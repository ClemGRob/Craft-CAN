#include "service/trace_file.hpp"

#include <charconv>
#include <istream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace craftcan {
namespace {

using View = std::string_view;
constexpr std::int64_t billion = 1000000000;
constexpr unsigned dlc_lengths[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};

bool space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

View token(View& text) {
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    const auto end = text.find_first_of(" \t\r");
    const auto result = text.substr(0, end);
    text.remove_prefix(result.size());
    return result;
}

bool empty(View text) { return token(text).empty(); }

template <typename T>
bool number(View text, T& value, int base = 10) {
    if (text.empty()) return false;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    return error == std::errc{} && end == text.data() + text.size();
}

bool timestamp(View text, std::int64_t& value, bool fraction_required) {
    const auto dot = text.find('.');
    std::uint64_t seconds = 0;
    if (!number(text.substr(0, dot), seconds)) return false;
    std::uint64_t fraction = 0;
    if (dot != View::npos) {
        const auto digits = text.substr(dot + 1);
        if (digits.empty() || digits.size() > 9 || !number(digits, fraction)) return false;
        for (auto i = digits.size(); i < 9; ++i) fraction *= 10;
    } else if (fraction_required) {
        return false;
    }
    const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (seconds > maximum / billion || seconds * billion > maximum - fraction) return false;
    value = static_cast<std::int64_t>(seconds * billion + fraction);
    return true;
}

bool ascii(View text) {
    for (unsigned char c : text)
        if (c > 126 || (c < 32 && c != '\t' && c != '\r')) return false;
    return true;
}

bool identifier(View text, Frame& frame, int base) {
    if (!text.empty() && text.back() == 'x') {
        frame.flags |= Frame::Extended;
        text.remove_suffix(1);
    }
    return number(text, frame.id, base) &&
           frame.id <= (frame.has(Frame::Extended) ? 0x1FFFFFFFU : 0x7FFU);
}

bool candump(View line, Frame& frame, View& channel) {
    if (!ascii(line)) return false;
    const auto time = token(line);
    if (time.size() < 3 || time.front() != '(' || time.back() != ')' ||
        !timestamp(time.substr(1, time.size() - 2), frame.t_ns, true)) return false;
    channel = token(line);
    if (channel.empty()) return false;
    const auto message = token(line);
    const auto hash = message.find('#');
    if (hash != 3 && hash != 8) return false;
    if (!number(message.substr(0, hash), frame.id, 16)) return false;
    if (hash == 3) {
        if (frame.id > 0x7FF) return false;
    } else {
        if (frame.id > 0x3FFFFFFF) return false;
        if (frame.id & 0x20000000) {
            frame.flags |= Frame::Error;
            frame.id &= 0x1FFFFFFF;
        } else {
            frame.flags |= Frame::Extended;
        }
    }
    auto data = message.substr(hash + 1);
    if (!data.empty() && data.front() == 'R') {
        frame.flags |= Frame::Remote;
        data.remove_prefix(1);
        unsigned length = 0;
        if ((!data.empty() && !number(data, length)) || length > 8) return false;
        frame.len = static_cast<std::uint8_t>(length);
    } else {
        if (!data.empty() && data.front() == '#') {
            if (data.size() < 2) return false;
            unsigned flags = 0;
            if (!number(data.substr(1, 1), flags, 16)) return false;
            frame.flags |= Frame::Fd;
            if (flags & 1) frame.flags |= Frame::Brs;
            if (flags & 2) frame.flags |= Frame::Esi;
            data.remove_prefix(2);
        }
        if (data.size() % 2 || data.size() > (frame.has(Frame::Fd) ? 128U : 16U)) return false;
        frame.len = static_cast<std::uint8_t>(data.size() / 2);
        for (unsigned i = 0; i < frame.len; ++i)
            if (!number(data.substr(i * 2, 2), frame.data[i], 16)) return false;
    }
    const auto direction = token(line);
    if (direction == "T") frame.flags |= Frame::Tx;
    else if (!direction.empty() && direction != "R") return false;
    return empty(line);
}

// Après les données, CANoe ajoute durée, longueur en bits, puis des drapeaux en hexadécimal.
// Leur bit 12 (EDL) distingue le CAN FD d'une trame classique journalisée au même format.
bool classic_in_fd_line(View rest) {
    token(rest);
    token(rest);
    std::uint32_t flags = 0;
    return number(token(rest), flags, 16) && (flags & 0x1000) == 0;
}

// 0 : événement ignoré, 1 : trame, -1 : ligne CAN illisible.
int asc(View line, Frame& frame, View& channel, int base) {
    const auto time = token(line);
    auto bus = token(line);
    const bool fd = bus == "CANFD";
    if (fd) bus = token(line);
    unsigned bus_number = 0;
    if (!fd && !number(bus, bus_number)) return 0;
    channel = bus;
    auto id = token(line);
    if (!fd && (id == "Statistic:" || id == "Statistics:" || id == "BusLoad")) return 0;
    if (!fd && id == "ErrorFrame") {
        frame.flags = Frame::Error;
        return timestamp(time, frame.t_ns, false) ? 1 : -1;
    }
    View direction;
    if (fd) {
        direction = id;
        id = token(line);
    } else {
        direction = token(line);
    }
    if (!fd && direction != "Rx" && direction != "Tx") return 0;
    if (!timestamp(time, frame.t_ns, false) || !number(bus, bus_number) || bus_number == 0 ||
        (direction != "Rx" && direction != "Tx")) return -1;
    if (id == "ErrorFrame") {
        frame.flags = Frame::Error;
        return 1;
    }
    if (!identifier(id, frame, base)) return -1;
    if (fd) {
        frame.flags |= Frame::Fd;
        auto brs_text = token(line);
        if (brs_text != "0" && brs_text != "1") brs_text = token(line);
        unsigned brs = 0, esi = 0, dlc = 0, length = 0;
        if (!number(brs_text, brs) || brs > 1 || !number(token(line), esi) || esi > 1 ||
            !number(token(line), dlc, 16) || dlc > 15 || !number(token(line), length) ||
            length != dlc_lengths[dlc]) return -1;
        if (brs) frame.flags |= Frame::Brs;
        if (esi) frame.flags |= Frame::Esi;
        frame.len = static_cast<std::uint8_t>(length);
    } else {
        const auto kind = token(line);
        if (kind != "d" && kind != "r") return -1;
        unsigned length = 0;
        if (kind == "r") {
            frame.flags |= Frame::Remote;
            auto after = line;
            if (number(token(after), length)) line = after;
        } else if (!number(token(line), length)) {
            return -1;
        }
        if (length > 8) return -1;
        frame.len = static_cast<std::uint8_t>(length);
    }
    if (!frame.has(Frame::Remote))
        for (unsigned i = 0; i < frame.len; ++i)
            if (!number(token(line), frame.data[i], base)) return -1;
    // Une trame classique avec plus d'octets qu'annoncé est incohérente.
    auto rest = line;
    if (std::uint64_t extra = 0; !fd && number(token(rest), extra, 16)) return -1;
    if (fd && frame.len <= 8 && classic_in_fd_line(line))
        frame.flags &= static_cast<std::uint8_t>(~(Frame::Fd | Frame::Brs | Frame::Esi));
    return 1;  // les champs suivants varient selon l'outil et ne changent pas la trame
}

void digits(std::string& out, std::uint64_t value, int base = 10, unsigned width = 0) {
    char buffer[32];
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value, base);
    (void)error;
    const auto size = static_cast<unsigned>(end - buffer);
    if (size < width) out.append(width - size, '0');
    out.append(buffer, end);
}

}  // namespace

TraceFile read_trace(std::istream& in) {
    enum class Format { Unknown, Candump, Asc };
    Format format = Format::Unknown;
    TraceFile result;
    std::string storage;
    std::size_t line_number = 0;
    int base = 16;
    bool relative = false;
    std::int64_t elapsed = 0;
    const auto reject = [&] {
        ++result.rejected_lines;
        if (result.errors.size() < 10)
            result.errors.push_back("Ligne " + std::to_string(line_number) + " : trame illisible");
    };
    while (std::getline(in, storage)) {
        ++line_number;
        View line = storage;
        const auto first = token(line);
        if (first.empty() || first.starts_with("//")) continue;
        const bool header = first == "date" || first == "base" || first == "timestamps" ||
                            first == "internal" || first == "Begin" || first == "End" || first == "Start";
        if (format == Format::Unknown) {
            if (first.front() == '(') format = Format::Candump;
            else if (header) format = Format::Asc;
            else {
                Frame probe;
                View channel;
                if (asc(storage, probe, channel, base) != 0) format = Format::Asc;
            }
        }
        if (format == Format::Asc && header) {
            if (first == "base") {
                const auto setting = token(line);
                if (setting == "dec") base = 10;
                else if (setting == "hex") base = 16;
                const auto key = token(line);
                if (key == "timestamps") relative = token(line) == "relative";
            } else if (first == "timestamps") {
                relative = token(line) == "relative";
            }
            continue;
        }
        if (format == Format::Unknown) continue;
        Frame frame;
        View channel;
        const int status = format == Format::Candump ? (candump(storage, frame, channel) ? 1 : -1)
                                                    : asc(storage, frame, channel, base);
        // Chaque délai relatif compte, même celui d'un événement ignoré ou d'une ligne illisible.
        if (format == Format::Asc && relative) {
            std::int64_t delta = 0;
            if (timestamp(first, delta, false)) {
                if (delta > std::numeric_limits<std::int64_t>::max() - elapsed) {
                    reject();
                    continue;
                }
                elapsed += delta;
                frame.t_ns = elapsed;
            }
        }
        // Sans fin de ligne, une trame coupée peut ressembler à une trame plus courte.
        if (status < 0 || (status > 0 && in.eof())) {
            reject();
            continue;
        }
        if (status == 0) continue;
        std::size_t index = 0;
        while (index < result.channels.size() && result.channels[index] != channel) ++index;
        if (index == result.channels.size()) {
            if (index == 256) throw std::runtime_error("Plus de 256 canaux dans la trace");
            result.channels.emplace_back(channel);
        }
        frame.channel = static_cast<std::uint8_t>(index);
        result.frames.push_back(frame);
    }
    if (in.bad()) throw std::runtime_error("Lecture de la trace impossible");
    if (format == Format::Unknown) throw std::runtime_error("Format de trace non reconnu");
    return result;
}

void append_candump(std::string& out, const Frame& frame, const std::string& channel) {
    if (frame.t_ns < 0 || frame.len > (frame.has(Frame::Fd) ? 64 : 8) ||
        frame.id > ((frame.has(Frame::Extended) || frame.has(Frame::Error)) ? 0x1FFFFFFFU : 0x7FFU) ||
        (frame.has(Frame::Remote) && frame.has(Frame::Fd)) ||
        (frame.has(Frame::Error) && frame.has(Frame::Extended)) ||
        (!frame.has(Frame::Fd) && (frame.has(Frame::Brs) || frame.has(Frame::Esi))) ||
        channel.empty() || !ascii(channel) || channel.find_first_of(" \t\r") != std::string::npos)
        throw std::runtime_error("Trame ou canal candump invalide");
    out += '(';
    digits(out, static_cast<std::uint64_t>(frame.t_ns / billion));
    out += '.';
    const auto fraction = static_cast<std::uint64_t>(frame.t_ns % billion);
    digits(out, fraction % 1000 ? fraction : fraction / 1000, 10, fraction % 1000 ? 9 : 6);
    out += ") ";
    out += channel;
    out += ' ';
    digits(out, frame.id | (frame.has(Frame::Error) ? 0x20000000U : 0U), 16,
           frame.has(Frame::Extended) || frame.has(Frame::Error) ? 8 : 3);
    out += '#';
    if (frame.has(Frame::Remote)) {
        out += 'R';
        digits(out, frame.len);
    } else {
        if (frame.has(Frame::Fd)) {
            out += '#';
            digits(out, (frame.has(Frame::Brs) ? 1U : 0U) | (frame.has(Frame::Esi) ? 2U : 0U), 16);
        }
        for (unsigned i = 0; i < frame.len; ++i) digits(out, frame.data[i], 16, 2);
    }
    out += frame.has(Frame::Tx) ? " T\n" : " R\n";
}

}  // namespace craftcan
