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

#include "check.hpp"
#include "service/channel.hpp"

using namespace craftcan;
using namespace std::chrono_literals;

namespace {

constexpr ChannelOptions quick{300ms, 300ms, 200ms};

// Un autre nœud du bus.
class Node {
public:
    explicit Node(const char* name) : fd_(::socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK, CAN_RAW)) {
        const int on = 1;
        const int buffer = 8 * 1024 * 1024;
        ::setsockopt(fd_, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &on, sizeof on);
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUFFORCE, &buffer, sizeof buffer);
        sockaddr_can address{};
        address.can_family = AF_CAN;
        address.can_ifindex = static_cast<int>(::if_nametoindex(name));
        CHECK(::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    }
    ~Node() { ::close(fd_); }
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    void send(std::uint32_t id) const {
        can_frame f{};
        f.can_id = id > 0x7FF ? id | CAN_EFF_FLAG : id;
        f.can_dlc = 1;
        CHECK(::write(fd_, &f, sizeof f) == sizeof f);
    }
    // Trames reçues jusqu'à un silence de `quiet`.
    std::vector<canfd_frame> read(std::chrono::milliseconds quiet = 0ms) const {
        std::vector<canfd_frame> frames;
        pollfd p{fd_, POLLIN, 0};
        while (::poll(&p, 1, static_cast<int>(quiet.count())) > 0) {
            canfd_frame f{};
            if (::read(fd_, &f, sizeof f) <= 0) break;
            frames.push_back(f);
        }
        return frames;
    }

private:
    int fd_;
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
    const Node node("vcan0");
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
    refuse([](auto& t) { t[1].len = 9; });
    refuse([](auto& t) { t[1].id = 0x2000'0000; });
    refuse([](auto& t) { t[1].flags = 0; });  // ID trop grand pour 11 bits
    refuse([](auto& t) { t[1].flags |= Frame::Error; });
    refuse([](auto& t) { t[1].flags |= Frame::Fd; t[1].len = 13; });
}

void test_content_timing_and_end() {
    Channel channel("vcan0", 2, quick);
    const Node node("vcan0");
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
    CHECK(status.max_late_ns < 50'000'000);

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
        CHECK(std::abs(span - 199'000'000) < 50'000'000);
    }
    CHECK(channel.active_ids().empty());
    CHECK(start(channel, trace).empty());  // pas de faux conflit avec nous-mêmes
}

void test_conflict() {
    Channel channel("vcan0", 0, quick);
    const Node node("vcan0");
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

void test_emergency_stop() {
    Channel channel("vcan0", 0, quick);
    const Node node("vcan0");
    std::this_thread::sleep_for(310ms);
    // Trames toutes dues en même temps : le pire cas pour un arrêt.
    for (int i = 0; i < 40; ++i) {
        arm(channel);
        CHECK(start(channel, make_trace(200'000, 0us)).empty());
        std::this_thread::sleep_for(std::chrono::microseconds(100 * i));
        channel.emergency_stop();
        const auto status = channel.status();
        (void)node.read();  // ce qui est parti avant le retour de emergency_stop
        CHECK(!status.replaying && status.state == ChannelState::Active);
        CHECK(status.stop_reason == StopReason::EmergencyStop);
        CHECK(status.sent < status.total);
        CHECK(node.read(5ms).empty());
        CHECK_THROWS(channel.start(status.loaded_trace, {}));  // il faut réarmer
    }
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
    const Node node("vcan0");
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
    (void)node.read();
    CHECK(node.read(20ms).empty());

    // Armé sans rejeu : désarmé aussi. Un signe de vie tardif ne réarme pas.
    arm(channel);
    std::this_thread::sleep_for(350ms);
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
    const Node node("vcan0");
    std::this_thread::sleep_for(310ms);
    arm(channel);
    CHECK(start(channel, make_trace(2000, 1ms)).empty());
    std::this_thread::sleep_for(50ms);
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
    CHECK(std::system("ip link set vcan1 up") == 0);
}

}  // namespace

int main() {
    test_states();
    test_load_rejects();
    test_content_timing_and_end();
    test_conflict();
    test_emergency_stop();
    test_close_while_replaying();
    test_link_loss();
    test_too_late();
    test_interface_down();
    return report();
}
