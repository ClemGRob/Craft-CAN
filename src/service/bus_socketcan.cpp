#include <linux/can.h>
#include <linux/can/error.h>
#include <linux/can/raw.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <system_error>

#include "service/bus.hpp"

namespace craftcan {
namespace {

[[noreturn]] void fail(const std::string& what) {
    throw std::system_error(errno, std::generic_category(), what);
}

struct Socket {
    int fd;
    explicit Socket(int value, const char* what) : fd(value) {
        if (fd < 0) fail(what);
    }
    ~Socket() { ::close(fd); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
};

void enable(int fd, int level, int option, const char* what) {
    const int on = 1;
    if (::setsockopt(fd, level, option, &on, sizeof on) != 0) fail(what);
}

std::int64_t clock_ns(clockid_t clock) {
    timespec t{};
    ::clock_gettime(clock, &t);
    return t.tv_sec * 1'000'000'000LL + t.tv_nsec;
}

Interface parse_link(const nlmsghdr* header, bool& is_can) {
    Interface result;
    const auto* info = static_cast<const ifinfomsg*>(NLMSG_DATA(header));
    is_can = info->ifi_type == ARPHRD_CAN;
    result.is_up = (info->ifi_flags & IFF_UP) != 0;
    int size = static_cast<int>(IFLA_PAYLOAD(header));
    for (const rtattr* a = IFLA_RTA(info); RTA_OK(a, size); a = RTA_NEXT(a, size)) {
        if (a->rta_type == IFLA_IFNAME) {
            result.name = static_cast<const char*>(RTA_DATA(a));
        } else if (a->rta_type == IFLA_LINKINFO) {
            int nested = static_cast<int>(RTA_PAYLOAD(a));
            for (const auto* n = static_cast<const rtattr*>(RTA_DATA(a)); RTA_OK(n, nested);
                 n = RTA_NEXT(n, nested)) {
                if (n->rta_type == IFLA_INFO_KIND) {
                    const std::string_view kind(static_cast<const char*>(RTA_DATA(n)),
                                                RTA_PAYLOAD(n));
                    result.is_virtual = kind.substr(0, kind.find('\0')) == "vcan";
                }
            }
        }
    }
    return result;
}

}  // namespace

// Renvoie false si la liste a changé pendant la lecture : il faut recommencer.
static bool read_interfaces(std::vector<Interface>& result) {
    const Socket sock(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE), "netlink");
    struct {
        nlmsghdr header;
        ifinfomsg info;
    } request{};
    request.header.nlmsg_len = sizeof request;
    request.header.nlmsg_type = RTM_GETLINK;
    request.header.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    if (::send(sock.fd, &request, sizeof request, 0) < 0) fail("netlink");

    alignas(nlmsghdr) char buffer[32768];
    for (;;) {
        const auto received = ::recv(sock.fd, buffer, sizeof buffer, 0);
        if (received < 0) fail("netlink");
        auto size = static_cast<unsigned>(received);
        for (auto* h = reinterpret_cast<const nlmsghdr*>(buffer); NLMSG_OK(h, size);
             h = NLMSG_NEXT(h, size)) {
            if (h->nlmsg_flags & NLM_F_DUMP_INTR) return false;
            if (h->nlmsg_type == NLMSG_DONE) return true;
            if (h->nlmsg_type == NLMSG_ERROR) {
                errno = -static_cast<const nlmsgerr*>(NLMSG_DATA(h))->error;
                fail("netlink");
            }
            bool is_can = false;
            auto link = parse_link(h, is_can);
            if (is_can) result.push_back(std::move(link));
        }
    }
}

std::vector<Interface> list_interfaces() {
    for (int attempt = 0; attempt < 10; ++attempt) {
        std::vector<Interface> result;
        if (read_interfaces(result)) return result;
    }
    throw std::runtime_error("la liste des interfaces change sans cesse");
}

struct Bus::Impl {
    Socket sock;
    std::uint8_t channel;
    std::string name;
    std::int64_t last_t_ns = monotonic_ns();
    bool is_virtual = false;

    Impl(const std::string& interface, std::uint8_t ch)
        : sock(::socket(PF_CAN, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, CAN_RAW), "socket CAN"),
          channel(ch),
          name(interface) {
        sockaddr_can address{};
        address.can_family = AF_CAN;
        address.can_ifindex = static_cast<int>(::if_nametoindex(interface.c_str()));
        // Un index nul ouvrirait toutes les interfaces à la fois.
        if (address.can_ifindex == 0) fail("interface " + interface);

        enable(sock.fd, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, "CAN FD");
        // Nos trames nous reviennent, marquées MSG_CONFIRM : on les distingue de celles des autres.
        enable(sock.fd, SOL_CAN_RAW, CAN_RAW_RECV_OWN_MSGS, "réception de nos trames");
        enable(sock.fd, SOL_SOCKET, SO_TIMESTAMPNS, "horodatage");
        // Sans CAP_NET_ADMIN, le noyau limite cette valeur à net.core.rmem_max.
        const int buffer = 8 * 1024 * 1024;
        if (::setsockopt(sock.fd, SOL_SOCKET, SO_RCVBUFFORCE, &buffer, sizeof buffer) != 0)
            ::setsockopt(sock.fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof buffer);
        const can_err_mask_t errors = CAN_ERR_MASK;
        if (::setsockopt(sock.fd, SOL_CAN_RAW, CAN_RAW_ERR_FILTER, &errors, sizeof errors) != 0)
            fail("trames d'erreur");
        if (::bind(sock.fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0)
            fail("interface " + interface);
        for (const auto& i : list_interfaces())
            if (i.name == interface) is_virtual = i.is_virtual;
    }

    // Le noyau horodate avec la date, qui peut sauter. On mesure l'âge de la trame, puis on le
    // retranche de l'horloge monotone. Le résultat reste entre la trame précédente et maintenant.
    std::int64_t to_monotonic(const timespec& stamp) {
        const auto age =
            clock_ns(CLOCK_REALTIME) - (stamp.tv_sec * 1'000'000'000LL + stamp.tv_nsec);
        const auto now = monotonic_ns();
        return last_t_ns = std::clamp<std::int64_t>(now - age, last_t_ns, now);
    }

    // Renvoie false quand il n'y a plus rien à lire.
    bool read_one(std::vector<Frame>& out) {
        canfd_frame raw{};
        iovec io{&raw, sizeof raw};
        alignas(cmsghdr) char control[128];
        msghdr message{};
        message.msg_iov = &io;
        message.msg_iovlen = 1;
        message.msg_control = control;
        message.msg_controllen = sizeof control;

        const auto size = ::recvmsg(sock.fd, &message, 0);
        if (size < 0) {
            if (errno == EAGAIN) return false;
            if (errno == EINTR) return true;
            fail("lecture sur " + name);
        }
        if (size != CAN_MTU && size != CANFD_MTU) return true;

        Frame frame;
        frame.channel = channel;
        frame.t_ns = monotonic_ns();
        for (auto* c = CMSG_FIRSTHDR(&message); c != nullptr; c = CMSG_NXTHDR(&message, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_TIMESTAMPNS) continue;
            timespec stamp;
            std::memcpy(&stamp, CMSG_DATA(c), sizeof stamp);
            frame.t_ns = to_monotonic(stamp);
        }
        if (message.msg_flags & MSG_CONFIRM) frame.flags |= Frame::Tx;
        if (raw.can_id & CAN_ERR_FLAG) {
            frame.flags |= Frame::Error;
            frame.id = raw.can_id & CAN_ERR_MASK;
        } else if (raw.can_id & CAN_EFF_FLAG) {
            frame.flags |= Frame::Extended;
            frame.id = raw.can_id & CAN_EFF_MASK;
        } else {
            frame.id = raw.can_id & CAN_SFF_MASK;
        }
        if (raw.can_id & CAN_RTR_FLAG) frame.flags |= Frame::Remote;
        if (size == CANFD_MTU) {
            frame.flags |= Frame::Fd;
            if (raw.flags & CANFD_BRS) frame.flags |= Frame::Brs;
            if (raw.flags & CANFD_ESI) frame.flags |= Frame::Esi;
        }
        frame.len = std::min<std::uint8_t>(raw.len, size == CANFD_MTU ? 64 : 8);
        std::copy_n(raw.data, frame.len, frame.data.begin());
        out.push_back(frame);
        return true;
    }
};

Bus::Bus(const std::string& interface, std::uint8_t channel)
    : impl_(std::make_unique<Impl>(interface, channel)) {}
Bus::~Bus() = default;

bool Bus::receive(std::vector<Frame>& out, std::chrono::milliseconds timeout) {
    pollfd p{impl_->sock.fd, POLLIN, 0};
    const int ready = ::poll(&p, 1, static_cast<int>(timeout.count()));
    if (ready < 0 && errno != EINTR) fail("attente sur " + impl_->name);
    if (ready < 0) return false;
    // Borne la durée d'un appel quand le bus émet plus vite que la lecture.
    for (int i = 0; i < 4096; ++i)
        if (!impl_->read_one(out)) return true;
    return false;
}

bool Bus::send(const Frame& frame) {
    canfd_frame raw{};
    raw.can_id = frame.id;
    if (frame.has(Frame::Extended)) raw.can_id |= CAN_EFF_FLAG;
    if (frame.has(Frame::Remote)) raw.can_id |= CAN_RTR_FLAG;
    raw.len = frame.len;
    if (frame.has(Frame::Brs)) raw.flags |= CANFD_BRS;
    if (frame.has(Frame::Esi)) raw.flags |= CANFD_ESI;
    std::copy_n(frame.data.begin(), frame.len, raw.data);
    const std::size_t size = frame.has(Frame::Fd) ? CANFD_MTU : CAN_MTU;
    if (::send(impl_->sock.fd, &raw, size, MSG_DONTWAIT) == static_cast<ssize_t>(size)) return true;
    if (errno == ENOBUFS || errno == EAGAIN || errno == EINTR) return false;
    fail("émission sur " + impl_->name);
}

bool Bus::is_virtual() const { return impl_->is_virtual; }

bool Bus::is_up() const {
    ifreq request{};
    impl_->name.copy(request.ifr_name, IFNAMSIZ - 1);
    return ::ioctl(impl_->sock.fd, SIOCGIFFLAGS, &request) == 0 && (request.ifr_flags & IFF_UP);
}

bool Bus::supports_fd() const {
    ifreq request{};
    impl_->name.copy(request.ifr_name, IFNAMSIZ - 1);
    return ::ioctl(impl_->sock.fd, SIOCGIFMTU, &request) == 0 && request.ifr_mtu == CANFD_MTU;
}

std::uint64_t Bus::lost_frames() const {
    // Lu sur la socket et non avec les trames, sinon les pertes en fin de rafale restent invisibles.
    std::uint32_t info[SK_MEMINFO_VARS]{};
    socklen_t size = sizeof info;
    if (::getsockopt(impl_->sock.fd, SOL_SOCKET, SO_MEMINFO, info, &size) != 0)
        fail("comptage des pertes");
    return info[SK_MEMINFO_DROPS];
}

}  // namespace craftcan
