#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <stdexcept>

#include "service/trace_file.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    craftcan::TraceFile trace;
    try {
        std::istringstream input(std::string(reinterpret_cast<const char*>(data), size));
        trace = craftcan::read_trace(input);
    } catch (const std::runtime_error&) {
        return 0;
    }
    for (auto frame : trace.frames) {
        std::string text;
        craftcan::append_candump(text, frame, trace.channels.at(frame.channel));
        std::istringstream input(text);
        const auto copy = craftcan::read_trace(input);
        frame.channel = 0;
        if (copy.rejected_lines || copy.frames.size() != 1 || copy.frames[0] != frame) std::abort();
    }
    return 0;
}
