// The terminal form of a through-hole or bolted body (ABT #3339 / #3406): what the part is
// fastened by, as a fixed set. The extractor derives it once (Views.cpp), the shard stores the
// enum, and browse_rows / the cross-reference spec carry the token below.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace kelvin {

// The values are stored in the shard: append only, never renumber.
enum class TerminalForm : uint32_t {
    NotStated = 0,  // the record's assembly and shapeType name none of the forms below
    Leaded = 1,     // through-hole wire leads, axial or radial
    SnapIn = 2,     // snap-in pins
    Screw = 3,      // screw terminals
};

// The stored integer back to the enum; a value outside the set is a corrupt shard.
inline TerminalForm terminal_form_from_u32(uint32_t v) {
    if (v > static_cast<uint32_t>(TerminalForm::Screw))
        throw std::runtime_error("terminal form " + std::to_string(v) + " is not a known value");
    return static_cast<TerminalForm>(v);
}

// The token a row / spec carries: "" = not stated.
inline const char* terminal_form_token(TerminalForm f) {
    switch (f) {
        case TerminalForm::NotStated: return "";
        case TerminalForm::Leaded: return "leaded";
        case TerminalForm::SnapIn: return "snap-in";
        case TerminalForm::Screw: return "screw";
    }
    throw std::runtime_error("terminal form is not a known value");
}
inline TerminalForm parse_terminal_form(const std::string& token) {
    for (const TerminalForm f : {TerminalForm::NotStated, TerminalForm::Leaded,
                                 TerminalForm::SnapIn, TerminalForm::Screw})
        if (token == terminal_form_token(f)) return f;
    throw std::runtime_error("terminal_form '" + token + "' is not a known value");
}

}  // namespace kelvin
