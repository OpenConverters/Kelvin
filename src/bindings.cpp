// PyKelvin — pybind11 module Heaviside consumes (like PyOpenMagnetics). Exposes the Engine and
// the index builder. designRequirements/options pass as dicts (pybind11_json); SelectionResult
// returns as a dict. Exceptions propagate to Python (NoCandidates carries the rejection
// histogram on its .args-serialized message and as a KelvinNoCandidates with attributes).
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <mutex>

#include <nlohmann/json.hpp>
#include <pybind11_json/pybind11_json.hpp>

#include "Constraints.hpp"
#include "CrossRef.hpp"
#include "CrossRefParams.hpp"
#include "CrossRefRescue.hpp"
#include "Index.hpp"
#include "KelvinApi.hpp"
#include "Select.hpp"

namespace py = pybind11;
using nlohmann::json;

namespace {
// Engine calls run without the GIL. A cold shard load or a rebuild takes tens of seconds; holding
// the GIL that long froze every other Python thread of the host, including the MCP server's event
// loop, so its /health stopped answering and the watchdog restarted it mid-load, in a loop (prod,
// 2026-11-12, after the 2.29M-part catalogue). The GIL used to serialise engine calls as a side
// effect, and the Engine's lazy shard state is not thread-safe, so this mutex keeps them
// serialised. Order matters: drop the GIL first, then wait for the engine, so a thread waiting
// here never blocks Python; on exit the engine is released before the GIL is taken back.
std::mutex g_engine_mutex;
struct EngineCall {
    py::gil_scoped_release no_gil;
    std::lock_guard<std::mutex> engine{g_engine_mutex};
};
}  // namespace

PYBIND11_MODULE(PyKelvin, m) {
    m.doc() = "Kelvin — deterministic TAS component selection (parity-locked to HS selector.py)";

    static py::exception<kelvin::NoCandidates> no_cand(m, "NoCandidates");
    static py::exception<kelvin::InvalidOptions> invalid_opt(m, "InvalidOptions");
    static py::exception<kelvin::DataError> data_err(m, "DataError");

    // Why the engine refused (ABT #3693): every InvalidOptions raised into Python carries
    // `.reason`, one of these, so a caller (the MCP's reason_of) decides on the code, never on
    // the message text.
    py::enum_<kelvin::InvalidReason>(m, "InvalidReason")
        .value("UNCLASSIFIED", kelvin::InvalidReason::Unclassified)
        .value("MISSING_REQUIREMENT", kelvin::InvalidReason::MissingRequirement)
        .value("UNKNOWN_REQUIREMENT", kelvin::InvalidReason::UnknownRequirement)
        .value("UNKNOWN_OPTION", kelvin::InvalidReason::UnknownOption)
        .value("INVALID_VALUE", kelvin::InvalidReason::InvalidValue);

    py::register_exception_translator([](std::exception_ptr p) {
        try {
            if (p) std::rethrow_exception(p);
        } catch (const kelvin::NoCandidates& e) {
            // Attach the rejection histogram + total as a dict on the exception message tail so
            // the HS adapter can reconstruct a SelectionError.
            json payload = {{"category", e.category},
                            {"rejections", e.rejections},
                            {"totalRowsConsidered", e.total_rows_considered}};
            no_cand(payload.dump().c_str());
        } catch (const kelvin::InvalidGateDriverRequest& e) {
            // The gate-driver selector's refusal carries a reason enum: sent as a JSON payload,
            // as NoCandidates is, so a caller switches on "reason", never on the message.
            json payload = {{"error", "InvalidGateDriverRequest"},
                            {"reason", kelvin::to_string(e.reason)},
                            {"key", e.key},
                            {"message", e.what()}};
            invalid_opt(payload.dump().c_str());
        } catch (const kelvin::InvalidOptions& e) {
            // Raise an instance carrying the reason (py::exception's call operator sets only the
            // message).
            py::object exc = py::reinterpret_borrow<py::object>(invalid_opt.ptr())(e.what());
            exc.attr("reason") = py::cast(e.reason);
            PyErr_SetObject(invalid_opt.ptr(), exc.ptr());
        } catch (const kelvin::DataError& e) {
            data_err(e.what());
        }
    });

    py::class_<kelvin::api::Engine>(m, "Engine")
        .def(py::init<std::string, std::string, bool>(), py::arg("data_dir"),
             py::arg("cache_dir") = std::string(), py::arg("quiet") = false)
        .def(
            "select",
            [](kelvin::api::Engine& e, const std::string& category, const json& req,
               const json& options) {
                EngineCall call;
                return e.select(category, req, options);
            },
            py::arg("category"), py::arg("design_requirements"), py::arg("options") = json::object())
        .def(
            "browse",
            [](kelvin::api::Engine& e, const std::string& category, const json& query) {
                EngineCall call;
                return e.browse(category, query);
            },
            py::arg("category"), py::arg("query") = json::object())
        .def(
            "fetch_record",
            [](kelvin::api::Engine& e, const std::string& category, uint64_t offset,
               uint32_t length) {
                EngineCall call;
                return e.fetch_record(category, offset, length);
            },
            py::arg("category"), py::arg("offset"), py::arg("length"))
        .def(
            "build_index",
            [](kelvin::api::Engine& e, const std::string& family) {
                EngineCall call;
                return e.build_index(family);
            },
            py::arg("family"))
        .def(
            "load_shard_bytes",
            [](kelvin::api::Engine& e, const std::string& family, const py::bytes& b) {
                std::string bytes = b;  // copy the buffer (needs the GIL)
                kelvin::ShardMeta m = [&] {
                    EngineCall call;
                    return e.load_shard_bytes(family, bytes);
                }();
                return json{{"family", kelvin::family_name(m.family)},
                            {"rowCount", m.row_count},
                            {"buildId", m.build_id},
                            {"hasCurveShard", m.has_curve_shard},
                            {"curvesBuildId", m.curves_build_id}};
            },
            py::arg("family"), py::arg("bytes"))
        .def(
            "load_curve_shard_bytes",
            [](kelvin::api::Engine& e, const std::string& family, const py::bytes& b) {
                std::string bytes = b;  // copy the buffer (needs the GIL)
                kelvin::ShardMeta m = [&] {
                    EngineCall call;
                    return e.load_curve_shard_bytes(family, bytes);
                }();
                return json{{"family", kelvin::family_name(m.family)},
                            {"rowCount", m.row_count},
                            {"buildId", m.build_id},
                            {"curvesBuildId", m.curves_build_id}};
            },
            py::arg("family"), py::arg("bytes"))
        .def(
            "select_components",
            [](kelvin::api::Engine& e, const json& tas, const json& options) {
                EngineCall call;
                return kelvin::api::select_components(e, tas, options);
            },
            py::arg("tas"), py::arg("options") = json::object());

    m.def(
        "bind_part",
        [](const json& tas, const std::string& ref, const json& envelope) {
            return kelvin::api::bind_part(tas, ref, envelope);
        },
        py::arg("tas"), py::arg("ref"), py::arg("envelope"));

    // Catalogue introspection: the families, and the browse query vocabulary of one family
    // (generated from Browse.hpp's field table, so it cannot drift from what browse accepts).
    m.def("family_names", &kelvin::api::family_names);
    m.def("family_fields", &kelvin::api::family_fields, py::arg("category"));

    // Cross-reference ranker: deterministic scored substitutes for an original.
    // Heaviside runs its LLM chooser over the returned candidates[]; Kirchhoff
    // consumes them directly. `original`/`candidates[]` are category-appropriate
    // spec dicts (SI units); `options.original_verified` tells the ranker whether
    // the original's specs were resolved (the honesty gate).
    m.def(
        "cross_reference",
        [](const std::string& category, const json& original, const json& candidates,
           const json& options) {
            // Pure function of its arguments (no engine state), so no engine lock: only the GIL
            // is dropped, and it is back before the result is converted (ABT #3938).
            py::gil_scoped_release no_gil;
            return kelvin::crossref::cross_reference_json(category, original, candidates, options);
        },
        py::arg("category"), py::arg("original"), py::arg("candidates"),
        py::arg("options") = json::object());

    // ── Deterministic crossref PRIMITIVES (Heaviside delegates its Python
    // scoring.py / param_check.py / stress.py / rescue bodies to these) ─────────
    m.def(
        "score_primary_value",
        [](const std::string& category, std::optional<double> original,
           std::optional<double> substitute, std::optional<double> original_tolerance_pct) -> json {
            bool has = false;
            auto r = kelvin::crossref::score_primary_value(category, original, substitute, has,
                                                           original_tolerance_pct);
            if (!has) return json(nullptr);  // category has no primary-value spec
            return json{{"verdict", r.verdict}, {"penalty", r.penalty}};
        },
        py::arg("category"), py::arg("original"), py::arg("substitute"),
        py::arg("original_tolerance_pct") = std::nullopt);

    m.def(
        "over_dimensioning_penalty",
        [](std::optional<double> required, std::optional<double> actual, double weight) {
            return kelvin::crossref::over_dimensioning_penalty(required, actual, weight);
        },
        py::arg("required"), py::arg("actual"), py::arg("weight") = 1.0);

    m.def(
        "evaluate_params",
        [](const std::string& category, const json& original, const json& substitute) -> json {
            json out = json::array();
            for (const auto& r :
                 kelvin::crossref::evaluate_params(category, original, substitute))
                out.push_back({{"name", r.key},
                               {"verdict", r.verdict},
                               {"missing_required_sub", r.missing_required_sub}});
            return out;
        },
        py::arg("category"), py::arg("original"), py::arg("substitute"));

    m.def(
        "required_inductance",
        [](const std::string& topology, const json& spec) -> json {
            auto L = kelvin::crossref::required_inductance(topology, spec);
            return L ? json(*L) : json(nullptr);
        },
        py::arg("topology"), py::arg("spec"));

    m.def(
        "footprint_area_mm2",
        [](const json& summary) { return kelvin::crossref::footprint_area_mm2(summary); },
        py::arg("summary"));

    m.def(
        "operating_point_magnetic_rescue",
        [](double l_required, double i_peak, std::optional<double> i_rms,
           const json& candidates) -> json {
            auto r = kelvin::crossref::operating_point_magnetic_rescue(l_required, i_peak, i_rms,
                                                                      candidates);
            if (!r) return json(nullptr);
            return json{{"summary", r->summary}, {"inductance", r->inductance}};
        },
        py::arg("l_required"), py::arg("i_peak"), py::arg("i_rms"), py::arg("candidates"));

    m.def(
        "build_and_write_index",
        [](const std::string& data_dir, const std::string& out_dir, const std::string& family) {
            kelvin::ShardMeta meta = [&] {
                EngineCall call;  // minutes on a multi-GB source: never under the GIL (ABT #3938)
                return kelvin::api::build_and_write_index(data_dir, out_dir, family);
            }();
            return json{{"family", kelvin::family_name(meta.family)},
                        {"rowCount", meta.row_count},
                        {"unreadableRowCount", meta.unreadable_row_count},
                        {"sourceLineCount", meta.source_line_count},
                        {"buildId", meta.build_id},
                        {"hasCurveShard", meta.has_curve_shard},
                        {"curvesBuildId", meta.curves_build_id}};
        },
        py::arg("data_dir"), py::arg("out_dir"), py::arg("family"));
}
