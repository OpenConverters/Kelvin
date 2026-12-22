// Strict readers for Kelvin's own option / query objects (ABT #3938). An option of the wrong
// type, or under a name nobody reads, is refused with an InvalidReason instead of being read as
// "not given": a limit the caller stated must never silently disappear. null = not given, as for
// designRequirements (ABT #3693).
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "Constraints.hpp"

namespace kelvin::option_check {

using json = nlohmann::json;

// null or an object; `what` names it in the message ("options", "operatingPoint").
inline void require_object(const json& o, const std::string& what) {
    if (!o.is_null() && !o.is_object())
        throw InvalidOptions(InvalidReason::InvalidValue, what + " must be an object");
}

inline bool given(const json& o, const char* key) {
    return o.is_object() && o.contains(key) && !o.at(key).is_null();
}

// Every given key of `o` must be one of `read`.
inline void check_keys(const json& o, const std::string& what,
                       std::initializer_list<std::initializer_list<const char*>> read) {
    require_object(o, what);
    if (!o.is_object()) return;
    for (const auto& [k, v] : o.items()) {
        if (v.is_null()) continue;
        bool known = false;
        std::string list;
        for (const auto& group : read)
            for (const char* r : group) {
                if (k == r) known = true;
                list += (list.empty() ? "" : ", ") + std::string(r);
            }
        if (!known)
            throw InvalidOptions(InvalidReason::UnknownOption,
                                 what + " '" + k + "' is not read here, so it is refused rather "
                                 "than ignored. Read: " + list);
    }
}

// `parent` names the object a nested key sits in ("lossOperatingPoint."), for the message.
[[noreturn]] inline void wrong_type(const json& o, const char* key, const char* want,
                                    const char* parent = "") {
    throw InvalidOptions(InvalidReason::InvalidValue, std::string("option '") + parent + key +
                                                          "' must be " + want + ", got " +
                                                          o.at(key).dump());
}

// A NaN disables every comparison it reaches, so it is refused; an infinity is a stated value.
inline std::optional<double> num(const json& o, const char* key, const char* parent = "") {
    if (!given(o, key)) return std::nullopt;
    if (!o.at(key).is_number() || std::isnan(o.at(key).get<double>()))
        wrong_type(o, key, "a number", parent);
    return o.at(key).get<double>();
}
inline std::optional<bool> boolean(const json& o, const char* key) {
    if (!given(o, key)) return std::nullopt;
    if (!o.at(key).is_boolean()) wrong_type(o, key, "true or false");
    return o.at(key).get<bool>();
}
inline std::optional<std::string> str(const json& o, const char* key, const char* parent = "") {
    if (!given(o, key)) return std::nullopt;
    if (!o.at(key).is_string() || o.at(key).get<std::string>().empty())
        wrong_type(o, key, "a non-empty string", parent);
    return o.at(key).get<std::string>();
}
inline std::optional<double> positive(const json& o, const char* key) {
    auto v = num(o, key);
    if (v && !(*v > 0)) wrong_type(o, key, "a positive number");
    return v;
}
// A count: a non-negative integer (0 is a valid count).
inline std::optional<std::size_t> count(const json& o, const char* key) {
    if (!given(o, key)) return std::nullopt;
    const json& v = o.at(key);
    if (!v.is_number_integer() || (!v.is_number_unsigned() && v.get<std::int64_t>() < 0))
        wrong_type(o, key, "a non-negative integer");
    return v.get<std::size_t>();
}
inline std::optional<std::vector<std::string>> str_list(const json& o, const char* key) {
    if (!given(o, key)) return std::nullopt;
    if (!o.at(key).is_array()) wrong_type(o, key, "an array of strings");
    std::vector<std::string> out;
    for (const json& e : o.at(key)) {
        if (!e.is_string() || e.get<std::string>().empty())
            wrong_type(o, key, "an array of non-empty strings");
        out.push_back(e.get<std::string>());
    }
    return out;
}

// The options object of cross_reference. `requirements` values are checked here too, so a
// requirement of the wrong type carries its reason.
inline void check_cross_reference(const json& options) {
    check_keys(options, "cross_reference options",
               {{"original_verified", "max_results", "primary_weight", "check_footprint",
                 "check_lifecycle", "operating_voltage", "requirements"}});
    boolean(options, "original_verified");
    count(options, "max_results");
    num(options, "primary_weight");
    boolean(options, "check_footprint");
    boolean(options, "check_lifecycle");
    num(options, "operating_voltage");
    if (!given(options, "requirements")) return;
    const json& req = options.at("requirements");
    if (!req.is_object()) wrong_type(options, "requirements", "an object {parameter: minimum}");
    for (const auto& [k, v] : req.items())
        if (!v.is_number() || std::isnan(v.get<double>()))
            wrong_type(req, k.c_str(), "a number", "requirements.");
}

}  // namespace kelvin::option_check
