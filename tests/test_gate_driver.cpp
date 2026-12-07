// [gate-driver] The gate-driver selector (Shannon proposal D23): controller-shard rows of category
// gateDriver filtered by peak source / sink current, channel configuration, isolation, the gate
// rail against the stated drive range, channel count, propagation delay and output kind. A part
// whose record does not state a filtered field is EXCLUDED under its own *_not_stated bucket,
// never read as 0. Order: lifecycle stated, USD unit cost (priced first), part number, line.
#include <limits>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "Index.hpp"
#include "KelvinApi.hpp"
#include "Requirements.hpp"
#include "Select.hpp"
#include "Views.hpp"

using namespace kelvin;
using json = nlohmann::json;

namespace {

ControllerRow driver(const char* mpn) {
    ControllerRow r;
    r.mpn = mpn;
    r.manufacturer = "ACME";
    r.status = "production";
    r.category = "gateDriver";
    r.gd_source_peak = 4;
    r.gd_sink_peak = 6;
    r.gd_drive_v_min = 10;
    r.gd_drive_v_max = 25;
    r.gd_propagation_delay = 50e-9;
    r.gd_channel_configuration = "halfBridge";
    r.channel_count = 2;
    r.isolation = "primaryToSecondary";
    r.has_isolation_rating = true;
    r.isolation_type = "reinforced";
    r.isolation_withstand_rms = 5000;
    r.isolation_working_voltage = 1500;
    r.gd_output_levels_kinds = {"railToRail", "railToRail"};
    r.gd_output_kinds = {"split", "split"};
    return r;
}

Shard<ControllerRow> shard_of(std::vector<ControllerRow> rows) {
    Shard<ControllerRow> s;
    s.meta.family = Family::Controller;
    for (size_t i = 0; i < rows.size(); ++i) rows[i].lineno = static_cast<uint32_t>(i + 1);
    s.meta.source_line_count = rows.size();
    s.meta.row_count = s.meta.physical_line_count = rows.size();
    s.rows = std::move(rows);
    return s;
}

std::vector<std::string> mpns(const json& res) {
    std::vector<std::string> out;
    for (const auto& c : res.at("candidates")) out.push_back(c.at("mpn").get<std::string>());
    return out;
}

// The selector's rejection histogram for a request no part satisfies.
json rejections_of(const Shard<ControllerRow>& sh, const GateDriverConstraints& c) {
    try {
        select_gate_driver(sh, c);
    } catch (const NoCandidates& e) {
        return e.rejections;
    }
    FAIL("expected NoCandidates");
    return json();
}

GateDriverRequestError request_error(const json& req) {
    try {
        gate_driver_constraints(req);
    } catch (const InvalidGateDriverRequest& e) {
        return e.reason;
    }
    FAIL("expected InvalidGateDriverRequest");
    return GateDriverRequestError::UnknownKey;
}

}  // namespace

TEST_CASE("gate driver: the extractor reads the CTAS gate-drive stage and isolation verbatim",
          "[gate-driver]") {
    const json env = json::parse(R"({"controller":{"manufacturerInfo":{
        "name":"ACME","reference":"GD1","status":"production",
        "datasheetInfo":{
          "function":{"category":"gateDriver","channelCount":2,"isolation":"primaryToSecondary"},
          "electrical":{
            "gateDrive":{"sourceCurrentPeak":4.0,"sinkCurrentPeak":6.0,
                         "driveVoltage":{"minimum":13.0,"maximum":30.0},
                         "negativeBiasMin":-8.0,"propagationDelay":4.5e-8,
                         "channelConfiguration":"halfBridge",
                         "outputLevels":[{"kind":"railToRail","highPin":"VDD","lowPin":"VSS",
                                          "onLevel":"high","inputPin":"IN",
                                          "output":{"kind":"split","sourcePin":"OUTH",
                                                    "sinkPin":"OUTL",
                                                    "pullUpResistance":{"nominal":1.0},
                                                    "pullDownResistance":{"nominal":0.5}}}]},
            "isolation":{"isolationType":"reinforced","withstandVoltageRms":5700,
                         "workingVoltage":2121,"workingVoltageRms":1500}}}},
        "distributorsInfo":[{"name":"D","cost":{"value":2.5,"currency":"USD"}},
                            {"name":"E","cost":{"value":2.0,"currency":"EUR"}}]}})");
    auto r = extract_controller(env);
    REQUIRE(r.has_value());
    CHECK(r->gd_source_peak == 4.0);
    CHECK(r->gd_sink_peak == 6.0);
    CHECK(r->gd_drive_v_min == 13.0);
    CHECK(r->gd_drive_v_max == 30.0);
    CHECK(std::isnan(r->gd_drive_v_nominal));
    CHECK(r->gd_negative_bias_min == -8.0);
    CHECK(r->gd_propagation_delay == 4.5e-8);
    CHECK(r->gd_channel_configuration == "halfBridge");
    CHECK(r->gd_output_levels_kinds == std::vector<std::string>{"railToRail"});
    CHECK(r->gd_output_kinds == std::vector<std::string>{"split"});
    CHECK(r->channel_count == 2);
    CHECK(r->isolation == "primaryToSecondary");
    CHECK(r->has_isolation_rating);
    CHECK(r->isolation_type == "reinforced");
    CHECK(r->isolation_withstand_rms == 5700);
    CHECK(r->isolation_working_voltage == 2121);
    CHECK(r->isolation_working_voltage_rms == 1500);
    CHECK(json::parse(r->price_quotes).size() == 2);

    // A record stating none of it: every field stays not stated, never 0.
    const json bare = json::parse(R"({"controller":{"manufacturerInfo":{"name":"ACME",
        "reference":"GD0","datasheetInfo":{"function":{"category":"gateDriver"}}}}})");
    auto b = extract_controller(bare);
    REQUIRE(b.has_value());
    CHECK(std::isnan(b->gd_source_peak));
    CHECK(std::isnan(b->gd_sink_peak));
    CHECK(std::isnan(b->gd_drive_v_min));
    CHECK(std::isnan(b->gd_drive_v_max));
    CHECK(std::isnan(b->gd_negative_bias_min));
    CHECK(std::isnan(b->gd_propagation_delay));
    CHECK(std::isnan(b->channel_count));
    CHECK(b->isolation.empty());
    CHECK_FALSE(b->has_isolation_rating);
    CHECK(b->gd_channel_configuration.empty());
    CHECK(b->price_quotes.empty());
}

TEST_CASE("gate driver: the new row fields survive the shard round trip", "[gate-driver]") {
    ControllerRow d = driver("RT1");
    d.gd_negative_bias_min = -5;
    d.price_quotes = R"([{"distributor":"D","unitCost":1.5,"currency":"USD"}])";
    auto sh = shard_of({d});
    auto back = deserialize_controller_shard(serialize_shard(sh));
    REQUIRE(back.rows.size() == 1);
    const ControllerRow& r = back.rows[0];
    CHECK(r.gd_source_peak == 4);
    CHECK(r.gd_sink_peak == 6);
    CHECK(r.gd_drive_v_min == 10);
    CHECK(r.gd_drive_v_max == 25);
    CHECK(r.gd_negative_bias_min == -5);
    CHECK(r.gd_propagation_delay == 50e-9);
    CHECK(r.gd_channel_configuration == "halfBridge");
    CHECK(r.gd_output_levels_kinds == d.gd_output_levels_kinds);
    CHECK(r.gd_output_kinds == d.gd_output_kinds);
    CHECK(r.channel_count == 2);
    CHECK(r.isolation == "primaryToSecondary");
    CHECK(r.has_isolation_rating);
    CHECK(r.isolation_type == "reinforced");
    CHECK(r.isolation_withstand_rms == 5000);
    CHECK(r.isolation_working_voltage == 1500);
    CHECK(r.price_quotes == d.price_quotes);
}

TEST_CASE("gate driver: a part not stating a filtered field is excluded in its own bucket",
          "[gate-driver]") {
    // One case per filter: the stating part passes, the unstated one is absent and counted
    // under *_not_stated, a stated-but-insufficient one under its own bucket.
    struct Case {
        const char* name;
        void (*unstate)(ControllerRow&);
        void (*fail)(ControllerRow&);
        void (*ask)(GateDriverConstraints&);
        GateDriverRejection not_stated, fails;
    };
    const Case cases[] = {
        {"source", [](ControllerRow& r) { r.gd_source_peak = kNaN(); },
         [](ControllerRow& r) { r.gd_source_peak = 1; },
         [](GateDriverConstraints& c) { c.min_source_peak = 4; },
         GateDriverRejection::SourceCurrentNotStated, GateDriverRejection::SourceCurrentBelowRequired},
        {"sink", [](ControllerRow& r) { r.gd_sink_peak = kNaN(); },
         [](ControllerRow& r) { r.gd_sink_peak = 1; },
         [](GateDriverConstraints& c) { c.min_sink_peak = 4; },
         GateDriverRejection::SinkCurrentNotStated, GateDriverRejection::SinkCurrentBelowRequired},
        {"channelConfiguration", [](ControllerRow& r) { r.gd_channel_configuration.clear(); },
         [](ControllerRow& r) { r.gd_channel_configuration = "singleLow"; },
         [](GateDriverConstraints& c) { c.channel_configurations = {"halfBridge"}; },
         GateDriverRejection::ChannelConfigurationNotStated,
         GateDriverRejection::ChannelConfigurationMismatch},
        {"isolated", [](ControllerRow& r) { r.isolation.clear(); r.has_isolation_rating = false; },
         [](ControllerRow& r) { r.isolation = "none"; r.has_isolation_rating = false; },
         [](GateDriverConstraints& c) { c.isolated = true; },
         GateDriverRejection::IsolationNotStated, GateDriverRejection::IsolationMismatch},
        {"isolationClass", [](ControllerRow& r) { r.isolation_type.clear(); },
         [](ControllerRow& r) { r.isolation_type = "functional"; },
         [](GateDriverConstraints& c) { c.minimum_isolation_class = "basic"; },
         GateDriverRejection::IsolationTypeNotStated, GateDriverRejection::IsolationTypeBelowRequired},
        {"withstand", [](ControllerRow& r) { r.isolation_withstand_rms = kNaN(); },
         [](ControllerRow& r) { r.isolation_withstand_rms = 2500; },
         [](GateDriverConstraints& c) { c.min_isolation_withstand_rms = 3000; },
         GateDriverRejection::IsolationWithstandNotStated,
         GateDriverRejection::IsolationWithstandBelowRequired},
        {"working", [](ControllerRow& r) { r.isolation_working_voltage = kNaN(); },
         [](ControllerRow& r) { r.isolation_working_voltage = 600; },
         [](GateDriverConstraints& c) { c.min_isolation_working_voltage = 1000; },
         GateDriverRejection::IsolationWorkingVoltageNotStated,
         GateDriverRejection::IsolationWorkingVoltageBelowRequired},
        {"rail", [](ControllerRow& r) { r.gd_drive_v_max = kNaN(); },
         [](ControllerRow& r) { r.gd_drive_v_max = 15; },
         [](GateDriverConstraints& c) { c.rail_high = 18; c.rail_low = 0; },
         GateDriverRejection::DriveVoltageRangeNotStated,
         GateDriverRejection::GateRailOutsideDriveVoltageRange},
        {"channelCount", [](ControllerRow& r) { r.channel_count = kNaN(); },
         [](ControllerRow& r) { r.channel_count = 1; },
         [](GateDriverConstraints& c) { c.min_channel_count = 2; },
         GateDriverRejection::ChannelCountNotStated, GateDriverRejection::ChannelCountBelowRequired},
        {"propagationDelay", [](ControllerRow& r) { r.gd_propagation_delay = kNaN(); },
         [](ControllerRow& r) { r.gd_propagation_delay = 200e-9; },
         [](GateDriverConstraints& c) { c.max_propagation_delay = 100e-9; },
         GateDriverRejection::PropagationDelayNotStated,
         GateDriverRejection::PropagationDelayAboveMaximum},
        {"outputLevelsKind", [](ControllerRow& r) { r.gd_output_levels_kinds.clear(); },
         [](ControllerRow& r) { r.gd_output_levels_kinds = {"railToRail", "regulated"}; },
         [](GateDriverConstraints& c) { c.output_levels_kinds = {"railToRail"}; },
         GateDriverRejection::OutputLevelsNotStated, GateDriverRejection::OutputLevelsKindMismatch},
        {"outputKind", [](ControllerRow& r) { r.gd_output_kinds.clear(); },
         [](ControllerRow& r) { r.gd_output_kinds = {"single"}; },
         [](GateDriverConstraints& c) { c.output_kinds = {"split"}; },
         GateDriverRejection::OutputKindNotStated, GateDriverRejection::OutputKindMismatch},
    };
    for (const auto& k : cases) {
        INFO(k.name);
        ControllerRow ok = driver("OK"), unstated = driver("UNSTATED"), fails = driver("FAILS");
        k.unstate(unstated);
        k.fail(fails);
        GateDriverConstraints c;
        k.ask(c);
        const auto res = select_gate_driver(shard_of({unstated, ok, fails}), c);
        CHECK(mpns(res) == std::vector<std::string>{"OK"});
        CHECK(res.at("rejections").at(to_string(k.not_stated)) == 1);
        CHECK(res.at("rejections").at(to_string(k.fails)) == 1);
        // Alone, the unstated part gives NoCandidates carrying its bucket.
        const json rej = rejections_of(shard_of({unstated}), c);
        CHECK(rej.at(to_string(k.not_stated)) == 1);
    }
}

TEST_CASE("gate driver: only category gateDriver is offered; no filter offers every driver",
          "[gate-driver]") {
    ControllerRow pwm = driver("PWM1");
    pwm.category = "pwmController";
    ControllerRow bare;
    bare.mpn = "BARE";
    bare.manufacturer = "ACME";
    bare.status = "production";
    bare.category = "gateDriver";
    const auto res = select_gate_driver(shard_of({pwm, driver("GD1"), bare}), {});
    CHECK(mpns(res) == std::vector<std::string>{"BARE", "GD1"});
    CHECK(res.at("rejections").at("not_gate_driver") == 1);
    CHECK(res.at("gateDriversInCatalogue") == 2);
    CHECK(res.at("selector") == "gateDriver");
}

TEST_CASE("gate driver: the gate rail is covered by the stated drive range, per basis",
          "[gate-driver]") {
    // +18 / -3 V (SiC). Bipolar: a stated negativeBiasMin admits the negative level.
    ControllerRow bip = driver("BIP");
    bip.isolation = "none";
    bip.has_isolation_rating = false;
    bip.gd_negative_bias_min = -5;
    ControllerRow bip_shallow = bip;
    bip_shallow.mpn = "BIPSHALLOW";
    bip_shallow.gd_negative_bias_min = -2;
    // Isolated without negativeBiasMin: the swing 21 V must lie inside [10, 25].
    ControllerRow flo = driver("FLOAT");
    ControllerRow flo_narrow = driver("FLOATNARROW");
    flo_narrow.gd_drive_v_max = 20;  // 18 fits, the 21 V swing does not
    // Non-isolated, no negativeBiasMin: no way to put the output at -3 V.
    ControllerRow lowside = driver("LOWSIDE");
    lowside.isolation = "none";
    lowside.has_isolation_rating = false;

    GateDriverConstraints c;
    c.rail_high = 18;
    c.rail_low = -3;
    const auto res =
        select_gate_driver(shard_of({bip, bip_shallow, flo, flo_narrow, lowside}), c);
    CHECK(mpns(res) == std::vector<std::string>{"BIP", "FLOAT"});
    const auto& rej = res.at("rejections");
    CHECK(rej.at("negative_rail_below_negative_bias_min") == 1);
    CHECK(rej.at("gate_rail_outside_drive_voltage_range") == 1);
    CHECK(rej.at("negative_rail_not_supported") == 1);
    for (const auto& cd : res.at("candidates")) {
        if (cd.at("mpn") == "BIP") CHECK(cd.at("gateRailBasis") == "bipolarOutput");
        if (cd.at("mpn") == "FLOAT") CHECK(cd.at("gateRailBasis") == "floatingOutputReference");
    }

    // +12 / 0 V (Si): unipolar, only high inside the range matters.
    GateDriverConstraints u;
    u.rail_high = 12;
    u.rail_low = 0;
    ControllerRow gan = driver("GAN");
    gan.gd_drive_v_min = 4.5;
    gan.gd_drive_v_max = 6.5;
    const auto res_u = select_gate_driver(shard_of({gan, lowside}), u);
    CHECK(mpns(res_u) == std::vector<std::string>{"LOWSIDE"});
    CHECK(res_u.at("candidates")[0].at("gateRailBasis") == "unipolar");
}

TEST_CASE("gate driver: isolation states, class order and contradictions", "[gate-driver]") {
    ControllerRow rating_only = driver("RATINGONLY");  // function.isolation not stated
    rating_only.isolation.clear();
    ControllerRow contradictory = driver("CONTRA");     // says none, carries a rating
    contradictory.isolation = "none";
    ControllerRow basic = driver("BASIC");
    basic.isolation_type = "basic";
    ControllerRow dbl = driver("DOUBLE");
    dbl.isolation_type = "double";
    GateDriverConstraints c;
    c.isolated = true;
    c.minimum_isolation_class = "reinforced";
    const auto res =
        select_gate_driver(shard_of({rating_only, contradictory, basic, dbl}), c);
    CHECK(mpns(res) == std::vector<std::string>{"DOUBLE", "RATINGONLY"});
    CHECK(res.at("rejections").at("isolation_contradictory") == 1);
    CHECK(res.at("rejections").at("isolation_type_below_required") == 1);

    GateDriverConstraints n;
    n.isolated = false;
    ControllerRow plain = driver("PLAIN");
    plain.isolation = "none";
    plain.has_isolation_rating = false;
    const auto res_n = select_gate_driver(shard_of({plain, basic}), n);
    CHECK(mpns(res_n) == std::vector<std::string>{"PLAIN"});
}

TEST_CASE("gate driver: order is lifecycle, then USD unit cost (priced first), then mpn",
          "[gate-driver]") {
    ControllerRow a = driver("A_UNPRICED");
    ControllerRow b = driver("B_CHEAP");
    b.price_quotes = R"([{"distributor":"D","unitCost":1.0,"currency":"USD"}])";
    ControllerRow c2 = driver("C_DEAR");
    c2.price_quotes = R"([{"distributor":"D","unitCost":3.0,"currency":"USD"},
                          {"distributor":"E","unitCost":2.0,"currency":"USD"}])";
    ControllerRow eur = driver("D_EUR_ONLY");  // a non-USD quote does not price the part
    eur.price_quotes = R"([{"distributor":"D","unitCost":0.1,"currency":"EUR"}])";
    ControllerRow nostatus = driver("0_NOSTATUS");
    nostatus.status.clear();
    nostatus.price_quotes = R"([{"distributor":"D","unitCost":0.01,"currency":"USD"}])";
    ControllerRow obsolete = driver("OBSOLETE");
    obsolete.status = "obsolete";
    const auto res = select_gate_driver(shard_of({nostatus, eur, c2, a, b, obsolete}), {});
    CHECK(mpns(res) == std::vector<std::string>{"B_CHEAP", "C_DEAR", "A_UNPRICED",
                                                "D_EUR_ONLY", "0_NOSTATUS"});
    CHECK(res.at("rejections").at("discontinued") == 1);
    CHECK(res.at("candidates")[1].at("price").at("lowestUsdUnitCost") == 2.0);
    CHECK(res.at("candidates")[4].at("sortKey").at("statusUnverified") == true);

    // Deterministic: the same input in another file order gives the same list.
    const auto again = select_gate_driver(shard_of({b, a, obsolete, c2, nostatus, eur}), {});
    CHECK(mpns(again) == mpns(res));
}

TEST_CASE("gate driver: malformed requests are refused with a reason enum", "[gate-driver]") {
    CHECK(request_error({{"minimumSourceCurrent", 4}}) == GateDriverRequestError::UnknownKey);
    CHECK(request_error({{"minimumSourceCurrentPeak", "4"}}) == GateDriverRequestError::WrongType);
    CHECK(request_error({{"minimumSourceCurrentPeak", -1}}) == GateDriverRequestError::InvalidValue);
    CHECK(request_error({{"channelConfiguration", "fullBridge"}}) ==
          GateDriverRequestError::UnknownEnumValue);
    CHECK(request_error({{"outputKind", json::array({"split", "open"})}}) ==
          GateDriverRequestError::UnknownEnumValue);
    CHECK(request_error({{"minimumIsolationClass", "strong"}}) ==
          GateDriverRequestError::UnknownEnumValue);
    CHECK(request_error({{"gateDriveRail", {{"high", 18}}}}) ==
          GateDriverRequestError::IncompleteRail);
    CHECK(request_error({{"gateDriveRail", {{"high", 18}, {"low", 3}}}}) ==
          GateDriverRequestError::InvalidValue);
    CHECK(request_error({{"gateDriveRail", {{"high", 18}, {"low", -3}, {"mid", 0}}}}) ==
          GateDriverRequestError::UnknownKey);
    CHECK(request_error({{"category", "pwmController"}}) == GateDriverRequestError::InvalidValue);
    CHECK(request_error({{"isolated", false}, {"minimumIsolationClass", "basic"}}) ==
          GateDriverRequestError::InvalidValue);
    CHECK(request_error({{"minimumChannelCount", 1.5}}) == GateDriverRequestError::InvalidValue);

    const auto c = gate_driver_constraints({{"category", "gateDriver"},
                                            {"channelConfiguration", {"halfBridge", "dualLow"}},
                                            {"isolated", true},
                                            {"minimumSourceCurrentPeak", 4},
                                            {"minimumSinkCurrentPeak", 4},
                                            {"gateDriveRail", {{"high", 18}, {"low", -3}}}});
    CHECK(c.channel_configurations == std::vector<std::string>{"halfBridge", "dualLow"});
    CHECK(c.isolated == true);
    CHECK(*c.rail_low == -3);
}

TEST_CASE("gate driver: Engine routes controller options.selector gateDriver", "[gate-driver]") {
    ControllerRow d = driver("GD1");
    api::Engine eng("", "", true);
    eng.load_shard_bytes("controller", serialize_shard(shard_of({d})));
    const json req = {{"minimumSourceCurrentPeak", 4}, {"gateDriveRail", {{"high", 18}, {"low", 0}}}};
    const auto res = eng.select("controller", req, {{"selector", "gateDriver"}});
    CHECK(mpns(res) == std::vector<std::string>{"GD1"});

    auto option_error = [&](const json& opts) {
        try {
            eng.select("controller", req, opts);
        } catch (const InvalidGateDriverRequest& e) {
            return e.reason;
        }
        FAIL("expected InvalidGateDriverRequest");
        return GateDriverRequestError::UnknownKey;
    };
    CHECK(option_error({{"selector", "gateDriver"}, {"tiebreaker", "lowest_cost"}}) ==
          GateDriverRequestError::TiebreakerRefused);
    CHECK(option_error({{"selector", "gateDriver"}, {"topology", "buck"}}) ==
          GateDriverRequestError::UnknownKey);
    CHECK_THROWS_AS(eng.select("controller", req, {{"selector", "mosfet"}}), InvalidOptions);
}

TEST_CASE("gate driver: the string facade carries the refusal's reason enum", "[gate-driver]") {
    const std::string out = api::select_string(
        "", "", "controller", R"({"minimumSourceCurrent": 4})", R"({"selector": "gateDriver"})");
    const json err = json::parse(out);
    CHECK(err.at("error") == "InvalidGateDriverRequest");
    CHECK(err.at("reason") == to_string(GateDriverRequestError::UnknownKey));
    CHECK(err.at("key") == "minimumSourceCurrent");
}

TEST_CASE("gate driver: a working voltage stated in V rms only is read, as it stands", "[gate-driver]") {
    ControllerRow r = driver("RMS");
    r.isolation_working_voltage = kNaN();
    r.isolation_working_voltage_rms = 600;
    GateDriverConstraints c;
    c.min_isolation_working_voltage = 600;
    CHECK(mpns(select_gate_driver(shard_of({r}), c)) == std::vector<std::string>{"RMS"});
    c.min_isolation_working_voltage = 601;   // not times the square root of 2
    CHECK(rejections_of(shard_of({r}), c).at("isolation_working_voltage_below_required") == 1);
    r.isolation_working_voltage = 900;       // the other basis reaches it
    CHECK(mpns(select_gate_driver(shard_of({r}), c)) == std::vector<std::string>{"RMS"});
}

TEST_CASE("gate driver: a working voltage asked in V rms", "[gate-driver]") {
    ControllerRow peak = driver("PEAK"), rms = driver("RMS"), none = driver("NONE");
    peak.isolation_working_voltage = 1414;       // 999.8 V rms
    rms.isolation_working_voltage = kNaN();
    rms.isolation_working_voltage_rms = 1000;
    none.isolation_working_voltage = kNaN();
    const GateDriverConstraints c = gate_driver_constraints({{"minimumIsolationWorkingVoltageRms", 1000}});
    CHECK(mpns(select_gate_driver(shard_of({peak, rms, none}), c)) == std::vector<std::string>{"RMS"});
    CHECK(rejections_of(shard_of({peak}), c).at("isolation_working_voltage_below_required") == 1);
    CHECK(rejections_of(shard_of({none}), c).at("isolation_working_voltage_not_stated") == 1);
    peak.isolation_working_voltage = 1415;
    CHECK(mpns(select_gate_driver(shard_of({peak}), c)) == std::vector<std::string>{"PEAK"});
}
