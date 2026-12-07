#include "CapacitorLoss.hpp"
#include "CrossRef.hpp"  // kGrossOverRatingFactor (one rule with the cross-reference)
#include "MfrPolicy.hpp"
#include "DiodeLoss.hpp"
#include "MagneticLoss.hpp"
#include "MosfetLoss.hpp"
#include "PriceBreaks.hpp"  // the price at a quantity (owner 2026-12-07)
#include "OpRanking.hpp"  // the operating-point ranking's UNVERIFIED key (all families)
#include "Select.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <vector>

namespace kelvin {
namespace {

// Distinct manufacturers across the candidate POOL (every gate-passing row, or every ranked row for the
// rank-not-gate families), sorted. Drives the GUI "restrict to one manufacturer" dropdown so it lists
// EVERY vendor that has a fitting part — not just the vendors of the top-N candidates shown. Computed
// over the full pool (before the diversity cap / allowlist), so it stays complete even under a restriction.
template <class Row>
json manufacturer_facet(const std::vector<const Row*>& pool) {
    std::set<std::string> mfrs;
    for (const Row* r : pool)
        if (r && !r->manufacturer.empty()) mfrs.insert(r->manufacturer);
    return json(std::vector<std::string>(mfrs.begin(), mfrs.end()));
}

// inf/NaN margin -> JSON null (Python float("inf") headrooms).
json num_or_null(double x) {
    if (std::isinf(x) || std::isnan(x)) return json(nullptr);
    return json(x);
}

json emit_rejections(const std::map<std::string, uint64_t>& rej) {
    json out = json::object();
    for (const auto& kv : rej)
        if (kv.second > 0) out[kv.first] = kv.second;
    return out;
}

// The rows to emit: the ranked rows that passed, under the caller's manufacturer policy. When none
// of them is from an allowlisted manufacturer there is no candidate, and that is said as such, with
// the rows the allowlist dropped, instead of returning an empty success (ABT #3938).
template <class Row>
std::vector<const Row*> choose(const std::vector<const Row*>& passing, size_t max_candidates,
                               const MfrPolicy& mfr, const char* constraints,
                               std::map<std::string, uint64_t> rej, uint64_t total_rows) {
    if (std::none_of(passing.begin(), passing.end(),
                     [&](const Row* r) { return mfr_allowed(r->manufacturer, mfr); })) {
        rej["manufacturer_not_allowed"] = passing.size();
        throw NoCandidates(constraints, emit_rejections(rej), total_rows);
    }
    return apply_mfr_policy(passing, max_candidates, mfr);
}

// ---- Lifecycle: ONE rule for every family (owner 2026-11-15) ---------------------------------
// Under excludeDiscontinued a STATED non-production status (nrnd, obsolete, preview, ...) drops
// the part (rejections "discontinued"); a record that states no status is KEPT and counts one
// more UNVERIFIED item — "status" joins its unverified list, a 'status not stated' note says
// why, and it ranks after the parts with fewer UNVERIFIED items. With excludeDiscontinued off
// every part is kept and nothing is counted. Returns false when the part is dropped.
bool status_gate(const RowBase& r, bool exclude_discontinued, std::map<std::string, uint64_t>& rej) {
    if (!exclude_discontinued || r.status.empty()) return true;
    if (r.status != "production") {
        rej["discontinued"]++;
        return false;
    }
    return true;
}

// The record states no lifecycle status while excludeDiscontinued is on: one UNVERIFIED item.
bool status_unverified(const RowBase& r, bool exclude_discontinued) {
    return exclude_discontinued && r.status.empty();
}

constexpr const char* kStatusNotStatedNote =
    "status not stated: the record names no lifecycle status, so it cannot be shown to be in "
    "production (counts one more UNVERIFIED item; the UNVERIFIED count is the first sort key, so "
    "it ranks after the parts that state production)";

// A candidate of a family whose own JSON carries no unverified list: "status" joins (or starts)
// its unverified list, the note joins its notes, and the sortKey says so — its unverifiedItems
// (the operating-point ranking's key) counts the item too.
void mark_status_unverified(json& cd) {
    cd["unverified"].push_back("status");
    cd["notes"].push_back(kStatusNotStatedNote);
    if (!cd.contains("sortKey")) return;  // a family that reports no sortKey (connector)
    json& sk = cd["sortKey"];
    sk["statusUnverified"] = true;
    if (sk.contains("unverifiedItems"))
        sk["unverifiedItems"] = sk["unverifiedItems"].get<std::size_t>() + 1;
}

template <class Row>
json base_candidate(const Row* r, RecordFetcher* fetcher) {
    json c;
    c["mpn"] = r->mpn;
    c["manufacturer"] = r->manufacturer;
    c["line"] = r->lineno;
    c["srcOffset"] = r->src_offset;
    c["srcLength"] = r->src_length;
    if (fetcher) c["envelope"] = fetcher->fetch(r->src_offset, r->src_length);
    return c;
}

// Board area of a MOSFET (owner 2026-11-14): the land the cross-reference resolves for it —
// the record's drawn L x W, else the case table's outline for its case code — in mm^2, with
// where it came from. Not resolvable -> mm2 null, "not stated".
json board_area_json(const MosfetRow& m) {
    json p = json::object();
    if (present(m.length_m)) p["length_m"] = m.length_m;
    if (present(m.width_m)) p["width_m"] = m.width_m;
    if (present(m.height_m)) p["height_m"] = m.height_m;
    if (!m.case_code.empty()) p["case_code"] = m.case_code;
    if (!m.mount.empty()) p["mount"] = m.mount;
    const auto d = crossref::dims_of(p, "mosfet");
    if (!d || !crossref::has_land(*d))
        return {{"mm2", nullptr},
                {"basis", "not stated: no drawn L x W and no resolvable case code" +
                              (m.case_code.empty() ? std::string() : " ('" + m.case_code + "')")}};
    return {{"mm2", *d->length * *d->width * 1e6},
            {"basis", d->land_from_table ? d->land_source
                                         : std::string("the record's drawn length x width")}};
}

// Price (owner 2026-11-14): the record's distributor unit costs; and (owner 2026-12-07) its
// quantity price tiers, read at the asked quantity by PriceBreaks.hpp.
json price_json(const MosfetRow& m, std::optional<double> quantity) {
    return kelvin::price_json(m.price_quotes, m.price_breaks, quantity);
}

json loss_term_json(const LossTerm& t) {
    json j;
    j["watts"] = t.watts ? json(*t.watts) : json(nullptr);
    if (t.watts) j["basis"] = t.basis;
    else j["missing"] = t.missing;
    return j;
}

// One candidate's operating-point loss: every term (watts + basis, or null + what is
// missing), the total (null while any term is UNVERIFIED), and the notes.
json loss_json(const LossBreakdown& lb, const LossOperatingPoint& op) {
    json loss;
    loss["position"] = to_string(op.position);
    loss["dutyCycle"] = lb.duty;
    loss["dutyBasis"] = lb.duty_basis;
    loss["irms"] = lb.irms;
    loss["terms"] = {{"conduction", loss_term_json(lb.conduction)},
                     {"switching", loss_term_json(lb.switching)},
                     {"gateDrive", loss_term_json(lb.gate_drive)},
                     {"coss", loss_term_json(lb.coss)}};
    // Which curve of a family each term read (owner 2026-12-07; only when a family is stated).
    json picks = json::object();
    for (const auto& [k, pk] : {std::pair{"conduction", lb.rds_on_tj_pick},
                                std::pair{"gateDrive", lb.qg_pick}, std::pair{"coss", lb.coss_pick}})
        if (pk != CurvePick::NotStated && pk != CurvePick::SingleCurve) picks[k] = to_string(pk);
    if (!picks.empty()) loss["curveFamilyPick"] = std::move(picks);
    const auto tot = lb.total();
    loss["total"] = tot ? json(*tot) : json(nullptr);
    loss["computedSum"] = lb.computed_sum();
    loss["unverified"] = lb.unverified();
    loss["notes"] = lb.notes;
    return loss;
}

json loss_op_json(const LossOperatingPoint& op) {
    json o = {{"position", to_string(op.position)}, {"inputVoltage", op.vin},
              {"outputCurrent", op.iout}, {"switchingFrequency", op.fsw},
              {"dutyCycle", op.duty_value()}};
    if (op.vout) o["outputVoltage"] = *op.vout;
    if (op.ripple_pp) o["inductorRippleCurrent"] = *op.ripple_pp;
    if (op.vdrive) o["gateDriveVoltage"] = *op.vdrive;
    if (op.idrive) o["gateDriveCurrent"] = *op.idrive;
    if (op.tj) o["junctionTemperature"] = *op.tj;
    return o;
}

}  // namespace

namespace {
// The transistor of a part that meets the request: the part's own one, or of a complementary pair
// (ABT #2453) the first that meets every limit by itself. Null when none does; the part is then
// counted once, under the reason of the transistor of the requested polarity.
template <class Row, class Refused>
const Row* fitting_die(const Row& row, Refused&& refused, const std::string& other_polarity,
                       std::map<std::string, uint64_t>& rej) {
    const char* why = refused(row);
    if (!why) return &row;
    if (row.other_die) {
        const char* why2 = refused(*row.other_die);
        if (!why2) return row.other_die.get();
        if (other_polarity == why) why = why2;
    }
    rej[why]++;
    return nullptr;
}
}  // namespace

json select_mosfet(const Shard<MosfetRow>& shard, const MosfetConstraints& c, MosfetTiebreaker tb,
                   size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;

    std::vector<const MosfetRow*> passing;
    // Why a transistor does not meet the request (its rejection bucket), null when it meets all.
    const auto refused = [&](const MosfetRow& m) -> const char* {
        if (!c.technology_allowed.empty() &&
            c.technology_allowed.find(m.technology) == c.technology_allowed.end()) return "technology";
        if (c.channel && m.channel != *c.channel) return "channel_mismatch";
        // A STATED multi-die configuration is separate switches in one package: it does not fill
        // a one-switch slot unless the request sets allowMultiDie (owner 2026-11-29, ABT #2508).
        // An unstated configuration is one die by the schema and passes.
        if (!c.allow_multi_die && (m.complementary_pair() || m.die_configuration == "dual" ||
                                   m.die_configuration == "complementary" ||
                                   m.die_configuration == "array")) return "multi_die";
        // An unstated Vds (NaN: a retracted rating, Views.cpp unstate_retracted_ratings) does
        // not meet a Vds floor; NaN < x is false, so it has its own bucket (ABT #2491).
        if (m.vds_rated < c.vds_min) return "vds_rated_low";
        if (!present(m.vds_rated)) return "vds_rated_unstated";
        // An unstated Id (NaN: a dual whose dies state none) does not meet an Id floor — it
        // is not read as passing (NaN < x is false) nor as 0; it has its own bucket.
        if (!present(m.id_continuous)) return "id_continuous_unstated";
        if (m.id_continuous < c.id_min) return "id_continuous_low";
        // An unstated Rds(on) cannot be shown to meet the required ceiling (NaN > x is false).
        if (m.rds_on > c.rds_on_max) return "rds_on_high";
        if (!present(m.rds_on)) return "rds_on_unstated";
        // A row with no stated Qg (NaN) is not rejected by a Qg ceiling: the constraint is
        // vacuous for it, and the evidence tier below ranks it as incomplete.
        if (present(m.qg_total) && m.qg_total > c.qg_max) return "qg_total_high";
        // The design's junction temperature (ABT #3693): a stated Tj max below it fails; a
        // record stating none cannot be shown to reach it (NaN < x is false, so its own bucket).
        if (c.tj_required) {
            if (!present(m.tj_max)) return "tj_max_unstated";
            if (m.tj_max < *c.tj_required) return "tj_max_low";
        }
        return nullptr;
    };
    for (const auto& m : shard.rows) {
        if (!status_gate(m, c.exclude_discontinued, rej)) continue;
        const MosfetRow* fit = fitting_die(m, refused, "channel_mismatch", rej);
        if (fit) passing.push_back(fit);
    }
    if (passing.empty())
        throw NoCandidates("MosfetConstraints", emit_rejections(rej), shard.meta.source_line_count);

    // LOWEST_TOTAL_LOSS op-point validation (Python raises ValueError otherwise).
    bool loss_mode = tb == MosfetTiebreaker::LowestTotalLoss;
    double op_i = 0, op_v = 0, op_d = 0, op_f = 0;
    if (loss_mode) {
        auto ok = [](const std::optional<double>& x) { return x.has_value() && *x > 0; };
        if (!ok(c.op_i_rms) || !ok(c.op_vds) || !ok(c.op_duty) || !ok(c.op_fsw))
            throw InvalidOptions(
                InvalidReason::MissingRequirement,
                "LOWEST_TOTAL_LOSS requires op_i_rms/op_vds/op_duty/op_fsw on MosfetConstraints");
        op_i = *c.op_i_rms; op_v = *c.op_vds; op_d = *c.op_duty; op_f = *c.op_fsw;
    }
    // LOWEST_OPERATING_POINT_LOSS (owner 2026-11-14): the caller's operating point, required.
    const bool op_loss_mode = tb == MosfetTiebreaker::LowestOperatingPointLoss;
    std::map<const MosfetRow*, LossBreakdown> op_loss;
    if (op_loss_mode) {
        if (!c.loss_op)
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "lowest_operating_point_loss requires a lossOperatingPoint "
                                 "(position, inputVoltage, outputCurrent, switchingFrequency, "
                                 "dutyCycle or outputVoltage)");
        c.loss_op->validate();
        for (const MosfetRow* m : passing) op_loss.emplace(m, switch_loss(*m, *c.loss_op));
    }
    constexpr double kIg = 1.0;  // gate-drive current proxy
    auto total_loss = [&](const MosfetRow* m) {
        double p_cond = op_d * op_i * op_i * m->rds_on;
        double p_sw = m->qg_total > 0 ? 0.5 * op_v * op_i * m->qg_total * op_f / kIg : 0.0;
        double p_coss = m->coss > 0 ? 0.5 * m->coss * op_v * op_v * op_f : 0.0;
        return p_cond + p_sw + p_coss;
    };
    auto metric = [&](const MosfetRow* m) -> double {
        switch (tb) {
            case MosfetTiebreaker::LowestRdsOn: return m->rds_on;
            // An absent Qg (NaN) must not reach the sort: NaN breaks the strict weak
            // ordering std::sort needs. It sorts LAST — an unknown gate charge is not the
            // lowest one, which is what the 0 it used to hold made it.
            case MosfetTiebreaker::LowestQg:
                return present(m->qg_total) ? m->qg_total
                                            : std::numeric_limits<double>::infinity();
            case MosfetTiebreaker::HighestVdsMargin: return -m->vds_rated / c.vds_min;
            case MosfetTiebreaker::HighestIdMargin: return -m->id_continuous / c.id_min;
            case MosfetTiebreaker::LowestTotalLoss: return total_loss(m);
            case MosfetTiebreaker::LowestOperatingPointLoss: return op_loss.at(m).computed_sum();
        }
        return 0;
    };
    // Operating-point loss: a candidate with an UNVERIFIED term ranks after every fully
    // computed one (owner 2026-11-14) — first key, ahead of the evidence tiers; among the
    // incomplete ones, fewer unverified terms first, then the sum of the terms that were
    // computed.
    // A candidate whose board area cannot be determined counts one more UNVERIFIED item (owner
    // 2026-11-14, every family: op_ranking).
    std::map<const MosfetRow*, op_ranking::SizeEvidence> op_size;
    if (op_loss_mode)
        for (const MosfetRow* m : passing) op_size.emplace(m, op_ranking::size_of(board_area_json(*m)));
    // A record stating no lifecycle status counts one more UNVERIFIED item (owner 2026-11-15,
    // every family), in every ranking: outside the operating-point loss it is the whole key.
    auto unverified_terms = [&](const MosfetRow* m) -> size_t {
        return (op_loss_mode
                    ? op_ranking::unverified_items(op_loss.at(m).unverified().size(), op_size.at(m))
                    : 0) +
               (status_unverified(*m, c.exclude_discontinued) ? 1 : 0);
    };
    // Gross over-rating (owner 2026-11-14): Vds or Id more than kGrossOverRatingFactor (3x)
    // the requirement. Each such axis is one step of a tier just above the metric, so an
    // over-rated part sinks below the parts of its evidence tier that are not; it is never
    // excluded. Same factor as the cross-reference's Y4 rule.
    auto over_rated_axes = [&](const MosfetRow* m) {
        std::vector<std::string> axes;
        if (m->vds_rated > crossref::kGrossOverRatingFactor * c.vds_min) axes.push_back("vds");
        if (present(m->id_continuous) && m->id_continuous > crossref::kGrossOverRatingFactor * c.id_min)
            axes.push_back("id");
        return axes;
    };
    // The tier ranks only where the ranking itself does not already weigh the rating (owner
    // 2026-11-14): under the operating-point loss the loss decides (over-rating is a flag and a
    // note), and under highest_vds_margin / highest_id_margin a higher rating is what was asked
    // for. Everywhere else it stays a tier.
    const bool over_rating_ranks = c.over_rating_tier && !op_loss_mode &&
                                   tb != MosfetTiebreaker::HighestVdsMargin &&
                                   tb != MosfetTiebreaker::HighestIdMargin;
    auto over_rated = [&](const MosfetRow* m) -> size_t {
        return over_rating_ranks ? over_rated_axes(m).size() : 0;
    };
    // Under the operating-point loss, total loss alone sets the order after the UNVERIFIED key
    // (owner 2026-11-14): the evidence / thermal tiers do not reorder it.
    auto evidence_tier = [&](const MosfetRow* m) -> int {
        return !op_loss_mode && m->evidence_incomplete() ? 1 : 0;
    };
    auto thermal_tier = [&](const MosfetRow* m) -> int {
        return !op_loss_mode && m->no_thermal() ? 1 : 0;
    };
    // tuple (evidence_incomplete, no_thermal, metric, lineno) ascending — mirrors Python min().
    std::sort(passing.begin(), passing.end(), [&](const MosfetRow* a, const MosfetRow* b) {
        auto ka = std::make_tuple(unverified_terms(a), evidence_tier(a), thermal_tier(a),
                                  over_rated(a), metric(a), a->lineno);
        auto kb = std::make_tuple(unverified_terms(b), evidence_tier(b), thermal_tier(b),
                                  over_rated(b), metric(b), b->lineno);
        return ka < kb;
    });

    json result;
    result["category"] = "mosfet";
    result["tiebreaker"] = to_string(tb);
    if (op_loss_mode) result["lossOperatingPoint"] = loss_op_json(*c.loss_op);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "MosfetConstraints", rej,
                               shard.meta.source_line_count);
    for (size_t i = 0; i < chosen.size(); ++i) {
        const MosfetRow* m = chosen[i];
        json cd = base_candidate(m, fetcher);
        cd["margins"] = {
            {"vds_margin", m->vds_rated / c.vds_min},
            {"id_margin", m->id_continuous / c.id_min},
            {"rds_on_headroom", c.rds_on_max / m->rds_on},
            {"qg_headroom", m->qg_total > 0 ? num_or_null(c.qg_max / m->qg_total) : json(nullptr)},
        };
        cd["evidence"] = {{"datasheetUsable", m->datasheet_usable},
                          {"thermalPresent", !m->no_thermal()},
                          {"qgPresent", m->qg_total > 0}};
        cd["boardArea"] = board_area_json(*m);
        cd["price"] = price_json(*m, c.price_quantity);
        cd["ratings"] = {{"vds", m->vds_rated},
                         {"id", num_or_null(m->id_continuous)},
                         {"rdsOn", m->rds_on}};
        if (c.over_rating_tier) {
            json orj = {{"axes", json::array()}, {"notes", json::array()}};
            for (const std::string& ax : over_rated_axes(m)) {
                const bool v = ax == "vds";
                const double have = v ? m->vds_rated : m->id_continuous;
                const double need = v ? c.vds_min : c.id_min;
                char b[400];
                std::snprintf(b, sizeof b,
                              "%s %g %s is %.3gx the requirement's %g %s — more than %gx: a "
                              "bigger body, higher cost and more capacitance are likely; %s",
                              v ? "drain-source voltage rating" : "continuous drain current rating",
                              have, v ? "V" : "A", have / need, need, v ? "V" : "A",
                              crossref::kGrossOverRatingFactor,
                              over_rating_ranks
                                  ? "ranked after closer-rated parts"
                                  : (op_loss_mode ? "flagged only: the operating-point loss "
                                                    "alone sets the order"
                                                  : "flagged only: this ranking does not "
                                                    "demote it"));
                orj["axes"].push_back(ax);
                orj["notes"].push_back(b);
            }
            cd["overRating"] = std::move(orj);
        }
        // A dual / complementary package stays offered, LABELLED (owner 2026-11-13, V3): its
        // ratings are per die and its pinout is not a single die's. Only stated values are
        // emitted; a record that states no configuration carries neither key.
        if (!m->die_configuration.empty())
            cd["evidence"]["dieConfiguration"] = m->die_configuration;
        if (!m->internal_connection.empty())
            cd["evidence"]["internalConnection"] = m->internal_connection;
        // Of a complementary pair, the transistor this candidate was chosen on.
        if (m->complementary_pair()) cd["evidence"]["die"] = m->channel;
        if (loss_mode) {
            double p_cond = op_d * op_i * op_i * m->rds_on;
            double p_sw = m->qg_total > 0 ? 0.5 * op_v * op_i * m->qg_total * op_f / kIg : 0.0;
            double p_coss = m->coss > 0 ? 0.5 * m->coss * op_v * op_v * op_f : 0.0;
            cd["sortKey"] = {{"metric", "total_loss"}, {"pCond", p_cond}, {"pSw", p_sw},
                             {"pCoss", p_coss}, {"total", p_cond + p_sw + p_coss}};
        } else if (op_loss_mode) {
            cd["loss"] = loss_json(op_loss.at(m), *c.loss_op);
            const LossBreakdown& lb = op_loss.at(m);
            const op_ranking::SizeEvidence& sz = op_size.at(m);
            if (sz.undetermined) cd["loss"]["notes"].push_back(sz.note);
            cd["sortKey"] = {{"metric", to_string(tb)}, {"value", lb.computed_sum()}};
            cd["sortKey"].update(op_ranking::sort_key_fields(lb.unverified().size(), sz));
        } else {
            cd["sortKey"] = {{"metric", to_string(tb)}, {"value", metric(m)}};
        }
        if (status_unverified(*m, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

namespace {

// Board area of a diode (owner 2026-11-14), resolved exactly as board_area_json(MosfetRow):
// the record's drawn L x W, else the case table's outline for its case code.
json board_area_json(const DiodeRow& d) {
    json p = json::object();
    if (present(d.length_m)) p["length_m"] = d.length_m;
    if (present(d.width_m)) p["width_m"] = d.width_m;
    if (present(d.height_m)) p["height_m"] = d.height_m;
    if (!d.case_code.empty()) p["case_code"] = d.case_code;
    if (!d.mount.empty()) p["mount"] = d.mount;
    const auto dm = crossref::dims_of(p, "diode");
    if (!dm || !crossref::has_land(*dm))
        return {{"mm2", nullptr},
                {"basis", "not stated: no drawn L x W and no resolvable case code" +
                              (d.case_code.empty() ? std::string() : " ('" + d.case_code + "')")}};
    return {{"mm2", *dm->length * *dm->width * 1e6},
            {"basis", dm->land_from_table ? dm->land_source
                                          : std::string("the record's drawn length x width")}};
}

// Price of a diode (owner 2026-11-14), as price_json(MosfetRow).
json price_json(const DiodeRow& d, std::optional<double> quantity) {
    return kelvin::price_json(d.price_quotes, d.price_breaks, quantity);
}

// The curves a diode row carries for the loss terms (datasheetInfo.curves, SI).
// A slot stating a family carries it instead of the single curve (v29, owner 2026-12-07).
DiodeCurves diode_curves_of(const DiodeRow& d) {
    return {&d.curves->vf_curve,  &d.curves->cj_curve,  &d.curves->ir_curve,
            &d.curves->vf_family, &d.curves->cj_family, &d.curves->ir_family};
}

json diode_loss_json(const DiodeLossBreakdown& lb, const DiodeLossOperatingPoint& op) {
    json loss;
    loss["position"] = to_string(op.position);
    loss["dutyCycle"] = lb.duty;
    loss["dutyBasis"] = lb.duty_basis;
    loss["forwardCurrent"] = lb.i_on;
    loss["averageForwardCurrent"] = lb.i_avg;
    loss["terms"] = {{"conduction", loss_term_json(lb.conduction)},
                     {"switching", loss_term_json(lb.switching)},
                     {"leakage", loss_term_json(lb.leakage)}};
    // Which curve of a family each term read (owner 2026-12-07; only when a family is stated).
    json picks = json::object();
    for (const auto& [k, pk] : {std::pair{"conduction", lb.vf_pick},
                                std::pair{"switching", lb.cj_pick}, std::pair{"leakage", lb.ir_pick}})
        if (pk != CurvePick::NotStated && pk != CurvePick::SingleCurve) picks[k] = to_string(pk);
    if (!picks.empty()) loss["curveFamilyPick"] = std::move(picks);
    const auto tot = lb.total();
    loss["total"] = tot ? json(*tot) : json(nullptr);
    loss["computedSum"] = lb.computed_sum();
    loss["unverified"] = lb.unverified();
    loss["notes"] = lb.notes;
    return loss;
}

json diode_loss_op_json(const DiodeLossOperatingPoint& op) {
    json o = {{"position", to_string(op.position)}, {"inputVoltage", op.vin},
              {"outputCurrent", op.iout}, {"switchingFrequency", op.fsw},
              {"dutyCycle", op.duty_value()}};
    if (op.vout) o["outputVoltage"] = *op.vout;
    if (op.ripple_pp) o["inductorRippleCurrent"] = *op.ripple_pp;
    if (op.tj) o["junctionTemperature"] = *op.tj;
    return o;
}

}  // namespace

json select_diode(const Shard<DiodeRow>& shard, const DiodeConstraints& c, DiodeTiebreaker tb,
                  size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const DiodeRow*> passing;
    for (const auto& d : shard.rows) {
        if (!status_gate(d, c.exclude_discontinued, rej)) continue;
        // Negated form on purpose: zener/TVS/ESD rows carry NaN where the subtype
        // publishes no forward rating, and `NaN < min` is FALSE — the natural-looking
        // `if (x < min) reject` therefore lets an UNKNOWN value pass a numeric gate.
        // Caught by the parity golden when TVS parts became selectable for a 1.5 A
        // requirement they say nothing about. Absent must fail the bound, not skip it.
        if (!(d.vrrm_rated >= c.vrrm_min)) { rej["vrrm_low"]++; continue; }
        if (!(d.if_avg_rated >= c.if_avg_min)) { rej["if_avg_low"]++; continue; }
        // A ceiling is not met by a record that does not state the figure (ABT #3938).
        if (c.qrr_max.has_value() && !present(d.qrr)) { rej["qrr_unstated"]++; continue; }
        if (c.qrr_max.has_value() && d.qrr > *c.qrr_max) { rej["qrr_high"]++; continue; }
        // Vf at the required current (ABT #3693; the rule is on DiodeConstraints::vf_max).
        if (c.vf_max) {
            if (!present(d.vf_typ)) { rej["vf_unstated"]++; continue; }
            if (!present(d.vf_test_current)) { rej["vf_basis_unstated"]++; continue; }
            if (d.vf_typ <= *c.vf_max) {
                if (!(d.vf_test_current >= c.if_avg_min)) { rej["vf_basis_mismatch"]++; continue; }
            } else {
                if (d.vf_test_current <= c.if_avg_min) { rej["vf_high"]++; continue; }
                rej["vf_basis_mismatch"]++; continue;
            }
        }
        if (c.trr_max) {
            if (!present(d.trr)) { rej["trr_unstated"]++; continue; }
            if (d.trr > *c.trr_max) { rej["trr_high"]++; continue; }
        }
        passing.push_back(&d);
    }
    if (passing.empty())
        throw NoCandidates("DiodeConstraints", emit_rejections(rej), shard.meta.source_line_count);

    // LOWEST_OPERATING_POINT_LOSS (owner 2026-11-14): the caller's operating point, required.
    const bool op_loss_mode = tb == DiodeTiebreaker::LowestOperatingPointLoss;
    std::map<const DiodeRow*, DiodeLossBreakdown> op_loss;
    if (op_loss_mode) {
        if (!c.loss_op)
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "lowest_operating_point_loss requires a lossOperatingPoint "
                                 "(position, inputVoltage, outputCurrent, switchingFrequency, "
                                 "dutyCycle or outputVoltage)");
        c.loss_op->validate();
        for (const DiodeRow* d : passing)
            op_loss.emplace(d, diode_loss(*d, *c.loss_op, diode_curves_of(*d)));
    }

    // A NaN metric would make this comparator violate strict weak ordering, which is UB
    // in std::sort — not merely a wrong order. vf_typ is NaN on subtypes that publish no
    // forward voltage (a zener may pass both gates and still have none), so an unknown
    // metric sorts LAST rather than being fed to the comparator.
    auto worst = std::numeric_limits<double>::infinity();
    auto metric = [&](const DiodeRow* d) -> double {
        double m = 0;
        switch (tb) {
            case DiodeTiebreaker::LowestVf: m = d->vf_typ; break;
            case DiodeTiebreaker::LowestQrr: m = d->qrr; break;
            case DiodeTiebreaker::HighestVrrmMargin: m = -d->vrrm_rated / c.vrrm_min; break;
            case DiodeTiebreaker::HighestIfMargin: m = -d->if_avg_rated / c.if_avg_min; break;
            case DiodeTiebreaker::LowestOperatingPointLoss: m = op_loss.at(d).computed_sum(); break;
        }
        return std::isnan(m) ? worst : m;
    };
    // Operating-point loss: a candidate with an UNVERIFIED term ranks after every fully
    // computed one (owner 2026-11-14) — first key; among the incomplete ones, fewer
    // unverified terms first, then the sum of the terms that were computed.
    // A candidate whose board area cannot be determined counts one more UNVERIFIED item (owner
    // 2026-11-14, every family: op_ranking).
    std::map<const DiodeRow*, op_ranking::SizeEvidence> op_size;
    if (op_loss_mode)
        for (const DiodeRow* d : passing) op_size.emplace(d, op_ranking::size_of(board_area_json(*d)));
    // A record stating no lifecycle status counts one more UNVERIFIED item (owner 2026-11-15,
    // every family), in every ranking: outside the operating-point loss it is the whole key.
    auto unverified_terms = [&](const DiodeRow* d) -> size_t {
        return (op_loss_mode
                    ? op_ranking::unverified_items(op_loss.at(d).unverified().size(), op_size.at(d))
                    : 0) +
               (status_unverified(*d, c.exclude_discontinued) ? 1 : 0);
    };
    // Gross over-rating (owner 2026-11-14): Vrrm or If(avg) more than kGrossOverRatingFactor
    // (3x) the requirement. A tier just above the metric under lowest_vf / lowest_qrr; a flag
    // and a note only under the operating-point loss (the loss decides) and the margin
    // rankings (a higher rating is what they ask for). Never excluded.
    auto over_rated_axes = [&](const DiodeRow* d) {
        std::vector<std::string> axes;
        if (d->vrrm_rated > crossref::kGrossOverRatingFactor * c.vrrm_min) axes.push_back("vrrm");
        if (present(d->if_avg_rated) && d->if_avg_rated > crossref::kGrossOverRatingFactor * c.if_avg_min)
            axes.push_back("if_avg");
        return axes;
    };
    const bool over_rating_ranks = c.over_rating_tier && !op_loss_mode &&
                                   tb != DiodeTiebreaker::HighestVrrmMargin &&
                                   tb != DiodeTiebreaker::HighestIfMargin;
    auto over_rated = [&](const DiodeRow* d) -> size_t {
        return over_rating_ranks ? over_rated_axes(d).size() : 0;
    };
    // Under the operating-point loss, total loss alone sets the order after the UNVERIFIED key
    // (owner 2026-11-14): the thermal tier does not reorder it.
    auto thermal_tier = [&](const DiodeRow* d) -> int {
        return !op_loss_mode && d->no_thermal() ? 1 : 0;
    };
    std::sort(passing.begin(), passing.end(), [&](const DiodeRow* a, const DiodeRow* b) {
        return std::make_tuple(unverified_terms(a), thermal_tier(a), over_rated(a), metric(a),
                               a->lineno) <
               std::make_tuple(unverified_terms(b), thermal_tier(b), over_rated(b), metric(b),
                               b->lineno);
    });

    json result;
    result["category"] = "diode";
    result["tiebreaker"] = to_string(tb);
    if (op_loss_mode) result["lossOperatingPoint"] = diode_loss_op_json(*c.loss_op);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "DiodeConstraints", rej,
                               shard.meta.source_line_count);
    bool qrr_active = c.qrr_max.has_value() && *c.qrr_max != 0.0;
    for (size_t i = 0; i < chosen.size(); ++i) {
        const DiodeRow* d = chosen[i];
        json cd = base_candidate(d, fetcher);
        cd["margins"] = {
            {"vrrm_margin", d->vrrm_rated / c.vrrm_min},
            {"if_avg_margin", d->if_avg_rated / c.if_avg_min},
            {"qrr_headroom",
             (qrr_active && d->qrr > 0) ? num_or_null(*c.qrr_max / d->qrr) : json(nullptr)},
        };
        cd["evidence"] = {{"thermalPresent", !d->no_thermal()}};
        cd["boardArea"] = board_area_json(*d);
        cd["price"] = price_json(*d, c.price_quantity);
        cd["ratings"] = {{"vrrm", d->vrrm_rated},
                         {"ifAvg", num_or_null(d->if_avg_rated)},
                         {"vf", num_or_null(d->vf_typ)}};
        if (!d->technology.empty()) cd["ratings"]["subType"] = d->technology;
        if (c.over_rating_tier) {
            json orj = {{"axes", json::array()}, {"notes", json::array()}};
            for (const std::string& ax : over_rated_axes(d)) {
                const bool v = ax == "vrrm";
                const double have = v ? d->vrrm_rated : d->if_avg_rated;
                const double need = v ? c.vrrm_min : c.if_avg_min;
                char b[400];
                std::snprintf(b, sizeof b,
                              "%s %g %s is %.3gx the requirement's %g %s — more than %gx: a "
                              "bigger body, higher cost and more capacitance are likely; %s",
                              v ? "repetitive reverse voltage rating" : "average forward current rating",
                              have, v ? "V" : "A", have / need, need, v ? "V" : "A",
                              crossref::kGrossOverRatingFactor,
                              over_rating_ranks
                                  ? "ranked after closer-rated parts"
                                  : (op_loss_mode ? "flagged only: the operating-point loss "
                                                    "alone sets the order"
                                                  : "flagged only: this ranking does not "
                                                    "demote it"));
                orj["axes"].push_back(ax);
                orj["notes"].push_back(b);
            }
            cd["overRating"] = std::move(orj);
        }
        if (op_loss_mode) {
            const DiodeLossBreakdown& lb = op_loss.at(d);
            cd["loss"] = diode_loss_json(lb, *c.loss_op);
            const op_ranking::SizeEvidence& sz = op_size.at(d);
            if (sz.undetermined) cd["loss"]["notes"].push_back(sz.note);
            cd["sortKey"] = {{"metric", to_string(tb)}, {"value", lb.computed_sum()}};
            cd["sortKey"].update(op_ranking::sort_key_fields(lb.unverified().size(), sz));
        } else {
            cd["sortKey"] = {{"metric", to_string(tb)}, {"value", metric(d)}};
        }
        if (status_unverified(*d, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

namespace {

// Board area and volume of a capacitor (owner 2026-11-14): the land the cross-reference resolves
// (crossref::dims_of — the record's drawn L x W, else the case table's outline for its code), and
// L x W x H with the height the record draws or its code spells out (a table's typical height is
// not the part's: dims_of drops it). Capacitor height matters, so the volume is reported beside
// the area; either is null with "not stated" when it cannot be resolved.
std::pair<json, json> capacitor_size_json(const CapacitorRow& x) {
    json p = json::object();
    if (present(x.length_m)) p["length_m"] = x.length_m;
    if (present(x.width_m)) p["width_m"] = x.width_m;
    if (present(x.height_m)) p["height_m"] = x.height_m;
    if (!x.case_code.empty()) p["case_code"] = x.case_code;
    if (!x.mount.empty()) p["mount"] = x.mount;
    if (!x.lead_form.empty()) p["lead_form"] = x.lead_form;
    if (!x.family.empty()) p["family"] = x.family;
    if (!x.technology.empty()) p["technology"] = x.technology;
    const auto d = crossref::dims_of(p, "capacitor");
    if (!d || !crossref::has_land(*d)) {
        const std::string why = "not stated: no drawn L x W and no resolvable case code" +
                                (x.case_code.empty() ? std::string() : " ('" + x.case_code + "')");
        return {json{{"mm2", nullptr}, {"basis", why}}, json{{"mm3", nullptr}, {"basis", why}}};
    }
    const std::string land = d->land_from_table ? d->land_source
                                                : std::string("the record's drawn length x width");
    json area = {{"mm2", *d->length * *d->width * 1e6}, {"basis", land}};
    json vol;
    if (d->height && *d->height > 0 && !d->height_from_table)
    {
        char h[64];
        std::snprintf(h, sizeof h, " x the stated height %.4g mm", *d->height * 1e3);
        vol = {{"mm3", *d->length * *d->width * *d->height * 1e9}, {"basis", land + h}};
    }
    else
        vol = {{"mm3", nullptr}, {"basis", "not stated: the record states no height"}};
    return {area, vol};
}

json capacitor_price_json(const CapacitorRow& x, std::optional<double> quantity) {
    return kelvin::price_json(x.price_quotes, x.price_breaks, quantity);
}

json capacitor_check_json(const CapacitorCheck& t, const char* unit_key) {
    json j;
    j[unit_key] = t.value ? json(*t.value) : json(nullptr);
    if (t.value) j["basis"] = t.basis;
    else j["missing"] = t.missing;
    return j;
}

json capacitor_loss_json(const CapacitorLossBreakdown& lb) {
    json loss;
    loss["position"] = to_string(lb.position);
    loss["dutyCycle"] = lb.duty;
    loss["dutyBasis"] = lb.duty_basis;
    loss["rippleCurrent"] = lb.i_ripple;
    loss["rippleCurrentBasis"] = lb.i_ripple_basis;
    loss["dcVoltage"] = lb.v_dc;
    json term = loss_term_json(lb.esr_loss);
    if (lb.esr_upper_bound) term["upperBound"] = true;  // ESR from tan(delta) (owner 2026-11-14)
    loss["terms"] = {{"esrLoss", term}};
    const auto tot = lb.total();
    loss["total"] = tot ? json(*tot) : json(nullptr);
    loss["computedSum"] = lb.computed_sum();
    loss["unverified"] = lb.unverified();
    json checks;
    checks["effectiveCapacitance"] = capacitor_check_json(lb.c_eff, "farads");
    if (lb.has_ripple_voltage()) {
        json rv = capacitor_check_json(lb.ripple_voltage, "volts");
        rv["limit"] = lb.max_ripple_v ? json(*lb.max_ripple_v) : json(nullptr);
        rv["overLimit"] = lb.over_ripple_voltage();
        checks["rippleVoltage"] = std::move(rv);
    }
    json rr = capacitor_check_json(lb.ripple_rating, "amperes");
    rr["needed"] = lb.i_ripple;
    const auto ok = lb.ripple_rating_ok();
    rr["meets"] = ok ? json(*ok) : json(nullptr);
    checks["rippleCurrentRating"] = std::move(rr);
    loss["checks"] = std::move(checks);
    loss["notes"] = lb.notes;
    return loss;
}

json capacitor_loss_op_json(const CapacitorOperatingPoint& op) {
    json o = {{"position", to_string(op.position)}, {"inputVoltage", op.vin},
              {"outputVoltage", op.vout}, {"outputCurrent", op.iout},
              {"switchingFrequency", op.fsw}, {"dutyCycle", op.duty()}};
    if (op.ripple_pp) o["inductorRippleCurrent"] = *op.ripple_pp;
    if (op.max_ripple_v) o["maxRippleVoltage"] = *op.max_ripple_v;
    if (op.ambient) o["ambientTemperature"] = *op.ambient;
    return o;
}

}  // namespace

json select_capacitor(const Shard<CapacitorRow>& shard, const CapacitorConstraints& c,
                      CapacitorTiebreaker tb, size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const CapacitorRow*> passing;
    for (const auto& x : shard.rows) {
        if (!status_gate(x, c.exclude_discontinued, rej)) continue;
        if (!c.technology_allowed.empty() &&
            c.technology_allowed.find(x.technology) == c.technology_allowed.end()) {
            rej["technology"]++; continue;
        }
        // An AC-only part (line-safety X/Y) has no DC rating: NaN would compare false and
        // wave it through, so it is refused under its own reason before the DC compare.
        if (!present(x.v_rated)) { rej["no_dc_rating"]++; continue; }
        if (x.v_rated < c.v_rated_min) { rej["v_rated_low"]++; continue; }
        // A capacitance resting only on retracted sources is not stated (NaN, Views.hpp
        // unstate_retracted_ratings): NaN would compare false and pass both bounds.
        if (!present(x.capacitance)) { rej["no_capacitance"]++; continue; }
        if (x.capacitance < c.capacitance_min) { rej["capacitance_low"]++; continue; }
        if (x.capacitance > c.capacitance_max) { rej["capacitance_high"]++; continue; }
        if (c.ripple_current_min.has_value()) {
            // An UNKNOWN ripple rating cannot satisfy a ripple requirement. Since absence
            // became NaN (ABT #455), `NaN < min` is false, so this test alone would have
            // waved every part with no published ripple current straight through as if it
            // met the requirement. Rejected under its own reason so the histogram says
            // "no published rating" rather than burying it in ripple_low.
            if (!present(x.ripple_current_rms)) { rej["ripple_unknown"]++; continue; }
            if (x.ripple_current_rms < *c.ripple_current_min) { rej["ripple_low"]++; continue; }
        }
        // The ESR ceiling (ABT #3693), compared as stated (the requirement names no frequency);
        // a record stating no ESR cannot be shown to meet it.
        if (c.esr_max) {
            if (!present(x.esr)) { rej["esr_unstated"]++; continue; }
            if (x.esr > *c.esr_max) { rej["esr_high"]++; continue; }
        }
        passing.push_back(&x);
    }
    if (passing.empty())
        throw NoCandidates("CapacitorConstraints", emit_rejections(rej),
                           shard.meta.source_line_count);

    // LOWEST_OPERATING_POINT_LOSS (owner 2026-11-14): the caller's operating point, required.
    const bool op_loss_mode = tb == CapacitorTiebreaker::LowestOperatingPointLoss;
    std::map<const CapacitorRow*, CapacitorLossBreakdown> op_loss;
    if (op_loss_mode) {
        if (!c.loss_op)
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "lowest_operating_point_loss requires a lossOperatingPoint "
                                 "(position, inputVoltage, outputVoltage, outputCurrent, "
                                 "switchingFrequency; inductorRippleCurrent for buckOutput)");
        c.loss_op->validate();
        for (const CapacitorRow* x : passing) op_loss.emplace(x, capacitor_loss(*x, *c.loss_op));
    }

    double ripple_min_denom =
        (c.ripple_current_min && *c.ripple_current_min != 0.0) ? *c.ripple_current_min : 1.0;
    auto metric = [&](const CapacitorRow* x) -> double {
        switch (tb) {
            case CapacitorTiebreaker::LowestEsr: return x->esr;
            case CapacitorTiebreaker::HighestRippleHeadroom:
                return -x->ripple_current_rms / ripple_min_denom;
            case CapacitorTiebreaker::HighestVoltageMargin: return -x->v_rated / c.v_rated_min;
            case CapacitorTiebreaker::HighestCapacitance: return -x->capacitance;
            case CapacitorTiebreaker::LowestOperatingPointLoss: return op_loss.at(x).computed_sum();
        }
        return 0;
    };
    // A NaN metric (the tiebreaker's parameter is not published for this part) must not
    // reach the comparison: NaN compares false both ways, which breaks the strict weak
    // ordering std::sort requires and is undefined behaviour, not merely a wrong order.
    // Rank unknown LAST behind a flag, exactly as no_thermal already does — and never by
    // substituting a number for the absent one, which is the defect being fixed.
    auto unknown_metric = [&](const CapacitorRow* x) { return std::isnan(metric(x)) ? 1 : 0; };
    // Operating-point loss (owner 2026-11-14): a candidate with an UNVERIFIED item ranks after
    // every fully verified one — an UNVERIFIED term, or a board area or volume that cannot be
    // determined (one more item; op_ranking, every family); then one over the caller's
    // ripple-voltage limit OR under the ripple-current rating after the ones that pass both;
    // then a rated voltage over 3x the need (below); then the loss (the thermal tier does not
    // reorder it).
    std::map<const CapacitorRow*, op_ranking::SizeEvidence> op_size;
    if (op_loss_mode)
        for (const CapacitorRow* x : passing) {
            const auto [area, vol] = capacitor_size_json(*x);
            op_size.emplace(x, op_ranking::size_of(area, &vol));
        }
    // A record stating no lifecycle status counts one more UNVERIFIED item (owner 2026-11-15,
    // every family), in every ranking: outside the operating-point loss it is the whole key.
    auto unverified_terms = [&](const CapacitorRow* x) -> size_t {
        return (op_loss_mode
                    ? op_ranking::unverified_items(op_loss.at(x).unverified().size(), op_size.at(x))
                    : 0) +
               (status_unverified(*x, c.exclude_discontinued) ? 1 : 0);
    };
    auto fails_ripple = [&](const CapacitorRow* x) -> int {
        return op_loss_mode && op_loss.at(x).fails_ripple_checks() ? 1 : 0;
    };
    auto thermal_tier = [&](const CapacitorRow* x) -> int {
        return !op_loss_mode && x->no_thermal() ? 1 : 0;
    };
    // Gross over-rating (owner 2026-11-14): rated voltage more than kGrossOverRatingFactor (3x)
    // the requirement. Judged on the rated voltage only: the ripple-current axis was dropped
    // (owner 2026-11-14); a ripple rating BELOW the need is the ripple key above, not this.
    struct OverAxis {
        std::string axis;
        double have, need;
    };
    auto over_rated_axes = [&](const CapacitorRow* x) {
        std::vector<OverAxis> axes;
        if (x->v_rated > crossref::kGrossOverRatingFactor * c.v_rated_min)
            axes.push_back({"voltage", x->v_rated, c.v_rated_min});
        return axes;
    };
    // The tier ranks where the ranking does not already weigh the rating (owner 2026-11-14, as
    // for MOSFETs): under highest_voltage_margin / highest_ripple_headroom a higher rating is
    // what was asked for. Unlike MOSFETs and diodes it ALSO ranks under the operating-point
    // loss (owner 2026-11-14): a capacitor's size and cost scale with its rated voltage, so an
    // over-rated part ranks after the UNVERIFIED and ripple keys' passers, before the loss —
    // part of that ranking's definition, so on whether or not the caller asked for the tier.
    const bool over_rating_ranks =
        op_loss_mode || (c.over_rating_tier && tb != CapacitorTiebreaker::HighestVoltageMargin &&
                         tb != CapacitorTiebreaker::HighestRippleHeadroom);
    auto over_rated = [&](const CapacitorRow* x) -> size_t {
        return over_rating_ranks ? over_rated_axes(x).size() : 0;
    };
    std::sort(passing.begin(), passing.end(), [&](const CapacitorRow* a, const CapacitorRow* b) {
        return std::make_tuple(unverified_terms(a), fails_ripple(a), thermal_tier(a),
                               unknown_metric(a), over_rated(a), metric(a), a->lineno) <
               std::make_tuple(unverified_terms(b), fails_ripple(b), thermal_tier(b),
                               unknown_metric(b), over_rated(b), metric(b), b->lineno);
    });

    json result;
    result["category"] = "capacitor";
    result["tiebreaker"] = to_string(tb);
    if (op_loss_mode) result["lossOperatingPoint"] = capacitor_loss_op_json(*c.loss_op);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "CapacitorConstraints", rej,
                               shard.meta.source_line_count);
    bool ripple_active = c.ripple_current_min.has_value() && *c.ripple_current_min > 0;
    for (size_t i = 0; i < chosen.size(); ++i) {
        const CapacitorRow* x = chosen[i];
        json cd = base_candidate(x, fetcher);
        cd["margins"] = {
            {"v_margin", x->v_rated / c.v_rated_min},
            {"capacitance_ratio", x->capacitance / c.capacitance_min},
            {"ripple_headroom",
             ripple_active ? num_or_null(x->ripple_current_rms / *c.ripple_current_min)
                           : json(nullptr)},
        };
        cd["evidence"] = {{"thermalPresent", !x->no_thermal()}};
        auto [area, vol] = capacitor_size_json(*x);
        cd["boardArea"] = std::move(area);
        cd["volume"] = std::move(vol);
        cd["price"] = capacitor_price_json(*x, c.price_quantity);
        cd["ratings"] = {{"voltage", x->v_rated},
                         {"capacitance", x->capacitance},
                         {"technology", x->technology},
                         {"dielectric", x->dielectric_code},
                         {"esr", num_or_null(x->esr)},
                         {"esrFrequency", num_or_null(x->esr_frequency)},
                         {"rippleCurrent", num_or_null(x->ripple_current_rms)},
                         {"rippleCurrentFrequency", num_or_null(x->ripple_current_frequency)},
                         {"rippleCurrentTemperature", num_or_null(x->ripple_current_temperature)}};
        if (c.over_rating_tier || op_loss_mode) {
            json orj = {{"axes", json::array()}, {"notes", json::array()}};
            for (const OverAxis& ax : over_rated_axes(x)) {
                char b[512];
                std::snprintf(b, sizeof b,
                              "rated voltage %g V is %.3gx the requirement's %.4g V — more than "
                              "%gx: a bigger body and higher cost are likely; %s",
                              ax.have, ax.have / ax.need, ax.need,
                              crossref::kGrossOverRatingFactor,
                              over_rating_ranks
                                  ? (op_loss_mode ? "ranked after closer-rated parts, ahead of "
                                                    "the operating-point loss (a capacitor's "
                                                    "size and cost scale with its voltage)"
                                                  : "ranked after closer-rated parts")
                                  : "flagged only: this ranking does not demote it");
                orj["axes"].push_back(ax.axis);
                orj["notes"].push_back(b);
            }
            cd["overRating"] = std::move(orj);
        }
        if (op_loss_mode) {
            const CapacitorLossBreakdown& lb = op_loss.at(x);
            cd["loss"] = capacitor_loss_json(lb);
            const op_ranking::SizeEvidence& sz = op_size.at(x);
            if (sz.undetermined) cd["loss"]["notes"].push_back(sz.note);
            cd["sortKey"] = {{"metric", to_string(tb)}, {"value", lb.computed_sum()},
                             {"overRippleVoltage", lb.over_ripple_voltage()},
                             {"underRippleCurrentRating", lb.under_ripple_rating()},
                             {"overRatedVoltage", over_rated(x) > 0}};
            cd["sortKey"].update(op_ranking::sort_key_fields(lb.unverified().size(), sz));
        } else {
            cd["sortKey"] = {{"metric", to_string(tb)}, {"value", metric(x)}};
        }
        if (status_unverified(*x, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

// A controller's CATEGORY says what its loop regulates; `intendedTopologies` says only which
// switching stage it can drive. Reading the second as an answer to the first put an offline
// PFC/LED driver on the first line of a 48 -> 12 V buck BOM: NCL30000's datasheet does list
// buckConverter, so it matched on topology, ranked as a "real controller", and won — while
// nothing about a 48 V DC rail asks for power-factor correction. It is a category error, not a
// ranking preference, and it is the part an FAE notices first. (ABT #694.)
//
// A caller that names the category explicitly still gets exactly what it asked for; this
// governs only the inference made on the caller's behalf.
namespace {
bool regulates_output_rail(const std::string& category, const std::string& topo) {
    // Neither of these closes a loop around a converter output at all: a supervisor WATCHES a
    // rail and asserts reset, and a shunt regulator is a two-terminal reference (a TL431).
    // Both carry a reference voltage, which is what `has_vref` rewards, so they rank as
    // credible controllers on the strength of the very field that marks them as not one.
    if (category == "supervisor" || category == "shuntRegulator") return false;
    // Drives the secondary-side rectifier FET of a converter someone else is controlling —
    // an adjunct to a topology, never the loop that sets the output.
    if (category == "syncRectifierController") return false;
    // A PFC controller's loop shapes INPUT current to follow the line voltage; its "output"
    // is a bulk rail held loosely, if at all. That belongs to a design whose stage IS the
    // front end, so it is admitted for the PFC topologies and refused for the rest —
    // including the buck stage its own datasheet correctly says it can drive.
    if (category == "pfcController")
        return topo == "power_factor_correction" || topo == "vienna";
    return true;
}
}  // namespace

json select_controller(const Shard<ControllerRow>& shard, const ControllerConstraints& c,
                       size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::string topo = c.topology;
    std::transform(topo.begin(), topo.end(), topo.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const ControllerRow*> passing;
    for (const auto& ctrl : shard.rows) {
        if (!status_gate(ctrl, c.exclude_discontinued, rej)) continue;
        // Before the topology list is consulted at all — a category that does not regulate
        // this design's output rail is not made suitable by listing its switching stage.
        const bool category_requested = c.category.has_value() && ctrl.category == *c.category;
        if (!category_requested && !regulates_output_rail(ctrl.category, topo)) {
            rej["category_does_not_regulate_this_rail"]++; continue;
        }
        // For a PFC FRONT END the category is the qualification and the listed topology is
        // just the switching stage that implements it — a boost-PFC controller (UCC3817,
        // L6562, NCP1654, FAN9611 …) records "boostConverter" because that is the stage it
        // drives, and boost IS how PFC is nearly always done. Filtering those on the literal
        // topology string left 9 of the 67 pfcControllers reachable by no design at all: the
        // topology filter kept them out of power_factor_correction and the category gate
        // above kept them out of buck/boost. Whichever way the catalogue spells the stage,
        // a part whose whole purpose is shaping line current belongs to a PFC design.
        const bool pfc_for_pfc =
            ctrl.category == "pfcController" &&
            (topo == "power_factor_correction" || topo == "vienna");
        bool has_topo = !ctrl.topologies.empty() && !pfc_for_pfc;
        bool topo_listed =
            std::find(ctrl.topologies.begin(), ctrl.topologies.end(), topo) != ctrl.topologies.end();
        bool has_any = std::find(ctrl.topologies.begin(), ctrl.topologies.end(), "any") !=
                       ctrl.topologies.end();
        bool has_all = std::find(ctrl.topologies.begin(), ctrl.topologies.end(), "all") !=
                       ctrl.topologies.end();
        if (has_topo && !topo_listed && !has_any && !has_all) { rej["topology"]++; continue; }
        // vin/fsw windows are permissive (0..1e12) — never reject (kept for structural parity).
        if (!(ctrl.vin_min() <= c.vin_nom && c.vin_nom <= ctrl.vin_max())) {
            rej["vin_out_of_range"]++; continue;
        }
        if (!(ctrl.fsw_min_khz() <= c.fsw_khz && c.fsw_khz <= ctrl.fsw_max_khz())) {
            rej["fsw_out_of_range"]++; continue;
        }
        if (c.integrated_fet.has_value() && ctrl.integrated_fet != *c.integrated_fet) {
            rej["integrated_fet_mismatch"]++; continue;
        }
        if (c.category.has_value() && ctrl.category != *c.category) {
            rej["category_mismatch"]++; continue;
        }
        passing.push_back(&ctrl);
    }
    if (passing.empty())
        throw NoCandidates("ControllerConstraints", emit_rejections(rej),
                           shard.meta.source_line_count);

    // Python: max(passing, key=(real_ctrl, has_vref, topo_specific)); first-maximal wins ties.
    // -> sort DESCENDING by the tuple, ties broken by ASCENDING lineno.
    auto rank = [&](const ControllerRow* x) {
        int real_ctrl = x->category == "gateDriver" ? 0 : 1;
        int has_vref = x->has_vref() ? 1 : 0;
        int topo_specific =
            std::find(x->topologies.begin(), x->topologies.end(), topo) != x->topologies.end() ? 1
                                                                                                : 0;
        return std::make_tuple(real_ctrl, has_vref, topo_specific);
    };
    // A record stating no lifecycle status is one UNVERIFIED item: it ranks after the parts
    // stating one (owner 2026-11-15, every family; ABT #2507), ahead of the structural rank.
    auto unv = [&](const ControllerRow* r) { return status_unverified(*r, c.exclude_discontinued) ? 1 : 0; };
    std::sort(passing.begin(), passing.end(), [&](const ControllerRow* a, const ControllerRow* b) {
        if (unv(a) != unv(b)) return unv(a) < unv(b);
        auto ra = rank(a), rb = rank(b);
        if (ra != rb) return ra > rb;       // higher tuple first
        return a->lineno < b->lineno;       // tie: earlier file order (Python first-maximal)
    });

    json result;
    result["category"] = "controller";
    result["tiebreaker"] = "controller_rank";
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "ControllerConstraints", rej,
                               shard.meta.source_line_count);
    for (size_t i = 0; i < chosen.size(); ++i) {
        const ControllerRow* x = chosen[i];
        json cd = base_candidate(x, fetcher);
        cd["margins"] = json::object();
        auto r = rank(x);
        cd["sortKey"] = {{"realController", std::get<0>(r)},
                         {"hasVref", std::get<1>(r)},
                         {"topologySpecific", std::get<2>(r)}};
        cd["evidence"] = {{"vrefPresent", x->has_vref()},
                          {"category", x->category},
                          {"isProduction", x->status == "production"},
                          {"integratedDriver", x->integrated_driver}};
        if (status_unverified(*x, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

namespace {
// The lowest USD unit cost among a row's distributor quotes; nullopt when it has none. Quotes in
// another currency are not converted (no exchange rate is on record) and do not price the part.
std::optional<double> lowest_usd_unit_cost(const ControllerRow& r) {
    if (r.price_quotes.empty()) return std::nullopt;
    std::optional<double> best;
    for (const json& q : json::parse(r.price_quotes)) {
        if (q.at("currency").get<std::string>() != "USD") continue;
        const double v = q.at("unitCost").get<double>();
        if (!best || v < *best) best = v;
    }
    return best;
}

bool all_in(const std::vector<std::string>& stated, const std::vector<std::string>& accepted) {
    for (const auto& s : stated)
        if (std::find(accepted.begin(), accepted.end(), s) == accepted.end()) return false;
    return true;
}

// What the record states about isolation: true isolated, false not isolated, nullopt not stated.
// Throws nothing; a record whose function.isolation says non-isolated while it carries an
// electrical.isolation rating is contradictory and reported as such by the caller.
enum class IsolationState { NotStated, Isolated, NotIsolated, Contradictory };
IsolationState isolation_state(const ControllerRow& r) {
    const bool fn_isolated = r.isolation == "primaryToSecondary";
    const bool fn_not = !r.isolation.empty() && !fn_isolated;
    if (fn_not && r.has_isolation_rating) return IsolationState::Contradictory;
    if (fn_isolated || r.has_isolation_rating) return IsolationState::Isolated;
    if (fn_not) return IsolationState::NotIsolated;
    return IsolationState::NotStated;
}
const char* to_string(IsolationState s) {
    switch (s) {
        case IsolationState::NotStated: return "notStated";
        case IsolationState::Isolated: return "isolated";
        case IsolationState::NotIsolated: return "notIsolated";
        case IsolationState::Contradictory: return "contradictory";
    }
    return "";
}

json nan_null(double x) { return std::isnan(x) ? json(nullptr) : json(x); }
}  // namespace

json select_gate_driver(const Shard<ControllerRow>& shard, const GateDriverConstraints& c,
                        size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    auto reject = [&](GateDriverRejection r) { rej[to_string(r)]++; };
    rej[to_string(GateDriverRejection::Unreadable)] = shard.meta.unreadable_row_count;
    struct Pass {
        const ControllerRow* row;
        GateRailBasis rail_basis;
        json checks;
    };
    std::vector<Pass> passing;
    uint64_t drivers = 0;
    for (const auto& r : shard.rows) {
        if (r.category != "gateDriver") { reject(GateDriverRejection::NotGateDriver); continue; }
        ++drivers;
        if (!status_gate(r, c.exclude_discontinued, rej)) continue;
        json checks = json::array();
        auto pass = [&](const char* key, json required, json stated) {
            checks.push_back({{"key", key}, {"required", std::move(required)},
                              {"stated", std::move(stated)}, {"verdict", "pass"}});
        };
        // Channel configuration (CTAS enum).
        if (!c.channel_configurations.empty()) {
            if (r.gd_channel_configuration.empty()) {
                reject(GateDriverRejection::ChannelConfigurationNotStated); continue;
            }
            if (!all_in({r.gd_channel_configuration}, c.channel_configurations)) {
                reject(GateDriverRejection::ChannelConfigurationMismatch); continue;
            }
            pass("channelConfiguration", c.channel_configurations, r.gd_channel_configuration);
        }
        // Isolation.
        const IsolationState iso = isolation_state(r);
        const bool needs_iso_state = c.isolated.has_value() || c.minimum_isolation_class ||
                                     c.min_isolation_withstand_rms ||
                                     c.min_isolation_working_voltage ||
                                     c.min_isolation_working_voltage_rms;
        if (needs_iso_state) {
            if (iso == IsolationState::Contradictory) {
                reject(GateDriverRejection::IsolationContradictory); continue;
            }
            if (iso == IsolationState::NotStated) {
                reject(GateDriverRejection::IsolationNotStated); continue;
            }
            // Not given but an isolation rating asked: only an isolated part carries one.
            const bool want = c.isolated.has_value() ? *c.isolated : true;
            if ((iso == IsolationState::Isolated) != want) {
                reject(GateDriverRejection::IsolationMismatch); continue;
            }
            pass("isolated", want, to_string(iso));
        }
        if (c.minimum_isolation_class) {
            if (r.isolation_type.empty()) { reject(GateDriverRejection::IsolationTypeNotStated); continue; }
            const int have = isolation_class_rank(r.isolation_type);
            if (have < 0) { reject(GateDriverRejection::IsolationTypeNotStated); continue; }
            if (have < isolation_class_rank(*c.minimum_isolation_class)) {
                reject(GateDriverRejection::IsolationTypeBelowRequired); continue;
            }
            pass("minimumIsolationClass", *c.minimum_isolation_class, r.isolation_type);
        }
        if (c.min_isolation_withstand_rms) {
            if (std::isnan(r.isolation_withstand_rms)) {
                reject(GateDriverRejection::IsolationWithstandNotStated); continue;
            }
            if (r.isolation_withstand_rms < *c.min_isolation_withstand_rms) {
                reject(GateDriverRejection::IsolationWithstandBelowRequired); continue;
            }
            pass("minimumIsolationWithstandVoltageRms", *c.min_isolation_withstand_rms,
                 r.isolation_withstand_rms);
        }
        if (c.min_isolation_working_voltage) {
            // Either basis; fmax ignores the one not stated.
            const double stated = std::fmax(r.isolation_working_voltage, r.isolation_working_voltage_rms);
            if (std::isnan(stated)) {
                reject(GateDriverRejection::IsolationWorkingVoltageNotStated); continue;
            }
            if (stated < *c.min_isolation_working_voltage) {
                reject(GateDriverRejection::IsolationWorkingVoltageBelowRequired); continue;
            }
            pass("minimumIsolationWorkingVoltage", *c.min_isolation_working_voltage,
                 {{"peak", nan_null(r.isolation_working_voltage)},
                  {"rms", nan_null(r.isolation_working_voltage_rms)}});
        }
        if (c.min_isolation_working_voltage_rms) {
            const double stated = std::fmax(r.isolation_working_voltage_rms,
                                            r.isolation_working_voltage / std::sqrt(2.0));
            if (std::isnan(stated)) {
                reject(GateDriverRejection::IsolationWorkingVoltageNotStated); continue;
            }
            if (stated < *c.min_isolation_working_voltage_rms) {
                reject(GateDriverRejection::IsolationWorkingVoltageBelowRequired); continue;
            }
            pass("minimumIsolationWorkingVoltageRms", *c.min_isolation_working_voltage_rms,
                 {{"peak", nan_null(r.isolation_working_voltage)},
                  {"rms", nan_null(r.isolation_working_voltage_rms)}});
        }
        // Peak drive currents.
        if (c.min_source_peak) {
            if (std::isnan(r.gd_source_peak)) { reject(GateDriverRejection::SourceCurrentNotStated); continue; }
            if (r.gd_source_peak < *c.min_source_peak) {
                reject(GateDriverRejection::SourceCurrentBelowRequired); continue;
            }
            pass("minimumSourceCurrentPeak", *c.min_source_peak, r.gd_source_peak);
        }
        if (c.min_sink_peak) {
            if (std::isnan(r.gd_sink_peak)) { reject(GateDriverRejection::SinkCurrentNotStated); continue; }
            if (r.gd_sink_peak < *c.min_sink_peak) {
                reject(GateDriverRejection::SinkCurrentBelowRequired); continue;
            }
            pass("minimumSinkCurrentPeak", *c.min_sink_peak, r.gd_sink_peak);
        }
        // Gate rail against the stated positive output-side drive range.
        GateRailBasis basis = GateRailBasis::NotRequested;
        if (c.rail_high) {
            const double hi = *c.rail_high, lo = *c.rail_low;
            if (std::isnan(r.gd_drive_v_min) || std::isnan(r.gd_drive_v_max)) {
                reject(GateDriverRejection::DriveVoltageRangeNotStated); continue;
            }
            auto inside = [&](double v) { return r.gd_drive_v_min <= v && v <= r.gd_drive_v_max; };
            if (lo == 0) {
                if (!inside(hi)) { reject(GateDriverRejection::GateRailOutsideDriveVoltageRange); continue; }
                basis = GateRailBasis::Unipolar;
            } else if (!std::isnan(r.gd_negative_bias_min)) {
                if (!inside(hi)) { reject(GateDriverRejection::GateRailOutsideDriveVoltageRange); continue; }
                if (lo < r.gd_negative_bias_min) {
                    reject(GateDriverRejection::NegativeRailBelowNegativeBiasMin); continue;
                }
                basis = GateRailBasis::BipolarOutput;
            } else if (iso == IsolationState::Isolated) {
                if (!inside(hi - lo)) { reject(GateDriverRejection::GateRailOutsideDriveVoltageRange); continue; }
                basis = GateRailBasis::FloatingOutputReference;
            } else {
                // A negative turn-off level needs a stated negativeBiasMin or an isolated output
                // whose return can sit on the negative rail; this record states neither.
                reject(GateDriverRejection::NegativeRailNotSupported); continue;
            }
            pass("gateDriveRail", {{"high", hi}, {"low", lo}},
                 {{"driveVoltageMinimum", r.gd_drive_v_min},
                  {"driveVoltageMaximum", r.gd_drive_v_max},
                  {"negativeBiasMin", nan_null(r.gd_negative_bias_min)},
                  {"basis", to_string(basis)}});
        }
        if (c.min_channel_count) {
            if (std::isnan(r.channel_count)) { reject(GateDriverRejection::ChannelCountNotStated); continue; }
            if (r.channel_count < *c.min_channel_count) {
                reject(GateDriverRejection::ChannelCountBelowRequired); continue;
            }
            pass("minimumChannelCount", *c.min_channel_count, r.channel_count);
        }
        if (c.max_propagation_delay) {
            if (std::isnan(r.gd_propagation_delay)) {
                reject(GateDriverRejection::PropagationDelayNotStated); continue;
            }
            if (r.gd_propagation_delay > *c.max_propagation_delay) {
                reject(GateDriverRejection::PropagationDelayAboveMaximum); continue;
            }
            pass("maximumPropagationDelay", *c.max_propagation_delay, r.gd_propagation_delay);
        }
        if (!c.output_levels_kinds.empty()) {
            if (r.gd_output_levels_kinds.empty()) {
                reject(GateDriverRejection::OutputLevelsNotStated); continue;
            }
            if (!all_in(r.gd_output_levels_kinds, c.output_levels_kinds)) {
                reject(GateDriverRejection::OutputLevelsKindMismatch); continue;
            }
            pass("outputLevelsKind", c.output_levels_kinds, r.gd_output_levels_kinds);
        }
        if (!c.output_kinds.empty()) {
            if (r.gd_output_kinds.empty()) { reject(GateDriverRejection::OutputKindNotStated); continue; }
            if (!all_in(r.gd_output_kinds, c.output_kinds)) {
                reject(GateDriverRejection::OutputKindMismatch); continue;
            }
            pass("outputKind", c.output_kinds, r.gd_output_kinds);
        }
        passing.push_back({&r, basis, std::move(checks)});
    }
    if (passing.empty())
        throw NoCandidates("GateDriverConstraints", emit_rejections(rej),
                           shard.meta.source_line_count);

    // Order: lifecycle stated first, then priced (USD) before unpriced and cheapest first, then
    // part number, then source line. Precompute the keys once.
    struct Key {
        int unv;
        int unpriced;
        double cost;
        const std::string* mpn;
        uint32_t lineno;
    };
    std::vector<std::pair<Key, size_t>> order;
    order.reserve(passing.size());
    for (size_t i = 0; i < passing.size(); ++i) {
        const ControllerRow& r = *passing[i].row;
        const auto cost = lowest_usd_unit_cost(r);
        order.push_back({{status_unverified(r, c.exclude_discontinued) ? 1 : 0, cost ? 0 : 1,
                          cost ? *cost : 0.0, &r.mpn, r.lineno},
                         i});
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
        const Key &x = a.first, &y = b.first;
        if (x.unv != y.unv) return x.unv < y.unv;
        if (x.unpriced != y.unpriced) return x.unpriced < y.unpriced;
        if (x.cost != y.cost) return x.cost < y.cost;
        if (*x.mpn != *y.mpn) return *x.mpn < *y.mpn;
        return x.lineno < y.lineno;
    });
    std::vector<const ControllerRow*> sorted;
    std::map<const ControllerRow*, size_t> pass_of;
    sorted.reserve(order.size());
    for (const auto& o : order) {
        sorted.push_back(passing[o.second].row);
        pass_of[passing[o.second].row] = o.second;
    }

    json result;
    result["category"] = "controller";
    result["selector"] = "gateDriver";
    result["tiebreaker"] = "gate_driver_rank";
    result["rankingRule"] =
        "lifecycle status stated before not stated; then parts with a USD distributor unit cost "
        "before parts with none, lowest cost first; then part number; then source line";
    result["restriction"] =
        "only gateDriver records that STATE every field the request filters on are candidates; "
        "a record lacking one is excluded under its *_not_stated rejection, never read as 0";
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["gateDriversInCatalogue"] = drivers;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    result["manufacturers"] = manufacturer_facet(sorted);
    json cands = json::array();
    const auto chosen = apply_mfr_policy(sorted, max_candidates, mfr);
    for (const ControllerRow* x : chosen) {
        const Pass& p = passing[pass_of.at(x)];
        json cd = base_candidate(x, fetcher);
        cd["gateDrive"] = {{"sourceCurrentPeak", nan_null(x->gd_source_peak)},
                           {"sinkCurrentPeak", nan_null(x->gd_sink_peak)},
                           {"driveVoltageMinimum", nan_null(x->gd_drive_v_min)},
                           {"driveVoltageMaximum", nan_null(x->gd_drive_v_max)},
                           {"driveVoltageNominal", nan_null(x->gd_drive_v_nominal)},
                           {"negativeBiasMin", nan_null(x->gd_negative_bias_min)},
                           {"propagationDelay", nan_null(x->gd_propagation_delay)},
                           {"channelConfiguration", x->gd_channel_configuration.empty()
                                                        ? json(nullptr)
                                                        : json(x->gd_channel_configuration)},
                           {"outputLevelsKinds", x->gd_output_levels_kinds},
                           {"outputKinds", x->gd_output_kinds}};
        cd["channelCount"] = nan_null(x->channel_count);
        cd["isolation"] = {{"state", to_string(isolation_state(*x))},
                           {"position", x->isolation.empty() ? json(nullptr) : json(x->isolation)},
                           {"isolationType",
                            x->isolation_type.empty() ? json(nullptr) : json(x->isolation_type)},
                           {"withstandVoltageRms", nan_null(x->isolation_withstand_rms)},
                           {"workingVoltage", nan_null(x->isolation_working_voltage)},
                           {"workingVoltageRms", nan_null(x->isolation_working_voltage_rms)}};
        cd["gateRailBasis"] = to_string(p.rail_basis);
        cd["checks"] = p.checks;
        json price;
        price["quotes"] = x->price_quotes.empty() ? json::array() : json::parse(x->price_quotes);
        const auto cost = lowest_usd_unit_cost(*x);
        price["lowestUsdUnitCost"] = cost ? json(*cost) : json(nullptr);
        price["basis"] = x->price_quotes.empty()
                             ? "not stated: the record carries no distributor cost"
                             : "unit cost as the distributor states it; no price breaks on record";
        cd["price"] = std::move(price);
        cd["unverified"] = json::array();
        cd["notes"] = json::array();
        cd["sortKey"] = {{"statusUnverified", false},
                         {"priced", cost.has_value()},
                         {"lowestUsdUnitCost", cost ? json(*cost) : json(nullptr)}};
        if (status_unverified(*x, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

json select_resistor(const Shard<ResistorRow>& shard, const ResistorConstraints& c,
                     size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const ResistorRow*> passing;
    for (const auto& r : shard.rows) {
        if (!status_gate(r, c.exclude_discontinued, rej)) continue;
        // A tolerance limit applies only when the caller states one (ABT #3693). A row whose
        // record states no tolerance (NaN) cannot be shown to meet it, so it is rejected under
        // its own reason, never passed as if it were tight.
        if (c.max_tolerance) {
            if (std::isnan(r.tolerance)) { rej["tolerance_unknown"]++; continue; }
            if (r.tolerance > *c.max_tolerance) { rej["tolerance_loose"]++; continue; }
        }
        // The caller's power rating (ABT #3693), the same way: a stated rating below it fails,
        // a record stating none cannot be shown to meet it and is rejected under its own reason.
        if (c.power_min) {
            if (std::isnan(r.power_rating)) { rej["power_unstated"]++; continue; }
            if (r.power_rating < *c.power_min) { rej["power_low"]++; continue; }
        }
        // Not stated (retracted-only, NaN): a NaN deviation would compare false and pass.
        if (!present(r.resistance)) { rej["no_resistance"]++; continue; }
        double dev = std::fabs(r.resistance - c.target_ohms) / c.target_ohms;
        if (dev > c.max_value_deviation) { rej["value_far"]++; continue; }
        passing.push_back(&r);
    }
    if (passing.empty())
        throw NoCandidates("ResistorConstraints", emit_rejections(rej),
                           shard.meta.source_line_count);

    auto dev_of = [&](const ResistorRow* r) {
        return std::fabs(r->resistance - c.target_ohms) / c.target_ohms;
    };
    // Python keeps the best by (tolerance, dev), first wins ties -> ascending (tolerance,dev,lineno).
    // A record stating no lifecycle status is one UNVERIFIED item: it ranks after the parts
    // stating one (owner 2026-11-15, every family; ABT #2507).
    auto unv = [&](const ResistorRow* r) { return status_unverified(*r, c.exclude_discontinued) ? 1 : 0; };
    // With no tolerance limit a record stating no tolerance passes; it sorts after every stated
    // tolerance (its own key, so a NaN never enters the comparison).
    auto tol_key = [](const ResistorRow* r) {
        return std::isnan(r->tolerance) ? std::make_pair(1, 0.0) : std::make_pair(0, r->tolerance);
    };
    std::sort(passing.begin(), passing.end(), [&](const ResistorRow* a, const ResistorRow* b) {
        return std::make_tuple(unv(a), tol_key(a), dev_of(a), a->lineno) <
               std::make_tuple(unv(b), tol_key(b), dev_of(b), b->lineno);
    });

    json result;
    result["category"] = "resistor";
    result["tiebreaker"] = "nearest_value";
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();  // == Python `considered`
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "ResistorConstraints", rej,
                               shard.meta.source_line_count);
    for (size_t i = 0; i < chosen.size(); ++i) {
        const ResistorRow* r = chosen[i];
        json cd = base_candidate(r, fetcher);
        cd["margins"] = json::object();
        cd["deviation"] = (r->resistance - c.target_ohms) / c.target_ohms;  // signed
        cd["sortKey"] = {{"tolerance", std::isnan(r->tolerance) ? json(nullptr) : json(r->tolerance)},
                         {"absDeviation", dev_of(r)}};
        if (status_unverified(*r, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

// ---- Phase 5 selectors -----------------------------------------------------
json select_igbt(const Shard<IgbtRow>& shard, const IgbtConstraints& c, IgbtTiebreaker tb,
                 size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const IgbtRow*> passing;
    for (const auto& g : shard.rows) {
        if (!status_gate(g, c.exclude_discontinued, rej)) continue;
        // An unstated Vces or Ic (NaN) does not meet its floor: own buckets, as the MOSFET's.
        if (g.vces_rated < c.vces_min) { rej["vces_low"]++; continue; }
        if (!present(g.vces_rated)) { rej["vces_unstated"]++; continue; }
        if (g.ic_continuous < c.ic_min) { rej["ic_low"]++; continue; }
        if (!present(g.ic_continuous)) { rej["ic_unstated"]++; continue; }
        // An unstated Vce(sat) (NaN) does not meet a stated ceiling (ABT #3938).
        if (c.vce_sat_max.has_value() && !present(g.vce_sat)) { rej["vce_sat_unstated"]++; continue; }
        if (c.vce_sat_max.has_value() && g.vce_sat > *c.vce_sat_max) {
            rej["vce_sat_high"]++; continue;
        }
        passing.push_back(&g);
    }
    if (passing.empty())
        throw NoCandidates("IgbtConstraints", emit_rejections(rej), shard.meta.source_line_count);
    auto metric = [&](const IgbtRow* g) -> double {
        switch (tb) {
            // An unstated Vce(sat) (NaN) must not reach the sort (strict weak ordering): it
            // sorts LAST (owner 2026-11-15) — the 0 it used to hold sorted it first.
            case IgbtTiebreaker::LowestVceSat:
                return present(g->vce_sat) ? g->vce_sat : std::numeric_limits<double>::infinity();
            case IgbtTiebreaker::HighestVcesMargin: return -g->vces_rated / c.vces_min;
            case IgbtTiebreaker::HighestIcMargin: return -g->ic_continuous / c.ic_min;
        }
        return 0;
    };
    // A record stating no lifecycle status is one UNVERIFIED item: it ranks after the parts
    // stating one (owner 2026-11-15, every family).
    auto unv = [&](const IgbtRow* r) { return status_unverified(*r, c.exclude_discontinued) ? 1 : 0; };
    std::sort(passing.begin(), passing.end(), [&](const IgbtRow* a, const IgbtRow* b) {
        return std::make_tuple(unv(a), a->no_thermal() ? 1 : 0, metric(a), a->lineno) <
               std::make_tuple(unv(b), b->no_thermal() ? 1 : 0, metric(b), b->lineno);
    });
    json result;
    result["category"] = "igbt";
    result["tiebreaker"] = to_string(tb);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "IgbtConstraints", rej,
                               shard.meta.source_line_count);
    for (size_t i = 0; i < chosen.size(); ++i) {
        const IgbtRow* g = chosen[i];
        json cd = base_candidate(g, fetcher);
        cd["margins"] = {{"vces_margin", g->vces_rated / c.vces_min},
                         {"ic_margin", g->ic_continuous / c.ic_min},
                         {"vce_sat_headroom",
                          (c.vce_sat_max && present(g->vce_sat) && g->vce_sat > 0)
                              ? num_or_null(*c.vce_sat_max / g->vce_sat)
                                                            : json(nullptr)}};
        cd["evidence"] = {{"thermalPresent", !g->no_thermal()}};
        cd["sortKey"] = {{"metric", to_string(tb)}, {"value", metric(g)}};
        if (status_unverified(*g, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

json select_bjt(const Shard<BjtRow>& shard, const BjtConstraints& c, BjtTiebreaker tb,
                size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const BjtRow*> passing;
    // Why a transistor does not meet the request (its rejection bucket), null when it meets all.
    const auto refused = [&](const BjtRow& b) -> const char* {
        if (c.polarity && b.polarity != *c.polarity) return "polarity_mismatch";
        // A STATED multi-die configuration is separate transistors in one package, as for the
        // MOSFET (ABT #2508): offered only under allowMultiDie. Unstated = one die, passes.
        if (!c.allow_multi_die && (b.complementary_pair() || b.die_configuration == "dual" ||
                                   b.die_configuration == "complementary" ||
                                   b.die_configuration == "array")) return "multi_die";
        // An unstated Vceo or Ic (NaN) does not meet its floor: own buckets, as the MOSFET's.
        if (b.vceo_rated < c.vceo_min) return "vceo_low";
        if (!present(b.vceo_rated)) return "vceo_unstated";
        if (b.ic_continuous < c.ic_min) return "ic_low";
        if (!present(b.ic_continuous)) return "ic_unstated";
        // An unstated hFE (NaN) does not meet a gain floor — not read as passing (NaN < x is
        // false) nor as 0; it has its own bucket, as the MOSFET's unstated Id.
        if (c.hfe_min.has_value() && !present(b.hfe_min)) return "hfe_unstated";
        if (c.hfe_min.has_value() && b.hfe_min < *c.hfe_min) return "hfe_low";
        return nullptr;
    };
    for (const auto& b : shard.rows) {
        if (!status_gate(b, c.exclude_discontinued, rej)) continue;
        const BjtRow* fit = fitting_die(b, refused, "polarity_mismatch", rej);
        if (fit) passing.push_back(fit);
    }
    if (passing.empty())
        throw NoCandidates("BjtConstraints", emit_rejections(rej), shard.meta.source_line_count);
    auto metric = [&](const BjtRow* b) -> double {
        switch (tb) {
            // An unstated hFE (NaN) must not reach the sort (strict weak ordering): it sorts
            // LAST, as the 0 it used to hold did.
            case BjtTiebreaker::HighestHfe:
                return present(b->hfe_min) ? -b->hfe_min : std::numeric_limits<double>::infinity();
            case BjtTiebreaker::HighestVceoMargin: return -b->vceo_rated / c.vceo_min;
            case BjtTiebreaker::HighestIcMargin: return -b->ic_continuous / c.ic_min;
        }
        return 0;
    };
    // A record stating no lifecycle status is one UNVERIFIED item: it ranks after the parts
    // stating one (owner 2026-11-15, every family).
    auto unv = [&](const BjtRow* r) { return status_unverified(*r, c.exclude_discontinued) ? 1 : 0; };
    std::sort(passing.begin(), passing.end(), [&](const BjtRow* a, const BjtRow* b) {
        return std::make_tuple(unv(a), a->no_thermal() ? 1 : 0, metric(a), a->lineno) <
               std::make_tuple(unv(b), b->no_thermal() ? 1 : 0, metric(b), b->lineno);
    });
    json result;
    result["category"] = "bjt";
    result["tiebreaker"] = to_string(tb);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "BjtConstraints", rej,
                               shard.meta.source_line_count);
    for (size_t i = 0; i < chosen.size(); ++i) {
        const BjtRow* b = chosen[i];
        json cd = base_candidate(b, fetcher);
        cd["margins"] = {{"vceo_margin", b->vceo_rated / c.vceo_min},
                         {"ic_margin", b->ic_continuous / c.ic_min},
                         {"hfe", num_or_null(b->hfe_min)}};
        // Of a complementary pair, the transistor this candidate was chosen on.
        if (b->complementary_pair()) cd["evidence"]["die"] = b->polarity;
        cd["sortKey"] = {{"metric", to_string(tb)}, {"value", metric(b)}};
        if (status_unverified(*b, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

json select_varistor(const Shard<VaristorRow>& shard, const VaristorConstraints& c,
                     VaristorTiebreaker tb, size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const VaristorRow*> passing;
    for (const auto& v : shard.rows) {
        if (!status_gate(v, c.exclude_discontinued, rej)) continue;
        // An unstated value (NaN) never meets a gated limit, floor or ceiling, and is counted in
        // its own *_unstated bucket (the ceilings since ABT #3938).
        if (!present(v.max_continuous_dc_voltage)) { rej["vc_unstated"]++; continue; }
        if (v.max_continuous_dc_voltage < c.rated_continuous_voltage) { rej["vc_low"]++; continue; }
        if (c.max_clamping_voltage.has_value() && !present(v.clamping_voltage)) {
            rej["clamping_unstated"]++; continue;
        }
        if (c.max_clamping_voltage.has_value() && v.clamping_voltage > *c.max_clamping_voltage) {
            rej["clamping_high"]++; continue;
        }
        if (c.min_peak_surge_current.has_value() && !present(v.peak_surge_current)) {
            rej["surge_unstated"]++; continue;
        }
        if (c.min_peak_surge_current.has_value() && v.peak_surge_current < *c.min_peak_surge_current) {
            rej["surge_low"]++; continue;
        }
        if (c.max_capacitance.has_value() && !present(v.capacitance)) {
            rej["capacitance_unstated"]++; continue;
        }
        if (c.max_capacitance.has_value() && v.capacitance > *c.max_capacitance) {
            rej["capacitance_high"]++; continue;
        }
        passing.push_back(&v);
    }
    if (passing.empty())
        throw NoCandidates("VaristorConstraints", emit_rejections(rej),
                           shard.meta.source_line_count);
    // Parts missing the ranked datum (NaN) are deprioritised — unknown, not best — and their
    // metric is 0 so no NaN reaches the sort.
    auto tier_metric = [&](const VaristorRow* v) -> std::tuple<int, double> {
        auto tm = [](double x, double key) -> std::tuple<int, double> {
            return present(x) ? std::tuple<int, double>{0, key} : std::tuple<int, double>{1, 0.0};
        };
        switch (tb) {
            case VaristorTiebreaker::LowestClampingVoltage:
                return tm(v->clamping_voltage, v->clamping_voltage);
            case VaristorTiebreaker::HighestSurge:
                return tm(v->peak_surge_current, -v->peak_surge_current);
            case VaristorTiebreaker::LowestCapacitance:
                return tm(v->capacitance, v->capacitance);
        }
        return {0, 0};
    };
    // A record stating no lifecycle status is one UNVERIFIED item: it ranks after the parts
    // stating one (owner 2026-11-15, every family).
    auto unv = [&](const VaristorRow* r) { return status_unverified(*r, c.exclude_discontinued) ? 1 : 0; };
    std::sort(passing.begin(), passing.end(), [&](const VaristorRow* a, const VaristorRow* b) {
        auto ka = tier_metric(a);
        auto kb = tier_metric(b);
        return std::make_tuple(unv(a), std::get<0>(ka), std::get<1>(ka), a->lineno) <
               std::make_tuple(unv(b), std::get<0>(kb), std::get<1>(kb), b->lineno);
    });
    json result;
    result["category"] = "varistor";
    result["tiebreaker"] = to_string(tb);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(passing);
    const auto chosen = choose(passing, max_candidates, mfr, "VaristorConstraints", rej,
                               shard.meta.source_line_count);
    for (size_t i = 0; i < chosen.size(); ++i) {
        const VaristorRow* v = chosen[i];
        json cd = base_candidate(v, fetcher);
        cd["margins"] = {
            {"vc_margin", v->max_continuous_dc_voltage / c.rated_continuous_voltage},
            {"clamping_headroom",
             (c.max_clamping_voltage && present(v->clamping_voltage))
                 ? num_or_null(*c.max_clamping_voltage / v->clamping_voltage)
                 : json(nullptr)},
            {"surge_headroom", (c.min_peak_surge_current && *c.min_peak_surge_current > 0)
                                   ? num_or_null(v->peak_surge_current / *c.min_peak_surge_current)
                                   : json(nullptr)}};
        cd["sortKey"] = {{"clampingVoltage", num_or_null(v->clamping_voltage)},
                         {"peakSurgeCurrent", num_or_null(v->peak_surge_current)}};
        if (status_unverified(*v, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

// ---- Magnetic (from-spec, rank-not-gate) -----------------------------------
namespace {
// Scoring weights — inductance closeness dominates; a sat-current / rated-current shortfall only
// breaks near-ties. All terms are natural-log distances (dimensionless, scale-free), so a 2x
// mismatch costs the same whether the target is 1 uH or 1 mH.
constexpr double kIndW = 1.0;    // weight: |ln(L/target)| closeness
constexpr double kSatW = 0.5;    // weight: peak-current saturation shortfall
constexpr double kRatW = 0.25;   // weight: rms-current rated shortfall
constexpr double kTurnsW = 1.0;  // weight: |ln(turnsRatio/target)| closeness (transformer selection)
// Penalty a candidate pays for lacking the datum a set target would score against (ranked below
// parts that have the datum but roughly this far off — never dropped).
const double kMissingInd = std::log(3.0);   // ~1.10  (≈ a 3x inductance mismatch)
const double kMissingCur = std::log(2.0);   // ~0.69  (≈ a 2x current shortfall)

// Per-dimension verdict: 2=pass, 1=marginal, 0=fail, -1=not-applicable (target or datum absent).
int inductance_status(bool have, double L, double target) {
    if (!have || !present(L) || L <= 0) return -1;
    double r = L / target;
    if (r >= 1.0 / 1.3 && r <= 1.3) return 2;   // within ±30 %
    if (r >= 0.5 && r <= 2.0) return 1;          // within a factor of 2
    return 0;
}
int headroom_status(bool have, double val, double ref) {
    if (!have || !present(val) || val <= 0) return -1;
    double h = val / ref;
    if (h >= 1.0) return 2;
    if (h >= 0.8) return 1;
    return 0;
}
// Winding structure: can any of the part's wiring configurations realize the circuit's winding count?
// Structure is not a degree of fit — a single-winding inductor cannot be a flyback transformer, and a
// part whose configurations all carry the wrong number of windings cannot be wired into the slot (the
// engine rejects it at bind time). Würth's own flyback selector treats turns ratios as its one
// strictlyRequired filter for the same reason. Still ranked, never dropped: a structural fail sorts
// behind every part that fits.
int winding_status(const std::optional<int>& want, uint32_t counts) {
    if (!want || *want < 0 || *want >= 32 || counts == 0) return -1;
    return (counts & (1u << *want)) ? 2 : 0;
}
const char* verdict_str(int v) {
    switch (v) {
        case 2: return "pass";
        case 1: return "marginal";
        case 0: return "fail";
    }
    return "unknown";
}
}  // namespace

json select_connector(const Shard<ConnectorRow>& shard, const ConnectorConstraints& c,
                      ConnectorTiebreaker tb, size_t max_candidates, RecordFetcher* fetcher,
                      const MfrPolicy& mfr) {
    c.validate();
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const ConnectorRow*> passing;
    for (const auto& v : shard.rows) {
        if (!status_gate(v, c.exclude_discontinued, rej)) continue;
        if (c.family && v.family != *c.family) { rej["family_mismatch"]++; continue; }
        if (c.polarity && v.polarity != *c.polarity) { rej["polarity_mismatch"]++; continue; }
        // exact contact count: a 10-position part is no substitute for a 26-position need
        if (c.positions) {
            if (!present(v.positions)) { rej["positions_undocumented"]++; continue; }
            if (v.positions != *c.positions) { rej["positions_mismatch"]++; continue; }
        }
        // gated ratings: an undocumented rating is rejected (counted), never assumed adequate
        if (c.current_min) {
            if (!present(v.rated_current)) { rej["current_undocumented"]++; continue; }
            if (v.rated_current < *c.current_min) { rej["current_low"]++; continue; }
        }
        if (c.voltage_min) {
            if (!present(v.rated_voltage)) { rej["voltage_undocumented"]++; continue; }
            if (v.rated_voltage < *c.voltage_min) { rej["voltage_low"]++; continue; }
        }
        passing.push_back(&v);
    }
    if (passing.empty())
        throw NoCandidates("ConnectorConstraints", emit_rejections(rej),
                           shard.meta.source_line_count);
    // Rank by rating headroom; a part missing the ranked datum is deprioritised, not dropped
    // (it already passed every gate the caller asked for).
    auto tier_metric = [&](const ConnectorRow* v) -> std::tuple<int, double> {
        switch (tb) {
            case ConnectorTiebreaker::HighestCurrentMargin:
                return {present(v->rated_current) ? 0 : 1,
                        present(v->rated_current) ? -v->rated_current : 0.0};
            case ConnectorTiebreaker::HighestVoltageMargin:
                return {present(v->rated_voltage) ? 0 : 1,
                        present(v->rated_voltage) ? -v->rated_voltage : 0.0};
        }
        return {0, 0};
    };
    // A record stating no lifecycle status is one UNVERIFIED item: it ranks after the parts
    // stating one (owner 2026-11-15, every family).
    auto unv = [&](const ConnectorRow* r) { return status_unverified(*r, c.exclude_discontinued) ? 1 : 0; };
    std::sort(passing.begin(), passing.end(), [&](const ConnectorRow* a, const ConnectorRow* b) {
        auto ka = tier_metric(a);
        auto kb = tier_metric(b);
        return std::make_tuple(unv(a), std::get<0>(ka), std::get<1>(ka), a->lineno) <
               std::make_tuple(unv(b), std::get<0>(kb), std::get<1>(kb), b->lineno);
    });
    json result;
    result["category"] = "connector";
    result["tiebreaker"] = to_string(tb);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    result["manufacturers"] = manufacturer_facet(passing);
    json cands = json::array();
    const auto chosen = choose(passing, max_candidates, mfr, "ConnectorConstraints", rej,
                               shard.meta.source_line_count);
    for (const ConnectorRow* v : chosen) {
        json cd = base_candidate(v, fetcher);
        cd["margins"] = {
            {"current_margin", (c.current_min && present(v->rated_current))
                                   ? num_or_null(v->rated_current / *c.current_min)
                                   : json(nullptr)},
            {"voltage_margin", (c.voltage_min && present(v->rated_voltage))
                                   ? num_or_null(v->rated_voltage / *c.voltage_min)
                                   : json(nullptr)},
        };
        cd["evidence"] = {
            {"family", v->family},
            {"interfaceStandard", v->interface_standard},
            {"series", v->series},
            {"polarity", v->polarity},
            {"positions", present(v->positions) ? json(v->positions) : json(nullptr)},
            {"ratedCurrentPerContact",
             present(v->rated_current) ? json(v->rated_current) : json(nullptr)},
            {"ratedVoltage", present(v->rated_voltage) ? json(v->rated_voltage) : json(nullptr)},
            {"isProduction", v->is_production},
        };
        if (status_unverified(*v, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

json select_magnetic(const Shard<MagneticRow>& shard, const MagneticConstraints& c,
                     size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();  // never throws — kept for structural parity with the other selectors
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;

    // RANK-NOT-GATE: every readable row is a candidate. We never drop a part for missing a spec —
    // each instead carries per-dimension margins + a pass/marginal/fail verdict so the UI can show
    // even imperfect matches. The one gate is the lifecycle rule every selector shares (owner
    // 2026-11-15): under excludeDiscontinued a STATED non-production status drops the part
    // ("discontinued"); a record stating none is kept as one more UNVERIFIED item.
    std::vector<const MagneticRow*> all;
    all.reserve(shard.rows.size());
    for (const auto& m : shard.rows)
        if (status_gate(m, c.exclude_discontinued, rej)) all.push_back(&m);
    if (all.empty())
        throw NoCandidates("MagneticConstraints", emit_rejections(rej), shard.meta.source_line_count);

    const bool have_L = c.target_inductance && *c.target_inductance > 0;
    const bool have_ipk = c.peak_current && *c.peak_current > 0;
    const bool have_irms = c.rms_current && *c.rms_current > 0;
    const bool have_TR = c.target_turns_ratio && *c.target_turns_ratio > 0;
    auto structure_fail = [&](const MagneticRow* m) {
        return winding_status(c.secondary_windings, m->secondary_counts) == 0 ? 1 : 0;
    };

    auto penalty = [&](const MagneticRow* m) -> double {
        double p = 0.0;
        if (have_L) {
            if (present(m->inductance) && m->inductance > 0)
                p += kIndW * std::fabs(std::log(m->inductance / *c.target_inductance));
            else
                p += kIndW * kMissingInd;
        }
        if (have_ipk) {
            if (present(m->saturation_current) && m->saturation_current > 0)
                p += kSatW * std::max(0.0, std::log(*c.peak_current / m->saturation_current));
            else
                p += kSatW * kMissingCur;
        }
        if (have_irms) {
            if (present(m->rated_current) && m->rated_current > 0)
                p += kRatW * std::max(0.0, std::log(*c.rms_current / m->rated_current));
            else
                p += kRatW * kMissingCur;
        }
        if (have_TR) {
            if (present(m->turns_ratio) && m->turns_ratio > 0)
                p += kTurnsW * std::fabs(std::log(m->turns_ratio / *c.target_turns_ratio));
            else
                p += kTurnsW * kMissingInd;  // no ratio datum → sink but never drop
        }
        return p;
    };
    // Unknown DCR sorts last among otherwise-equal parts (a real low-DCR part is preferred).
    auto dcr_key = [](const MagneticRow* m) {
        return present(m->dcr) ? m->dcr : std::numeric_limits<double>::infinity();
    };
    // Lifecycle tier (owner 2026-11-15): production < status not stated < a stated
    // non-production status (only reachable with excludeDiscontinued off, which drops none). A
    // part stating no status must not tie with an obsolete one.
    auto lifecycle_tier = [](const MagneticRow* m) {
        return m->status == "production" ? 0 : m->status.empty() ? 1 : 2;
    };
    // Ascending tuple: (structural fit, lifecycle tier, fit penalty, lower DCR, source line) —
    // deterministic. The lifecycle tier is the first key among the parts that can be wired, as
    // the +1 UNVERIFIED of a status-less part is the first key of every other selector: it
    // ranks after the parts that state production.
    std::sort(all.begin(), all.end(), [&](const MagneticRow* a, const MagneticRow* b) {
        return std::make_tuple(structure_fail(a), lifecycle_tier(a), penalty(a), dcr_key(a), a->lineno) <
               std::make_tuple(structure_fail(b), lifecycle_tier(b), penalty(b), dcr_key(b), b->lineno);
    });

    json result;
    result["category"] = "magnetic";
    result["tiebreaker"] = "best_fit";
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = all.size();
    result["rejections"] = emit_rejections(rej);
    result["target"] = {{"inductance", have_L ? json(*c.target_inductance) : json(nullptr)},
                        {"peakCurrent", have_ipk ? json(*c.peak_current) : json(nullptr)},
                        {"rmsCurrent", have_irms ? json(*c.rms_current) : json(nullptr)},
                        {"turnsRatio", have_TR ? json(*c.target_turns_ratio) : json(nullptr)},
                        {"secondaryWindings",
                         c.secondary_windings ? json(*c.secondary_windings) : json(nullptr)},
                        {"kind", c.kind}};

    json cands = json::array();
    result["manufacturers"] = manufacturer_facet(all);
    const auto chosen = choose(all, max_candidates, mfr, "MagneticConstraints", rej,
                               shard.meta.source_line_count);
    for (const MagneticRow* m : chosen) {
        json cd = base_candidate(m, fetcher);
        int is = inductance_status(have_L, m->inductance, have_L ? *c.target_inductance : 1.0);
        int ss = headroom_status(have_ipk, m->saturation_current, have_ipk ? *c.peak_current : 1.0);
        int rs = headroom_status(have_irms, m->rated_current, have_irms ? *c.rms_current : 1.0);
        // Turns-ratio closeness reuses the inductance ±30 % / factor-2 bands (same "match a value" shape).
        int trs = inductance_status(have_TR, m->turns_ratio, have_TR ? *c.target_turns_ratio : 1.0);
        int ws = winding_status(c.secondary_windings, m->secondary_counts);
        int overall = -1;  // worst of the evaluated dimensions; -1 => nothing evaluable
        for (int s : {is, ss, rs, trs, ws})
            if (s >= 0) overall = (overall < 0) ? s : std::min(overall, s);

        cd["margins"] = {
            {"inductance_ratio",
             (have_L && present(m->inductance)) ? num_or_null(m->inductance / *c.target_inductance)
                                                : json(nullptr)},
            {"inductance_log_distance",
             (have_L && present(m->inductance) && m->inductance > 0)
                 ? num_or_null(std::fabs(std::log(m->inductance / *c.target_inductance)))
                 : json(nullptr)},
            {"saturation_headroom",
             (have_ipk && present(m->saturation_current))
                 ? num_or_null(m->saturation_current / *c.peak_current)
                 : json(nullptr)},
            {"rated_headroom",
             (have_irms && present(m->rated_current))
                 ? num_or_null(m->rated_current / *c.rms_current)
                 : json(nullptr)},
            {"turns_ratio_ratio",
             (have_TR && present(m->turns_ratio) && m->turns_ratio > 0)
                 ? num_or_null(m->turns_ratio / *c.target_turns_ratio)
                 : json(nullptr)},
        };
        cd["verdict"] = verdict_str(overall);
        cd["verdictByDimension"] = {{"inductance", verdict_str(is)},
                                    {"saturationCurrent", verdict_str(ss)},
                                    {"ratedCurrent", verdict_str(rs)},
                                    {"turnsRatio", verdict_str(trs)},
                                    {"windingStructure", verdict_str(ws)}};
        json counts = json::array();
        for (int n = 0; n < 32; ++n)
            if (m->secondary_counts & (1u << n)) counts.push_back(n);
        cd["evidence"] = {{"deviceType", m->device_type},
                          {"family", m->family},
                          {"isProduction", m->is_production},
                          {"inductance", num_or_null(m->inductance)},
                          {"saturationCurrent", num_or_null(m->saturation_current)},
                          {"ratedCurrent", num_or_null(m->rated_current)},
                          {"turnsRatio", num_or_null(m->turns_ratio)},
                          {"secondaryWindingCounts", m->secondary_counts ? counts : json(nullptr)},
                          {"dcr", num_or_null(m->dcr)},
                          {"selfResonantFrequency", num_or_null(m->srf)}};
        cd["sortKey"] = {{"metric", "best_fit"}, {"penalty", penalty(m)}};
        if (status_unverified(*m, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

// ---- Magnetic: lowest_operating_point_loss (owner 2026-11-14) ------------------------------
namespace {

json mag_check_json(const MagneticCheck& k) {
    json j = {{"status", k.str()}};
    if (k.unverified()) j["missing"] = k.missing;
    else j["basis"] = k.basis;
    return j;
}

json mag_loss_json(const MagneticLossBreakdown& lb, const InductorOperatingPoint& op) {
    json loss;
    loss["position"] = to_string(op.position);
    loss["conductionMode"] = to_string(op.mode);
    loss["dutyCycle"] = lb.duty;
    loss["dutyBasis"] = lb.duty_basis;
    loss["inductanceAtPeak"] = lb.inductance;
    loss["inductanceBasis"] = lb.inductance_basis;
    loss["ripplePeakToPeak"] = lb.ripple_pp;
    loss["peakCurrent"] = lb.ipk;
    loss["peakCurrentBasis"] = lb.ipk_basis;
    loss["rmsCurrent"] = lb.irms;
    loss["rmsCurrentBasis"] = lb.irms_basis;
    if (lb.frequency) {
        loss["switchingFrequency"] = *lb.frequency;
        loss["switchingFrequencyBasis"] = lb.frequency_basis;
    }
    loss["terms"] = {{"dcr", loss_term_json(lb.dcr)}, {"coreLoss", loss_term_json(lb.core)}};
    loss["checks"] = {{"inductance", mag_check_json(lb.inductance_gate)},
                      {"saturation", mag_check_json(lb.saturation)},
                      {"thermal", mag_check_json(lb.thermal)}};
    const auto tot = lb.total();
    loss["total"] = tot ? json(*tot) : json(nullptr);
    loss["computedSum"] = lb.computed_sum();
    loss["unverified"] = lb.unverified();
    loss["notes"] = lb.notes;
    return loss;
}

json mag_loss_op_json(const InductorOperatingPoint& op) {
    json o = {{"position", to_string(op.position)}, {"conductionMode", to_string(op.mode)},
              {"inputVoltage", op.vin}, {"outputVoltage", op.vout}, {"outputCurrent", op.iout}};
    if (op.fsw) o["switchingFrequency"] = *op.fsw;
    if (op.vin_min) o["minimumInputVoltage"] = *op.vin_min;
    if (op.window_min_l) o["minimumInductance"] = *op.window_min_l;
    if (op.window_max_l) o["maximumInductance"] = *op.window_max_l;
    if (op.mode == ConductionMode::Dcm) {
        const DcmBoundary d = dcm_maximum_inductance(op);
        o["dcmMaximumInductance"] = d.l_max;
        o["dcmMaximumInductanceBasis"] = d.basis;
    }
    if (op.ambient) o["ambientTemperature"] = *op.ambient;
    return o;
}

// Board area of a magnetic: its record's DRAWN length x width only (dims_of never sizes a
// magnetic from a case code), mm^2.
json mag_board_area_json(const MagneticRow& m) {
    json p = json::object();
    if (present(m.length_m)) p["length_m"] = m.length_m;
    if (present(m.width_m)) p["width_m"] = m.width_m;
    if (present(m.height_m)) p["height_m"] = m.height_m;
    if (!m.case_code.empty()) p["case_code"] = m.case_code;
    if (!m.mount.empty()) p["mount"] = m.mount;
    const auto d = crossref::dims_of(p, "magnetic");
    if (!d || !crossref::has_land(*d))
        return {{"mm2", nullptr},
                {"basis", "not stated: the record draws no length x width (a magnetic is never "
                          "sized from its case code)"}};
    return {{"mm2", *d->length * *d->width * 1e6},
            {"basis", "the record's drawn length x width"}};
}

// Volume of a magnetic (owner 2026-11-14: equal billing with the board area): its record's
// DRAWN length x width x height, the bounding box, mm^3.
json mag_volume_json(const MagneticRow& m) {
    std::vector<std::string> miss;
    if (!present(m.length_m)) miss.push_back("length");
    if (!present(m.width_m)) miss.push_back("width");
    if (!present(m.height_m)) miss.push_back("height");
    if (!miss.empty()) {
        std::string w;
        for (const auto& x : miss) w += (w.empty() ? "" : ", ") + x;
        return {{"mm3", nullptr},
                {"basis", "not stated: the record draws no " + w +
                              " (a magnetic is never sized from its case code)"}};
    }
    return {{"mm3", m.length_m * m.width_m * m.height_m * 1e9},
            {"basis", "the record's drawn length x width x height (bounding box)"}};
}

json mag_price_json(const MagneticRow& m, std::optional<double> quantity) {
    return kelvin::price_json(m.price_quotes, m.price_breaks, quantity);
}

}  // namespace

json select_magnetic_op_loss(const Shard<MagneticRow>& shard, const MagneticConstraints& c,
                             size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    if (!c.loss_op)
        throw InvalidOptions(InvalidReason::MissingRequirement,
                             "lowest_operating_point_loss requires a lossOperatingPoint "
                             "(position, inputVoltage, outputVoltage, outputCurrent, "
                             "switchingFrequency)");
    c.loss_op->validate();
    const InductorOperatingPoint& op = *c.loss_op;
    // ccm gates on the required (minimum) inductance; dcm and crm gate on the operating
    // point's own limits and do not read it.
    std::optional<double> L_req;
    if (op.mode == ConductionMode::Ccm) {
        if (!c.target_inductance || !(*c.target_inductance > 0))
            throw InvalidOptions(InvalidReason::MissingRequirement,
                                 "lowest_operating_point_loss in conductionMode ccm requires the "
                                 "required inductance (designRequirements.magnetizingInductance)");
        L_req = c.target_inductance;
    }
    // The rejection count of each mode's inductance gate.
    const char* gate_rej = op.mode == ConductionMode::Ccm   ? "inductance_below_required"
                           : op.mode == ConductionMode::Dcm ? "inductance_above_dcm_maximum"
                                                            : "inductance_outside_crm_window";

    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<const MagneticRow*> passing;
    std::map<const MagneticRow*, MagneticLossBreakdown> loss;
    for (const auto& m : shard.rows) {
        if (!status_gate(m, c.exclude_discontinued, rej)) continue;
        // Power inductors only: a transformer, coupled inductor, common-mode choke, bead or
        // cable core is not a buck inductor, whatever its inductance.
        if (m.device_type != "inductor") {
            rej["subtype_" + (m.device_type.empty() ? std::string("unstated") : m.device_type)]++;
            continue;
        }
        // A part whose every stated wiring configuration has secondaries is not a
        // single-winding inductor (0 = the record states no structure: not a mismatch).
        if (m.secondary_counts != 0 && !(m.secondary_counts & 1u)) {
            rej["no_single_winding_configuration"]++;
            continue;
        }
        if (!present(m.inductance) || !(m.inductance > 0)) { rej["inductance_unstated"]++; continue; }
        // ccm gates on the required L; dcm / crm only note the distance from it.
        MagneticLossBreakdown lb = magnetic_loss(m, op, L_req ? L_req : c.target_inductance);
        if (lb.inductance_gate.failed()) { rej[gate_rej]++; continue; }
        if (lb.saturation.failed()) { rej["saturation_current_below_peak"]++; continue; }
        if (lb.thermal.failed()) { rej["rated_current_below_rms"]++; continue; }
        loss.emplace(&m, std::move(lb));
        passing.push_back(&m);
    }
    if (passing.empty())
        throw NoCandidates("MagneticConstraints", emit_rejections(rej),
                           shard.meta.source_line_count);

    // Total loss alone orders, after the UNVERIFIED key (owner 2026-11-14). The core-loss term
    // is UNVERIFIED for every record and is left out of both keys (interim owner rule). A
    // candidate whose board area or volume cannot be determined counts one more UNVERIFIED
    // item (owner 2026-11-14, every family: op_ranking, read from the JSON the candidate shows).
    std::map<const MagneticRow*, op_ranking::SizeEvidence> op_size;
    std::map<const MagneticRow*, std::size_t> unv;
    for (const MagneticRow* m : passing) {
        const json area = mag_board_area_json(*m), vol = mag_volume_json(*m);
        op_size.emplace(m, op_ranking::size_of(area, &vol));
        unv[m] = op_ranking::unverified_items(loss.at(m).rank_unverified(), op_size.at(m)) +
                 (status_unverified(*m, c.exclude_discontinued) ? 1 : 0);  // owner 2026-11-15
    }
    std::sort(passing.begin(), passing.end(), [&](const MagneticRow* a, const MagneticRow* b) {
        return std::make_tuple(unv.at(a), loss.at(a).computed_sum(), a->lineno) <
               std::make_tuple(unv.at(b), loss.at(b).computed_sum(), b->lineno);
    });

    json result;
    result["category"] = "magnetic";
    result["tiebreaker"] = to_string(MagneticTiebreaker::LowestOperatingPointLoss);
    result["lossOperatingPoint"] = mag_loss_op_json(op);
    result["target"] = {{"inductance", L_req ? json(*L_req) : json(nullptr)}};
    if (op.mode != ConductionMode::Ccm && c.target_inductance)
        result["notes"] = json::array(
            {std::string("the required inductance stated in the requirements is not a gate in "
                         "conductionMode ") +
             to_string(op.mode) + ": the operating point's own limits are"});
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    result["manufacturers"] = manufacturer_facet(passing);
    json cands = json::array();
    const auto chosen = choose(passing, max_candidates, mfr, "MagneticConstraints", rej,
                               shard.meta.source_line_count);
    for (const MagneticRow* m : chosen) {
        const MagneticLossBreakdown& lb = loss.at(m);
        json cd = base_candidate(m, fetcher);
        cd["loss"] = mag_loss_json(lb, op);
        const op_ranking::SizeEvidence& sz = op_size.at(m);
        if (sz.undetermined) cd["loss"]["notes"].push_back(sz.note);
        cd["ratings"] = {{"inductance", m->inductance},
                         {"inductanceTolerance",
                          present(m->inductance_tol_minus_pct)
                              ? json{{"minusPercent", m->inductance_tol_minus_pct},
                                     {"plusPercent", m->inductance_tol_plus_pct}}
                              : json(nullptr)},
                         {"saturationCurrent", num_or_null(m->saturation_current)},
                         {"saturationPercentDrop", num_or_null(m->saturation_percent_drop)},
                         {"ratedCurrent", num_or_null(m->rated_current)},
                         {"dcr", num_or_null(m->dcr)},
                         {"dcrIsMaximum", present(m->dcr) ? json(m->dcr_is_maximum) : json(nullptr)}};
        // Over-rating (flag + note only under this ranking, owner 2026-11-14): Isat against
        // Ipk, the rated current against Irms.
        json orj = {{"axes", json::array()}, {"notes", json::array()}};
        auto flag = [&](const char* axis, const char* what, double have, double need,
                        const char* need_name) {
            if (!(present(have) && have > crossref::kGrossOverRatingFactor * need)) return;
            char b[400];
            std::snprintf(b, sizeof b,
                          "%s %.4g A is %.3gx the operating point's %s %.4g A — more than %gx: "
                          "a bigger body and higher cost are likely; flagged only: the "
                          "operating-point loss alone sets the order",
                          what, have, have / need, need_name, need,
                          crossref::kGrossOverRatingFactor);
            orj["axes"].push_back(axis);
            orj["notes"].push_back(b);
        };
        flag("isat", "saturation current", m->saturation_current, lb.ipk, "Ipk");
        flag("ratedCurrent", "rated current", m->rated_current, lb.irms, "Irms");
        if (lb.over_sized) {
            orj["axes"].push_back("inductance");
            orj["notes"].push_back(lb.over_sized_note);
        }
        cd["overRating"] = std::move(orj);
        cd["boardArea"] = mag_board_area_json(*m);
        cd["volume"] = mag_volume_json(*m);
        cd["price"] = mag_price_json(*m, c.price_quantity);
        cd["evidence"] = {{"deviceType", m->device_type},
                          {"family", m->family},
                          {"isProduction", m->is_production},
                          {"hasBiasCurve", !m->bias_curve_current.empty()}};
        // unverifiedTerms counts the UNVERIFIED checks and loss terms the ranking reads
        // (rank_unverified: core loss left out); unverifiedItems adds the size item.
        cd["sortKey"] = {{"metric", "lowest_operating_point_loss"}, {"value", lb.computed_sum()}};
        cd["sortKey"].update(op_ranking::sort_key_fields(lb.rank_unverified(), sz));
        if (status_unverified(*m, c.exclude_discontinued)) mark_status_unverified(cd);
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

// ---- Timing and analog ICs (owner-approved 2026-11-15) ------------------------------------
// Both rank by evidence, the way every operating-point ranking does: a requirement the record
// states and fails rejects the part (its own rejection bucket); one the record does not state
// lets it through UNVERIFIED, and a candidate ranks after every candidate with fewer UNVERIFIED
// items. A size nobody can determine counts one more UNVERIFIED item (OpRanking.hpp), so a part
// that cannot be sized never ranks ahead of one that can. Nothing is defaulted or guessed.
namespace {

// A stated "15 ppm" reads back as 1.4999999999999999e-05: compare stated limits with a relative
// slack at the floating-point level, far below any real datasheet step.
constexpr double kSpecRelEps = 1e-9;
bool at_most(double v, double limit) { return v <= limit + std::fabs(limit) * kSpecRelEps; }
bool at_least(double v, double limit) { return v >= limit - std::fabs(limit) * kSpecRelEps; }
bool same_value(double a, double b) {
    return std::fabs(a - b) <= kSpecRelEps * std::max(std::fabs(a), std::fabs(b));
}

enum class SpecVerdict { Pass, Fail, Unverified };
const char* to_string(SpecVerdict v) {
    switch (v) {
        case SpecVerdict::Pass: return "pass";
        case SpecVerdict::Fail: return "fail";
        case SpecVerdict::Unverified: return "unverified";
    }
    return "";
}

// One judged requirement. `stated` / `stated_hi` are the record's value(s) (NaN = not stated),
// `stated_s` a categorical one ("" = not stated). `bucket` names the rejection on a fail.
struct SpecCheck {
    std::string key;
    SpecVerdict verdict = SpecVerdict::Unverified;
    double stated = kNaN();
    double stated_hi = kNaN();
    std::string stated_s;
    json required;
    const char* bucket = "";
    bool categorical = false;
    bool range = false;
    // What the stated value is, when it is not the quantity the key names (an oscillator's
    // all-inclusive stability judged against a tolerance limit, decision 5). "" = the key's own.
    std::string basis;
};

SpecCheck check_max(const char* key, double stated, double limit, const char* bucket) {
    SpecCheck k{key};
    k.stated = stated, k.required = {{"maximum", limit}}, k.bucket = bucket;
    k.verdict = !present(stated)          ? SpecVerdict::Unverified
                : at_most(stated, limit)  ? SpecVerdict::Pass
                                          : SpecVerdict::Fail;
    return k;
}
SpecCheck check_min(const char* key, double stated, double limit, const char* bucket) {
    SpecCheck k{key};
    k.stated = stated, k.required = {{"minimum", limit}}, k.bucket = bucket;
    k.verdict = !present(stated)          ? SpecVerdict::Unverified
                : at_least(stated, limit) ? SpecVerdict::Pass
                                          : SpecVerdict::Fail;
    return k;
}
SpecCheck check_equal(const char* key, double stated, double want, const char* bucket) {
    SpecCheck k{key};
    k.stated = stated, k.required = {{"equal", want}}, k.bucket = bucket;
    k.verdict = !present(stated)            ? SpecVerdict::Unverified
                : same_value(stated, want)  ? SpecVerdict::Pass
                                            : SpecVerdict::Fail;
    return k;
}
SpecCheck check_category(const char* key, const std::string& stated, const std::string& want,
                         const char* bucket) {
    SpecCheck k{key};
    k.stated_s = stated, k.required = {{"equal", want}}, k.bucket = bucket, k.categorical = true;
    k.verdict = stated.empty() ? SpecVerdict::Unverified
                : stated == want ? SpecVerdict::Pass
                                 : SpecVerdict::Fail;
    return k;
}
// The asked voltage must lie inside the part's [min, max] supply. A stated end that excludes it
// fails; with one end unstated and the other passing, the part is UNVERIFIED.
SpecCheck check_supply(double lo, double hi, double v) {
    SpecCheck k{"supplyVoltage"};
    k.stated = lo, k.stated_hi = hi, k.required = {{"value", v}}, k.bucket = "supply_out_of_range";
    k.range = true;
    if ((present(lo) && !at_most(lo, v)) || (present(hi) && !at_least(hi, v)))
        k.verdict = SpecVerdict::Fail;
    else if (present(lo) && present(hi)) k.verdict = SpecVerdict::Pass;
    else k.verdict = SpecVerdict::Unverified;
    return k;
}
// The part's operating-temperature range must cover the asked end(s). Temperatures are plain
// degC (negative and zero are ordinary values), compared exactly.
SpecCheck check_temperature(double lo, double hi, std::optional<double> want_lo,
                            std::optional<double> want_hi) {
    SpecCheck k{"operatingTemperature"};
    k.stated = lo, k.stated_hi = hi, k.bucket = "temperature_range_short", k.range = true;
    k.required = json::object();
    if (want_lo) k.required["minimum"] = *want_lo;
    if (want_hi) k.required["maximum"] = *want_hi;
    bool unverified = false;
    if (want_lo) {
        if (!present(lo)) unverified = true;
        else if (lo > *want_lo) { k.verdict = SpecVerdict::Fail; return k; }
    }
    if (want_hi) {
        if (!present(hi)) unverified = true;
        else if (hi < *want_hi) { k.verdict = SpecVerdict::Fail; return k; }
    }
    k.verdict = unverified ? SpecVerdict::Unverified : SpecVerdict::Pass;
    return k;
}

json spec_check_json(const SpecCheck& k) {
    json j = {{"key", k.key}, {"verdict", to_string(k.verdict)}, {"required", k.required}};
    if (k.categorical) j["stated"] = k.stated_s.empty() ? json(nullptr) : json(k.stated_s);
    else if (k.range)
        j["stated"] = {{"minimum", present(k.stated) ? json(k.stated) : json(nullptr)},
                       {"maximum", present(k.stated_hi) ? json(k.stated_hi) : json(nullptr)}};
    else j["stated"] = present(k.stated) ? json(k.stated) : json(nullptr);
    if (!k.basis.empty()) j["basis"] = k.basis;
    return j;
}

// The size of a timing / analog part: the land the cross-reference resolves for it (the
// record's drawn L x W, else the case table's outline for its case code) and its DRAWN height
// (never a table height: a code fixes a land, not one vendor's body height).
struct SpecSize {
    std::optional<crossref::Dims> dims;
    json area;  // {mm2, basis}
};
SpecSize spec_size(const RowBase& r, const char* category) {
    json p = json::object();
    if (present(r.length_m)) p["length_m"] = r.length_m;
    if (present(r.width_m)) p["width_m"] = r.width_m;
    if (present(r.height_m)) p["height_m"] = r.height_m;
    if (!r.case_code.empty()) p["case_code"] = r.case_code;
    if (!r.mount.empty()) p["mount"] = r.mount;
    SpecSize s;
    s.dims = crossref::dims_of(p, category);
    if (!s.dims || !crossref::has_land(*s.dims))
        s.area = {{"mm2", nullptr},
                  {"basis", "not stated: no drawn L x W and no resolvable case code" +
                                (r.case_code.empty() ? std::string()
                                                     : " ('" + r.case_code + "')")}};
    else
        s.area = {{"mm2", *s.dims->length * *s.dims->width * 1e6},
                  {"basis", s.dims->land_from_table ? s.dims->land_source
                                                    : std::string("the record's drawn length x width")}};
    return s;
}

// Footprint limit, rotation-free: the longer side against the longer limit, the shorter
// against the shorter. Not judged (UNVERIFIED) without both land axes — that unknown size is the
// one UNVERIFIED size item, not a second one.
SpecCheck check_footprint(const SpecSize& s, double max_l, double max_w) {
    SpecCheck k{"footprint"};
    const double big = std::max(max_l, max_w), small = std::min(max_l, max_w);
    k.required = {{"maximumLength", big}, {"maximumWidth", small}};
    k.bucket = "footprint_too_large", k.range = true;
    if (!s.dims || !crossref::has_land(*s.dims)) return k;  // Unverified
    const double pl = std::max(*s.dims->length, *s.dims->width);
    const double pw = std::min(*s.dims->length, *s.dims->width);
    k.stated = pl, k.stated_hi = pw;
    k.verdict = at_most(pl, big) && at_most(pw, small) ? SpecVerdict::Pass : SpecVerdict::Fail;
    return k;
}
SpecCheck check_height(const SpecSize& s, double max_h) {
    double h = kNaN();
    if (s.dims && s.dims->height && !s.dims->height_from_table && *s.dims->height > 0)
        h = *s.dims->height;
    return check_max("height", h, max_h, "too_tall");
}

// A survivor: its checks, the size evidence and the UNVERIFIED count the ranking reads.
template <class Row>
struct SpecSurvivor {
    const Row* row = nullptr;
    std::vector<SpecCheck> checks;
    SpecSize size;
    op_ranking::SizeEvidence size_ev;
    size_t unverified_checks = 0;  // excluding the footprint check (that is the size item)
    // The record states no lifecycle status while excludeDiscontinued is on (decision 8): the
    // part is kept and this counts one more UNVERIFIED item.
    bool status_unverified = false;
    std::vector<std::string> flags;  // "programmable", "overRated" (no effect on order)
    std::vector<std::string> notes;
    size_t unverified_items() const {
        return op_ranking::unverified_items(unverified_checks + (status_unverified ? 1 : 0), size_ev);
    }
};

// Judge one row's checks: the first failing check names the rejection; false = rejected.
bool spec_gate(const std::vector<SpecCheck>& checks, std::map<std::string, uint64_t>& rej) {
    for (const SpecCheck& k : checks)
        if (k.verdict == SpecVerdict::Fail) {
            rej[k.bucket]++;
            return false;
        }
    return true;
}

template <class Row>
json spec_candidate(const SpecSurvivor<Row>& s, RecordFetcher* fetcher) {
    json cd = base_candidate(s.row, fetcher);
    json checks = json::array(), unverified = json::array();
    for (const SpecCheck& k : s.checks) {
        checks.push_back(spec_check_json(k));
        if (k.verdict == SpecVerdict::Unverified) unverified.push_back(k.key);
    }
    if (s.status_unverified) unverified.push_back("status");
    if (s.size_ev.undetermined && std::find(unverified.begin(), unverified.end(), json("footprint")) ==
                                      unverified.end())
        unverified.push_back("size");
    cd["checks"] = std::move(checks);
    cd["unverified"] = std::move(unverified);
    cd["boardArea"] = s.size.area;
    cd["sortKey"] =
        op_ranking::sort_key_fields(s.unverified_checks + (s.status_unverified ? 1 : 0), s.size_ev);
    cd["flags"] = s.flags;
    json notes = json(s.notes);
    if (s.status_unverified) notes.push_back(kStatusNotStatedNote);
    if (s.size_ev.undetermined) notes.push_back(s.size_ev.note);
    cd["notes"] = std::move(notes);
    return cd;
}

// Margins (the meters): limit / stated for a maximum, stated / limit for a minimum; null when
// the record does not state the value.
json spec_margins(const std::vector<SpecCheck>& checks) {
    json m = json::object();
    for (const SpecCheck& k : checks) {
        if (k.categorical || k.range || !k.required.is_object()) continue;
        std::string name = k.key + "_headroom";
        if (k.required.contains("maximum")) {
            const double lim = k.required.at("maximum").get<double>();
            m[name] = present(k.stated) && k.stated > 0 ? num_or_null(lim / k.stated) : json(nullptr);
        } else if (k.required.contains("minimum")) {
            const double lim = k.required.at("minimum").get<double>();
            m[name] = present(k.stated) && lim > 0 ? num_or_null(k.stated / lim) : json(nullptr);
        }
    }
    return m;
}

// The board area as an ascending sort key: a part whose area is not determined sorts after
// every part whose area is (it already counts one more UNVERIFIED item; this only orders
// among parts with equal counts).
std::pair<int, double> area_key(const SpecSize& s) {
    const json& mm2 = s.area.at("mm2");
    if (mm2.is_null()) return {1, 0.0};
    return {0, mm2.get<double>()};
}

std::string fmt_num(double v) {
    std::ostringstream o;
    o.precision(4);
    o << v;
    return o.str();
}

// Timing part kinds (decisions 5 and 6): a passive resonator (crystal or ceramic resonator)
// needs a load capacitance and no supply; an oscillator needs a supply and has no load
// capacitance. Anything else (a 555 timer, an unstated technology) is neither, and is judged
// by the requirement checks alone.
enum class TimingKind { Passive, Oscillator, Other };
TimingKind timing_kind(const std::string& technology) {
    static const std::set<std::string> kPassive{"quartzCrystal", "ceramicResonator"};
    static const std::set<std::string> kOscillator{"crystalOscillator", "mems", "tcxo",
                                                   "ocxo",  "vcxo", "programmable"};
    if (kPassive.count(technology)) return TimingKind::Passive;
    if (kOscillator.count(technology)) return TimingKind::Oscillator;
    return TimingKind::Other;
}

}  // namespace

json select_timing(const Shard<TimingRow>& shard, const TimingConstraints& c,
                   size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    const double f0 = *c.frequency, dev_max = *c.max_frequency_deviation;
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<SpecSurvivor<TimingRow>> passing;
    std::map<const TimingRow*, double> dev_by_row;  // |f_part - f0| / f0 (0 for a programmable blank)
    for (const auto& t : shard.rows) {
        if (!status_gate(t, c.exclude_discontinued, rej)) continue;
        const bool status_unv = status_unverified(t, c.exclude_discontinued);
        // Identity gates: the technology and output type asked for are what the part IS.
        if (c.technology && t.technology != *c.technology) { rej["technology_mismatch"]++; continue; }
        if (c.output_type && t.output_type != *c.output_type) { rej["output_type_mismatch"]++; continue; }
        // Decision 6: a requirement that only one kind of part has names the kind wanted. A
        // load capacitance asks for a crystal (oscillators rejected); a supply voltage asks for
        // an oscillator (passive crystals / resonators rejected).
        const TimingKind kind = timing_kind(t.technology);
        if (c.load_capacitance && kind == TimingKind::Oscillator) {
            rej["oscillator_for_load_capacitance"]++;
            continue;
        }
        if (c.supply_voltage && kind == TimingKind::Passive) {
            rej["passive_for_supply_voltage"]++;
            continue;
        }
        // The frequency is the part's identity: it must be stated and within the asked deviation.
        // Decision 7: a programmable blank that states only the span it can be ordered at
        // matches when that span contains the target, and ranks as an exact match.
        SpecSurvivor<TimingRow> s;
        s.row = &t;
        s.status_unverified = status_unv;
        double dev = 0.0;
        if (present(t.frequency)) {
            dev = std::fabs(t.frequency - f0) / f0;
            if (!at_most(dev, dev_max)) { rej["frequency_off"]++; continue; }
        } else if (present(t.frequency_min) && present(t.frequency_max)) {
            if (!(at_least(f0, t.frequency_min) && at_most(f0, t.frequency_max))) {
                rej["frequency_outside_programmable_range"]++;
                continue;
            }
            s.flags.push_back("programmable");
            s.notes.push_back("programmable: states no fixed frequency, only the range " +
                              fmt_num(t.frequency_min) + " Hz to " + fmt_num(t.frequency_max) +
                              " Hz; it must be ordered or programmed for " + fmt_num(f0) + " Hz");
        } else {
            rej["frequency_not_stated"]++;
            continue;
        }
        std::vector<SpecCheck> checks;
        if (c.max_tolerance) {
            // Decision 5: an oscillator whose record states no tolerance but an all-inclusive
            // stability (initial tolerance + temperature + ageing ...) is judged on that
            // stability against the tolerance limit: the stated figure bounds the tolerance.
            if (!present(t.frequency_tolerance) && kind == TimingKind::Oscillator &&
                present(t.frequency_stability)) {
                SpecCheck k = check_max("frequencyTolerance", t.frequency_stability, *c.max_tolerance,
                                        "tolerance_loose");
                k.basis = "frequencyStability (all-inclusive)";
                checks.push_back(std::move(k));
                s.notes.push_back("tolerance judged on the stated all-inclusive stability (" +
                                  fmt_num(t.frequency_stability * 1e6) +
                                  " ppm): the record states no separate tolerance");
            } else {
                checks.push_back(check_max("frequencyTolerance", t.frequency_tolerance,
                                           *c.max_tolerance, "tolerance_loose"));
            }
        }
        if (c.max_stability)
            checks.push_back(check_max("frequencyStability", t.frequency_stability, *c.max_stability,
                                       "stability_loose"));
        if (c.load_capacitance)
            checks.push_back(check_equal("loadCapacitance", t.load_capacitance, *c.load_capacitance,
                                         "load_capacitance_mismatch"));
        if (c.supply_voltage) checks.push_back(check_supply(t.vsupply_min, t.vsupply_max, *c.supply_voltage));
        if (c.temp_min_c || c.temp_max_c)
            checks.push_back(check_temperature(t.temp_min_c, t.temp_max_c, c.temp_min_c, c.temp_max_c));
        if (!spec_gate(checks, rej)) continue;
        s.size = spec_size(t, "timeBase");
        if (c.max_length) checks.push_back(check_footprint(s.size, *c.max_length, *c.max_width));
        if (c.max_height) checks.push_back(check_height(s.size, *c.max_height));
        if (!spec_gate(checks, rej)) continue;
        s.checks = std::move(checks);
        s.size_ev = op_ranking::size_of(s.size.area);
        for (const SpecCheck& k : s.checks)
            if (k.verdict == SpecVerdict::Unverified && k.key != "footprint") ++s.unverified_checks;
        dev_by_row[&t] = dev;
        passing.push_back(std::move(s));
    }
    if (passing.empty())
        throw NoCandidates("TimingConstraints", emit_rejections(rej), shard.meta.source_line_count);

    // Decision 1: fewest UNVERIFIED items; then the nearest frequency; then the TIGHTEST stated
    // stability (a part stating none after every part that states one); then the smallest board
    // area (undetermined last); then file order.
    auto stab_key = [](const TimingRow* t) {
        return present(t->frequency_stability) ? std::pair{0, t->frequency_stability}
                                               : std::pair{1, 0.0};
    };
    std::sort(passing.begin(), passing.end(), [&](const auto& a, const auto& b) {
        return std::make_tuple(a.unverified_items(), dev_by_row.at(a.row), stab_key(a.row),
                               area_key(a.size), a.row->lineno) <
               std::make_tuple(b.unverified_items(), dev_by_row.at(b.row), stab_key(b.row),
                               area_key(b.size), b.row->lineno);
    });
    std::vector<const TimingRow*> rows;
    rows.reserve(passing.size());
    for (const auto& s : passing) rows.push_back(s.row);
    std::map<const TimingRow*, const SpecSurvivor<TimingRow>*> by_row;
    for (const auto& s : passing) by_row[s.row] = &s;

    json result;
    result["category"] = "timing";
    result["tiebreaker"] = "fewest_unverified";
    result["order"] = {"unverifiedItems", "frequencyDeviation", "frequencyStability", "boardArea",
                       "fileOrder"};
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    result["manufacturers"] = manufacturer_facet(rows);
    json cands = json::array();
    for (const TimingRow* t : choose(rows, max_candidates, mfr, "TimingConstraints", rej,
                                     shard.meta.source_line_count)) {
        const SpecSurvivor<TimingRow>& s = *by_row.at(t);
        json cd = spec_candidate(s, fetcher);
        // signed fraction; 0 for a programmable blank (it is ordered at the target)
        cd["frequencyDeviation"] = present(t->frequency) ? (t->frequency - f0) / f0 : 0.0;
        cd["sortKey"]["frequencyDeviation"] = dev_by_row.at(t);
        cd["sortKey"]["frequencyStability"] =
            present(t->frequency_stability) ? json(t->frequency_stability) : json(nullptr);
        cd["sortKey"]["boardAreaMm2"] = s.size.area.at("mm2");
        cd["margins"] = spec_margins(s.checks);
        cd["evidence"] = {
            {"deviceType", t->device_type},
            {"technology", t->technology},
            {"outputType", t->output_type},
            {"frequency", present(t->frequency) ? json(t->frequency) : json(nullptr)},
            {"frequencyRange",
             present(t->frequency_min) ? json{{"minimum", t->frequency_min}, {"maximum", t->frequency_max}}
                                       : json(nullptr)},
            {"frequencyTolerance", present(t->frequency_tolerance) ? json(t->frequency_tolerance) : json(nullptr)},
            {"frequencyStability", present(t->frequency_stability) ? json(t->frequency_stability) : json(nullptr)},
            {"loadCapacitance", present(t->load_capacitance) ? json(t->load_capacitance) : json(nullptr)},
            {"status", t->status.empty() ? json(nullptr) : json(t->status)},
            {"isProduction", t->is_production},
        };
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

namespace {
// Decision 2: the per-type key figure that orders fully-judged analog parts. `lower` = smaller is
// better. Types without one (difference amplifier, buffer, multiplier) skip the step.
struct AnalogKeyFigure {
    const char* name;
    double AnalogRow::*field;
    bool lower;
};
std::optional<AnalogKeyFigure> analog_key_figure(const std::string& type) {
    if (type == "operationalAmplifier" || type == "comparator" ||
        type == "instrumentationAmplifier" || type == "programmableGainAmplifier")
        return AnalogKeyFigure{"inputOffsetVoltage", &AnalogRow::input_offset_voltage, true};
    if (type == "adc") return AnalogKeyFigure{"sampleRate", &AnalogRow::sample_rate, false};
    if (type == "dac") return AnalogKeyFigure{"resolution", &AnalogRow::resolution, false};
    if (type == "analogSwitch" || type == "multiplexer")
        return AnalogKeyFigure{"onResistance", &AnalogRow::on_resistance, true};
    return std::nullopt;
}
}  // namespace

json select_analog(const Shard<AnalogRow>& shard, const AnalogConstraints& c,
                   size_t max_candidates, RecordFetcher* fetcher, const MfrPolicy& mfr) {
    c.validate();
    (void)analog_requirement_keys(c.device_type);  // throws for a type with no selector
    const std::optional<AnalogKeyFigure> key_fig = analog_key_figure(c.device_type);
    std::map<std::string, uint64_t> rej;
    rej["unreadable_row"] = shard.meta.unreadable_row_count;
    std::vector<SpecSurvivor<AnalogRow>> passing;
    std::map<const AnalogRow*, json> over_by_row;
    for (const auto& a : shard.rows) {
        if (a.device_type != c.device_type) { rej["device_type_mismatch"]++; continue; }
        if (!status_gate(a, c.exclude_discontinued, rej)) continue;
        const bool status_unv = status_unverified(a, c.exclude_discontinued);
        std::vector<SpecCheck> checks;
        if (c.channels)
            checks.push_back(check_equal("numberOfChannels", a.channels, *c.channels, "channels_mismatch"));
        if (c.supply_voltage) checks.push_back(check_supply(a.vsupply_min, a.vsupply_max, *c.supply_voltage));
        if (c.max_input_offset_voltage)
            checks.push_back(check_max("inputOffsetVoltage", a.input_offset_voltage,
                                       *c.max_input_offset_voltage, "offset_voltage_high"));
        if (c.max_input_bias_current)
            checks.push_back(check_max("inputBiasCurrent", a.input_bias_current,
                                       *c.max_input_bias_current, "bias_current_high"));
        if (c.min_gain_bandwidth)
            checks.push_back(check_min("gainBandwidthProduct", a.gain_bandwidth, *c.min_gain_bandwidth,
                                       "gain_bandwidth_low"));
        if (c.min_slew_rate)
            checks.push_back(check_min("slewRate", a.slew_rate, *c.min_slew_rate, "slew_rate_low"));
        if (c.min_cmrr)
            checks.push_back(check_min("commonModeRejectionRatio", a.cmrr, *c.min_cmrr, "cmrr_low"));
        if (c.min_resolution)
            checks.push_back(check_min("resolution", a.resolution, *c.min_resolution, "resolution_low"));
        if (c.min_sample_rate)
            checks.push_back(check_min("sampleRate", a.sample_rate, *c.min_sample_rate, "sample_rate_low"));
        if (c.max_on_resistance)
            checks.push_back(check_max("onResistance", a.on_resistance, *c.max_on_resistance,
                                       "on_resistance_high"));
        if (c.architecture)
            checks.push_back(check_category("architecture", a.architecture, *c.architecture,
                                            "architecture_mismatch"));
        if (c.input_stage)
            checks.push_back(check_category("inputStage", a.input_stage, *c.input_stage,
                                            "input_stage_mismatch"));
        if (!spec_gate(checks, rej)) continue;
        SpecSurvivor<AnalogRow> s;
        s.row = &a;
        s.status_unverified = status_unv;
        // Decision 3: a GBW, slew rate or sample rate more than kGrossOverRatingFactor (3x) the
        // requirement is FLAGGED on the card. Flag only: it does not change the order.
        json over = json::array();
        for (const SpecCheck& k : checks) {
            if (k.key != "gainBandwidthProduct" && k.key != "slewRate" && k.key != "sampleRate")
                continue;
            if (k.verdict != SpecVerdict::Pass) continue;
            const double need = k.required.at("minimum").get<double>();
            if (k.stated > crossref::kGrossOverRatingFactor * need) {
                over.push_back({{"key", k.key}, {"stated", k.stated}, {"required", need},
                                {"ratio", k.stated / need}});
                s.notes.push_back("over-rated: " + k.key + " " + fmt_num(k.stated) + " is " +
                                  fmt_num(k.stated / need) + "x the " + fmt_num(need) +
                                  " asked (flag only, no effect on the order)");
            }
        }
        if (!over.empty()) s.flags.push_back("overRated");
        over_by_row[&a] = std::move(over);
        s.checks = std::move(checks);
        s.size = spec_size(a, "analog");
        s.size_ev = op_ranking::size_of(s.size.area);
        for (const SpecCheck& k : s.checks)
            if (k.verdict == SpecVerdict::Unverified) ++s.unverified_checks;
        passing.push_back(std::move(s));
    }
    if (passing.empty())
        throw NoCandidates("AnalogConstraints", emit_rejections(rej), shard.meta.source_line_count);

    // Decision 2: fewest UNVERIFIED items; then the type's key figure (best first; a part that
    // does not state it after every part that does; skipped for types without one); then the
    // smallest board area (undetermined last); then file order.
    auto fig_key = [&](const AnalogRow* a) -> std::pair<int, double> {
        if (!key_fig) return {0, 0.0};
        const double v = a->*(key_fig->field);
        if (!present(v)) return {1, 0.0};
        return {0, key_fig->lower ? std::fabs(v) : -v};
    };
    std::sort(passing.begin(), passing.end(), [&](const auto& x, const auto& y) {
        return std::make_tuple(x.unverified_items(), fig_key(x.row), area_key(x.size), x.row->lineno) <
               std::make_tuple(y.unverified_items(), fig_key(y.row), area_key(y.size), y.row->lineno);
    });
    std::vector<const AnalogRow*> rows;
    rows.reserve(passing.size());
    for (const auto& s : passing) rows.push_back(s.row);
    std::map<const AnalogRow*, const SpecSurvivor<AnalogRow>*> by_row;
    for (const auto& s : passing) by_row[s.row] = &s;

    json result;
    result["category"] = "analog";
    result["deviceType"] = c.device_type;
    result["tiebreaker"] = "fewest_unverified";
    json order = json::array({"unverifiedItems"});
    if (key_fig)
        order.push_back(std::string(key_fig->lower ? "lowest " : "highest ") + key_fig->name);
    order.push_back("boardArea");
    order.push_back("fileOrder");
    result["order"] = std::move(order);
    result["totalRowsConsidered"] = shard.meta.source_line_count;
    result["alternativesConsidered"] = passing.size();
    result["rejections"] = emit_rejections(rej);
    result["manufacturers"] = manufacturer_facet(rows);
    json cands = json::array();
    for (const AnalogRow* a : choose(rows, max_candidates, mfr, "AnalogConstraints", rej,
                                     shard.meta.source_line_count)) {
        const SpecSurvivor<AnalogRow>& s = *by_row.at(a);
        json cd = spec_candidate(s, fetcher);
        cd["margins"] = spec_margins(s.checks);
        cd["overRated"] = over_by_row.at(a);
        if (key_fig) {
            const double v = a->*(key_fig->field);
            cd["sortKey"]["keyFigure"] = {{"name", key_fig->name},
                                          {"value", present(v) ? json(v) : json(nullptr)}};
        }
        cd["sortKey"]["boardAreaMm2"] = s.size.area.at("mm2");
        cd["evidence"] = {{"deviceType", a->device_type},
                          {"architecture", a->architecture},
                          {"inputStage", a->input_stage},
                          {"status", a->status.empty() ? json(nullptr) : json(a->status)},
                          {"isProduction", a->is_production}};
        cands.push_back(std::move(cd));
    }
    result["candidates"] = std::move(cands);
    return result;
}

}  // namespace kelvin
