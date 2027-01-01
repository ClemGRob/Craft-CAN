#include <cmath>
#include <fstream>
#include <iterator>

#include "analysis/dbc.hpp"
#include "check.hpp"

using namespace craftcan;

namespace {

bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

std::string with_signal(const std::string& layout) {
    return "VERSION \"\"\n\nNS_ :\n\nBS_:\n\nBU_: X\n\nBO_ 1 A: 2 X\n SG_ S : " + layout +
           " (1,0) [0|0] \"\" X\n SG_ T : 0|8@1+ (1,0) [0|0] \"\" X\n";
}

}  // namespace

int main() {
    std::ifstream file(TEST_DATA "/convoyeur.dbc", std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    const Dbc dbc = Dbc::parse(text);

    CHECK(dbc.messages().size() == 10);
    CHECK(dbc.warnings().empty());
    CHECK(dbc.find(0x321, true) == nullptr);  // même ID, autre type
    CHECK(dbc.find(0x321, false) != nullptr);

    const auto& motion = *dbc.find(0x0A0102A1, true);
    CHECK(motion.transmitter == "SENS");
    Frame frame;
    frame.len = 8;
    frame.data = {0x05, 0xDC, 0x00, 0x27, 0x10, 0x00, 0xF7, 0xAA};
    CHECK(near(motion.find("BeltSpeed")->physical(frame), 1.5));       // Motorola
    CHECK(near(motion.find("BeltPosition")->physical(frame), 10.0));   // Motorola, 24 bits
    CHECK(near(motion.find("SequenceNo")->physical(frame), 7));        // Intel, 4 bits

    // Écrire un signal ne touche pas aux autres bits, et arrondit au pas le plus proche.
    motion.find("BeltSpeed")->set_physical(frame, 2.3);
    CHECK(frame.data[0] == 0x08 && frame.data[1] == 0xFC);
    motion.find("SequenceNo")->set_raw(frame, 2);
    CHECK(frame.data[6] == 0xF2 && frame.data[7] == 0xAA && frame.data[3] == 0x27);
    CHECK_THROWS((motion.find("BeltSpeed")->set_physical(frame, 66), 0));
    CHECK_THROWS((motion.find("BeltSpeed")->set_physical(frame, -1), 0));
    CHECK_THROWS((motion.find("BeltSpeed")->set_physical(frame, NAN), 0));

    // Signal signé, et unité convertie depuis le latin-1.
    const auto& environment = *dbc.find(0x0A0103A1, true);
    const auto& ambient = *environment.find("AmbientTemperature");
    CHECK(ambient.unit == "°C");
    ambient.set_physical(frame, -10);
    CHECK(frame.data[2] == 0xFF && frame.data[3] == 0x9C);
    CHECK(near(ambient.physical(frame), -10));

    // Intel signé négatif.
    const auto& motor = *environment.find("MotorTemperature");
    frame.data = {0x38, 0xFF};
    CHECK(near(motor.physical(frame), -20));
    motor.set_physical(frame, -0.1);
    CHECK(frame.data[0] == 0xFF && frame.data[1] == 0xFF);

    // 64 bits, jusqu'au dernier octet d'une trame CAN FD, dans les deux ordres.
    const auto wide = Dbc::parse(
        "VERSION \"\"\n\nNS_ :\n\nBS_:\n\nBU_: X\n\nBO_ 1 A: 64 X\n"
        " SG_ I : 448|64@1- (1,0) [0|0] \"\" X\n SG_ M : 455|64@0- (1,0) [0|0] \"\" X\n"
        " SG_ C : 444|64@1+ (1,0) [0|0] \"\" X\n");
    CHECK(wide.warnings().empty());
    Frame fd;
    fd.len = 64;
    fd.data[56] = 0x02;
    fd.data[63] = 0x80;
    const auto& signals = wide.messages().at(0).signals;
    CHECK(signals.at(0).raw(fd) == 0x8000'0000'0000'0002ULL);
    CHECK(signals.at(1).raw(fd) == 0x0200'0000'0000'0080ULL);
    CHECK(signals.at(2).raw(fd) == 0x20);  // à cheval sur 9 octets
    CHECK(signals.at(0).physical(fd) < -9.2e18);

    // Aller-retour de tous les signaux, aux deux extrêmes.
    for (const auto& m : dbc.messages())
        for (const auto& s : m.signals)
            for (const std::uint8_t fill : {0x00, 0xFF}) {
                Frame f;
                f.len = static_cast<std::uint8_t>(m.size);
                f.data.fill(fill);
                const auto all = s.bit_size == 64 ? ~0ULL : (1ULL << s.bit_size) - 1;
                CHECK(s.raw(f) == (fill ? all : 0));
                s.set_raw(f, all / 3);
                CHECK(s.raw(f) == all / 3);
                Frame g = f;
                s.set_physical(g, s.physical(f));
                CHECK(g == f);
            }

    // Multiplexage et trames trop courtes.
    const auto& diagnostic = *dbc.find(0x0A0104A1, true);
    frame.data = {1};
    CHECK(diagnostic.contains(*diagnostic.find("ErrorCode"), frame));
    CHECK(!diagnostic.contains(*diagnostic.find("OperatingHours"), frame));
    frame.len = 2;
    CHECK(!diagnostic.contains(*diagnostic.find("ErrorCode"), frame));
    frame.len = 0;
    CHECK(!diagnostic.contains(*diagnostic.find("DiagPage"), frame));

    CHECK(dbc.find(0x0A0102B2, true)->find("MotorState")->names.at(0) == "Arrêté");

    // Fichiers invalides : une erreur claire ou un signal écarté, jamais de plantage.
    CHECK_THROWS(Dbc::parse(""));
    CHECK_THROWS(Dbc::parse(text.substr(0, 2500)));
    CHECK_THROWS(Dbc::parse(with_signal("0|200@1+")));
    CHECK_THROWS(Dbc::parse(with_signal(std::string(500, ' ') + "0|200@1+")));
    CHECK_THROWS(Dbc::parse(with_signal("0 |\n 200 @1+")));
    CHECK_THROWS(Dbc::parse(with_signal("0|200/* ] */@1+")));
    CHECK_THROWS(Dbc::parse(with_signal("0|/* ] */200@1+")));
    CHECK_THROWS(Dbc::parse(with_signal("0|0@1+")));
    CHECK_THROWS(Dbc::parse(with_signal("99999999999999999999|8@1+")));
    for (const auto* layout : {"8|16@1+", "7|17@0+", "60|8@1-"}) {
        const auto partial = Dbc::parse(with_signal(layout));
        CHECK(partial.warnings().size() == 1);
        CHECK(partial.messages().at(0).signals.size() == 1);
    }
    return report();
}
