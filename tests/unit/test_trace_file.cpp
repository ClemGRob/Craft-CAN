#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>

#include "check.hpp"
#include "service/trace_file.hpp"

using namespace craftcan;

namespace {

TraceFile read(const std::string& text) {
    std::istringstream input(text);
    return read_trace(input);
}

void roundtrip(const TraceFile& trace) {
    std::string text;
    for (const auto& frame : trace.frames) append_candump(text, frame, trace.channels[frame.channel]);
    const auto copy = read(text);
    CHECK(copy.rejected_lines == 0);
    CHECK(copy.channels == trace.channels);
    CHECK(copy.frames == trace.frames);
}

void candump_cases() {
    const auto trace = read(
        "\r\n(1700000000.123456) can0 0A0102A1#0102\r\n"
        "(0.1) can1 321#R\n"
        "(0.12) can1 001#R8 T\n"
        "(0.123456789) can0 001##30102 R\n"
        "(0.000000001) can0 20000080#0102030405060708\n"
        "(0.12345678) can0 00000321# T\n"
        "(0.123) can0 321##0\n"
        "(0.1234) can0 321##1aa\n"
        "(0.12345) can0 321##2aa\n"
        "(0.1234567) can0 321#ff R\n"
        "(9223372036.854775807) can0 000#\n");
    CHECK(trace.frames.size() == 11);
    CHECK(trace.rejected_lines == 0);
    CHECK(trace.channels == (std::vector<std::string>{"can0", "can1"}));
    const auto& frames = trace.frames;
    CHECK(frames.at(0).id == 0x0A0102A1 && frames.at(0).has(Frame::Extended));
    CHECK(frames.at(0).t_ns == 1700000000123456000LL);
    CHECK(frames.at(1).has(Frame::Remote) && frames.at(1).len == 0);
    CHECK(frames.at(2).has(Frame::Tx) && frames.at(2).len == 8);
    CHECK(frames.at(3).has(Frame::Fd) && frames.at(3).has(Frame::Brs) && frames.at(3).has(Frame::Esi));
    CHECK(frames.at(4).flags == Frame::Error && frames.at(4).id == 0x80);
    CHECK(frames.at(5).has(Frame::Extended) && frames.at(5).len == 0);
    CHECK(frames.back().t_ns == std::numeric_limits<std::int64_t>::max());
    roundtrip(trace);
    std::string text;
    append_candump(text, frames.at(3), "can0");
    CHECK(text.starts_with("(0.123456789)"));
    text.clear();
    append_candump(text, frames.at(0), "can0");
    CHECK(text.starts_with("(1700000000.123456)"));

    const std::string invalid[] = {
        "(-1.0) can0 001#", "(1.) can0 001#", "(1.1234567890) can0 001#",
        "(9223372036.854775808) can0 001#", "(9999999999999999999999999.1) can0 001#",
        "(1.0) can0 800#", "(1.0) can0 40000000#", "(1.0) can0 1234#",
        "(1.0) can0 001#0", "(1.0) can0 001#001122334455667788",
        "(1.0) can0 001#gg", "(1.0) can0 001#R9", "(1.0) can0 001#R-1",
        "(1.0) can0 001##", "(1.0) can0 001##x00", "(1.0) can0 001#00 X",
        "(1.0) can0 001#00 R extra", "(1.0) can0 001#\xFF",
        std::string("(1.0) can0 001#") + '\0' + "junk"
    };
    for (const auto& line : invalid) {
        const auto rejected = read(line + '\n');
        CHECK(rejected.frames.empty());
        CHECK(rejected.rejected_lines == 1);
        CHECK(rejected.errors.size() == 1);
    }
    auto invalid_frame = frames[0];
    invalid_frame.len = 65;
    CHECK_THROWS(append_candump(text, invalid_frame, "can0"));
    CHECK_THROWS(append_candump(text, frames[0], "can\n0"));
}

void asc_cases() {
    const auto trace = read(
        "date Fri Jan 1 00:00:00 2027\r\n"
        "base hex timestamps absolute\ninternal events logged\n// fictif\n"
        "Begin Triggerblock\nStart of measurement\n"
        " 0.020000 1 0A0102A1x Rx d 8 05 DC 00 27 10 00 F7 AA Length = 123 BitCount = 99 ID = 167838369\n"
        "0.03 2 321 Tx r\n"
        "0.04 1 123 Rx r 8 Length = 44\n"
        "0.05 1 ErrorFrame\n"
        "0.06 1 ErrorFrame Rx\n"
        "0.07 CANFD 1 Rx 321 SymbolicName 1 0 f 64 " + std::string(64 * 3, ' ') +
        "\nEnd TriggerBlock\n");
    CHECK(trace.frames.size() == 5);
    CHECK(trace.rejected_lines == 1);
    CHECK(trace.frames.at(0).data[7] == 0xAA);
    CHECK(trace.frames.at(1).flags == Frame::Remote);
    CHECK(trace.frames.at(2).len == 8);
    CHECK(trace.frames.at(3).has(Frame::Error));
    roundtrip(trace);

    std::string fd = "base hex\ntimestamps absolute\n0.03 CANFD 1 Tx 321 Named 1 0 f 64";
    for (unsigned i = 0; i < 64; ++i) fd += " a5";
    fd += " Length = 100 BitCount = 200\n0.04 CANFD 2 Rx 1fffffffx 0 1 9 12";
    for (unsigned i = 0; i < 12; ++i) fd += " ff";
    fd += "\n0.05 CANFD 1 Rx 321 0 0 0 0\n";
    const auto extended = read(fd);
    CHECK(extended.rejected_lines == 0 && extended.frames.size() == 3);
    CHECK(extended.frames.at(0).len == 64 && extended.frames.at(0).has(Frame::Brs));
    CHECK(!extended.frames.at(0).has(Frame::Tx));
    CHECK(extended.frames.at(1).has(Frame::Extended) && extended.frames.at(1).has(Frame::Esi));
    roundtrip(extended);

    const auto decimal = read("base dec timestamps relative\n"
                              "0.01 1 801 Tx d 2 255 128\n"
                              "0.02 1 167838369x Rx d 1 10\n"
                              "0.001 CANFD 1 Rx 801 1 1 1 1 254\n");
    CHECK(decimal.frames.size() == 3 && decimal.rejected_lines == 0);
    CHECK(decimal.frames.at(0).id == 0x321 && decimal.frames.at(0).data[0] == 255);
    CHECK(decimal.frames.at(1).t_ns == 30000000 && decimal.frames.at(1).data[0] == 10);
    CHECK(decimal.frames.at(2).t_ns == 31000000 && decimal.frames.at(2).data[0] == 254);
    roundtrip(decimal);

    const auto ignored = read("date fictive\nbase hex\n"
                              "0.01 1 Statistic: Rx 42\n0.02 LIN 1 Rx 42\n"
                              "0.03 Ethernet 1 paquet\n0.04 System événement\n"
                              "0.05 1 BusLoad 10\nEnd TriggerBlock\n");
    CHECK(ignored.frames.empty() && ignored.rejected_lines == 0);
    const auto relative = read("base hex timestamps relative\n"
                               "0.1 1 321 Rx d 0\n0.2 System événement\n"
                               "0.3 1 321 Rx d 0\n");
    CHECK(relative.frames.back().t_ns == 600000000);

    const char* invalid[] = {
        "0.1 CANFD 1 Rx Name 1 0 1 1 ff", "0.1 CANFD 1 Rx 321 1 0 9 8 00",
        "0.1 CANFD 1 Rx 321 2 0 0 0", "0.1 CANFD 1 Rx 321 1 2 0 0",
        "0.1 CANFD 1 Rx 321 0 0 10 0", "0.1 CANFD 1 Rx 321 0 0 0 65",
        "0.1 1 800 Rx d 0", "0.1 1 20000000x Rx d 0", "0.1 1 321 Rx d 9",
        "0.1 1 321 Rx d 2 ff", "0.1 1 321 Rx d 1 ff ff", "0.1 1 321 Rx d 1 100",
        "0.1 1 321 Rx r 9", "0.1 1 321 Rx r 1 ff",
        "-0.1 1 321 Rx d 0", "9223372037.0 1 321 Rx d 0", "0.1 1 321 Rx d 1 \xFF",
        "0.1 1 Name Rx d 0", "0.1 1 321 Rx z 0"
    };
    for (const auto* line : invalid) {
        const auto rejected = read(std::string("base hex\n") + line + '\n');
        CHECK(rejected.frames.empty());
        CHECK(rejected.rejected_lines == 1);
    }
    const auto overflow = read("base hex timestamps relative\n"
                               "9223372036.854775807 1 321 Rx d 0\n"
                               "0.000000001 1 321 Rx d 0\n");
    CHECK(overflow.frames.size() == 1 && overflow.rejected_lines == 1);
}

void robustness() {
    CHECK_THROWS(read(""));
    CHECK_THROWS(read("// commentaire\n"));
    CHECK_THROWS(read("contenu inconnu\n"));
    CHECK(read("0.1 1 321 Rx d 0\n").frames.size() == 1);
    CHECK(read("date fictive\n").frames.empty());
    for (const std::string text : {
             "(0.1) can0 321#0102 R\n(0.2) can1 123#R8 T\n",
             "base hex\n0.1 1 321 Rx d 2 01 02\n0.2 1 123 Tx r 8\n"}) {
        const auto full = read(text);
        for (std::size_t cut = 0; cut <= text.size(); ++cut) {
            try {
                const auto partial = read(text.substr(0, cut));
                std::size_t complete = 0;
                for (std::size_t pos = 0; pos < cut; ++pos)
                    if (text[pos] == '\n') ++complete;
                if (text.starts_with("base") && complete) --complete;
                CHECK(partial.frames.size() == complete);
                for (std::size_t i = 0; i < partial.frames.size(); ++i)
                    CHECK(partial.frames[i] == full.frames[i]);
            } catch (const std::runtime_error&) {
                CHECK(text.substr(0, cut).find('\n') == std::string::npos);
            }
        }
    }
    const auto long_line = read("base hex\n0.1 1 321 Rx d 0 " + std::string(1000000, 'f') +
                                "\n0.2 1 321 Rx d 0\n");
    CHECK(long_line.frames.size() == 2);
    std::string errors;
    for (unsigned i = 0; i < 20; ++i) errors += "(0.1) can0 321#gg\n";
    const auto rejected = read(errors);
    CHECK(rejected.rejected_lines == 20 && rejected.errors.size() == 10);
    CHECK(rejected.errors.front().starts_with("Ligne 1 :"));
    CHECK(rejected.errors.back().starts_with("Ligne 10 :"));

    std::string channels;
    for (unsigned i = 0; i < 256; ++i)
        channels += "(0.1) can" + std::to_string(i) + " 321#\n";
    CHECK(read(channels).channels.size() == 256);
    CHECK_THROWS(read(channels + "(0.1) extra 321#\n"));
}

void conveyor() {
    std::ifstream input(TEST_DATA "/convoyeur.asc", std::ios::binary);
    CHECK(input.is_open());
    const auto trace = read_trace(input);
    CHECK(trace.rejected_lines == 0);
    CHECK(trace.frames.size() > 1700);
    CHECK(trace.frames.front().t_ns >= 0 && trace.frames.back().t_ns <= 10000000000LL);
    std::map<std::uint32_t, unsigned> counters;
    std::map<std::uint32_t, std::int64_t> previous;
    std::int64_t last = 0;
    for (const auto& frame : trace.frames) {
        CHECK(frame.t_ns >= last);
        last = frame.t_ns;
        const bool sequence = frame.id == 0x0A0102A1 || frame.id == 0x0A0103A1 ||
                              frame.id == 0x0A0102B2 || frame.id == 0x0A0201C0 ||
                              frame.id == 0x0A0202C0;
        if (sequence) {
            CHECK((frame.data[6] & 15) == counters[frame.id] % 16);
            unsigned crc = 0xFF;
            for (unsigned i = 0; i < 7; ++i) {
                crc ^= frame.data[i];
                for (unsigned bit = 0; bit < 8; ++bit)
                    crc = ((crc << 1) ^ ((crc & 0x80) ? 0x1D : 0)) & 0xFF;
            }
            CHECK(frame.data[7] == (crc ^ 0xFF));
        }
        const bool fast = frame.id == 0x0A0102A1 || frame.id == 0x0A0102B2 || frame.id == 0x0A0201C0;
        const auto period = fast ? 20000000LL :
                            frame.id == 0x0A0103A1 ? 500000000LL :
                            frame.id == 0x321 || frame.id == 0x0A0203C0 ? 100000000LL : 1000000000LL;
        if (counters[frame.id]) CHECK(std::abs(frame.t_ns - previous[frame.id] - period) <= 400000);
        previous[frame.id] = frame.t_ns;
        ++counters[frame.id];
        if (frame.id == 0x0A0102A1) {
            const double time = static_cast<double>(frame.t_ns) / 1e9;
            const double speed = static_cast<double>((frame.data[0] << 8) | frame.data[1]) / 1000;
            const double position = static_cast<double>((frame.data[2] << 16) | (frame.data[3] << 8) |
                                                         frame.data[4]) / 1000;
            CHECK(std::abs(speed - 0.4 * std::min(time, 10 - time)) <= 0.000501);
            const auto integral = time <= 5 ? 0.2 * time * time : 10 - 0.2 * (10 - time) * (10 - time);
            CHECK(std::abs(position - integral) <= 0.000501);
        }
    }
    CHECK(counters.size() == 10 && counters[0x321] == 101);
    roundtrip(trace);
}

}  // namespace

// Lignes telles que les écrivent CANoe et python-can.
void test_real_world_asc() {
    std::istringstream in(
        "date Sam Sep 30 15:06:13.191 2017\nbase hex  timestamps relative\n"
        "1.000000 1  18EBFF00x  Rx  d 8 01 02 03 04 05 06 07 08  Length = 273910 BitCount = 141 ID = 418119424x\n"
        "0.500000 1  zzz  Rx  d 1 01\n"
        "0.250000 2  ErrorFrame  ECC: 10100010\n"
        "0.250000 CANFD 1 Rx ErrorFrame Not Acknowledge error, dominant error flag fffe c7 31ca\n"
        "0.000000 CANFD 1 Rx 321  Nom 1 0 8 8 01 02 03 04 05 06 07 08 100000 130 3000 0 46500250 460a0250\n"
        "0.000000 CANFD 1 Rx 322  0 0 1 1 01 100000 130 0 0 46500250 460a0250 20011736 20010205\n"
        "0.000000 CANFD 1 Rx 323  0 0 9 12 01 02 03 04 05 06 07 08 09 0a 0b 0c 100000 130 1000 0\n");
    const auto trace = craftcan::read_trace(in);
    CHECK(trace.rejected_lines == 1);
    CHECK(trace.frames.size() == 6);
    if (trace.frames.size() != 6) return;
    CHECK(trace.frames[0].id == 0x18EBFF00 && trace.frames[0].data[7] == 8);
    CHECK(trace.frames[1].t_ns == 1'750'000'000);  // la ligne illisible compte dans le temps
    CHECK(trace.frames[1].has(craftcan::Frame::Error) && trace.frames[2].has(craftcan::Frame::Error));
    CHECK(trace.frames[3].has(craftcan::Frame::Fd) && trace.frames[3].has(craftcan::Frame::Brs));
    CHECK(!trace.frames[4].has(craftcan::Frame::Fd));
    CHECK(trace.frames[5].has(craftcan::Frame::Fd) && trace.frames[5].len == 12);
}

int main() {
    test_real_world_asc();
    candump_cases();
    asc_cases();
    robustness();
    conveyor();
    return report();
}
