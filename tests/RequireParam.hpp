// The params row a test is about, looked up as a required row (ABT #3947): a check written as
// "if (name == ...) CHECK(verdict)" passes silently when the engine stops emitting the row.
#pragma once

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>

namespace kelvin_test {

inline const nlohmann::json& require_param(const nlohmann::json& candidate, const std::string& name) {
    for (const auto& p : candidate.at("params"))
        if (p.at("name") == name) return p;
    throw std::runtime_error("no params row '" + name + "' in " + candidate.dump());
}

}  // namespace kelvin_test
