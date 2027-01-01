#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

#include "analysis/edit.hpp"
#include "check.hpp"

using namespace craftcan;

namespace {

template <class Exception, class Action>
void throws(Action action) {
    bool caught = false;
    try {
        action();
    } catch (const Exception&) {
        caught = true;
    } catch (...) {
    }
    CHECK(caught);
}

Frame frame(std::uint32_t id, unsigned length = 8) {
    Frame result;
    result.id = id;
    result.len = static_cast<std::uint8_t>(length);
    return result;
}

void algorithms() {
    const std::array<std::uint8_t, 9> data{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    const std::array<std::uint64_t, 8> expected{0x4B, 0x37, 0xDF, 0xF4, 0x29B1, 0x31, 0xDD, 0x22};
    CHECK(checksum_algorithms().size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& algorithm = checksum_algorithms()[i];
        CHECK(!algorithm.label.empty());
        CHECK(algorithm.bits == (i == 4 ? 16 : 8));
        CHECK(checksum(algorithm.name, data.data(), data.size()) == expected[i]);
    }
    throws<std::invalid_argument>([&] { checksum("inconnu", data.data(), data.size()); });
    CHECK(checksum("sum8", nullptr, 0) == 0);
    CHECK(checksum("crc16_ccitt_false", nullptr, 0) == 0xFFFF);
}

void bytes() {
    const Dbc dbc;
    auto f = frame(123, 2);
    f.data = {10, 255};
    const std::vector<Frame> origin{f};
    MessageRules rule{key_of(f), {{"", 0, Operation::Set, 12.6},
                                  {"", 0, Operation::Add, 2},
                                  {"", 0, Operation::Scale, 1.5},
                                  {"", 2, Operation::Set, 999}}, std::nullopt, std::nullopt};
    const auto edited = apply_rules(origin, dbc, {rule});
    CHECK(edited[0].data[0] == 23);
    CHECK(edited[0].data[1] == 255);
    CHECK(origin[0] == f);
    CHECK(apply_rules(origin, dbc, {}) == origin);
    for (const auto operation : {Operation::Set, Operation::Add, Operation::Scale}) {
        rule.edits = {{"", 0, operation, 300}};
        throws<std::out_of_range>([&] { apply_rules(origin, dbc, {rule}); });
    }
    for (const double value : std::array<double, 4>{-1.0, 255.5, INFINITY, NAN}) {
        rule.edits = {{"", 0, Operation::Set, value}};
        throws<std::out_of_range>([&] { apply_rules(origin, dbc, {rule}); });
    }
    rule.edits = {{"", 64, Operation::Set, 0}};
    throws<std::invalid_argument>([&] { apply_rules(origin, dbc, {rule}); });
    rule.edits.clear();
    throws<std::invalid_argument>([&] { apply_rules(origin, dbc, {rule, rule}); });
    throws<std::invalid_argument>([&] { apply_rules({}, dbc, {rule}); });
    rule.key.channel = 1;
    throws<std::invalid_argument>([&] { apply_rules(origin, dbc, {rule}); });
    rule.key = key_of(f);
    rule.edits = {{"Missing", 0, Operation::Set, 0}};
    throws<std::invalid_argument>([&] { apply_rules(origin, dbc, {rule}); });
    rule.edits.clear();
    rule.counter = CounterRule{"Missing"};
    throws<std::invalid_argument>([&] { apply_rules(origin, dbc, {rule}); });
    rule.counter.reset();
    rule.checksum = ChecksumRule{"Missing", "sum8"};
    throws<std::invalid_argument>([&] { apply_rules(origin, dbc, {rule}); });
    rule.checksum.reset();
    rule.edits = {{"", 0, Operation::Set, 1}};
    for (const auto flag : {Frame::Remote, Frame::Error}) {
        f.flags = flag;
        CHECK(apply_rules({f}, dbc, {rule})[0] == f);
    }
}

void motion() {
    std::ifstream file(TEST_DATA "/convoyeur.dbc", std::ios::binary);
    const Dbc dbc = Dbc::parse({std::istreambuf_iterator<char>(file), {}});
    const auto& message = *dbc.find(0x0A0102A1, true);
    const auto& speed = *message.find("BeltSpeed");
    const auto& sequence = *message.find("SequenceNo");
    const auto& crc = *message.find("Crc");
    std::vector<Frame> origin;
    for (unsigned i = 0; i < 20; ++i) {
        auto f = frame(message.id);
        f.flags = Frame::Extended;
        f.t_ns = i * 1000;
        speed.set_physical(f, 1 + i * 0.1);
        sequence.set_raw(f, (14 + i) % 16);
        crc.set_raw(f, checksum("crc8_sae_j1850", f.data.data(), 7));
        origin.push_back(f);
    }
    auto other = origin[0];
    other.channel = 1;
    origin.insert(origin.begin() + 2, other);
    other.channel = 0;
    other.id++;
    origin.insert(origin.begin() + 3, other);
    other = origin[0];
    other.flags = 0;
    origin.insert(origin.begin() + 4, other);
    const auto saved = origin;
    const auto key = key_of(origin[0]);
    const CounterRule counter{"SequenceNo"};
    const ChecksumRule checksum_rule{"Crc", "crc8_sae_j1850", 0, 6};
    const auto count = verify_counter(origin, dbc, key, counter);
    CHECK(count.checked == 19 && count.mismatches == 0 && !count.first_mismatch);
    CHECK(verify_checksum(origin, dbc, key, checksum_rule).checked == 20);
    CHECK(verify_checksum(origin, dbc, key, checksum_rule).mismatches == 0);
    MessageRules rule{key, {{"BeltSpeed", 0, Operation::Scale, 1.5}}, counter, checksum_rule};
    const auto edited = apply_rules(origin, dbc, {rule});
    CHECK(origin == saved);
    for (std::size_t i = 0; i < origin.size(); ++i) {
        CHECK(edited[i].t_ns == origin[i].t_ns);
        CHECK(edited[i].id == origin[i].id && edited[i].channel == origin[i].channel);
        CHECK(edited[i].flags == origin[i].flags && edited[i].len == origin[i].len);
        if (key_of(origin[i]) != key) CHECK(edited[i] == origin[i]);
        else CHECK(std::abs(speed.physical(edited[i]) - speed.physical(origin[i]) * 1.5) < 1e-9);
    }
    CHECK(sequence.raw(edited[0]) == 14);
    CHECK(verify_counter(edited, dbc, key, counter).mismatches == 0);
    CHECK(verify_checksum(edited, dbc, key, checksum_rule).mismatches == 0);
    rule.checksum.reset();
    CHECK(verify_checksum(apply_rules(origin, dbc, {rule}), dbc, key, checksum_rule).mismatches > 0);
    auto bad = origin;
    bad[7].data[7] ^= 1;
    const auto invalid = verify_checksum(bad, dbc, key, checksum_rule);
    CHECK(invalid.checked == 20 && invalid.mismatches == 1 && invalid.first_mismatch == 7);
    sequence.set_raw(bad[7], 10);
    sequence.set_raw(bad[8], 11);
    const auto invalid_counter = verify_counter(bad, dbc, key, counter);
    CHECK(invalid_counter.mismatches == 2 && invalid_counter.first_mismatch == 7);
    rule.checksum = checksum_rule;
    CHECK(verify_counter(apply_rules(bad, dbc, {rule}), dbc, key, counter).mismatches == 0);
    for (const auto operation : {Operation::Set, Operation::Add}) {
        rule.edits = {{"BeltSpeed", 0, operation, 1.25}};
        const auto changed = apply_rules(origin, dbc, {rule});
        CHECK(std::abs(speed.physical(changed[0]) - (operation == Operation::Set ? 1.25 : 2.25)) < 1e-9);
    }
    rule.edits = {{"BeltSpeed", 0, Operation::Set, -1}};
    throws<std::out_of_range>([&] { apply_rules(origin, dbc, {rule}); });
    rule.edits = {{"Missing"}};
    throws<std::invalid_argument>([&] { apply_rules(origin, dbc, {rule}); });
    throws<std::invalid_argument>([&] { verify_counter({}, dbc, key, counter); });
    throws<std::invalid_argument>([&] { verify_checksum({}, dbc, key, checksum_rule); });
}

void layouts() {
    const auto dbc = Dbc::parse(
        "VERSION \"\"\n\nNS_ :\n\nBS_:\n\nBU_: X\n\nBO_ 1 A: 8 X\n"
        " SG_ M M : 0|8@1+ (1,0) [0|0] \"\" X\n"
        " SG_ C m1 : 8|4@1+ (1,0) [0|0] \"\" X\n"
        " SG_ S m1 : 16|8@1+ (1,0) [0|0] \"\" X\n"
        " SG_ F : 32|32@1+ (1,0) [0|0] \"\" X\n"
        "BO_ 2 B: 64 X\n"
        " SG_ Wide : 0|64@1+ (1,0) [0|0] \"\" X\n"
        " SG_ Intel : 68|16@1+ (1,0) [0|0] \"\" X\n"
        " SG_ Motorola : 95|16@0+ (1,0) [0|0] \"\" X\n"
        " SG_ Signed : 104|8@1- (1,0) [0|0] \"\" X\n"
        "SIG_VALTYPE_ 1 F : 1;\n");
    CHECK(dbc.warnings().empty());
    auto f = frame(1);
    f.data = {1, 2, 0};
    const auto key = key_of(f);
    MessageRules rule{key, {{"C", 0, Operation::Add, 1}}, CounterRule{"C", 5},
                      ChecksumRule{"S", "sum8", 0, 7}};
    auto inactive = f;
    inactive.data[0] = 0;
    auto remote = f;
    remote.flags = Frame::Remote;
    auto error = f;
    error.flags = Frame::Error;
    auto short_frame = f;
    short_frame.len = 1;
    std::vector<Frame> trace{f, inactive, remote, error, short_frame, f, f, f};
    const auto edited = apply_rules(trace, dbc, {rule});
    for (unsigned i = 1; i <= 4; ++i) CHECK(edited[i] == trace[i]);
    CHECK(edited[0].data[1] == 3 && edited[5].data[1] == 4);
    CHECK(edited[6].data[1] == 5 && edited[7].data[1] == 0);
    const auto count = verify_counter(edited, dbc, key, *rule.counter);
    CHECK(count.checked == 3 && count.mismatches == 0);
    CHECK(verify_checksum(edited, dbc, key, *rule.checksum).checked == 4);
    CHECK(verify_checksum(edited, dbc, key, *rule.checksum).mismatches == 0);
    short_frame.len = 3;
    throws<std::invalid_argument>([&] { apply_rules({short_frame}, dbc, {rule}); });
    const auto short_check = verify_checksum({short_frame}, dbc, key, *rule.checksum);
    CHECK(short_check.checked == 1 && short_check.mismatches == 1 && short_check.first_mismatch == 0);
    rule.counter->maximum = 16;
    throws<std::invalid_argument>([&] { apply_rules(trace, dbc, {rule}); });
    throws<std::invalid_argument>([&] { verify_counter(trace, dbc, key, *rule.counter); });
    rule.counter = CounterRule{"F"};
    throws<std::invalid_argument>([&] { apply_rules(trace, dbc, {rule}); });
    rule.counter.reset();
    for (const ChecksumRule& invalid : {ChecksumRule{"S", "crc16_ccitt_false", 0, 7},
                                       {"F", "sum8", 0, 7}, {"C", "sum8", 0, 7},
                                       {"S", "inconnu", 0, 7}, {"Missing", "sum8", 0, 7},
                                       {"S", "sum8", 4, 3}, {"S", "sum8", 0, 64},
                                       {"S", "sum8", 2, 2}}) {
        rule.checksum = invalid;
        throws<std::invalid_argument>([&] { apply_rules(trace, dbc, {rule}); });
        throws<std::invalid_argument>([&] { verify_checksum(trace, dbc, key, invalid); });
    }
    auto wide = frame(2, 64);
    wide.flags = Frame::Fd;
    const auto& message = *dbc.find(2, false);
    const auto& signal = *message.find("Wide");
    signal.set_raw(wide, std::numeric_limits<std::uint64_t>::max());
    rule = MessageRules{key_of(wide), {}, CounterRule{"Wide"}, std::nullopt};
    auto changed = apply_rules({wide, wide, wide}, dbc, {rule});
    CHECK(signal.raw(changed[0]) == std::numeric_limits<std::uint64_t>::max());
    CHECK(signal.raw(changed[1]) == 0 && signal.raw(changed[2]) == 1);
    CHECK(verify_counter(changed, dbc, key_of(wide), *rule.counter).mismatches == 0);
    for (const auto* name : {"Intel", "Motorola", "Signed"}) {
        wide.data.fill(1);
        rule = MessageRules{key_of(wide), {}, std::nullopt, ChecksumRule{name, "sum8", 0, 63}};
        changed = apply_rules({wide}, dbc, {rule});
        // Intel touche trois octets, Motorola deux et Signed un.
        const unsigned excluded = std::string_view(name) == "Intel" ? 3 : std::string_view(name) == "Motorola" ? 2 : 1;
        CHECK(message.find(name)->raw(changed[0]) == 64 - excluded);
        CHECK(verify_checksum(changed, dbc, key_of(wide), *rule.checksum).mismatches == 0);
    }
    rule.checksum = ChecksumRule{"Motorola", "crc16_ccitt_false", 0, 8};
    changed = apply_rules({wide}, dbc, {rule});
    CHECK(message.find("Motorola")->raw(changed[0]) == checksum("crc16_ccitt_false", wide.data.data(), 9));
    CHECK(verify_checksum(changed, dbc, key_of(wide), *rule.checksum).mismatches == 0);
}

}  // namespace

int main() {
    algorithms();
    bytes();
    motion();
    layouts();
    return report();
}
