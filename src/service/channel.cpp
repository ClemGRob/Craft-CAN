#include "service/channel.hpp"

#include <algorithm>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace craftcan {
namespace {

using namespace std::chrono_literals;

constexpr std::int64_t max_timestamp_ns = std::int64_t{1} << 62;  // 146 ans
constexpr std::size_t max_pending = 1'000'000;

std::int64_t ns(std::chrono::nanoseconds d) { return d.count(); }

std::chrono::steady_clock::time_point at(std::int64_t t) {
    return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(t));
}

bool valid_length(const Frame& f) {
    if (!f.has(Frame::Fd)) return f.len <= 8;
    constexpr std::uint8_t allowed[] = {12, 16, 20, 24, 32, 48, 64};
    return f.len <= 8 || std::ranges::find(allowed, f.len) != std::end(allowed);
}

}  // namespace

// Un std::mutex n'est pas équitable : en rafale, le rejeu le reprendrait sans cesse et un arrêt
// d'urgence attendrait la fin de la rafale. On annonce donc l'attente, et le rejeu cède la place.
class Channel::Guard {
public:
    explicit Guard(const Channel& channel) : mutex_(channel.mutex_) {
        ++channel.waiting_;
        mutex_.lock();
        --channel.waiting_;
    }
    ~Guard() { mutex_.unlock(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

private:
    std::mutex& mutex_;
};

Channel::Channel(const std::string& interface, std::uint8_t index, ChannelOptions options)
    : interface_(interface), index_(index), options_(options), bus_(interface, index) {
    listening_since_ns_ = monotonic_ns();
    receiver_ = std::thread([this] { receive_loop(); });
    replayer_ = std::thread([this] { replay_loop(); });
}

Channel::~Channel() {
    {
        const Guard lock(*this);
        halt(StopReason::User, true);
        quit_ = true;
    }
    wake_.notify_all();
    replayer_.join();
    receiver_.join();
}

ChannelStatus Channel::status() const {
    const Guard lock(*this);
    ChannelStatus s;
    s.interface = interface_;
    s.is_virtual = bus_.is_virtual();
    s.state = state_;
    s.replaying = replaying_;
    s.stop_reason = stop_reason_;
    s.error = error_;
    s.loaded_trace = trace_number_;
    s.sent = next_;
    s.total = trace_.size();
    s.replay_start_ns = start_ns_;
    s.max_late_ns = max_late_ns_;
    s.received = received_;
    s.lost = bus_.lost_frames() + dropped_;
    return s;
}

std::vector<Frame> Channel::take_captured() {
    const Guard lock(*this);
    return std::exchange(captured_, {});
}

std::set<MessageKey> Channel::active_ids() const {
    const Guard lock(*this);
    return active_ids_locked();
}

std::set<MessageKey> Channel::active_ids_locked() const {
    const auto oldest = monotonic_ns() - ns(options_.conflict_window);
    std::set<MessageKey> ids;
    for (const auto& [key, seen] : last_seen_)
        if (seen >= oldest) ids.insert(key);
    return ids;
}

void Channel::set_state(ChannelState state) {
    const Guard lock(*this);
    if (state == ChannelState::Armed) {
        if (state_ == ChannelState::Armed) return;
        if (state_ != ChannelState::Active)
            throw std::logic_error("activez le canal avant de l'armer");
        // Sur une vraie interface, l'écoute seule et la purge de la file du noyau demandent
        // de configurer le lien. Tant que ce n'est pas fait, on n'émet que sur vcan.
        if (!bus_.is_virtual())
            throw std::logic_error("armement refusé : " + interface_ + " n'est pas un bus virtuel");
        link_seen_ns_ = monotonic_ns();
        stop_reason_ = StopReason::None;
        error_.clear();
    } else if (state_ == ChannelState::Armed) {
        halt(StopReason::User, true);
    }
    state_ = state;
    wake_.notify_all();
}

std::uint32_t Channel::load(std::vector<Frame> trace) {
    if (trace.empty()) throw std::invalid_argument("la trace à rejouer est vide");
    const bool fd_allowed = bus_.supports_fd();
    std::set<MessageKey> ids;
    const auto origin = trace.front().t_ns;
    const auto source_channel = trace.front().channel;
    if (origin < 0 || trace.back().t_ns > max_timestamp_ns)
        throw std::invalid_argument("la trace contient un horodatage invalide");
    std::int64_t previous = origin;
    for (auto& f : trace) {
        if (f.channel != source_channel)
            throw std::invalid_argument("choisissez les messages d'un seul canal à la fois");
        if (f.t_ns < previous) throw std::invalid_argument("la trace n'est pas triée");
        previous = f.t_ns;
        if (f.has(Frame::Error))
            throw std::invalid_argument("une trame d'erreur ne se rejoue pas");
        if (!valid_length(f) || f.id > (f.has(Frame::Extended) ? 0x1FFF'FFFFU : 0x7FFU))
            throw std::invalid_argument("la trace contient une trame invalide");
        if (f.has(Frame::Fd) && !fd_allowed)
            throw std::invalid_argument(interface_ + " n'accepte pas les trames CAN FD");
        f.channel = index_;
        f.t_ns -= origin;
        ids.insert(key_of(f));
    }
    const Guard lock(*this);
    if (replaying_) throw std::logic_error("un rejeu est en cours");
    trace_.swap(trace);  // l'ancienne trace est libérée après le verrou
    trace_ids_.swap(ids);
    next_ = 0;
    static std::atomic<std::uint32_t> last_number{0};
    return trace_number_ = ++last_number;
}

std::vector<MessageKey> Channel::start(std::uint32_t trace,
                                       const std::set<MessageKey>& confirmed) {
    const Guard lock(*this);
    if (state_ != ChannelState::Armed) throw std::logic_error("le canal n'est pas armé");
    if (replaying_) throw std::logic_error("un rejeu est déjà en cours");
    if (trace == 0 || trace != trace_number_)
        throw std::logic_error("la trace à rejouer a changé : préparez-la de nouveau");
    const auto now = monotonic_ns();
    if (now - link_seen_ns_ > ns(options_.link_timeout)) throw std::logic_error("liaison perdue");
    if (listening_since_ns_ == 0) throw std::logic_error("le bus n'est pas encore lisible");
    const auto missing = ns(options_.conflict_window) - (now - listening_since_ns_);
    if (missing > 0)
        throw std::logic_error("écoute du bus en cours, réessayez dans " +
                               std::to_string(missing / 1'000'000'000 + 1) + " s");
    std::vector<MessageKey> conflicts;
    for (const auto& key : active_ids_locked())
        if (trace_ids_.contains(key) && !confirmed.contains(key)) conflicts.push_back(key);
    if (!conflicts.empty()) return conflicts;

    confirmed_ = confirmed;
    next_ = 0;
    max_late_ns_ = 0;
    stop_reason_ = StopReason::None;
    error_.clear();
    start_ns_ = 0;  // fixé au départ réel
    // Une trame d'un autre nœud attend peut-être encore dans la socket, ou dans une lecture en
    // cours. La deuxième lecture à venir commence forcément après cet instant et la verra.
    first_send_read_ = complete_reads_ + 2;
    replaying_ = true;
    wake_.notify_all();
    return {};
}

void Channel::stop() {
    const Guard lock(*this);
    if (replaying_) halt(StopReason::User, false);
}

void Channel::emergency_stop() {
    const Guard lock(*this);
    halt(StopReason::EmergencyStop, true);
}

void Channel::link_alive() {
    const Guard lock(*this);
    // Un signe de vie tardif ne ranime pas une liaison déjà perdue.
    const auto now = monotonic_ns();
    if (state_ == ChannelState::Armed && now - link_seen_ns_ > ns(options_.link_timeout))
        halt(StopReason::LinkLost, true);
    link_seen_ns_ = now;
}

void Channel::link_lost() {
    const Guard lock(*this);
    halt(StopReason::LinkLost, true);
}

void Channel::halt(StopReason reason, bool disarm) {
    if (state_ != ChannelState::Armed) return;
    replaying_ = false;
    stop_reason_ = reason;
    if (disarm) state_ = ChannelState::Active;
    wake_.notify_all();
}

// On a pu manquer les trames d'un autre nœud : arrêt, et l'écoute repart de zéro.
void Channel::observation_broken(const std::string& why) {
    halt(StopReason::BusError, true);
    error_ = why;
    listening_since_ns_ = 0;
}

void Channel::receive_loop() {
    std::vector<Frame> batch;
    for (;;) {
        batch.clear();
        bool complete = false;
        std::string failure;
        try {
            complete = bus_.receive(batch, 50ms);
            if (!bus_.is_up()) failure = "l'interface " + interface_ + " est coupée";
        } catch (const std::system_error& e) {
            failure = e.what();
        }
        {
            const Guard lock(*this);
            if (quit_) return;
            for (const auto& f : batch) {
                if (f.has(Frame::Tx) || f.has(Frame::Error)) continue;
                const auto key = key_of(f);
                last_seen_[key] = f.t_ns;
                if (replaying_ && trace_ids_.contains(key) && !confirmed_.contains(key))
                    halt(StopReason::Conflict, true);
            }
            received_ += batch.size();
            // Borne la mémoire si personne ne vient chercher les trames.
            if (captured_.size() < max_pending)
                captured_.insert(captured_.end(), batch.begin(), batch.end());
            else
                dropped_ += batch.size();
            if (!failure.empty()) observation_broken(failure);
            if (const auto lost = bus_.lost_frames(); lost != lost_) {
                lost_ = lost;
                observation_broken("trames reçues perdues : la machine ne suit pas");
            }
            if (complete && failure.empty()) {
                ++complete_reads_;
                if (listening_since_ns_ == 0) listening_since_ns_ = monotonic_ns();
                if (replaying_) wake_.notify_all();
            }
        }
        if (!failure.empty()) std::this_thread::sleep_for(50ms);
    }
}

void Channel::replay_loop() {
#ifdef __linux__
    // Par défaut le noyau peut retarder un réveil de 50 µs pour les regrouper.
    ::prctl(PR_SET_TIMERSLACK, 1UL);
#endif
    std::unique_lock lock(mutex_);
    while (!quit_) {
        if (waiting_ > 0) {
            lock.unlock();
            while (waiting_ > 0) std::this_thread::yield();
            lock.lock();
            continue;  // tout a pu changer entre-temps, quit_ compris
        }
        if (state_ != ChannelState::Armed) {
            wake_.wait(lock);
            continue;
        }
        const auto now = monotonic_ns();
        const auto link_deadline = link_seen_ns_ + ns(options_.link_timeout);
        if (now > link_deadline) {
            halt(StopReason::LinkLost, true);
        } else if (!replaying_) {
            wake_.wait_until(lock, at(link_deadline + 1));
        } else if (complete_reads_ < first_send_read_) {
            wake_.wait_until(lock, at(link_deadline + 1));
        } else if (start_ns_ == 0) {
            start_ns_ = now;
        } else if (next_ == trace_.size()) {
            halt(StopReason::EndOfTrace, false);
        } else if (const auto due = start_ns_ + trace_[next_].t_ns;
                   due > now) {
            wake_.wait_until(lock, at(std::min(due, link_deadline + 1)));
        } else if (now - due > ns(options_.max_late)) {
            halt(StopReason::TooLate, true);
        } else {
            max_late_ns_ = std::max(max_late_ns_, now - due);
            send_next(lock, now);
        }
    }
}

void Channel::send_next(std::unique_lock<std::mutex>& lock, std::int64_t now) {
    try {
        if (bus_.send(trace_[next_])) {
            ++next_;
        } else {
            // File pleine : on rend le verrou et on réessaie, jusqu'à max_late.
            wake_.wait_until(lock, at(now + 500'000));
        }
    } catch (const std::system_error& e) {
        halt(StopReason::BusError, true);
        error_ = e.what();
    }
}

}  // namespace craftcan
