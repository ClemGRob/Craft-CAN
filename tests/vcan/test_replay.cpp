// Émission sur un vcan jetable, observée et perturbée par des sockets indépendantes de Channel.
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <functional>
#include <utility>

#include "check.hpp"
#include "service/channel.hpp"

using namespace craftcan;
using namespace std::chrono_literals;

namespace {

constexpr ChannelOptions quick{300ms, 300ms, 200ms};

// Un autre nœud du bus. Il lit en continu : sa socket ne déborde pas pendant une rafale.
class Node {
public:
    explicit Node(const char* name) : fd_(::socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK, CAN_RAW)) {
        const int on = 1;
        ::setsockopt(fd_, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &on, sizeof on);
        sockaddr_can address{};
        address.can_family = AF_CAN;
        address.can_ifindex = static_cast<int>(::if_nametoindex(name));
        CHECK(::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
        reader_ = std::thread([this] { loop(); });
    }
    ~Node() {
        quit_ = true;
        reader_.join();
        ::close(fd_);
    }
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    void send(std::uint32_t id) const {
        can_frame f{};
        f.can_id = id > 0x7FF ? id | CAN_EFF_FLAG : id;
        f.can_dlc = 1;
        CHECK(::write(fd_, &f, sizeof f) == sizeof f);
    }
    // Trames reçues depuis le dernier appel, après un silence d'au moins `quiet`.
    std::vector<canfd_frame> read(std::chrono::milliseconds quiet = 5ms) {
        for (std::uint64_t before = ~0ULL; before != count_;) {
            before = count_;
            std::this_thread::sleep_for(quiet);
        }
        const std::lock_guard lock(mutex_);
        return std::exchange(frames_, {});
    }

private:
    void loop() {
        pollfd p{fd_, POLLIN, 0};
        while (!quit_) {
            if (::poll(&p, 1, 10) <= 0) continue;
            canfd_frame f{};
            while (::read(fd_, &f, sizeof f) > 0) {
                const std::lock_guard lock(mutex_);
                frames_.push_back(f);
                ++count_;
            }
        }
    }

    int fd_;
    std::atomic<bool> quit_{false};
    std::atomic<std::uint64_t> count_{0};
    std::mutex mutex_;
    std::vector<canfd_frame> frames_;
    std::thread reader_;
};

std::vector<Frame> make_trace(std::size_t count, std::chrono::microseconds period,
                              std::uint32_t id = 0x0A0102A1) {
    std::vector<Frame> trace(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& f = trace[i];
        f.t_ns = 1'000'000'000 + static_cast<std::int64_t>(i) * period.count() * 1000;
        f.id = id;
        if (id > 0x7FF) f.flags = Frame::Extended;
        f.len = 8;
        f.data[0] = static_cast<std::uint8_t>(i);
        f.data[1] = static_cast<std::uint8_t>(i >> 8);
    }
    return trace;
}

// Attend une condition en gardant la liaison vivante, sauf si keep_alive est faux.
bool wait_for(Channel& channel, const std::function<bool(const ChannelStatus&)>& done,
              std::chrono::milliseconds limit = 3s, bool keep_alive = true) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (keep_alive) channel.link_alive();
        if (done(channel.status())) return true;
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

bool stopped(const ChannelStatus& s) { return !s.replaying; }

void arm(Channel& channel) {
    if (channel.status().state == ChannelState::ListenOnly) {
        channel.set_state(ChannelState::Active);
    }
    channel.set_state(ChannelState::Armed);
}

std::vector<MessageKey> start(Channel& channel, std::vector<Frame> trace,
                              const std::set<MessageKey>& confirmed = {}) {
    return channel.start(channel.load(std::move(trace)), confirmed);
}

void test_states() {
    Channel channel("vcan0", 0, quick);
    Node node("vcan0");
    CHECK(channel.status().state == ChannelState::ListenOnly);
    CHECK(channel.status().is_virtual);
    CHECK_THROWS((channel.set_state(ChannelState::Armed), 0));  // pas de saut
    const auto trace = channel.load(make_trace(10, 1ms));
    CHECK_THROWS(channel.start(trace, {}));  // écoute seule
    channel.set_state(ChannelState::Active);
    CHECK_THROWS(channel.start(trace, {}));  // non armé
    channel.set_state(ChannelState::Armed);
    CHECK_THROWS(channel.start(trace, {}));      // pas encore assez écouté
    CHECK(wait_for(channel, [](auto&) { return false; }, 320ms) == false);
    CHECK_THROWS(channel.start(trace + 1, {}));  // pas la trace chargée
    CHECK(node.read(20ms).empty());
    CHECK(channel.start(trace, {}).empty());
    CHECK_THROWS(channel.start(trace, {}));      // déjà en cours
    CHECK_THROWS(channel.load(make_trace(1, 1ms)));
    channel.set_state(ChannelState::ListenOnly);  // redescendre arrête
    CHECK(!channel.status().replaying);
    CHECK(channel.status().state == ChannelState::ListenOnly);
}

void test_load_rejects() {
    Channel channel("vcan0", 0, quick);
    const auto refuse = [&](auto change) {
        auto trace = make_trace(3, 1ms);
        change(trace);
        CHECK_THROWS(channel.load(trace));
    };
    refuse([](auto& t) { t.clear(); });
    refuse([](auto& t) { t[1].t_ns = 0; });
    refuse([](auto& t) { t[0].t_ns = INT64_MIN; });
    refuse([](auto& t) { t[2].t_ns = INT64_MAX; });
    refuse([](auto& t) { t[1].channel = 1; });  // deux canaux mélangés
    refuse([](auto& t) { t[1].len = 9; });
    refuse([](auto& t) { t[1].id = 0x2000'0000; });
    refuse([](auto& t) { t[1].flags = 0; });  // ID trop grand pour 11 bits
    refuse([](auto& t) { t[1].flags |= Frame::Error; });
    refuse([](auto& t) { t[1].flags |= Frame::Fd; t[1].len = 13; });
}

void test_content_timing_and_end() {
    Channel channel("vcan0", 2, quick);
    Node node("vcan0");
    std::this_thread::sleep_for(310ms);
    auto trace = make_trace(200, 1ms);
    trace[5].id = 0x321;
    trace[5].flags = Frame::Fd | Frame::Brs;
    trace[5].len = 64;
    trace[5].data[63] = 0xAB;
    (void)channel.take_captured();
    arm(channel);
    CHECK(start(channel, trace).empty());
    CHECK(wait_for(channel, stopped));
    std::this_thread::sleep_for(60ms);
    const auto status = channel.status();
    CHECK(status.stop_reason == StopReason::EndOfTrace);
    CHECK(status.state == ChannelState::Armed);  // fin normale
    CHECK(status.sent == 200);
    CHECK(status.max_late_ns < 20'000'000);

    const auto seen = node.read();
    CHECK(seen.size() == 200);
    CHECK(seen.size() == 200 && seen[5].can_id == 0x321 && seen[5].len == 64 &&
          seen[5].flags & CANFD_BRS && seen[5].data[63] == 0xAB);
    CHECK(seen.size() == 200 && seen[199].can_id == (0x0A0102A1 | CAN_EFF_FLAG) &&
          seen[199].data[0] == 199);

    // Nos trames sont capturées et marquées, mais ne comptent pas comme une activité du bus.
    const auto captured = channel.take_captured();
    CHECK(captured.size() == 200);
    for (const auto& f : captured) CHECK(f.has(Frame::Tx) && f.channel == 2);
    if (captured.size() == 200) {
        const auto span = captured.back().t_ns - captured.front().t_ns;
        CHECK(std::abs(span - 199'000'000) < 20'000'000);
    }
    CHECK(channel.active_ids().empty());
    CHECK(start(channel, trace).empty());  // pas de faux conflit avec nous-mêmes
}

void test_conflict() {
    Channel channel("vcan0", 0, quick);
    Node node("vcan0");
    std::this_thread::sleep_for(310ms);
    const MessageKey sensor{0, true, 0x0A0102A1};
    const auto trace = make_trace(2000, 1ms);
    arm(channel);

    node.send(0x0A0102A1);
    node.send(0x123);  // hors de la trace
    std::this_thread::sleep_for(20ms);
    (void)node.read();
    channel.link_alive();
    CHECK(start(channel, trace) == std::vector{sensor});
    CHECK(!channel.status().replaying);
    CHECK(node.read(20ms).empty());  // rien n'est parti
    CHECK(start(channel, trace, {{0, false, 0x0A1}}) == std::vector{sensor});  // autre ID confirmé

    // Confirmé : le rejeu démarre, et ce même ID ne l'arrête pas.
    CHECK(start(channel, trace, {sensor}).empty());
    node.send(0x0A0102A1);
    CHECK(!wait_for(channel, stopped, 50ms));
    channel.stop();
    CHECK(channel.status().stop_reason == StopReason::User);
    CHECK(channel.status().state == ChannelState::Armed);

    // Un ancien ID est oublié. S'il réapparaît pendant le rejeu, on s'arrête et on désarme.
    CHECK(!wait_for(channel, [](auto&) { return false; }, 320ms));
    CHECK(start(channel, trace).empty());
    node.send(0x123);
    CHECK(!wait_for(channel, stopped, 50ms));
    node.send(0x0A0102A1);
    CHECK(wait_for(channel, stopped, 100ms));
    CHECK(channel.status().stop_reason == StopReason::Conflict);
    CHECK(channel.status().state == ChannelState::Active);
}

// Trames déjà reçues mais pas encore traitées au moment de start().
void test_conflict_pending_at_start() {
    Channel channel("vcan0", 0, quick);
    Node node("vcan0");
    std::this_thread::sleep_for(310ms);
    for (int i = 0; i < 30; ++i) {
        const std::uint32_t id = 0x0A000000U + static_cast<std::uint32_t>(i);  // jamais vu
        arm(channel);
        const auto trace = channel.load(make_trace(100, 1ms, id));
        (void)node.read();
        node.send(id);
        if (channel.start(trace, {}).empty()) {
            CHECK(wait_for(channel, stopped, 200ms));
            CHECK(channel.status().stop_reason == StopReason::Conflict);
            CHECK(channel.status().sent == 0);
        }
        CHECK(node.read().empty());  // rien n'est parti
    }
}

void test_emergency_stop() {
    Channel channel("vcan0", 0, {300ms, 0ms, 200ms});
    Node node("vcan0");
    // Trames toutes dues en même temps : le pire cas pour un arrêt.
    for (int i = 0; i < 40; ++i) {
        arm(channel);
        (void)node.read();
        CHECK(start(channel, make_trace(200'000, 0us)).empty());
        CHECK(wait_for(channel, [](auto& s) { return s.sent > 0 || !s.replaying; }));
        std::this_thread::sleep_for(std::chrono::microseconds(50 * i));
        channel.emergency_stop();
        const auto at_return = channel.status();
        CHECK(!at_return.replaying && at_return.state == ChannelState::Active);
        // Une rafale pareille peut aussi faire perdre des trames, ce qui arrête le rejeu avant nous.
        CHECK(at_return.stop_reason == StopReason::EmergencyStop ||
              at_return.stop_reason == StopReason::BusError);
        CHECK(at_return.sent > 0 && at_return.sent < at_return.total);
        // Tout ce que voit le bus était parti au retour de l'arrêt, rien de plus.
        // L'observateur peut en perdre sur une machine chargée, mais jamais en voir plus.
        const auto observed = node.read().size();
        CHECK(observed > 0 && observed <= at_return.sent);
        CHECK(channel.status().sent == at_return.sent);
        CHECK_THROWS(channel.start(at_return.loaded_trace, {}));  // il faut réarmer
    }
    // Rythme soutenu mais réaliste : 10 000 trames par seconde, et le motif est bien l'arrêt.
    arm(channel);
    CHECK(start(channel, make_trace(20'000, 100us)).empty());
    CHECK(wait_for(channel, [](auto& s) { return s.sent > 500; }));
    channel.emergency_stop();
    CHECK(channel.status().stop_reason == StopReason::EmergencyStop);
}

void test_close_while_replaying() {
    for (int i = 0; i < 40; ++i) {
        Channel channel("vcan0", 0, {300ms, 0ms, 200ms});
        arm(channel);
        CHECK(start(channel, make_trace(5000, 0us)).empty());
        if (i % 2 == 0) (void)channel.status();
    }
}

void test_link_loss() {
    Channel channel("vcan0", 0, quick);
    Node node("vcan0");
    std::this_thread::sleep_for(310ms);
    arm(channel);
    CHECK(start(channel, make_trace(5000, 1ms)).empty());
    channel.link_alive();
    const auto last_sign = monotonic_ns();
    CHECK(wait_for(channel, stopped, 1s, false));
    CHECK(channel.status().stop_reason == StopReason::LinkLost);
    CHECK(channel.status().state == ChannelState::Active);
    std::this_thread::sleep_for(60ms);
    const auto captured = channel.take_captured();
    CHECK(!captured.empty());
    const auto delay = captured.empty() ? 0 : captured.back().t_ns - last_sign;
    CHECK(delay > 200'000'000 && delay < 310'000'000);
    CHECK(node.read(20ms).size() == channel.status().sent);

    // Armé sans rejeu : désarmé aussi. Un signe de vie tardif ne réarme pas.
    arm(channel);
    std::this_thread::sleep_for(350ms);
    CHECK(channel.status().state == ChannelState::Active);
    CHECK(channel.status().stop_reason == StopReason::LinkLost);
    channel.link_alive();
    CHECK(channel.status().state == ChannelState::Active);

    // Liaison fermée : arrêt immédiat.
    arm(channel);
    CHECK(start(channel, make_trace(5000, 1ms)).empty());
    channel.link_lost();
    CHECK(!channel.status().replaying);
    CHECK(channel.status().stop_reason == StopReason::LinkLost);
}

void test_too_late() {
    Channel channel("vcan0", 0, {5s, 300ms, 200ms});
    Node node("vcan0");
    std::this_thread::sleep_for(310ms);
    arm(channel);
    CHECK(start(channel, make_trace(2000, 1ms)).empty());
    CHECK(wait_for(channel, [](auto& status) { return status.sent > 50; }));
    // Le programme est gelé 400 ms : il ne doit pas rattraper son retard en rafale.
    const auto self = ::getpid();
    const auto child = ::fork();
    if (child == 0) {
        ::kill(self, SIGSTOP);
        ::usleep(400'000);
        ::kill(self, SIGCONT);
        ::_exit(0);
    }
    ::waitpid(child, nullptr, 0);
    CHECK(wait_for(channel, stopped, 500ms));
    CHECK(channel.status().stop_reason == StopReason::TooLate);
    CHECK(channel.status().state == ChannelState::Active);
    CHECK(channel.status().sent < 200);
}

void test_interface_down() {
    Channel channel("vcan1", 0, quick);
    std::this_thread::sleep_for(310ms);
    arm(channel);
    CHECK(start(channel, make_trace(2000, 1ms)).empty());
    CHECK(std::system("ip link set vcan1 down") == 0);
    CHECK(wait_for(channel, stopped, 300ms));
    CHECK(channel.status().stop_reason == StopReason::BusError);
    CHECK(channel.status().state == ChannelState::Active);
    CHECK(!channel.status().error.empty());
    // Le temps passé interface coupée ne compte pas comme de l'écoute.
    std::this_thread::sleep_for(400ms);
    CHECK(std::system("ip link set vcan1 up") == 0);
    arm(channel);
    CHECK_THROWS(channel.start(channel.status().loaded_trace, {}));
    CHECK(!wait_for(channel, [](auto&) { return false; }, 400ms));
    CHECK(channel.start(channel.status().loaded_trace, {}).empty());
}

}  // namespace

void test_trace_numbers_are_unique() {
    Channel first("vcan0", 0, {300ms, 0ms, 200ms});
    Channel second("vcan1", 0, {300ms, 0ms, 200ms});
    const auto old = first.load(make_trace(3, 1ms));
    CHECK(second.load(make_trace(3, 1ms)) != old);
    arm(second);
    CHECK_THROWS(second.start(old, {}));
}

int main() {
    test_trace_numbers_are_unique();
    test_states();
    test_load_rejects();
    test_content_timing_and_end();
    test_conflict();
    test_conflict_pending_at_start();
    test_emergency_stop();
    test_close_while_replaying();
    test_link_loss();
    test_too_late();
    test_interface_down();
    return report();
}
