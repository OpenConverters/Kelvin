#pragma once
// The one value a two-terminal part is known by (ABT #822, #3940): a capacitor's
// capacitance, a resistor's resistance, a magnetic's inductance. Used by the
// kelvin-values tool. A part with no single stated value has none here.

#include "DimensionJson.hpp"  // PEAS::resolve_dimensional_values

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace Kelvin::values {

enum class ValueStatus {
    Resolved,
    NotACandidate,   // not a capacitor, resistor or magnetic record
    NotStated,       // the part is known, its value is not on record
    Ambiguous,       // the record states several different values
};

struct ComponentValue {
    ValueStatus status = ValueStatus::NotACandidate;
    std::string value;       // "4.7uH" when Resolved
    std::string reference;   // manufacturer part number
};

// SI, with a unit, so the consumer never has to guess: "100pF", "4.7uF",
// "4.7MOhm". Six significant digits. The prefix is chosen from the ROUNDED
// number, so 1e-6 F is "1uF" and never "1000nF".
inline std::string format_si(double v, const char* unit) {
    static const struct { double mult; const char* prefix; } steps[] = {
        {1e-12, "p"}, {1e-9, "n"}, {1e-6, "u"}, {1e-3, "m"},
        {1.0, ""},    {1e3, "k"},  {1e6, "M"},  {1e9, "G"}};
    constexpr size_t n = sizeof steps / sizeof steps[0];
    char b[64];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof b, "%.6g", v / steps[i].mult);
        if (std::strtod(b, nullptr) < 1000.0 || i + 1 == n)
            return std::string(b) + steps[i].prefix + unit;
    }
    return "";
}

inline ComponentValue value_of(const nlohmann::json& rec) {
    static const struct { const char *family, *key, *unit; } families[] = {
        {"capacitor", "capacitance", "F"},
        {"magnetic", "inductance", "H"},
        {"resistor", "resistance", "Ohm"},
    };
    ComponentValue r;
    const nlohmann::json none = nlohmann::json::object();
    auto child = [&none](const nlohmann::json& j, const char* k) -> const nlohmann::json& {
        return j.is_object() && j.contains(k) ? j.at(k) : none;
    };
    for (const auto& f : families) {
        if (!rec.contains(f.family)) continue;
        const auto& mi = child(rec.at(f.family), "manufacturerInfo");
        const auto& ref = child(mi, "reference");
        if (ref.is_string()) r.reference = ref.get<std::string>();
        r.status = ValueStatus::NotStated;

        auto take = [&](const nlohmann::json& el) {
            const auto& v = child(el, f.key);
            const bool stated =
                v.is_number() ||
                (v.is_object() && (child(v, "nominal").is_number() ||
                                   child(v, "minimum").is_number() ||
                                   child(v, "maximum").is_number()));
            if (!stated) return;
            const double x = PEAS::resolve_dimensional_values(v);
            if (!(x > 0)) return;
            const std::string text = format_si(x, f.unit);
            if (r.status == ValueStatus::NotStated) {
                r.status = ValueStatus::Resolved;
                r.value = text;
            } else if (r.value != text) {
                r.status = ValueStatus::Ambiguous;
            }
        };
        // A magnetic's electrical block is an ARRAY, one entry per function or
        // connection; the other families state one object.
        const auto& electrical = child(child(mi, "datasheetInfo"), "electrical");
        if (electrical.is_array())
            for (const auto& el : electrical) take(el);
        else
            take(electrical);
        if (r.status == ValueStatus::Ambiguous) r.value.clear();
        return r;
    }
    return r;
}

}  // namespace Kelvin::values
