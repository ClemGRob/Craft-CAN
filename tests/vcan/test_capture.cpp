// Capture sur un vcan jetable. Les trames viennent d'une socket brute, pas de Craft CAN.
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>

#include "check.hpp"
#include "service/bus.hpp"

using namespace craftcan;
using namespace std::chrono_literals;

namespace {

int open_sender(const char* name) {
    const int fd = ::socket(PF_CAN, SOCK_RAW, CAN_RAW);
    const int on = 1;
    ::setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &on, sizeof on);
    sockaddr_can address{};
    address.can_family = AF_CAN;
    address.can_ifindex = static_cast<int>(::if_nametoindex(name));
    CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    return fd;
}

}  // namespace

int main() {
    const auto interfaces = list_interfaces();
    CHECK(interfaces.size() == 2);
    for (const auto& i : interfaces) CHECK(i.is_virtual && i.is_up);

    CHECK_THROWS(Bus("absente0", 0));

    Bus bus("vcan0", 3);
    const int sender = open_sender("vcan0");

    can_frame classic{};
    classic.can_id = 0x0A0102A1 | CAN_EFF_FLAG;
    classic.can_dlc = 8;
    std::memcpy(classic.data, "\x01\x02\x03\x04\x05\x06\x07\x08", 8);
    canfd_frame fd{};
    fd.can_id = 0x321;
    fd.len = 64;
    fd.flags = CANFD_BRS;
    fd.data[63] = 0xAB;

    const auto before = monotonic_ns();
    CHECK(::write(sender, &classic, sizeof classic) == sizeof classic);
    CHECK(::write(sender, &fd, sizeof fd) == sizeof fd);

    std::vector<Frame> frames;
    for (int i = 0; i < 20 && frames.size() < 2; ++i) bus.receive(frames, 100ms);
    const auto after = monotonic_ns();

    CHECK(frames.size() == 2);
    if (frames.size() == 2) {
        CHECK(key_of(frames[0]) == (MessageKey{3, true, 0x0A0102A1}));
        CHECK(frames[0].len == 8 && frames[0].data[7] == 8);
        CHECK(!frames[0].has(Frame::Tx));
        CHECK(key_of(frames[1]) == (MessageKey{3, false, 0x321}));
        CHECK(frames[1].has(Frame::Fd) && frames[1].has(Frame::Brs));
        CHECK(frames[1].len == 64 && frames[1].data[63] == 0xAB);
        // 1 ms de marge : les deux horloges ne sont pas lues au même instant.
        CHECK(frames[0].t_ns >= before - 1'000'000 && frames[1].t_ns <= after + 1'000'000);
        CHECK(frames[0].t_ns <= frames[1].t_ns + 1'000'000);
    }

    // L'heure est celle de l'arrivée, pas celle de la lecture. Le noyau active l'horodatage
    // en différé après l'ouverture de la socket, d'où plusieurs essais.
    bool kernel_time = false;
    for (int attempt = 0; attempt < 10 && !kernel_time; ++attempt) {
        frames.clear();
        CHECK(::write(sender, &classic, sizeof classic) == sizeof classic);
        ::usleep(60'000);
        CHECK(::write(sender, &classic, sizeof classic) == sizeof classic);
        ::usleep(60'000);
        bus.receive(frames, 100ms);
        CHECK(frames.size() == 2);
        kernel_time = frames.size() == 2 && frames[1].t_ns - frames[0].t_ns > 55'000'000 &&
                      monotonic_ns() - frames[1].t_ns > 55'000'000;
    }
    CHECK(kernel_time);

    frames.clear();
    bus.receive(frames, 0ms);
    CHECK(frames.empty());
    CHECK(bus.lost_frames() == 0);

    // Une lecture trop lente doit se voir, pas passer inaperçue.
    for (int i = 0; i < 200'000; ++i) (void)!::write(sender, &classic, sizeof classic);
    while (frames.size() < 200'000) {
        const auto count = frames.size();
        bus.receive(frames, 50ms);
        if (frames.size() == count) break;
    }
    CHECK(frames.size() + bus.lost_frames() == 200'000);
    CHECK(bus.lost_frames() > 0);

    ::close(sender);
    return report();
}
