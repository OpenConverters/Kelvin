// Per-family extracted row views — the selector's working representation.
//
// Each struct is the C++ mirror of the corresponding Heaviside `from_envelope` typed view
// (heaviside/catalogue/selector.py). The field set is intentionally the exact subset the
// selector filters/ranks on, plus the identity (mpn/manufacturer) and the source locator
// (lineno + byte span into the NDJSON, used to fetch the full envelope for winners).
//
// A nullable numeric (e.g. rth_ja "None" in Python) is represented as NaN. Helpers below
// make the NaN<->present intent explicit so the selector code reads like the Python.
#pragma once
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "TerminalForm.hpp"

namespace kelvin {

enum class Family : uint32_t {
    Mosfet = 1,
    Diode = 2,
    Capacitor = 3,
    Resistor = 4,
    Controller = 5,
    // Phase 5 — new selectors (no HS reference; review-gated, physics-sensible bounds).
    Igbt = 6,
    Bjt = 7,
    Varistor = 8,
    // Magnetic (from-spec): unlike the parametric families this one RANKS the whole catalogue
    // and returns the top-N even when nothing meets the spec (no hard gate) — see select_magnetic.
    Magnetic = 9,
    // Analog ICs and timing devices: browse families that gained a requirement-gated,
    // evidence-ranked selector on 2026-11-15 (select_analog / select_timing).
    Analog = 10,
    Timing = 11,
    Connector = 12,
};

inline const char* family_name(Family f) {
    switch (f) {
        case Family::Mosfet: return "mosfet";
        case Family::Diode: return "diode";
        case Family::Capacitor: return "capacitor";
        case Family::Resistor: return "resistor";
        case Family::Controller: return "controller";
        case Family::Igbt: return "igbt";
        case Family::Bjt: return "bjt";
        case Family::Varistor: return "varistor";
        case Family::Magnetic: return "magnetic";
        case Family::Analog: return "analog";
        case Family::Timing: return "timing";
        case Family::Connector: return "connector";
    }
    return "unknown";
}

inline const char* family_file(Family f) {
    switch (f) {
        case Family::Mosfet: return "mosfets.ndjson";
        case Family::Diode: return "diodes.ndjson";
        case Family::Capacitor: return "capacitors.ndjson";
        case Family::Resistor: return "resistors.ndjson";
        case Family::Controller: return "controllers.ndjson";
        case Family::Igbt: return "igbts.ndjson";
        case Family::Bjt: return "bjts.ndjson";
        case Family::Varistor: return "varistors.ndjson";
        case Family::Magnetic: return "magnetics.ndjson";
        case Family::Analog: return "analog_ics.ndjson";
        case Family::Timing: return "timing_devices.ndjson";
        case Family::Connector: return "connectors.ndjson";
    }
    return "";
}

inline double kNaN() { return std::numeric_limits<double>::quiet_NaN(); }
inline bool present(double x) { return !std::isnan(x); }

// Common locator carried by every family row.
// A measured curve carried on a row (v22, owner 2026-11-14: "compare ALL existing graphs").
// x ascending, no duplicates, as float (compact: the curve is a measurement read to a few
// digits). The two vectors are shared: identical grids and curves are stored once in the
// shard's string pool and once in memory (most frequency grids repeat across a series).
// Empty (null x) = the record states no usable curve. `temperature` / `dc_bias` /
// `frequency` are the measurement conditions the record states for the curve (NaN = not
// stated); two curves whose stated conditions differ are not compared.
struct CurvePts {
    std::shared_ptr<const std::vector<float>> x, y;
    double temperature = std::numeric_limits<double>::quiet_NaN();
    double dc_bias = std::numeric_limits<double>::quiet_NaN();
    double frequency = std::numeric_limits<double>::quiet_NaN();
    // Further conditions (MOSFET / diode / connector curves, owner 2026-11-14): named SI
    // numbers the record states beyond the three above (gateSourceVoltage, drainSourceVoltage,
    // duration, maxTemperatureRise, ...), keys sorted, values parallel; and one free-text
    // condition ("" = none), e.g. the mounting an ambient rating was measured on. Compared
    // like the three above.
    std::vector<std::string> cond_keys;
    std::vector<double> cond_vals;
    std::string cond_text;
    // A datasheetInfo.curves entry stating no axis label (xLabel / yLabel, which carry the
    // units) and whose units its record's own scalar could not confirm: its points are NOT
    // read (x / y stay empty) and this marks that the record states the curve all the same —
    // the comparison reports it UNVERIFIED with a note instead of taking the numbers as SI.
    bool unit_unstated = false;
    // Owner 2026-11-14: an unlabelled curve IS read as SI when its record's own scalar lies on
    // it within 2 % at the scalar's stated condition (Views.cpp settle_unit_unstated):
    // unit_inferred, and unit_note names the scalar that confirmed it. On a curve left
    // unit_unstated, unit_note says why it was not read ("" = no reason recorded).
    bool unit_inferred = false;
    std::string unit_note;
    bool empty() const { return !x || x->empty(); }
    // True when the curve states nothing at all (no points, no condition, no unit marker): the
    // state of a curve the record does not carry. A curve set holding only such curves gets no
    // record in the curve shard (v23).
    bool is_default() const {
        return empty() && (!y || y->empty()) && std::isnan(temperature) && std::isnan(dc_bias) &&
               std::isnan(frequency) && cond_keys.empty() && cond_vals.empty() &&
               cond_text.empty() && !unit_unstated && !unit_inferred && unit_note.empty();
    }
};

// v23 (owner 2026-11-15) — a row's measured curves are not in its family's base shard
// (<family>.kidx) but in a separate curve shard (<family>.curves.kidx), loaded on demand: at
// v22 the curves inline in the rows tripled the capacitor shard (155 MB -> 518 MB, 1.8 GB of
// WASM heap) and the browser ran out of memory loading the families together.
//
// Reading a curve of a row whose curve shard has not been attached THROWS this: an unloaded
// curve is not an empty one, and comparing against it as "the record states no curve" would
// silently turn every curve verdict into a missing-data one.
struct CurvesNotLoaded : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// The handle a row holds on its curve set. Three states:
//   * curves loaded, row states none: no set (reads return an empty set);
//   * curves loaded, row states some: the set;
//   * detached: the row came from a base shard whose curve shard is not attached — every
//     read throws CurvesNotLoaded.
// A row built in memory (extracted from its record) is never detached. Only the base-shard
// reader detaches, and only attach_curve_shard (Index.hpp) attaches. The set is shared (a row
// copy shares it) and copied on write.
template <class Set>
class CurveSlot {
   public:
    const Set& get() const {
        if (detached_)
            throw CurvesNotLoaded(std::string("kelvin: the ") + Set::kFamily +
                                  " curve shard (" + Set::kFamily +
                                  ".curves.kidx) is not loaded; this needs the row's measured "
                                  "curves — load the curve shard beside the base shard first");
        return p_ ? *p_ : empty_set();
    }
    const Set& operator*() const { return get(); }
    const Set* operator->() const { return &get(); }
    // Write access (the extractor, tests): creates the set, copies a shared one first.
    Set& mut() {
        if (detached_)
            throw CurvesNotLoaded(std::string("kelvin: cannot write the curves of a ") +
                                  Set::kFamily + " row whose curve shard is not loaded");
        if (!p_)
            p_ = std::make_shared<Set>();
        else if (p_.use_count() > 1)
            p_ = std::make_shared<Set>(*p_);
        return *p_;
    }
    bool detached() const { return detached_; }
    // The set, or null when the row states none; for the curve-shard writer. Throws when
    // detached, like get().
    const Set* stated() const {
        get();
        return p_ && p_->any() ? p_.get() : nullptr;
    }
    void detach() {
        p_.reset();
        detached_ = true;
    }
    void attach(std::shared_ptr<Set> p) {
        p_ = std::move(p);
        detached_ = false;
    }

   private:
    static const Set& empty_set() {
        static const Set e{};
        return e;
    }
    std::shared_ptr<Set> p_;
    bool detached_ = false;
};

// The mosfet row's measured curves (v23: stored in mosfet.curves.kidx).
struct MosfetCurveSet {
    static constexpr const char* kFamily = "mosfet";
    // datasheetInfo.curves (owner rule 2026-11-14, compared by CrossRefCurveChecks.hpp): the
    // capacitances against Vds, Rds(on) against Id and against Tj, and the gate-charge curve
    // (x = Qg in C, y = Vgs), each with the conditions the record states; empty = not stated.
    CurvePts ciss_curve, coss_curve, crss_curve, rds_on_id_curve, rds_on_tj_curve, qg_curve;
    // v29 (owner 2026-12-07, PEAS curveOrFamily): a SAS curve slot holds ONE curve or a FAMILY,
    // a list of >= 2 curves each stating its conditions (e.g. Rds(on)(Tj) at Vgs 4.5 V and
    // 10 V). A slot holds one or the other, never both: the single curve above, or its family
    // here (in the record's order; the single curve then stays empty). Which member a reader
    // uses is chosen explicitly against the operating conditions (CurveFamily.hpp
    // select_curve); the cross-reference compares members stated under the same conditions.
    std::vector<CurvePts> ciss_family, coss_family, crss_family, rds_on_id_family,
        rds_on_tj_family, qg_family;
    // electrical.ambientRatings[] (of the package, or of the identical dies a multi-die record
    // is read from): one curve per rating, x = ambient degC, y = |continuous drain current| A,
    // conditions timeBase / duration / gate-source voltage and the mounting as free text. This
    // is the AMBIENT-rated current, a different quantity from id_continuous (case-rated); it is
    // compared only as its own curve, never substituted for Id.
    std::vector<CurvePts> id_ambient_curves;
    // False when the set states nothing (the curve shard then carries no record for the row).
    bool any() const {
        return !ciss_curve.is_default() ||
               !coss_curve.is_default() ||
               !crss_curve.is_default() ||
               !rds_on_id_curve.is_default() ||
               !rds_on_tj_curve.is_default() ||
               !qg_curve.is_default() ||
               !id_ambient_curves.empty() ||
               !ciss_family.empty() || !coss_family.empty() || !crss_family.empty() ||
               !rds_on_id_family.empty() || !rds_on_tj_family.empty() || !qg_family.empty();
    }
};

// The diode row's measured curves (v23: stored in diode.curves.kidx).
struct DiodeCurveSet {
    static constexpr const char* kFamily = "diode";
    // datasheetInfo.curves (owner rule 2026-11-14): Vf against If, Ir against Vr and Cj
    // against Vr, each with the conditions the record states (temperature); empty = none.
    CurvePts vf_curve, ir_curve, cj_curve;
    // v29 (owner 2026-12-07, PEAS curveOrFamily): the slot's family instead of its single curve
    // (e.g. Vf(If) at Tj 25, 125 and 175 degC); as MosfetCurveSet's *_family.
    std::vector<CurvePts> vf_family, ir_family, cj_family;
    // False when the set states nothing (the curve shard then carries no record for the row).
    bool any() const {
        return !vf_curve.is_default() ||
               !ir_curve.is_default() ||
               !cj_curve.is_default() ||
               !vf_family.empty() || !ir_family.empty() || !cj_family.empty();
    }
};

// The capacitor row's measured curves (v23: stored in capacitor.curves.kidx).
struct CapacitorCurveSet {
    static constexpr const char* kFamily = "capacitor";
    // v22 (owner 2026-11-14): the record's ESR-vs-frequency curve (CAS electrical.esrPoints,
    // Hz -> ohm), read whole. Compared curve-vs-curve on the overlap and read at the other
    // side's stated ESR frequency to resolve a basis mismatch.
    CurvePts esr_curve;
    // v22 (owner 2026-11-14): |Z| vs frequency (CAS electrical.impedancePoints, Hz -> ohm), with
    // the conditions the record states (temperature, DC bias).
    CurvePts z_curve;
    // v22 (owner 2026-11-14): capacitance vs frequency (CAS electrical.capacitanceFrequencyPoints,
    // Hz -> F), kept up to the first sample <= 0: past self-resonance the record states the
    // reactance as a negative "capacitance", which is not a capacitance (|Z| covers it).
    CurvePts cf_curve;
    // v22 (owner 2026-11-14): ESL vs frequency (CAS electrical.inductanceFrequencyPoints, Hz -> H).
    CurvePts esl_curve;
    // v22 (owner 2026-11-14): effective capacitance vs DC bias (CAS electrical.capacitanceBiasPoints,
    // V -> F, absolute farads as every record states them), with the one measurement
    // temperature the record states. Compared on the overlap of the two bias ranges.
    CurvePts bias_curve;
    // v22 (owner 2026-11-14): the ripple rating's own tables, as stated (multiplier or amperes;
    // only the ratio of two readings is ever used): vs frequency (Hz, from
    // rippleCurrentFrequencyPoints / rippleCurrentPoints) and vs ambient temperature (degC,
    // rippleCurrentTemperaturePoints; a CASE-temperature table is not kept). Kept only when
    // evidently this rating's table (Views.cpp read_ripple_table); the ranker moves a ripple
    // rating to the other side's frequency / temperature basis with them.
    CurvePts ripple_f_curve;
    CurvePts ripple_t_curve;
    // False when the set states nothing (the curve shard then carries no record for the row).
    bool any() const {
        return !esr_curve.is_default() ||
               !z_curve.is_default() ||
               !cf_curve.is_default() ||
               !esl_curve.is_default() ||
               !bias_curve.is_default() ||
               !ripple_f_curve.is_default() ||
               !ripple_t_curve.is_default();
    }
};

// The magnetic row's measured curves (v23: stored in magnetic.curves.kidx).
struct MagneticCurveSet {
    static constexpr const char* kFamily = "magnetic";
    // v22 (owner 2026-11-14, "compare ALL existing graphs"): EVERY L(I) curve the record states
    // (inductancePoints, one per stated temperature; an untemperatured set is its own curve),
    // in henries vs amperes, with or without a 0 A point, in the shared curve storage (the
    // CurvePts temperature is the curve's). Ascending temperature, the unstated one last.
    std::vector<CurvePts> l_curves;
    // v22 (owner 2026-11-14): the rated currents qualified by their temperature rise
    // (ratedCurrentPoints): x = rise (K), y = current (A), temperature = ambient (degC, NaN =
    // not stated). May hold ONE point (a single rating at its rise). Empty when not stated or
    // not readable as one rating per rise (Views.cpp magnetic_rated_points).
    CurvePts rated_points;
    // Measured curves (v22, owner 2026-11-14: "compare ALL existing graphs") in the shared
    // curve storage (CurvePts, as the capacitor's), empty when the record states fewer than
    // two usable samples. The ranker compares them curve vs curve (CrossRefMagneticCurves.hpp).
    CurvePts z_curve;  // |Z|(f), Hz -> ohm (a CMC's: common mode)
    CurvePts r_curve;  // R(f), Hz -> ohm (resistancePoints)
    CurvePts x_curve;  // X(f), Hz -> ohm, signed (reactancePoints)
    // A common-mode choke's other curves (v22, owner 2026-11-14): its differential-mode |Z|(f)
    // (the curve dm_impedance_* are read off) and its common- / differential-mode insertion
    // loss, Hz -> dB (commonModeInsertionLossPoints / differentialModeInsertionLossPoints).
    CurvePts dm_z_curve, cm_il_curve, dm_il_curve;
    // False when the set states nothing (the curve shard then carries no record for the row).
    bool any() const {
        return !rated_points.is_default() ||
               !z_curve.is_default() ||
               !r_curve.is_default() ||
               !x_curve.is_default() ||
               !dm_z_curve.is_default() ||
               !cm_il_curve.is_default() ||
               !dm_il_curve.is_default() ||
               !l_curves.empty();
    }
};

// The connector row's measured curves (v23: stored in connector.curves.kidx).
struct ConnectorCurveSet {
    static constexpr const char* kFamily = "connector";
    // derating.currentVsAmbient (owner rule 2026-11-14): x = ambient degC, y = the stated
    // FRACTION of rated_current (0..1), condition maxTemperatureRise; empty = none stated.
    CurvePts current_ambient_curve;
    // False when the set states nothing (the curve shard then carries no record for the row).
    bool any() const {
        return !current_ambient_curve.is_default();
    }
};
struct RowBase {
    uint32_t lineno = 0;      // 1-based source line (the determinism tie-break key)
    uint64_t src_offset = 0;  // byte offset of the raw line start in the NDJSON
    uint32_t src_length = 0;  // raw line length (bytes, excluding the newline)
    std::string mpn;
    std::string manufacturer;
    // Physical body size, metres, from datasheetInfo.mechanical. NaN when the
    // record carries no drawing — the cross-reference footprint check then falls
    // back to resolving `case_code`, and reports "unknown" if that fails too
    // rather than assuming the part fits.
    double length_m = kNaN();
    double width_m = kNaN();
    double height_m = kNaN();
    std::string case_code;  // part.case / mechanical.case — the fallback size source
    // mechanical.assemblyType (smt / tht / chassis): an EXPLICIT mount type, far
    // more reliable than inferring it from a package string, which is all
    // Heaviside had. Empty when the record does not state it.
    std::string mount;
    // m — the lead (pin-row) pitch of a leaded body, mechanical.dimensions.pitch: a radial
    // capacitor's PCM 15 is its land pattern, the body outline only its keep-out. NaN when
    // the record states none — the footprint check then cannot call a leaded part's land
    // kept from its body alone (Qarlos 2026-11-08, MKP4D034704D00MSSD vs R60II34705030K).
    double lead_pitch_m = kNaN();
    // Every datasheetInfo.provenance entry of the record is retracted: whatever the row says
    // rests on a source that has been withdrawn (VLIN1626-02G's one citation is a category
    // browse page naming no order code), so none of it can verify a pass or a fit. False when
    // the record states no provenance at all — that is a different gap, not a retraction
    // (ABT #2035).
    bool provenance_retracted = false;
    // v26 (owner 2026-11-29, ABT #2608) — the record states provenance and EVERY entry,
    // retracted or not, has verification "inferredNotVerified": nothing in it was read from the
    // part's own datasheet (BSC025N10NS6's one entry is a series page). The cross-reference gives
    // such a substitute a caveat note and no clean drop_in. False when the record states no
    // provenance at all — that gap is not this one.
    bool provenance_inferred_only = false;
    // v22 (owner 2026-11-13, S1) — the datasheetInfo fields that rest ONLY on retracted
    // provenance while other fields have a live source (retracted_only_fields, Views.hpp):
    // "electrical.reverseVoltage", "mechanical.case", ... Empty for a record with no retracted
    // entry, one whose every entry is retracted (provenance_retracted above), or one with a live
    // entry for the whole record. The cross-reference reads a comparison resting on one of them
    // as UNVERIFIED with a note naming the retraction. `retraction_reason` joins the
    // retractionReason labels of the entries that withdrew them — or, for a record whose
    // every entry is retracted, of all its entries (Qarlos r26 31990757).
    std::vector<std::string> retracted_fields;
    std::string retraction_reason;
    // v20 — the record draws its leaded body as L x W x T with no height, and nothing in it
    // says which of L and W is the height above the board: TDK and Murata put L across the
    // leads and W upward, KEMET the other way round (Views.cpp fill_dimensions). The box is
    // then left unfilled (length/width/height NaN) and the cross-reference reports the
    // footprint UNVERIFIED with a note instead of guessing an orientation.
    bool box_axes_ambiguous = false;
    // v24 (owner 2026-11-15) — manufacturerInfo.status as stated, every family ("" when the
    // record states none). The selectors' lifecycle rule (select_status_gate, Select.cpp) reads
    // it: under excludeDiscontinued a STATED non-production status drops the part, a missing one
    // keeps it as one more UNVERIFIED item. is_production (status == "production") cannot tell
    // those two apart.
    std::string status;
    // v28 (Alf 2026-12-06, PEAS manufacturerInfo.orderableCodes) — every orderable code the
    // maker lists under this part, other than the MPN, EXACTLY as printed and in record order:
    // a hyphen can be identity (TI's LM324N is an orderable code of LM324, while LM324-N is
    // another device), so nothing here is normalised. Empty when the record states none;
    // never derived from the MPN. read_orderable_codes (Views.hpp) fills it and throws a
    // typed MalformedOrderableCodes on a malformed list.
    std::vector<std::string> order_codes;
    // v34 (ABT #4012, #3642) — the distinct orderableCodes[].status and [].package of those
    // codes, as printed and in record order, with "" as one entry when some code states none.
    // Empty when no code states one. A summary, not one entry per code, to keep the shard small.
    std::vector<std::string> order_code_statuses;
    std::vector<std::string> order_code_packages;
};

struct MosfetRow : RowBase {
    // Required by the extractor (a record lacking one is unreadable), so never absent. NaN by
    // default all the same (owner 2026-11-15, no defaults): a row nobody filled is not stated.
    double vds_rated = kNaN(), rds_on = kNaN();
    // The Tc = 25 degC rating. NaN when unstated: a multi-die record whose dies state no Id (see
    // extract_mosfet, owner 2026-11-13 V1), a T_A-only one, or one rated only at a hotter case. Never 0
    // — a filter or margin must read it as not stated.
    double id_continuous = kNaN();
    // The AMBIENT-referred continuous drain current (Alf 2026-12-09), read only when the record
    // states no case-referred one (no electrical.continuousDrainCurrent): SAS mosfet.json puts
    // a rating printed at T_A (board-mounted, every SOT-23 / SO-8 / SC-70 sheet) in
    // electrical.ambientRatings[].points[] and never in continuousDrainCurrent. 1,142 such
    // records (Infineon / Central 2N7002 ...) were unreadable before. Two parallel arrays
    // sorted by ambient temperature: id_ambient_ta [degC] and id_ambient_a = |I_D| [A] at it.
    // At each temperature the figure is the SMALLEST |I_D| the record states there over its
    // non-transient conditions (mountings), at its full gate drive (the largest |Vgs| a point
    // there states; a point stating none is the datasheet's one rating): the record's
    // guaranteed headline figure at that temperature. A transient (t <= 10 s) rating is not a
    // continuous one and is not read. Empty when the record states no such point. NEVER a
    // stand-in for id_continuous: a different basis, which the cross-reference compares only
    // with another ambient rating at a temperature both state (CrossRef.hpp, "id").
    std::vector<double> id_ambient_ta, id_ambient_a;
    // NaN when the record states none — NOT 0, which is what both of these used to hold for
    // an absent field. 0 C of gate charge and a 0 V worst-case threshold are physically
    // impossible and are the same bits a stated 0 would produce, so the browse row and every
    // consumer reading the shard saw `vgs_threshold_max: 0` / `qg_total: 0` for a record that
    // says nothing (2,018 MOSFETs state only a nominal or a minimum threshold: SQJ409EP,
    // BSC020N04LS, IGO60R040D1 ...). Absence travels as NaN like coss below; browse renders
    // it null and the ranker reports the comparison UNVERIFIED.
    double qg_total = kNaN();
    double vgs_threshold_max = kNaN();
    // |Vgs(th)| TYPICAL (gateThresholdVoltage.nominal, as a magnitude), NaN when not stated.
    // It is NOT a maximum and is never read as one; it is carried because a typical above the
    // original's guaranteed MAXIMUM already proves the substitute's maximum is higher (max >=
    // typ): 1,350 records state only a nominal, and onsemi's logic-level NVMFS5C670NLET1G
    // (Vth max 2 V) took BSC060N10NS6 (typ 3.5 V) with the threshold 'unverified' and no
    // caveat (Qarlos 2026-11-09, seed 21098941). v20.
    double vgs_threshold_typ = kNaN();
    // NOT 0, for the same reason as the capacitor ESR below: most of the catalogue does
    // not publish Coss, and 0 F is both physically impossible and indistinguishable from
    // a stated value. The browse row showed "coss": 0 next to null for every other absent
    // field, i.e. a MOSFET with zero output capacitance (ABT #484). Absence travels as
    // NaN, which browse renders as null and numeric filters exclude.
    double coss = kNaN();
    // The drain-source voltage the record's capacitances (Coss among them) are stated at
    // (SAS electrical.capacitanceMeasurementVds), NaN when not stated. Coss falls by orders
    // of magnitude with Vds, so two Coss values compare only on a common basis (Qarlos r11
    // seed 24240811: IPD95R2K0P7's 5 pF, stated at no Vds and read off its curve near
    // 400 V, passed against AOD4N60's 53 pF at 25 V). v21.
    double coss_vds = kNaN();
    // Rds(on) is only meaningful at the Vgs it was measured at: a logic-level
    // part specified at 4.5 V and a standard part at 10 V are not comparable as
    // bare scalars. Distributor tables that omit this (Mouser) make the two
    // indistinguishable, which is a documented substitution hazard.
    double rds_on_vgs = kNaN();
    double vgs_max = kNaN();       // absolute gate-source rating
    // v22 (owner 2026-11-14, operating-point loss ranking) — the datasheet values the buck
    // switch loss terms are computed from, NaN / empty when the record does not state them
    // (the term is then UNVERIFIED, never estimated). Qgs / Qgd: electrical.gateSourceCharge /
    // gateDrainCharge (C; the schema carries the whole Qgs, no Qgs2). qg_vgs: the Vgs the
    // stated Qg is specified at (electrical.totalGateChargeVgs).
    double qgs = kNaN(), qgd = kNaN(), qg_vgs = kNaN();
    // The loss terms read the Coss(Vds), Rds(on)(Tj) and gate-charge curves below
    // (coss_curve, rds_on_tj_curve, qg_curve: one set of curve fields, with the conditions
    // each record states — MosfetLoss.hpp reads the Vgs / Vds a curve was taken at from them).
    // v22 (owner 2026-11-14) — the record's distributor unit-cost quotes, as a compact JSON
    // array [{distributor, unitCost, currency, moq?}] ("" when none). PEAS distributorInfo
    // carries ONE unit `cost` per distributor and no price breaks, so a price AT a quantity
    // is never on record; a cost <= 0 is not a price and is not kept (the tiers, when the
    // record states them, are price_breaks below).
    std::string price_quotes;
    // v29 (owner 2026-12-07, PEAS distributorInfo.priceBreaks[]): the record's quantity price
    // tiers as a compact JSON array, one entry per distributor entry stating them:
    // [{distributor, reference?, tiers: [{quantity, unitPrice, currency}]}], tiers ascending in
    // quantity ("" when none). The price at a quantity is read from them by PriceBreaks.hpp
    // (the tier with the largest quantity <= the one asked; below the first tier is a typed
    // outcome, never the first price).
    std::string price_breaks;
    std::string qualification;     // AEC-Q101 etc., when the datasheet states it
    double rth_ja = kNaN(), rth_jc = kNaN(), tj_max = kNaN();
    // v27 (ABT #2845): W — electrical.powerDissipation, the continuous dissipation rating as the
    // record states it (10,287 of 14,255 MOSFET records). NaN = not stated. TK9Q65W (80 W IPAK)
    // took 7.1 W SOT-223 parts as 'upgrade' because no row carried it.
    double power_dissipation = kNaN();
    // Body-diode reverse recovery (ABT #3133 / #3250): electrical.reverseRecoveryCharge (C) and
    // reverseRecoveryTime (s), as the record states them (2,022 / 1,616 of 14,354 records). 0 is
    // a STATED value (GaN HEMTs print Qrr = 0: no minority-carrier diode), so absence is NaN,
    // never 0. Shard format v27 (lead 2026-12-08: a new row field does not bump the version).
    // trr: since SAS 1573f57 (Alf ruling 218) a dimensionWithTolerance, resolved with
    // PEAS::resolve_dimensional_values preferring the printed MAXIMUM (maximum -> nominal ->
    // minimum; proposal Q4: the filter and the cross-reference compare limits).
    double qrr = kNaN(), trr = kNaN();
    std::string technology;   // Si / SiC / GaN (part.technology)
    // part.subType: nChannel / pChannel (or powerBlock, or "" when the record names none).
    // The ratings above are magnitudes for both channels, so without this a P-channel part
    // is indistinguishable from an N-channel one of the same ratings.
    std::string channel;
    // part.dieConfiguration ('dual' / 'complementary'; 'single' when stated), "" when the
    // record states none — by the schema that is one die, but it is carried as unstated so
    // the ranker grades it the way the diode rule does. A multi-die record has no package
    // electrical block (SAS mosfet.json: `dies` INSTEAD of `electrical`); the row is read
    // from its dies only when every die states the same electrical block (v22).
    std::string die_configuration;
    // part.internalConnection of a multi-die record ('halfBridge' / 'independent' /
    // 'commonDrain' ...), "" when unstated; graded like the diode one (owner 2026-11-13, V2).
    std::string internal_connection;
    // v23 (owner 2026-11-15): the measured curves live in the family's curve shard
    // (<family>.curves.kidx), not in the base shard; see MosfetCurveSet and CurveSlot.
    CurveSlot<MosfetCurveSet> curves;
    bool is_production = false;
    bool datasheet_usable = false;  // !_datasheet_unusable(datasheetUrl), precomputed at index time
    // v34 (ABT #4046): what electrical.ambientRatings states and the fields above leave out, for
    // the notes only: neither is ever a stand-in for a case-referred or a continuous rating.
    //  * id_transient_*: the time-limited |I_D| [A] of a record whose ONLY drain-current ratings
    //    are transient (123 records), at ambient id_transient_ta [degC], for id_transient_s [s].
    //  * pd_ambient_*: the P_D [W] of a record that states no powerDissipation but an ambient one
    //    (967 records), at pd_ambient_ta [degC]. A continuous rating is read before a transient
    //    one; pd_ambient_limit_s is the time limit [s] of a transient one, NaN = none.
    // One figure each: the longest duration, the ambient temperature nearest 25 degC (the hotter
    // on a tie), full gate drive, the smallest over the mountings. NaN = not stated.
    double id_transient_ta = kNaN(), id_transient_a = kNaN(), id_transient_s = kNaN();
    double pd_ambient_ta = kNaN(), pd_ambient_w = kNaN(), pd_ambient_limit_s = kNaN();
    // v34 (ABT #4127): |electrical.pulsedDrainCurrent| [A]. An upper bound on what the part
    // carries, never a stand-in for id_continuous: read by the cross-reference only when a
    // substitute states no continuous rating. NaN = not stated.
    double id_pulsed = kNaN();
    // v34 (ABT #4125): the Vds rating [V] the record states only on retracted provenance, moved
    // here when vds_rated is left unstated (unstate_retracted_ratings). For the note that names
    // it; never compared and never a rating. NaN = none withdrawn.
    double vds_withdrawn = kNaN();
    // v34 (ABT #4196): the case-referred |I_D| [A] the record states beside or instead of the
    // 25 degC one, as IgbtRow::ic_points_tc / ic_points_a: two parallel arrays sorted by case
    // temperature [degC], filled when SAS continuousDrainCurrent is the points form (its
    // continuousDrainCurrentAt100C, when stated too, is the 100 degC point), empty for a bare
    // number. id_100c is continuousDrainCurrentAt100C beside a bare number: the
    // cross-reference reads it only against a record in the points form. NaN = not stated.
    std::vector<double> id_points_tc, id_points_a;
    double id_100c = kNaN();
    // v35 (Alf 2026-12-29, ABT #4247): what the losses of a waveform need beside the fields above
    // (WaveformLoss.hpp), NaN when not stated. electrical.internalGateResistance [ohm],
    // gateThresholdVoltage and gatePlateauVoltage [V], bodyDiodeForwardVoltage [V], each resolved
    // with PEAS::resolve_dimensional_values (nominal, or the middle of a stated range): a loss is
    // of a typical part, where vgs_threshold_max above is a limit. qrr_didt: the current slope
    // [A/s] at which reverseRecoveryCharge was measured
    // (reverseRecoveryTestConditions.currentSlope); the charge depends on it. Magnitudes for a
    // P-channel part.
    double gate_resistance = kNaN(), vgs_threshold = kNaN(), vgs_plateau = kNaN(), vsd = kNaN(), qrr_didt = kNaN();
    // v36 (Alf 2026-12-30): the forward current [A] of that same test
    // (reverseRecoveryTestConditions.forwardCurrent), above which the charge is larger than stated.
    double qrr_current = kNaN();
    // v37 (ABT #2453): the P-channel transistor of a complementary package, a full row of the same
    // part; this row is then the N-channel one. Null for every other part. Never nested.
    std::shared_ptr<const MosfetRow> other_die;
    bool second_of_pair = false;  // this row is some row's other_die (not stored: set on reading)
    bool complementary_pair() const { return other_die != nullptr || second_of_pair; }
    // Python evidence tier: no stated (positive) Qg OR datasheet unusable. Written as
    // `!(qg_total > 0)` so an absent (NaN) Qg counts as incomplete — `qg_total <= 0` is false
    // for NaN.
    bool evidence_incomplete() const { return !(qg_total > 0.0) || !datasheet_usable; }
    bool no_thermal() const { return !present(rth_ja) || !present(tj_max); }
};

struct DiodeRow : RowBase {
    // NaN by default (owner 2026-11-15, no defaults); the extractor sets each one it reads.
    double vrrm_rated = kNaN(), if_avg_rated = kNaN(), vf_typ = kNaN();
    // v34 (ABT #4125): as MosfetRow::vds_withdrawn, for vrrm_rated [V]. Never set for a zener,
    // whose vrrm_rated is its Vz.
    double vrrm_withdrawn = kNaN();
    // NOT 0. Most of the catalogue publishes no reverse recovery at all — 15,165 of the
    // 17,888 diode records state neither, and only 719 state a charge — and writing 0 for
    // "not stated" is an in-band sentinel: it is the ideal diode, and the same bits the
    // 260 records that genuinely state Qrr = 0 produce. The browse row read "qrr": 0,
    // "trr": 0 beside null for every other absent field on the same row (ABT #489), and
    // 0-for-missing makes a recovery gate compare 0 against 0 and pass silently. Absence
    // travels as NaN, which browse renders as null, numeric filters exclude and the
    // lowest_qrr tiebreaker sorts LAST instead of rewarding as the best part in the
    // catalogue (the treatment vf_typ above already gets). A STATED 0 is kept as 0: on a
    // Schottky/SiC there is no minority charge to recover, which is a measurement, not a
    // gap. trr is a dimensionWithTolerance since SAS 1573f57 (Alf ruling 218), resolved like
    // MosfetRow::trr: the printed maximum when stated, else the nominal.
    double qrr = kNaN(), trr = kNaN();
    // V — the two ends of electrical.breakdownVoltage, and the +/- grade they define
    // (a FRACTION, as ResistorRow::tolerance is). For a zener the WINDOW is the part:
    // an A-grade BZX84-A3V6-Q guarantees 3.56-3.64 V (1.11 %) where the B grade of the
    // same 3.6 V nominal guarantees 3.42-3.78 V (5 %), and one does not stand in for the
    // other in a reference or a clamp. 3,728 of the 8,274 catalogue zeners state a band
    // (plus 137 TVS), and vrrm_rated above keeps only the resolved NOMINAL, so the band
    // reached nothing: a nominal-only candidate was reported "vrrm: pass" against a
    // 1.11 % original with no mention of the grade anywhere (ABT #488). Absent stays NaN
    // — a missing bound is unknown, never a zero-width window.
    double vz_min = kNaN(), vz_max = kNaN(), vz_tolerance = kNaN();
    // W — electrical.powerDissipation, the continuous dissipation rating. Every catalogue
    // zener states one (13,881 of 13,881), and it was never carried, so a 0.3 W SOD-323
    // zener came back drop_in for a 0.5 W original (Qarlos 2026-11-08). NaN when the
    // record does not state it; never a "typical" value.
    double power_dissipation = kNaN();
    double rth_ja = kNaN(), rth_jc = kNaN(), tj_max = kNaN();
    std::string technology;   // part.subType (schottky / fastRecovery / ...)
    // part.dieConfiguration ('single' / 'dual' / 'array') and part.internalConnection
    // ('commonCathode' / 'commonAnode' / 'series' / 'independent'), verbatim; empty = the
    // record does not state it. They fix the BASIS of every electrical value: SAS
    // diode.json defines electrical.* of a 'dual' package as PER DIODE (per leg), never the
    // package total. Not carried, a 2 x 10 A VFT2060C (forwardCurrent 10, per leg) was held
    // against MBRF1560CT's 15 A — a record stating no die configuration, whose 15 A is the
    // vendor table's whole-device figure (7.5 A per leg) — and graded if_avg 'pass'
    // (Qarlos 2026-11-08, run 4 seed 20292785). Never inferred from the MPN.
    std::string die_configuration, internal_connection;
    // v22 (SAS bcc7a93): how many diodes the package holds, as the record states it —
    // electrical.numberOfElements for a package of identical diodes (the electrical block
    // then describes ONE of them), else the length of datasheetInfo.dies[] when the record
    // describes its diodes one by one. NaN = not stated; never inferred from the pin count,
    // the MPN or the configuration (the ranker reads a stated 'dual' / 'single' as 2 / 1,
    // which is how SAS defines them).
    double number_of_elements = kNaN();
    // v23 (owner 2026-11-15): the measured curves live in the family's curve shard
    // (<family>.curves.kidx), not in the base shard; see DiodeCurveSet and CurveSlot.
    CurveSlot<DiodeCurveSet> curves;
    // Transient-suppression specs (tvs / esd). These, not Vrrm, are what a protection diode
    // IS: the surge it absorbs, the level it clamps to, the capacitance it loads the line
    // with. None was carried, so a 400 W SMAJ came back an 'upgrade' for a 15 kW 15KP and a
    // 90 pF part 'recommended' for a 1.2 pF one (ABT #2036, #2040, #2041, #2048-#2051).
    // NaN when the record does not state the value. A surge rating is only meaningful at the
    // impulse it was measured with (10/1000 vs 8/20 differ several-fold), so each carries the
    // record's stated waveform; empty = not stated, never assumed.
    double clamping_voltage = kNaN(), clamping_current = kNaN();
    double peak_pulse_power = kNaN(), peak_pulse_current = kNaN();
    double junction_capacitance = kNaN();
    // The reverse voltage the junction capacitance is stated AT (electrical.
    // junctionCapacitanceVr, V). Cj falls steeply with reverse bias, so 250 pF at 1 V and
    // 170 pF at 48 V say nothing about which part loads the line more: PMEG6020EPAF against
    // MBRS2560T3G was graded 'pass' on exactly that pair (Qarlos r8, seed 22774605). NaN =
    // not stated; 0 V is a real basis (Cj at zero bias), never read as absent. v21.
    double junction_capacitance_vr = kNaN();
    // The forward current the forward voltage is stated AT (electrical.forwardVoltageAt, A;
    // 7,010 of 50,987 records in TAS 6bd04c7). Vf rises with current, so 0.5 V at 1.5 A and
    // 0.5 V at 3 A are not the same part (owner 2026-11-13, Y5). NaN = not stated. v22.
    double vf_test_current = kNaN();
    // v22 (owner 2026-11-14, operating-point loss) — electrical.reverseLeakageCurrent (A), NaN
    // when not stated. SAS states neither the reverse voltage nor the temperature it is
    // specified at, so the loss term names both as not stated.
    double reverse_leakage = kNaN();
    // v22 (owner 2026-11-14, price) — the record's distributor unit-cost quotes, as on
    // MosfetRow::price_quotes ("" when none).
    std::string price_quotes;
    // v29 (owner 2026-12-07, PEAS distributorInfo.priceBreaks[]): the record's quantity price
    // tiers as a compact JSON array, one entry per distributor entry stating them:
    // [{distributor, reference?, tiers: [{quantity, unitPrice, currency}]}], tiers ascending in
    // quantity ("" when none). The price at a quantity is read from them by PriceBreaks.hpp
    // (the tier with the largest quantity <= the one asked; below the first tier is a typed
    // outcome, never the first price).
    std::string price_breaks;
    std::string clamping_waveform, peak_pulse_power_waveform, peak_pulse_current_waveform;
    // part.qualification verbatim ("Automotive (AEC-Q101)", 5,352 of 47,193 diode records);
    // empty = the record states none. Not carried, an AEC-Q101 original (ROHM
    // RB168VYM150FHTR) was swapped for non-automotive Schottkys with no caveat (Qarlos
    // 2026-11-09, seed 21308399). v20.
    std::string qualification;
    // electrical.polarity of a TVS / ESD record, verbatim: "unidirectional" or "bidirectional";
    // "" = the record does not state it (SAS: "never inferred from a part-number suffix",
    // absent = not stated). Not carried, SMF4L16AH and TESDS5V0A, whose records state
    // "unidirectional", came back with a polarity "stated by neither record" (Qarlos r32,
    // seeds 35132627 / 35237356). 7,027 of 50,987 diode records state it (TAS 33069cb), 1,943
    // of them in no decoded part-number series; none contradicts its part-number decode.
    // v25 (not shipped yet, so no version bump).
    std::string tvs_polarity;
    // electrical.zenerTestCurrent (A): the current the zener voltage (breakdownVoltage) is
    // specified AT. NaN = not stated; never a "typical" 5 mA. Two zeners' Vz are compared as
    // stated only on a common test current (owner 2026-11-21, C3). v25, no version bump.
    double vz_test_current = kNaN();
    // v26 (owner 2026-11-29, ABT #2609): electrical.surgeCurrent (A), the non-repetitive peak
    // forward surge current I_FSM — what survives power-up inrush, hot-plug into a bulk
    // capacitor or a fault. Not carried, onsemi NSR1020MW2T1G (5 A) came back an 'upgrade' for
    // Central CMSH1-20M (30 A). 12,929 of 50,987 diode records state it; SAS states no waveform
    // or duration for it (no basis field exists), so two stated values are compared as stated.
    // NaN = not stated; never 0 and never a "typical" value.
    double surge_current = kNaN();
    // v27 (owner 2026-12-03, ABT #2768; SAS fc2d13a electrical.rectifiedOutputCurrent): a BRIDGE
    // rectifier's (part.internalConnection 'bridge') maximum average rectified OUTPUT current, A,
    // as the datasheet prints it — a package value, never per diode. It is the bridge's current
    // rating and is compared bridge-vs-bridge only; it is never copied into if_avg_rated (the
    // per-diode I_F(AV)) nor divided by the diode count. NaN = not stated; never 0.
    double rectified_output_current = kNaN();
    // v27 (ABT #2855; SAS electrical.esdVoltageContact / esdVoltageAir): the IEC 61000-4-2
    // contact and air discharge withstand ratings, V, as stated (1,099 / 558 of the diode
    // records, all esd / tvs). Littelfuse AQ3400-02UTG (30 kV / 30 kV) took substitutes with no
    // word about its ESD rating because no row carried it. NaN = not stated; never 0.
    double esd_voltage_contact = kNaN();
    double esd_voltage_air = kNaN();
    bool is_production = false;
    bool no_thermal() const { return !present(rth_ja) || !present(tj_max); }
};

// Construction of a capacitor's terminations, CAS part.termination (Alf 2026-12-21, CAS 5b7557c;
// ABT #2783). Unstated is its own value, never read as Standard. A string other than the schema's
// two is a data error (the extractor throws).
enum class CapacitorTermination : uint32_t {
    Unstated = 0,
    Standard = 1,
    Flexible = 2,
};
inline constexpr uint32_t kCapacitorTerminationMax =
    static_cast<uint32_t>(CapacitorTermination::Flexible);

// The schema's enum string for a stated termination; throws for Unstated (there is no string).
inline const char* capacitor_termination_name(CapacitorTermination t) {
    switch (t) {
        case CapacitorTermination::Standard: return "standard";
        case CapacitorTermination::Flexible: return "flexible";
        case CapacitorTermination::Unstated: break;
    }
    throw std::logic_error("capacitor_termination_name: the termination is not stated");
}

// The termination a schema enum string names; nullopt for any other string (the caller throws).
inline std::optional<CapacitorTermination> capacitor_termination_from(const std::string& s) {
    for (uint32_t i = 1; i <= kCapacitorTerminationMax; ++i)
        if (s == capacitor_termination_name(static_cast<CapacitorTermination>(i)))
            return static_cast<CapacitorTermination>(i);
    return std::nullopt;
}

struct CapacitorRow : RowBase {
    double capacitance = kNaN();  // NaN by default (owner 2026-11-15); the extractor requires it
    // DC rating. ABSENT (NaN) on a part rated for AC only (line-safety X/Y and AC film
    // capacitors), which then carries v_rated_ac instead; every indexed row has one of the two.
    double v_rated = kNaN();
    double v_rated_ac = kNaN();  // electrical.voltageRatedAcMax
    // NOT 0. Most of the catalogue does not publish these — 204,060 records carry no ESR
    // and 218,775 no ripple current — and writing 0.0 for "not stated" is an in-band
    // sentinel: nothing downstream can tell an absent value from a real one, because they
    // are the same bits. A 0 ohm ESR is also physically impossible, and it sorted every
    // part with NO data above the genuinely low-ESR parts a user was looking for
    // (ABT #455). Absence travels as NaN, which browse renders as null and numeric
    // filters exclude.
    double ripple_current_rms = kNaN(), esr = kNaN();
    double rth = kNaN();
    std::string technology;      // part.technology (ceramic-class-2, film-…)
    std::string dielectric_code; // part.dielectricCode (X7R / C0G / X5R …)
    // manufacturerInfo.family, else part.series. Carried for ONE reason: it is the
    // only place an IEC 60384-14 line-safety approval appears anywhere in a TAS
    // capacitor record — the schema has no safety-class field (ABT #677) — and the
    // vendors write it into the series NAME ("MKP-X1 R", "MKP-X2", "MKP-Y2",
    // "R47 X1 440 VAC"). 4,227 of the 253,830 capacitor records name a class this
    // way. Dropping the string left the cross-reference with nothing but voltages to
    // compare, and it graded six X2 parts 'drop_in' upgrades for an X1 mains
    // capacitor (ABT #557).
    std::string family;
    // v20: the IEC 60384-14 safety class as the record STATES it (CAS part.safetyClass.class:
    // x1 / x2 / y1 / y2 / y4 / x1y2 / x1y1 / none), verbatim. "" = the record states no class
    // (field absent or null) — unknown, never "none". The schema gained this field after
    // ABT #677; before v20 Kelvin read only the series name, so a Vishay F339 X2 part whose
    // record says safetyClass x2 and names no series took non-safety DC film capacitors as
    // 'recommended' (Qarlos 2026-11-09, seed 20784754).
    std::string safety_class;
    // ESR without its measurement frequency is not comparable — a 120 Hz figure
    // and a 100 kHz figure differ severalfold on the same part.
    double esr_frequency = kNaN();
    // v22 (owner 2026-11-14): esr / esr_frequency were NOT stated by the record but read by
    // Kelvin off its ESR curve at 100 kHz (Views.cpp, ABT #2031). The 100 kHz is then not a
    // rating frequency the record states, so the useful band of the impedance-type curves
    // starts at 1 MHz for it (CrossRef.hpp useful_band).
    bool esr_from_curve = false;
    // v20: the frequency ripple_current_rms is stated AT (CAS electrical.rippleCurrentFrequency,
    // Hz). NaN = not stated. A 100 Hz and a 20 kHz ripple rating of the same can differ by
    // 40 % or more, so the cross-reference compares the two ratings only on a common basis
    // (Qarlos 2026-11-09, seed 20365838).
    double ripple_current_frequency = kNaN();
    // v22 (no bump; not yet deployed): the temperature ripple_current_rms is stated AT (CAS
    // electrical.rippleCurrentTemperature, degC). NaN = not stated. An 85 degC and a 105 degC
    // rating of the same can differ severalfold, so they are compared only on a common basis
    // (Qarlos r26 32304944: 600MXH270MEFCSN35X50 1.67 A @ 105 degC passed against
    // B43541A8277M060 2.25 A @ 85 degC).
    double ripple_current_temperature = kNaN();
    // v20: the capacitance band the record GUARANTEES (CAS electrical.capacitance.minimum /
    // .maximum, farads), kept in farads exactly as stated. NaN (both) unless the record states
    // both ends and they bracket the nominal with a non-zero width. A small part's tolerance
    // is absolute (+/-0.05 pF on 0.3 pF), a larger one's is a percentage; the record states
    // only the two ends, so the band travels as farads and is compared as farads (Qarlos
    // 2026-11-09: a +/-5 % C0G took the same grade as a +/-1 % original, seed 20365838).
    double capacitance_min = kNaN();
    double capacitance_max = kNaN();
    // v20: the leaded body's form, from mechanical.shape.shapeType: "axial" (a shapeType
    // naming "axial") or "radial" (one naming "radial"); "" when the record says neither.
    // Axial vs radial is a different land pattern (lead exit at the two ends of the body vs
    // both leads on one face), so the cross-reference compares it as land identity (Qarlos
    // 2026-11-09, seeds 21517857 / 20994212).
    std::string lead_form;
    // ABT #3339 / #3406: the terminal form the record states, from mechanical.shape.assembly and
    // shapeType together. Both a snap-in can and a wire-leaded one are assembly class "leaded"
    // and shape "radial", but their terminals and holes are not the same. The assembly alone does
    // not tell: 6,084 electrolytics state assembly THT with a shapeType "Snap-in". NotStated when
    // the two slots name none of the three, or name two different ones.
    TerminalForm terminal_form = TerminalForm::NotStated;
    // ABT #3392: the automotive qualification the record states, one of the fixed values
    // "AEC-Q200", "Automotive" (a market label naming no AEC-Q qualification) and
    // "Non-automotive" (a stated general / mobile application), or "" = not stated, never
    // "commercial". It is mapped once, at extraction, from datasheetInfo.application, the exact
    // "AEC-Q200" entry of part.safetyClass.approvals and part.qualification (ABT #3760).
    // Samsung CL31E155KOH6PNE ("Automotive, AEC-Q200") took KEMET C1206C155K3NAC7800 as a
    // drop_in with no automotive-grade word.
    std::string qualification;
    // v20: the qualified reliability level the record states (PEAS qualifiedReliability on
    // part: specification, the failure-rate grade letter as the specification letters it,
    // and the failure rate in 1/s). "" / NaN when not stated. A MIL-PRF-55681 grade S part
    // replaced by a commercial one is not a drop-in, which nothing compared before (Qarlos
    // 2026-11-09, seed 20365838).
    std::string qualified_spec;
    std::string qualified_grade;
    double qualified_failure_rate = kNaN();
    // Equivalent series INDUCTANCE, from the record's equivalent circuit
    // (CAS modelParams.ls). The one number a layout cannot supply and a
    // package name cannot stand in for: within a single 0402 the real spread
    // is 120 to 1392 pH, so "0402 -> 0.4 nH" is not an approximation of it.
    // Faraday resonates every decoupling capacitor on this (ABT #1122).
    double esl = kNaN();
    double temp_min_c = kNaN();
    double temp_max_c = kNaN();
    // The body height's stated MAXIMUM (m), from the same drawing field height_m resolves
    // (mechanical[.dimensions].height.maximum). NaN = not stated; never a nominal or a table
    // value. A tantalum height read from a case designation is a maximum and is compared
    // against this (owner 2026-11-21, C8). v25, no version bump.
    double height_max = kNaN();
    // v26 (ABT #2676): the rated endurance, CAS / PEAS lifetime.lifetimeEndurance (h): "rated
    // endurance life in hours at rated conditions (voltage, temperature)". CAS has no field for
    // the temperature it is rated at; the rated temperature the record states is its upper
    // category temperature (temp_max_c), the basis the cross-reference compares it on. Not
    // carried, Vishay 259 PHM-SI (3000 h) came back 'equivalent' for Cornell Dubilier
    // 381EL681M250A032 (7000 h). 72,502 of the capacitor records state a positive figure
    // (29,414 more state 0, which is no rating), 2026-11-30. NaN = not stated; never 0.
    double lifetime_endurance = kNaN();
    bool is_production = false;
    // v23 (owner 2026-11-15): the measured curves live in the family's curve shard
    // (<family>.curves.kidx), not in the base shard; see CapacitorCurveSet and CurveSlot.
    CurveSlot<CapacitorCurveSet> curves;
    // v22 (owner 2026-11-14, capacitor operating-point selector) — the record's distributor
    // unit-cost quotes as a compact JSON array [{distributor, unitCost, currency, moq?}] ("" when
    // none), read as MosfetRow::price_quotes is: one unit cost per distributor, no price breaks,
    // a cost <= 0 is not a price.
    std::string price_quotes;
    // v29 (owner 2026-12-07, PEAS distributorInfo.priceBreaks[]): the record's quantity price
    // tiers as a compact JSON array, one entry per distributor entry stating them:
    // [{distributor, reference?, tiers: [{quantity, unitPrice, currency}]}], tiers ascending in
    // quantity ("" when none). The price at a quantity is read from them by PriceBreaks.hpp
    // (the tier with the largest quantity <= the one asked; below the first tier is a typed
    // outcome, never the first price).
    std::string price_breaks;
    // v22 (owner 2026-11-14, capacitor operating-point selector) — the dissipation factor
    // tan(delta) the record states (CAS electrical.dissipationFactor, a fraction) and the
    // frequency it is stated AT (electrical.dissipationFactorFrequency, Hz). NaN = not stated;
    // the frequency is kept only alongside a stated factor. Never inferred from the series.
    double dissipation_factor = kNaN();
    double dissipation_factor_frequency = kNaN();
    // v32 (Alf ruling 193, 2026-12-20): the record states the factor as a dimensionWithTolerance,
    // and `dissipation_factor` is its resolve_dimensional_values value. True when only a maximum
    // is stated, the limit a maker prints ("tan delta <= 0.10", a class-1 "Q >= 1000"): an upper
    // bound, not a typical value (ruling 189). False for a nominal (or a minimum/maximum pair).
    bool dissipation_factor_is_maximum = false;
    // The termination construction the record states (CAS part.termination; ABT #2783). Next
    // shard format after v33.
    CapacitorTermination termination = CapacitorTermination::Unstated;
    bool no_thermal() const { return !present(rth); }
};

struct ResistorRow : RowBase {
    // NaN = not stated, never 0 (owner 2026-11-15). The extractor requires resistance and
    // leaves tolerance / power_rating NaN when the record states none (or a non-positive one).
    double resistance = kNaN(), tolerance = kNaN(), power_rating = kNaN();
    // manufacturerInfo.family, else part.series — the ONLY device-class evidence a RAS
    // resistor record carries (the schema has no element- or terminal-count field). A chip
    // resistor ARRAY ("Chip Resistor Array", "Chip Resistor Networks", YAGEO YC/TC) is N
    // isolated elements and 2N terminals in a body whose OUTLINE is an ordinary chip size,
    // rated per element. Dropping the string left the cross-reference judging a 4-element
    // array by body size alone and grading discrete two-terminal chips as drop-ins for it
    // (ABT #481).
    std::string family;
    bool is_production = false;  // not filtered on today, carried for completeness/evidence
    // The temperature the power rating is stated AT (electrical.powerRatingTemperature, degC)
    // and the derating curve the record states (factors.powerDerating: amplitude, as a
    // fraction of power_rating, at each temperature). NaN / empty = not on record. A 0.05 W
    // rating at 125 degC and a 0.1 W rating at 70 degC that derates to zero at 125 degC are
    // not comparable as 0.05 vs 0.1, so the cross-reference compares the power each part
    // delivers at the ORIGINAL's rating temperature (v18).
    double power_rating_temperature = kNaN();
    std::vector<double> derating_temperature;
    std::vector<double> derating_amplitude;
    // v19 (Qarlos 2026-11-08, seeds 20269028-20300704). All carried exactly as the record
    // states them; absent = "" / NaN, never a typical value.
    //   technology: part.technology, the RAS resistive-element enum (thinFilm, thickFilm,
    //     metalFilm, wirewound, metalFoil, currentSenseShunt, ...). Required by the schema.
    //   tcr: electrical.temperatureCoefficient, ppm/K as stated (signed).
    //   temp_min_c / temp_max_c: thermal.operatingTemperature, degC.
    //   current_sense / pulse_withstanding: the FUNCTION the record states, from its
    //     technology (currentSenseShunt) or its own class text (manufacturerInfo.family,
    //     part.series, part.description): "Current Sensing Resistors ...", "Anti-Surge ...",
    //     "Anti Pulse Chip Resistors". Never from the MPN. See resistor_function_class.
    std::string technology;
    double tcr = kNaN();
    double temp_min_c = kNaN();
    double temp_max_c = kNaN();
    bool current_sense = false;
    bool pulse_withstanding = false;
    // electrical.maxVoltage, the maximum continuous working voltage (RAS), in V. NaN = not
    // stated. Not carried, a KOA HV73V 800 V high-voltage chip took 200 V general-purpose
    // chips with no voltage verdict at all (Qarlos r10 seed 23612437; r8 seed 22565147: a
    // 500 V CMF60). v21.
    double max_voltage = kNaN();
    // v22 (RAS 3ba21f6 / 66a3d72): the network structure the record states. Absent = "" /
    // NaN, never inferred from the MPN, the family string or the case.
    //   number_of_elements: electrical.numberOfElements (a network of identical elements;
    //     the electrical block is then per element), else the length of
    //     datasheetInfo.elements[] (a network read from its elements, see extract_resistor).
    //   internal_connection: part.internalConnection — isolated / bussed / centerCommon /
    //     diagonalCommon, verbatim.
    double number_of_elements = kNaN();
    std::string internal_connection;
    // electrical.maxOverloadVoltage (RAS), the maximum short-pulse / overload voltage, in V.
    // NaN = not stated, never derived from max_voltage or from P x R. Compared as stated, beside
    // the working-voltage rule (ABT #3737, Qarlos r48 #63: an 800 V high-voltage chip took
    // 200 V general-purpose parts as drop-ins on min(Vmax, sqrt(P x R)) alone). Shard format
    // v33.
    double max_overload_voltage = kNaN();
    // The automotive qualification the record states (RAS part.qualification; ABT #3327), mapped
    // once at extraction to "AEC-Q200" or "Automotive" (a market label naming no AEC-Q
    // qualification), as CapacitorRow::qualification. "" = not stated, never "commercial". Next
    // shard format after v33.
    std::string qualification;
};

struct IgbtRow : RowBase {
    // NaN = not stated, never 0 (owner 2026-11-15). Vces / Ic are required by the extractor;
    // vce_sat stays NaN when the record states no collectorEmitterSaturation.
    double vces_rated = kNaN(), ic_continuous = kNaN(), vce_sat = kNaN();
    double rth_jc = kNaN(), tj_max = kNaN();
    // A — the collector current Vce(sat) is stated at (electrical.collectorEmitterSaturationIc);
    // NaN when unstated. v24: the cross-reference compares two Vce(sat) only at one current.
    double vce_sat_ic = kNaN();
    // J — the turn-off energy Eoff (electrical.turnOffEnergy; v27, owner 2026-12-05, ABT
    // #2958). NaN when unstated. SAS states no test conditions (Vce, Ic, Rg, Tj) for it, so
    // none is carried.
    double eoff = kNaN();
    // s — the short-circuit withstand time (electrical.shortCircuitTime; ABT #3285). NaN when
    // unstated. SAS states no test conditions (Vce, Vge, Tj) for it, so none is carried.
    double short_circuit_time = kNaN();
    std::string technology;  // Si / SiC (part.technology)
    bool is_production = false;
    // v29 (Alf 2026-12-08, ABT #3183): every continuous collector current the record states
    // with its case temperature, when it states the SAS points form ({value, temperature}),
    // as two parallel arrays sorted by temperature [degC] / [A]. Empty for a bare number (that
    // is the 25 degC rating alone, ic_continuous). The cross-reference compares Ic at the
    // highest case temperature both records state.
    std::vector<double> ic_points_tc, ic_points_a;
    // Next format after v30 (rule R7, Alf 2026-12-15; ABT #3089): SAS igbt.json
    // part.antiParallelDiode (SAS 89b88be), a built-in diode across collector and emitter (a
    // co-packed die or a reverse-conducting IGBT's monolithic diode). `anti_parallel_diode_stated`
    // is false when the record states neither: unknown, never "no diode".
    bool anti_parallel_diode = false;
    bool anti_parallel_diode_stated = false;
    // Next format after v33 (ABT #4011): the maximum gate-emitter voltage [V]
    // (electrical.gateEmitterVoltageMax), the total gate charge [C] (electrical.totalGateCharge)
    // and the turn-on energy Eon [J] (electrical.turnOnEnergy). NaN when unstated. SAS states no
    // test conditions for the last two, so none is carried.
    double gate_voltage_max = kNaN();
    double qg = kNaN();
    double eon = kNaN();
    // Next format after v33 (ABT #3245): SAS part.isolatedPackage, a mounting tab / backside
    // isolated from the collector. `isolated_package_stated` is false when the record states
    // neither: unknown, never "not isolated", and never read from the case name.
    bool isolated_package = false;
    bool isolated_package_stated = false;
    // V RMS for 1 minute (part.isolationVoltage), tab to terminals. NaN when unstated.
    double isolation_voltage = kNaN();
    // Next format after v33 (ABT #3641): V, the voltage the built-in collector-gate clamp of an
    // ignition IGBT limits the collector to (electrical.collectorEmitterClampVoltage). NaN when
    // the record states no clamp: unknown, never "unclamped".
    double clamp_voltage = kNaN();
    bool no_thermal() const { return !present(tj_max); }
};

// v34 (ABT #3739): the thermal condition a power rating is stated at, SAS bjt.json
// electrical.powerDissipationBasis: a 20 W at Tc and a 1.35 W at Ta are different ratings.
// Unstated is its own value, never read as a basis. A string other than the schema's three is a
// data error (the extractor throws).
enum class PowerBasis : uint32_t { Unstated = 0, Case = 1, Ambient = 2, Board = 3 };
inline constexpr uint32_t kPowerBasisMax = static_cast<uint32_t>(PowerBasis::Board);

// The schema's enum string for a stated basis; throws for Unstated (there is no string).
inline const char* power_basis_name(PowerBasis b) {
    switch (b) {
        case PowerBasis::Case: return "case";
        case PowerBasis::Ambient: return "ambient";
        case PowerBasis::Board: return "board";
        case PowerBasis::Unstated: break;
    }
    throw std::logic_error("power_basis_name: the power rating's basis is not stated");
}

// The basis a schema enum string names; nullopt for any other string (the caller throws).
inline std::optional<PowerBasis> power_basis_from(const std::string& s) {
    for (uint32_t i = 1; i <= kPowerBasisMax; ++i)
        if (s == power_basis_name(static_cast<PowerBasis>(i))) return static_cast<PowerBasis>(i);
    return std::nullopt;
}

struct BjtRow : RowBase {
    // NaN = not stated (owner 2026-11-15): a 0 default showed a missing hFE or Pd as "0" in
    // browse rows and on cards. Vceo and Ic are required by the extractor, so always set.
    double vceo_rated = kNaN(), ic_continuous = kNaN(), hfe_min = kNaN(), power_dissipation = kNaN();
    double tj_max = kNaN();
    std::string technology;
    std::string polarity;  // part.subType: npn / pnp; ratings above are magnitudes for both
    double transition_frequency = kNaN();  // Hz — electrical.transitionFrequency (fT); v24
    // V — electrical.saturationVoltage (v24), with the collector current it is stated at
    // (electrical.saturationVoltageIc, SAS dd9d6e2) and the current hFE is stated at
    // (electrical.dcCurrentGainIc; carried, not graded yet). NaN when unstated.
    double vce_sat = kNaN();
    double vce_sat_ic = kNaN();
    double hfe_ic = kNaN();
    // v25 (ABT #2445): the built-in bias resistors of a pre-biased ("digital", BRT / RET)
    // transistor, SAS bjt.json electrical.biasResistors. Its presence is what marks the part as
    // pre-biased (no separate flag in the schema), so `prebiased` is a stated fact either way:
    // false = a plain BJT. Ohm, resolved with PEAS::resolve_dimensional_values.
    //   bias_r1      R1 (baseResistance, the series base resistor). NaN when the block states
    //                none: the schema says nothing about an omitted R1, so it is unknown,
    //                never 0 (an R2-only type such as DDTA114G states only R2).
    //   bias_r2      R2 (baseEmitterResistance). NaN when omitted.
    //   bias_r2_open the schema's meaning of an omitted R2 on a pre-biased part: R2 is OPEN
    //                (R1-only types such as PDTC114T), a stated fact, not an unknown. A
    //                separate flag rather than an in-band +inf or 0.
    // Read from the record's top-level electrical, or from its dies when every die states the
    // same transistor (extract_bjt, as extract_mosfet; Alf 2026-12-09).
    bool prebiased = false;
    double bias_r1 = kNaN();
    double bias_r2 = kNaN();
    bool bias_r2_open = false;
    // v27 (ABT #2990): PEAS part.qualification, verbatim ("" = not stated, never "commercial"),
    // as the MOSFET / diode / analog rows carry it. Not carried, ROHM SSTA06HZGT116 ("Automotive
    // (AEC-Q101)") took onsemi MMBTA06LT1G (no qualification on record) as a clean drop-in with
    // no automotive-grade word. 95 of 6,419 BJT records state it (2026-12-05).
    std::string qualification;
    // v27 (ABT #3093): the collector-base voltage rating V_CBO, SAS bjt.json
    // electrical.collectorBaseVoltage, a magnitude like vceo_rated. NaN when unstated (unknown,
    // never 0). Not carried, Central 2N3020 (V_CBO 140 V) took onsemi BC63916-D27Z (100 V) with
    // nothing said about the lower rating.
    double vcbo_rated = kNaN();
    // v30 (ABT #3032): SAS bjt.json part.darlington, a Darlington pair presented as one
    // transistor. `darlington_stated` is false when the record states neither: unknown, never
    // "single" (about 3,900 of 6,455 records state nothing, some of them known Darlingtons).
    bool darlington = false;
    bool darlington_stated = false;
    // v27 (ABT #3187): the guaranteed MAXIMUM DC current gain, SAS bjt.json
    // electrical.dcCurrentGain.maximum (the gain group's upper bound), at hfe_ic like hfe_min.
    // NaN unless the record states a maximum: a bare-number or nominal-only gain states none.
    // Not carried, Infineon BC847BL3 (hFE 200-450, a B group) took onsemi BC550CTA (420-800, a C
    // group) as an upgrade with no note.
    double hfe_max = kNaN();
    // v29 (Alf 2026-12-09): part.dieConfiguration (dual / complementary) and
    // part.internalConnection (independent / commonEmitter ...) as stated ("" = not stated), as
    // MosfetRow carries them. A dual read from its identical dies (extract_bjt) holds
    // per-transistor values; the cross-reference grades both as identities.
    std::string die_configuration, internal_connection;
    bool is_production = false;
    // v34 (ABT #4026): the absolute maximum input voltages of a pre-biased transistor, SAS bjt.json
    // electrical.inputVoltageMax (forward) and electrical.inputReverseVoltageMax, V, magnitudes for
    // an NPN and a PNP alike (the schema stores them so). NaN when unstated (unknown, never 0).
    // 590 records state both at top level and 209 identical duals per transistor (TAS 179d9a8).
    double input_voltage_max = kNaN();
    double input_reverse_voltage_max = kNaN();
    // v34 (ABT #3652): the total power of a multi-die PACKAGE with every die conducting, W, SAS
    // bjt.json datasheetInfo.packagePowerDissipation (legal only beside dies[]).
    // power_dissipation above stays the per-transistor rating. NaN when unstated; never derived
    // from the per-transistor figure. 247 of the 249 identical duals state it (TAS 179d9a8).
    double package_power_dissipation = kNaN();
    // v34 (ABT #3739): the basis power_dissipation is stated at. Two ratings are compared only on
    // the same stated basis (CrossRef.hpp).
    PowerBasis power_dissipation_basis = PowerBasis::Unstated;
    // v37 (ABT #2453): the pnp transistor of a complementary package; this row is then the npn one.
    // As MosfetRow::other_die.
    std::shared_ptr<const BjtRow> other_die;
    bool second_of_pair = false;
    bool complementary_pair() const { return other_die != nullptr || second_of_pair; }
    bool no_thermal() const { return !present(tj_max); }
};

// v34 (ABT #4023): which figure of the record's diameter (a PEAS dimensionWithTolerance) a varistor
// row's body diameter is. Littelfuse and Bourns state a nominal disc size, YAGEO and Ruilongyuan a
// maximum: two different figures of one body. Unstated: the record states no diameter object.
enum class DiameterKind : uint32_t { Unstated = 0, Nominal = 1, Maximum = 2, Minimum = 3 };
inline constexpr uint32_t kDiameterKindMax = static_cast<uint32_t>(DiameterKind::Minimum);

// The figure's name; throws for Unstated (there is no string).
inline const char* diameter_kind_name(DiameterKind k) {
    switch (k) {
        case DiameterKind::Nominal: return "nominal";
        case DiameterKind::Maximum: return "maximum";
        case DiameterKind::Minimum: return "minimum";
        case DiameterKind::Unstated: break;
    }
    throw std::logic_error("diameter_kind_name: the row's diameter kind is not stated");
}

// The kind a name stands for; nullopt for any other string (the caller throws).
inline std::optional<DiameterKind> diameter_kind_from(const std::string& s) {
    for (uint32_t i = 1; i <= kDiameterKindMax; ++i)
        if (s == diameter_kind_name(static_cast<DiameterKind>(i))) return static_cast<DiameterKind>(i);
    return std::nullopt;
}

struct VaristorRow : RowBase {
    // NaN = not stated (owner 2026-11-15): a 0 default showed a missing clamping voltage,
    // surge current, Vdc or capacitance as "0" in browse rows and on cards. The varistor
    // voltage is required by the extractor, so always set.
    double varistor_voltage = kNaN(), clamping_voltage = kNaN(), peak_surge_current = kNaN();
    double max_continuous_dc_voltage = kNaN(), capacitance = kNaN();
    // v24 (owner 2026-11-15): RAS electrical.maxContinuousAcVoltage (V rms) and
    // electrical.energyAbsorption (J, 10/1000 us single pulse). NaN when unstated.
    double max_continuous_ac_voltage = kNaN(), energy_absorption = kNaN();
    // v25 (Qarlos r32/r33): the test conditions the surge and clamping ratings are stated at —
    // RAS electrical.surgeWaveform (the impulse peakSurgeCurrent is rated at, "" = not stated)
    // and electrical.clampingCurrent (A, the current clampingVoltage is measured at, NaN = not
    // stated) — and thermal.operatingTemperature (degC, NaN = not stated).
    std::string surge_waveform;
    double clamping_current = kNaN();
    double temp_min_c = kNaN(), temp_max_c = kNaN();
    std::string technology;
    bool is_production = false;
    // v34 (ABT #4024): RAS electrical.energyAbsorption2ms (J, one 2 ms rectangular pulse). A
    // different pulse from energy_absorption's 10/1000 us: never compared or merged with it.
    double energy_absorption_2ms = kNaN();
    // v34 (ABT #4023): the figure length_m is when the body is stated by its diameter, and the
    // minimum diameter (m) the record states beside it (NaN = none), which is what can still
    // prove a disc larger than another maker's nominal size.
    DiameterKind diameter_kind = DiameterKind::Unstated;
    double diameter_min = kNaN();
};

// v34 (Alf 2026-12-25, ABT #4138): how a cable core is mounted on the cable, MAS cableCore
// electrical.mountingForm (solidRing / snapOn / split / screwable). Unstated is its own value,
// never read as any of the four; another string is a data error (the extractor throws).
enum class CableCoreMountingForm : uint32_t {
    Unstated = 0,
    SolidRing = 1,
    SnapOn = 2,
    Split = 3,
    Screwable = 4,
};
inline constexpr uint32_t kCableCoreMountingFormMax =
    static_cast<uint32_t>(CableCoreMountingForm::Screwable);

// The schema's enum string for a stated form; throws for Unstated (there is no string).
inline const char* cable_core_mounting_form_name(CableCoreMountingForm f) {
    switch (f) {
        case CableCoreMountingForm::SolidRing: return "solidRing";
        case CableCoreMountingForm::SnapOn: return "snapOn";
        case CableCoreMountingForm::Split: return "split";
        case CableCoreMountingForm::Screwable: return "screwable";
        case CableCoreMountingForm::Unstated: break;
    }
    throw std::logic_error("cable_core_mounting_form_name: the mounting form is not stated");
}
// The form a schema string names, or none for any other string.
inline std::optional<CableCoreMountingForm> cable_core_mounting_form(const std::string& s) {
    for (const auto f : {CableCoreMountingForm::SolidRing, CableCoreMountingForm::SnapOn,
                         CableCoreMountingForm::Split, CableCoreMountingForm::Screwable})
        if (s == cable_core_mounting_form_name(f)) return f;
    return std::nullopt;
}

// v33 (owner 2026-12-21, ABT #3649): MAS magneticDatasheetPart.application (schemas/magnetic.json
// -> utils.json#/$defs/application, MAS 41f5ddc): the application class the maker states for the
// part. Unstated is its own value, never read as any of the three. An application string other
// than the schema's three is a data error (the extractor throws), never mapped to one of them.
enum class MagneticApplication : uint32_t {
    Unstated = 0,
    Power = 1,
    SignalProcessing = 2,
    InterferenceSuppression = 3,
};
inline constexpr uint32_t kMagneticApplicationMax =
    static_cast<uint32_t>(MagneticApplication::InterferenceSuppression);

// The schema's enum string for a stated application; throws for Unstated (there is no string).
inline const char* magnetic_application_name(MagneticApplication a) {
    switch (a) {
        case MagneticApplication::Power: return "power";
        case MagneticApplication::SignalProcessing: return "signalProcessing";
        case MagneticApplication::InterferenceSuppression: return "interferenceSuppression";
        case MagneticApplication::Unstated: break;
    }
    throw std::logic_error("magnetic_application_name: the application is not stated");
}

// v33 (Alf 2026-12-24, ABT #4064): the insulation class an isolation barrier is certified to,
// PEAS isolationRating.isolationType (utils.json#/$defs/isolationClass). Unstated is its own
// value, never read as a class. The numeric order is the protection order used to compare two
// stated classes, except that Double and Reinforced give the same protection
// (isolation_class_level). A string other than the schema's five is a data error (the extractor
// throws), never mapped to one of them.
enum class IsolationClass : uint32_t {
    Unstated = 0,
    Functional = 1,
    Basic = 2,
    Supplementary = 3,
    Double = 4,
    Reinforced = 5,
};
inline constexpr uint32_t kIsolationClassMax = static_cast<uint32_t>(IsolationClass::Reinforced);

// The schema's enum string for a stated class; throws for Unstated (there is no string).
inline const char* isolation_class_name(IsolationClass c) {
    switch (c) {
        case IsolationClass::Functional: return "functional";
        case IsolationClass::Basic: return "basic";
        case IsolationClass::Supplementary: return "supplementary";
        case IsolationClass::Double: return "double";
        case IsolationClass::Reinforced: return "reinforced";
        case IsolationClass::Unstated: break;
    }
    throw std::logic_error("isolation_class_name: the isolation class is not stated");
}

// The class a schema enum string names; nullopt for any other string (the caller throws).
inline std::optional<IsolationClass> isolation_class_from(const std::string& s) {
    for (uint32_t i = 1; i <= kIsolationClassMax; ++i)
        if (s == isolation_class_name(static_cast<IsolationClass>(i)))
            return static_cast<IsolationClass>(i);
    return std::nullopt;
}

// functional < basic < supplementary < double = reinforced; throws for Unstated.
inline int isolation_class_level(IsolationClass c) {
    switch (c) {
        case IsolationClass::Functional: return 1;
        case IsolationClass::Basic: return 2;
        case IsolationClass::Supplementary: return 3;
        case IsolationClass::Double:
        case IsolationClass::Reinforced: return 4;
        case IsolationClass::Unstated: break;
    }
    throw std::logic_error("isolation_class_level: the isolation class is not stated");
}

// v34 (ABT #3145, #3304): one digital interface a programmable analog IC offers, AAS
// utils.json#/$defs/digitalInterface. A part may offer several, so a row holds a set of them (one
// bit each, digital_interface_bit); an empty set is "not stated", never "none". A string outside
// the schema's list is a data error (the extractor throws).
enum class DigitalInterface : uint32_t {
    Spi = 0,
    I2c = 1,
    Parallel = 2,
    Microwire = 3,
    PinStrap = 4,
    SerialLvds = 5,
    ParallelLvds = 6,
    Jesd204 = 7,
    UpDown = 8,
    PushButton = 9,
    BitstreamCmos = 10,
    BitstreamLvds = 11,
    Manchester = 12,
};
inline constexpr uint32_t kDigitalInterfaceCount = 13;
inline constexpr uint32_t kDigitalInterfaceMask = (1u << kDigitalInterfaceCount) - 1u;
inline constexpr uint32_t digital_interface_bit(DigitalInterface i) {
    return 1u << static_cast<uint32_t>(i);
}
// The 1-bit output of a bare delta-sigma modulator: a different class from a host interface, the
// design's own decimation filter makes the samples.
inline constexpr uint32_t kModulatorBitstreamMask =
    digital_interface_bit(DigitalInterface::BitstreamCmos) |
    digital_interface_bit(DigitalInterface::BitstreamLvds) |
    digital_interface_bit(DigitalInterface::Manchester);

// The schema's enum string.
inline const char* digital_interface_name(DigitalInterface i) {
    switch (i) {
        case DigitalInterface::Spi: return "SPI";
        case DigitalInterface::I2c: return "I2C";
        case DigitalInterface::Parallel: return "parallel";
        case DigitalInterface::Microwire: return "microwire";
        case DigitalInterface::PinStrap: return "pinStrap";
        case DigitalInterface::SerialLvds: return "serialLVDS";
        case DigitalInterface::ParallelLvds: return "parallelLVDS";
        case DigitalInterface::Jesd204: return "JESD204";
        case DigitalInterface::UpDown: return "upDown";
        case DigitalInterface::PushButton: return "pushButton";
        case DigitalInterface::BitstreamCmos: return "bitstreamCmos";
        case DigitalInterface::BitstreamLvds: return "bitstreamLvds";
        case DigitalInterface::Manchester: return "manchester";
    }
    throw std::logic_error("digital_interface_name: not a digital interface");
}

// The interface a schema enum string names; nullopt for any other string (the caller throws).
inline std::optional<DigitalInterface> digital_interface_from(const std::string& s) {
    for (uint32_t i = 0; i < kDigitalInterfaceCount; ++i)
        if (s == digital_interface_name(static_cast<DigitalInterface>(i)))
            return static_cast<DigitalInterface>(i);
    return std::nullopt;
}

// v34 (ABT #4107): what a digital potentiometer brings out per channel, AAS digitalPotentiometer
// electrical.configuration: both ends and the wiper, or one end and the wiper.
enum class PotentiometerConfiguration : uint32_t { Unstated = 0, Potentiometer = 1, Rheostat = 2 };
inline constexpr uint32_t kPotentiometerConfigurationMax = 2;

// The schema's enum string; throws for Unstated.
inline const char* potentiometer_configuration_name(PotentiometerConfiguration c) {
    switch (c) {
        case PotentiometerConfiguration::Potentiometer: return "potentiometer";
        case PotentiometerConfiguration::Rheostat: return "rheostat";
        case PotentiometerConfiguration::Unstated: break;
    }
    throw std::logic_error("potentiometer_configuration_name: the configuration is not stated");
}

// The configuration a schema enum string names; nullopt for any other string (the caller throws).
inline std::optional<PotentiometerConfiguration> potentiometer_configuration_from(
    const std::string& s) {
    for (uint32_t i = 1; i <= kPotentiometerConfigurationMax; ++i)
        if (s == potentiometer_configuration_name(static_cast<PotentiometerConfiguration>(i)))
            return static_cast<PotentiometerConfiguration>(i);
    return std::nullopt;
}

// v34 (ABT #4108): a DAC's output stage, AAS dac electrical.outputType.
enum class DacOutputType : uint32_t {
    Unstated = 0,
    VoltageBuffered = 1,
    VoltageUnbuffered = 2,
    Current = 3,
};
inline constexpr uint32_t kDacOutputTypeMax = 3;

// The schema's enum string; throws for Unstated.
inline const char* dac_output_type_name(DacOutputType t) {
    switch (t) {
        case DacOutputType::VoltageBuffered: return "voltageBuffered";
        case DacOutputType::VoltageUnbuffered: return "voltageUnbuffered";
        case DacOutputType::Current: return "current";
        case DacOutputType::Unstated: break;
    }
    throw std::logic_error("dac_output_type_name: the output type is not stated");
}

// The output type a schema enum string names; nullopt for any other string (the caller throws).
inline std::optional<DacOutputType> dac_output_type_from(const std::string& s) {
    for (uint32_t i = 1; i <= kDacOutputTypeMax; ++i)
        if (s == dac_output_type_name(static_cast<DacOutputType>(i)))
            return static_cast<DacOutputType>(i);
    return std::nullopt;
}

// A catalogue magnetic (inductor / transformer / coupled-inductor / choke / chip-bead). Every
// electrical datum is nullable (NaN when the datasheet omits it) — that is deliberate: the
// magnetic selector RANKS on what is present rather than gating on it, so a part with a null
// saturation current is deprioritised, never dropped. Fields are the primary-winding projection
// of manufacturerInfo.datasheetInfo.electrical[0] (the array's first entry).
struct MagneticRow : RowBase {
    double inductance = kNaN();           // H  — electrical[0].inductance (nominal)
    double saturation_current = kNaN();   // A  — saturationCurrentPeak, else the ~20%-drop table headline
    // %  — the inductance-drop criterion saturation_current is quoted at, from the record's
    // saturationCurrents table (NaN when the record states none for that point). Vendors quote
    // Isat at 10 %, 20 % or 30 % drop, and a bare scalar let a 0.56 A @30 % part read as an
    // upgrade on a 0.5 A @10 % original (ABT #2042). The ranker compares only at a common
    // criterion.
    double saturation_percent_drop = kNaN();
    // v20: the record's WHOLE saturation table, as three parallel arrays (one entry per stated
    // point): current (A), the inductance-drop criterion it is quoted at (%, NaN = not stated)
    // and the measurement temperature (degC, NaN = not stated). The saturationCurrents entries
    // in record order, plus the saturationCurrentPeak scalar as a criterion-unknown point when
    // no table entry states that same current. Empty when the record states no Isat at all.
    // The scalar above kept only the point nearest 20 %, so a Coilcraft 1.3/1.5/1.7 A at
    // 10/20/30 % curve reached the ranker as 1.5 A @ 20 % alone and its 30 % figure — the one
    // that bounds an unknown-criterion original — was lost (Qarlos 2026-11-08, seed 20300704).
    std::vector<double> sat_table_current;
    std::vector<double> sat_table_percent_drop;
    std::vector<double> sat_table_temperature;
    double rated_current = kNaN();        // A  — max(ratedCurrents[])
    double dcr = kNaN();                  // Ω  — dcResistance (worst-case / maximum), else dcResistances[0]
    double srf = kNaN();                  // Hz — selfResonantFrequency
    double turns_ratio = kNaN();          // —  electrical[0].turnsRatios[0] (transformers): primary:secondary
    // v22: the WHOLE electrical[0].turnsRatios array (primary:secondary for each secondary, record
    // order), each resolved with PEAS::resolve_dimensional_values. Empty when the record states
    // none. The cross-reference compares it element-wise (owner 2026-11-13, R2).
    std::vector<double> turns_ratios;
    // v22: the turnsRatios array of EVERY electrical[] wiring configuration that states one, in
    // record order (a transformer with an auxiliary winding files "all windings" [8, 6] and
    // "auxiliary windings open" [8]); each array all-or-nothing as turns_ratios. The
    // cross-reference credits the best-matching configuration pair (owner 2026-11-13, W4).
    std::vector<std::vector<double>> turns_ratio_configs;
    // v22: the inductance tolerance band the record STATES, as percent below / above the nominal:
    // electrical[0].inductance.minimum and .maximum (both required, resolved with the PEAS
    // resolver at MINIMUM / MAXIMUM) against the resolved nominal. NaN when the record states no
    // two-sided band. The cross-reference narrows the inductance PASS window to it (owner
    // 2026-11-13, R1).
    double inductance_tol_minus_pct = kNaN();
    double inductance_tol_plus_pct = kNaN();
    // v22 (owner 2026-11-13, Z5): the record's L(I) curve (electrical[].inductancePoints) as
    // read by magnetic_saturation_from_bias_curve (Views.cpp): currents ascending from the 0 A
    // small-signal point, and L / L(0) at each. Empty when the record states no usable curve.
    // Kept also when the record states a bare Isat. sat_table_from_curve: the saturation table
    // above was READ OFF this curve (the record states no Isat), not stated.
    std::vector<double> bias_curve_current;
    std::vector<double> bias_curve_ratio;
    // The temperature (degC) the picked curve is stated at; NaN = not stated (owner
    // 2026-11-14: two curves are read against each other only at one temperature).
    double bias_curve_temperature = kNaN();
    bool sat_table_from_curve = false;
    // v23 (owner 2026-11-15): the measured curves live in the family's curve shard
    // (<family>.curves.kidx), not in the base shard; see MagneticCurveSet and CurveSlot.
    CurveSlot<MagneticCurveSet> curves;
    // Winding structure: bit n set when some electrical[] wiring configuration has n windings besides
    // the primary (a single-winding inductor/chip bead sets bit 0; a transformer or coupled inductor sets
    // bit turnsRatios.size()). 0 means no configuration states its structure (e.g. a transformer entry
    // without turnsRatios) — unknown, never read as a mismatch.
    uint32_t secondary_counts = 0;
    // Chip beads: a bead's entire published spec is Z at 100 MHz (+/-25%), rated
    // current, DCR and size — and the industry's own engineers say that scalar is
    // "irrelevant and misleading" on its own, because parts with identical
    // Z@100MHz can differ several-fold in where and how high they actually peak.
    // Peak |Z| and its frequency are in NO vendor's datasheet table; they are
    // derived here from the measured impedance curve where the catalogue has one.
    double impedance_100mhz = kNaN();     // ohm
    double impedance_peak = kNaN();       // ohm
    double impedance_peak_freq = kNaN();  // Hz
    // v29 (owner 2026-12-08, ABT #3077): a |Z| rating the record states at ONE frequency away
    // from 100 MHz (its impedancePoints hold a single sample, more than 5 MHz from it; the
    // common-mode one on a CMC). 742792901 states only 2900 ohm at 90 MHz, which no reading
    // above carries. The ranker reads the substitute's |Z|(f) curve at that frequency. NaN =
    // no such rating.
    double impedance_spot = kNaN();       // ohm
    double impedance_spot_freq = kNaN();  // Hz
    // A common-mode choke's differential-mode readings (v22, owner 2026-11-14): the same three
    // readings off its DM |Z|(f) curve (differentialModeImpedancePoints, or the impedancePoints
    // tagged winding "differential"); the three above are then its common-mode readings.
    double dm_impedance_100mhz = kNaN();     // ohm
    double dm_impedance_peak = kNaN();       // ohm
    double dm_impedance_peak_freq = kNaN();  // Hz
    // A cable core's fit and configuration (v22, owner 2026-11-14): the largest cable / bundle
    // outer diameter that passes through it (maximumCableOuterDiameter, m) and the number of
    // cable passes its |Z| is stated for (numberTurns). NaN = not stated.
    double cable_max_diameter = kNaN();  // m
    double number_turns = kNaN();
    std::string device_type;              // electrical[0].subtype (inductor/transformer/…): annotated, never gated
    std::string family;                   // manufacturerInfo.family or part.family (series, for context)
    // v26 (ABT #2665 follow-up): MAS part.shielded as the record states it, tri-state like
    // AnalogRow.rail_to_rail_input: "yes" / "no" for a stated boolean, "" when unstated (never
    // "no"). The cross-reference warns when a shielded original meets an unshielded substitute.
    std::string shielded;
    // v29 (owner 2026-12-08, ABT #3199): MAS part.automotive as the record states it, tri-state
    // like shielded: "yes" / "no" for a stated boolean, "" when unstated (never "no"). 8,678
    // magnetic records state true and 9,185 false (TAS shards 2026-12-06). A stated-automotive
    // original against a substitute not stated automotive is never 'recommended'.
    std::string automotive;
    // v33 (owner 2026-12-21, ABT #3649): MAS part.application as the record states it (see
    // MagneticApplication). 42,893 of 135,888 TAS magnetics state it (TAS 52e4834). The
    // cross-reference grades two different stated applications major_review and one stated by a
    // single record at most partial.
    MagneticApplication application = MagneticApplication::Unstated;
    // v20: the operating-temperature range (PEAS thermal.operatingTemperature, degC), which the
    // cross-reference compares: a 200 degC original took 125 degC parts with no caveat (Qarlos
    // 2026-11-09, seed 20680025). NaN = not stated, never a typical range.
    double temp_min_c = kNaN();
    double temp_max_c = kNaN();
    // v22 (owner 2026-11-14, operating-point ranking): whether `dcr` is the record's stated
    // MAXIMUM (true) or its nominal / typical (false: the record states no maximum). The loss
    // basis names which one the DCR loss rests on.
    bool dcr_is_maximum = false;
    // v34 (Alf 2026-12-24, ABT #2779): the record's typical (nominal) DCR, whether or not it also
    // states a maximum, so the cross-reference can compare typical with typical. NaN = none.
    double dcr_typical = kNaN();
    // v34 (Alf 2026-12-25, ABT #4134): MAS part.numberOfWindings as stated, NaN when unstated
    // (never derived from the turns ratios or the device type). The cross-reference compares it
    // for common-mode chokes: a two-winding choke does not replace a three-phase one.
    double number_of_windings = kNaN();
    // v34 (Alf 2026-12-25, ABT #4138): a cable core's mounting form (see CableCoreMountingForm);
    // Unstated for every other device type.
    CableCoreMountingForm mounting_form = CableCoreMountingForm::Unstated;
    // v22 (owner 2026-11-14, price): the record's distributor unit costs as a JSON array of
    // {distributor, unitCost, currency[, moq]}; empty when the record states none.
    std::string price_quotes;
    // v29 (owner 2026-12-07, PEAS distributorInfo.priceBreaks[]): the record's quantity price
    // tiers as a compact JSON array, one entry per distributor entry stating them:
    // [{distributor, reference?, tiers: [{quantity, unitPrice, currency}]}], tiers ascending in
    // quantity ("" when none). The price at a quantity is read from them by PriceBreaks.hpp
    // (the tier with the largest quantity <= the one asked; below the first tier is a typed
    // outcome, never the first price).
    std::string price_breaks;
    bool is_production = false;
    bool has_inductance() const { return present(inductance); }
};

// A catalogue analog IC (op-amp / comparator / ADC / DAC / switch / mux / ...). Browse-only:
// every datum is nullable and nothing gates — the row is the parametric-search projection of
// analog.<subtype>.manufacturerInfo.datasheetInfo.electrical.
struct AnalogRow : RowBase {
    double channels = kNaN();             // numberOfChannels
    double input_offset_voltage = kNaN(); // V
    double input_bias_current = kNaN();   // A
    double gain_bandwidth = kNaN();       // Hz — gainBandwidthProduct
    double slew_rate = kNaN();            // V/s
    double cmrr = kNaN();                 // dB
    double vsupply_min = kNaN();          // V — supply.minimumSupplyVoltage
    double vsupply_max = kNaN();          // V — supply.maximumSupplyVoltage
    double resolution = kNaN();           // bits (ADC/DAC)
    double sample_rate = kNaN();          // S/s (ADC)
    double on_resistance = kNaN();        // Ω (switch/mux)
    // v24: the rest of what the cross-reference's kAnalog table compares.
    double offset_drift = kNaN();         // V/K — inputOffsetVoltageDrift
    double quiescent_current = kNaN();    // A per channel — supply.quiescentCurrentPerChannel
    double propagation_delay = kNaN();    // s — propagationDelay (comparators)
    std::string device_type;              // the analog.<subtype> key (operationalAmplifier, adc, …)
    std::string architecture;
    std::string input_stage;
    // railToRailInput / railToRailOutput: "yes" / "no" as stated, "" when unstated (tri-state:
    // unstated is never "no").
    std::string rail_to_rail_input;
    std::string rail_to_rail_output;
    std::string output_stage;             // outputStage (comparators: pushPull / openDrain …)
    // v25 (Qarlos r32-33): a switch's pole/throw arrangement (analogSwitch
    // electrical.switchConfiguration: SPST-NO / SPST-NC / SPDT ...) or a multiplexer's ratio
    // (multiplexer electrical.multiplexerConfiguration: 8:1 / 4:1 x2 / Crosspoint/exchange ...),
    // as stated; "" when unstated or another subtype.
    std::string configuration;
    // v25 (owner 2026-11-21, B4): a digital isolator's channel split, AAS digitalIsolator
    // electrical.forwardChannels / reverseChannels, as stated (0 is a stated count); NaN when
    // unstated or another subtype. Each is an identity of its own; `channels` of an isolator is
    // their sum, set only when both are stated.
    double forward_channels = kNaN();
    double reverse_channels = kNaN();
    // v25 (owner 2026-11-21, B5): the gain range an instrumentation amplifier is specified over,
    // AAS instrumentationAmplifier electrical.minimumGain / maximumGain (V/V), each resolved with
    // PEAS::resolve_dimensional_values; NaN when unstated. Only instrumentation-amplifier
    // records state them (122 / 126 of them, 2026-11-21).
    double minimum_gain = kNaN();
    double maximum_gain = kNaN();
    // v25 (owner 2026-11-21, B7): a digital isolator's withstand isolation voltage (PEAS
    // isolationRating electrical.isolation.withstandVoltageRms, V RMS) and the duration of that
    // test (withstandVoltageDuration, s), stated by all 48 isolator records (all 60 s); NaN
    // when unstated.
    double isolation_voltage_rms = kNaN();
    double isolation_duration_s = kNaN();
    // degC — thermal.operatingTemperature, read for every analog subtype (the cross-reference
    // compares it for every subtype, owner 2026-11-21, B11). Negative and zero are ordinary
    // values, not absence; NaN when unstated.
    double temp_min_c = kNaN();
    double temp_max_c = kNaN();
    // v25 (owner 2026-11-21, B12): a difference amplifier's fixed on-chip gain, AAS
    // differenceAmplifier electrical.gain (V/V), resolved with PEAS::resolve_dimensional_values;
    // NaN when unstated or another subtype. Stated by all 37 difference-amplifier records
    // (2026-11-21: 0.2 / 0.5 / 1 / 2 / 10 / 14 / 20); none states a pin-selectable gainOptions set.
    double fixed_gain = kNaN();
    // v26 (ABT #2660): a converter's signal-to-noise ratio, AAS converterDynamics
    // electrical.dynamics.signalToNoiseRatio (dB), and the input frequency it is specified at
    // (dynamics.measurementFrequency, Hz) — the basis two SNR figures are compared on. Not
    // carried, AD7655 (86 dB) came back an 'upgrade' for ADS8684 (92 dB) on sample rate alone.
    // 1,870 of the ADC records state the SNR, none the frequency (2026-11-30). NaN = not
    // stated; never 0 and never a typical value.
    double snr_db = kNaN();
    double snr_frequency = kNaN();
    // v27 (ABT #2875): PEAS part.qualification, verbatim ("" = not stated, never "commercial"),
    // as the MOSFET / diode rows carry it. Not carried, TI TLC2274A-Q1 ("Automotive") took
    // substitutes stating no qualification with no automotive-grade word. 298 of 8,258 analog
    // records state it (2026-12-03).
    std::string qualification;
    // v27 (ABT #2933): a digital isolator's maximum data rate per channel (AAS digitalIsolator
    // electrical.maximumDataRate, bit/s), stated by 143 of the 144 isolator records
    // (2026-12-05); NaN when unstated. Not carried, a 100 Mbit/s ISOW7741DFMR came back
    // 'equivalent' for a 150 Mbit/s TD541S-41H5.
    double data_rate = kNaN();
    // v27 (ABT #2977): the -3 dB on-path bandwidth (AAS electrical.bandwidth, Hz), stated by 430
    // switch / multiplexer records and 23 amplifiers (2026-12-05); NaN when unstated. The
    // ranker compares it for a switch / multiplexer original.
    double bandwidth = kNaN();
    // v27 (ABT #2931): a switch's / multiplexer's charge injection Q_INJ (AAS
    // electrical.chargeInjection, C), signed as the datasheet prints it; NaN when unstated (0 is
    // a stated value). Stated by 391 switch / multiplexer records (2026-12-05). No rule grades
    // it: the ranker discloses it, never passes or fails it.
    double charge_injection = kNaN();
    // v27 (ABT #2932): a digital isolator's output level when its input side loses power or its
    // input is open (AAS digitalIsolator electrical.defaultOutputState: "high" / "low"), as
    // stated; "" when unstated, never a default level. Stated by 96 of the 144 isolator records
    // (2026-12-05). Two different stated levels WARN (owner 2026-12-05).
    std::string default_output_state;
    // v27 (ABT #2949): the number of pins with the shutdown function in the record's pinout
    // (PEAS datasheetInfo.pinout[].function == "shutdown"; TLV2373 states 1SHDN and 2SHDN; on
    // an amplifier "enable" / "disable" too, the same control, ABT #3287), a
    // stated count (0 included) when the record states a pinout; NaN when it states none.
    // 2,500 analog records state a pinout, 84 of them with shutdown pins (2026-12-05). A
    // substitute with fewer FAILs a feature row (owner 2026-12-05).
    double shutdown_pins = kNaN();
    // v27 (ABT #3146): a converter's spurious-free dynamic range, AAS converterDynamics
    // electrical.dynamics.spuriousFreeDynamicRange (dB), on the same measurementFrequency basis
    // as the SNR (snr_frequency). 1,028 ADC records state it (2026-12-08); NaN when unstated.
    double sfdr_db = kNaN();
    // v27 (ABT #3125): the number of pins of a record's stated pinout (PEAS
    // datasheetInfo.pinout[].pin), set only when its numbered pins run 1..N without a gap (a
    // thermal pad, function 'thermalPad', and a pin '0' are not leads and are left out); NaN when
    // the record states no pinout or its numbering is not a contiguous 1..N (489 of the 2,500
    // analog pinouts have gaps or merged package columns, 2026-12-08).
    double pinout_pins = kNaN();
    // v27 (ABT #3170): a digital isolator's output enable, AAS digitalIsolator
    // electrical.outputEnable, "yes" / "no" as stated, "" when unstated (tri-state: unstated is
    // never "no"). Stated by 84 of the 144 isolator records (2026-12-08).
    std::string output_enable;
    // v27 (ABT #3169): a digital isolator's integrated isolated DC-DC (AAS digitalIsolator
    // electrical.integratedIsolatedPower, ADI isoPower / TI ISOW): its maximum output current
    // (A) and its output voltage window (V), each NaN when not stated. 30 isolator records state
    // the block (2026-12-08). The schema has no way to state "none", so a record without the
    // block says nothing either way.
    double isolated_power_current = kNaN();
    double isolated_power_vout_min = kNaN();
    double isolated_power_vout_max = kNaN();
    // v27 (ABT #3171): a digital isolator's common-mode transient immunity (PEAS isolationRating
    // electrical.isolation.cmti, V/s). Stated by 109 of the 144 isolator records (2026-12-08);
    // NaN when unstated.
    double cmti = kNaN();
    // ABT #3731: an op-amp's rated output drive current per channel (AAS operationalAmplifier
    // electrical.outputCurrent, A). Stated by 1,456 of the 3,624 op-amp records (TAS 3734165);
    // NaN when unstated.
    double output_current = kNaN();
    // v33 (Alf 2026-12-24, ABT #4064): the stated insulation class (electrical.isolation
    // .isolationType), on every analog subtype that states one: 213 digital isolators and 113
    // isolated converters, amplifiers and current sensors (TAS 2bf5301).
    IsolationClass isolation_class = IsolationClass::Unstated;
    bool is_production = false;
    // v34 (ABT #4065): a converter's integral nonlinearity (AAS adc / dac
    // electrical.integralNonlinearity), in LSB as stated: an LSB is full scale / 2^resolution, so
    // two parts are compared as a fraction of full scale, never on this number. Stated by 1,135
    // ADC and 28 DAC records (TAS 179d9a8); NaN when unstated.
    double integral_nonlinearity = kNaN();
    // v34 (ABT #3145): the digital interfaces the record states (electrical.digitalInterface), a
    // set of digital_interface_bit; 0 = not stated. Stated by 51 ADC and 46 DAC records (TAS
    // 179d9a8), and by the digital potentiometers.
    uint32_t digital_interface = 0;
    // v34 (ABT #3652): the insulation of an isolation barrier (PEAS isolationRating
    // electrical.isolation), NaN when unstated: the maximum surge isolation voltage (surgeVoltage,
    // V) and the external creepage and clearance (m). Of 358 digital isolators 245 state the
    // surge voltage, 248 the creepage and 212 the clearance (TAS 179d9a8).
    double surge_isolation_voltage = kNaN();
    double creepage = kNaN();
    double clearance = kNaN();
    // v34 (ABT #4107): a digital potentiometer's own ratings, NaN when unstated or another subtype.
    // All 434 records state the first two, 433 a tolerance and 426 a coefficient (TAS 179d9a8).
    double total_resistance = kNaN();  // ohm, end to end (electrical.totalResistance)
    double wiper_positions = kNaN();   // taps per channel (electrical.numberOfPositions)
    // Fraction (0.2 = +/-20 %): electrical.resistanceTolerance, or the larger distance from
    // total_resistance to the ends of its window when the record states the window instead (as
    // TPL0401A-10 does, 8 / 10 / 12 kohm).
    double resistance_tolerance = kNaN();
    double temperature_coefficient = kNaN();  // ppm/K, signed as stated
    PotentiometerConfiguration potentiometer_configuration =
        PotentiometerConfiguration::Unstated;  // electrical.configuration, stated by 9
    // v34 (ABT #4108): a DAC's speed and output stage, unstated on every other subtype. Of 358 DACs
    // 291 state the update rate, 300 the settling time and 284 the output type (TAS 179d9a8). The
    // rate is not `sample_rate`, which is an ADC's: AAS names the two apart.
    double update_rate = kNaN();    // S/s (electrical.updateRate)
    double settling_time = kNaN();  // s, to the accuracy the datasheet states
    DacOutputType dac_output_type = DacOutputType::Unstated;  // electrical.outputType
};

// A catalogue timing device (quartz crystal / MEMS / XO / TCXO / ...). Browse-only projection
// of timeBase.<subtype>.manufacturerInfo.datasheetInfo.electrical.
// v34 (ABT #4143): how a spread-spectrum oscillator modulates its output, TDAS oscillator.json
// electrical.spreadSpectrum.mode. Unstated is its own value: the record states no spread spectrum. A
// string other than the schema's two is a data error (the extractor throws), never mapped.
enum class SpreadMode : uint32_t {
    Unstated = 0,
    DownSpread = 1,    // below the nominal frequency only
    CenterSpread = 2,  // symmetrically around it
};
inline constexpr uint32_t kSpreadModeMax = static_cast<uint32_t>(SpreadMode::CenterSpread);

// The schema's enum string for a stated mode; throws for Unstated (there is no string).
inline const char* spread_mode_name(SpreadMode m) {
    switch (m) {
        case SpreadMode::DownSpread: return "downSpread";
        case SpreadMode::CenterSpread: return "centerSpread";
        case SpreadMode::Unstated: break;
    }
    throw std::logic_error("spread_mode_name: the spread-spectrum mode is not stated");
}

// The mode a schema enum string names; nullopt for any other string (the caller throws).
inline std::optional<SpreadMode> spread_mode_from(const std::string& s) {
    for (uint32_t i = 1; i <= kSpreadModeMax; ++i)
        if (s == spread_mode_name(static_cast<SpreadMode>(i))) return static_cast<SpreadMode>(i);
    return std::nullopt;
}

struct TimingRow : RowBase {
    double frequency = kNaN();            // Hz
    double frequency_tolerance = kNaN();  // fraction (±)
    double frequency_stability = kNaN();  // fraction (±)
    double load_capacitance = kNaN();     // F
    double esr = kNaN();                  // Ω — equivalentSeriesResistance
    double rms_phase_jitter = kNaN();     // s
    double vsupply_min = kNaN();          // V — supply.minimumSupplyVoltage
    double vsupply_max = kNaN();          // V
    std::string device_type;              // the timeBase.<subtype> key (oscillator / timer)
    std::string technology;               // quartzCrystal / mems / crystalOscillator / tcxo / …
    std::string output_type;
    std::string mode;
    // electrical.enableFunction (v20) — the control pin's function: none / outputEnable /
    // standby / triState. Stated by 10,792 of the 22,418 records; "" when unstated. The
    // cross-reference compares it as pinout identity (Qarlos 2026-11-09).
    std::string enable_function;
    // degC — thermal.operatingTemperature, stated by 22,366 of the 22,418 records. It was not
    // extracted, so a -10..+70 degC crystal ranked first as an 'upgrade' for a -40..+125 degC
    // original with no temperature verdict at all (ABT #2033, #2046). Negative and zero are
    // ordinary values here, not absence.
    double temp_min_c = kNaN();
    double temp_max_c = kNaN();
    // F — electrical.builtInCapacitance (v21): the value of the load capacitors built into a
    // three-terminal ceramic resonator (TDAS: "absent = no built-in capacitors"). Stated by 335
    // of the 410 ceramic-resonator records (TAS 0d5241d), none of which states loadCapacitance,
    // so it is the only load datum a resonator carries. Not folded into load_capacitance: a
    // crystal's CL is the load the board must present, a resonator's figure is the capacitors
    // it brings with it, and the two are different quantities. It was not extracted, so a 15 pF
    // and a 22 pF resonator compared as equals (Qarlos r11/r13). NaN when unstated.
    double built_in_capacitance = kNaN();
    // Hz — electrical.frequencyRange {minimum, maximum} (v22, TDAS ab9f3c4): the span a
    // factory-programmable blank (SiT3901 1-26 MHz) or a DCXO can be configured to. Both ends
    // or neither: NaN when the record states no range, or one whose minimum exceeds its
    // maximum. The cross-reference reads it between two programmable parts
    // (programmable_frequency_fit). No TAS record carried it when it was added.
    double frequency_min = kNaN();
    double frequency_max = kNaN();
    // A — electrical.supply.currentConsumption (TDAS: steady-state operating supply current, a
    // plain number in A). The timing comparison table has carried a current_consumption spec
    // since it was ported, but no row filled it, so it never ran (owner 2026-11-13, S3). NaN
    // when unstated; a stated 0 is left unset like the supply voltages (set_if_pos).
    double current_consumption = kNaN();
    // v34 (ABT #3652): electrical.pullRange — how far a voltage- or digitally-controlled oscillator
    // can be pulled off its nominal frequency (TDAS: the absolute pull range, stored as the +/-
    // half-band magnitude, a dimensionless fraction, 1 ppm = 1e-6). Stated by 1,067 oscillator
    // records (TAS 179d9a8). Not carried, a VCXO came back for one with a wider pull with
    // nothing said. NaN when unstated.
    double pull_range = kNaN();
    // v30 (ABT #3426): electrical.resonantImpedance, ohm — a ceramic resonator's maximum resonant
    // impedance, its ESR-equivalent (TDAS). Stated by 682 of the 700 ceramic-resonator records
    // (2026-12-13) and by no other technology; none of them states equivalentSeriesResistance.
    // Not carried, no resonator impedance was ever compared. NaN when unstated.
    double resonant_impedance = kNaN();
    bool is_production = false;
    // v34 (ABT #4143): electrical.spreadSpectrum {bandwidth, mode} — the modulation of a
    // spread-spectrum oscillator, a fraction of the nominal frequency (+/-2 % is 0.02). Stated by
    // 54 records (TAS 179d9a8). Not carried, a +/-2 % part ranked first for a fixed-frequency
    // 100 ppm one with nothing said. Both or neither: NaN / Unstated when the record states none.
    double spread_bandwidth = kNaN();
    SpreadMode spread_mode = SpreadMode::Unstated;
};

// A catalogue connector. Browse-only projection of connector.manufacturerInfo.datasheetInfo
// (electrical.ratedCurrentPerContact/ratedVoltage, mechanical.positions/pitch,
// environmental.operatingTemperature, familyDetails, part).
// An AWG size as the standard numbers them (ASTM B258): a whole number from 4/0 (-3) to 56. A
// catalogue figure outside that (2178, 2.7174; ABT #3652) is a parsing error, not a wire.
inline bool is_awg_size(double awg) { return awg >= -3.0 && awg <= 56.0 && awg == std::floor(awg); }

struct ConnectorRow : RowBase {
    double rated_current = kNaN();  // A per contact
    // v23 (owner 2026-11-15): the measured curves live in the family's curve shard
    // (<family>.curves.kidx), not in the base shard; see ConnectorCurveSet and CurveSlot.
    CurveSlot<ConnectorCurveSet> curves;
    double rated_voltage = kNaN();  // V
    double positions = kNaN();      // contact count
    // m — contact-to-contact spacing. A connector record carries no body outline, so this IS
    // its land pattern: pin N sits (N-1) x pitch from pin 1. 246k of the 392k catalogue rows
    // state one and it was dropped on the way into the shard, which is why 2.54 mm parts were
    // graded drop_in against a 2.00 mm original (ABT #485).
    double pitch = kNaN();
    // mechanical.rows — how many rows the positions are split into. positions / rows is the
    // length of a row, and the row length is what turns a small pitch difference into a pin
    // that misses its hole: 23 x 0.08 mm = 1.84 mm at the end of a 24-way 5.00 mm strip in a
    // 5.08 mm board (Qarlos 2026-11-08). NaN when unstated.
    double rows = kNaN();
    // degC — environmental.operatingTemperature, a HARD environmental limit and the only
    // rating a connector carries besides current and voltage. 365,680 of the 391,073
    // catalogue rows state one and it was dropped on the way into the shard, so a +105 degC
    // substitute for a +125 degC original was reported "upgrade" with no temperature verdict
    // anywhere in the table (ABT #520). Negative and zero are ordinary values here, not
    // absence — a cold limit is normally below 0 degC.
    double temp_min_c = kNaN();
    double temp_max_c = kNaN();
    // mechanical.matingCycles — how many times the interface may be separated and remade.
    // 56,573 of the 391,073 catalogue rows state one (ABT #487).
    double mating_cycles = kNaN();
    std::string family;             // familyDetails.family (boardToBoard / terminalBlock / …)
    // familyDetails.interfaceStandard (when standardised) — and familyDetails.interface, the
    // rf variant's spelling of the same axis (SMA / BNC / U.FL / FAKRA …), 8,235 rows that
    // reached the ranker with this empty and their interface reported unchecked (ABT #505).
    std::string interface_standard;
    std::string polarity;           // part.matingPolarity (male / female / hermaphroditic)
    std::string series;             // part.series
    // material.contactPlating.matingAreaMaterialRef (au-gold / sn-tin / ag-silver / ni-nickel)
    // — the finish on the separable surface itself, stated by 97,144 rows. Only the MATERIAL
    // is carried: gold over 0.25 um and gold over 0.76 um are the same interface, differing
    // in wear life, which is what mating_cycles above states.
    std::string contact_plating;
    // familyDetails.termination (crimp / idc / poke-in / solderCup / screw / busbar / fastTab
    // / ringLug) — how the wire attaches, stated by 9,908 rows. All three were reported absent
    // from the catalogue by the family caveat while the records carried them (ABT #487).
    // A terminalBlock states the same axis as familyDetails.clampType (screw / springCage /
    // pushIn / insulationDisplacement / barrier), 11,627 rows, and lands here too: the two are
    // one property under two schema spellings, never both present on one record (ABT #505).
    std::string termination;
    // mechanical.orientation (vertical / rightAngle / horizontal / mezzanine / edge / cable):
    // the axis the counterpart mates along. A vertical FPC connector was recommended for a
    // right-angle original with no orientation verdict at all (Qarlos 2026-11-08). Empty
    // when unstated.
    std::string orientation;
    // familyDetails.pluggable on a terminalBlock: "true" (a pluggable plug), "false" (a fixed
    // PCB block) or "" when unstated. A string, not a bool, because absence is a third state
    // and must never read as false (Qarlos 2026-11-08).
    std::string pluggable;
    // Family-variant identities, read only from the structured CONAS fields (never from a
    // description or an MPN), compared as identities when both records state one (owner,
    // 2026-11-12, "Identity when stated"). Empty when unstated.
    //   familyFpcFfc.actuatorType   (zif / nonZif / flip / slide / backflip): how the flex is
    //     locked in — a different actuator is a different insertion and latching design.
    //   familyCircular.shellSize    (vendor shell code: 'M8', 'M12', '13', '25' …),
    //   familyCircular.coding       (keying: 'A', 'B', 'D', 'N' …),
    //   familyCircular.couplingType (threaded / bayonet / pushPull / snap): the shell, the key
    //     and the coupling decide whether the mating half fits, locks and turns at all.
    std::string actuator_type;
    std::string shell_size;
    std::string coding;
    std::string coupling_type;
    // v29 (ABT #3070): familyDetails.tailLength, m — the solder-tail length of a pin header /
    // socket, stated by 91,629 of the catalogue rows (2026-12-08). Not carried, 2.79-3.18 mm
    // tail headers came back for Sullins NRBC040DFHN-RC, a 20.57 mm long-tail header, with
    // nothing said. NaN when unstated.
    double tail_length = kNaN();
    // v29 (ABT #3085): electrical.dielectricWithstandingVoltage, V — the proof voltage the
    // insulation between contacts withstands, stated by 123,733 catalogue rows (2026-12-08).
    // Not carried, a 750 V substitute for a 1000 V-rated original showed only 'unverified'
    // with nothing named. NaN when unstated.
    double dielectric_withstanding_voltage = kNaN();
    // v29 (ABT #3101): familyDetails.levels — a terminal block's number of wiring levels
    // (decks), stated by 10,356 catalogue rows (2026-12-08). Not carried, a multi-level block
    // came back for CUI TB0014-508-12BE, a single-level one, with nothing said. NaN when
    // unstated.
    double levels = kNaN();
    // v29 (ABT #3102): familyDetails.stackHeight, m — the mated board-to-board stack height,
    // stated by 1,931 catalogue rows (2026-12-08). Not carried, substitutes came back for
    // Amphenol 10159559-A30221RLF (10 mm stack) with no word about the board spacing. NaN when
    // unstated.
    double stack_height = kNaN();
    // v30 (ABT #3284): mating.matesWith[].matedHeight, m — the mated stack height with each listed
    // counterpart, the distinct figures ascending. Stated by 53,666 catalogue rows (2026-12-13;
    // 27,874 of them state two, one per counterpart series), none of which states
    // familyDetails.stackHeight. Not carried, 0.4-0.5 mm-pitch plugs came back 'recommended' for
    // Molex 5024306012 (1.0 mm mated) with no word about the board spacing. Empty when unstated.
    std::vector<double> mated_heights;
    // v34 (ABT #3652): familyDetails.wireGaugeRange — the conductors the wire side accepts, on a
    // terminalBlock / wireToBoard / wireToWire record; 31,438 state one (TAS 179d9a8). Not
    // carried, Molex 399200305 (10-35 mm2) came back for WAGO 2636-1355 (0.75-16 mm2) with nothing
    // said. Each end is NaN when unstated (4,449 records state a maximum area only).
    //   wire_area_*: m2. wire_awg_*: the AWG NUMBER, so wire_awg_min is the THICKEST wire (the
    //   records' own convention: minimumAwg 22, maximumAwg 28). 0 and below are real sizes
    //   (1/0 = 0, 4/0 = -3). The two are never converted into each other.
    double wire_area_min = kNaN();
    double wire_area_max = kNaN();
    double wire_awg_min = kNaN();
    double wire_awg_max = kNaN();
    // The record states a range in that unit that cannot be one (reversed, or an end that is no wire size): both its
    // ends are then left unstated above, and the cross-reference says so.
    bool wire_area_unusable = false;
    bool wire_awg_unusable = false;
    bool is_production = false;
};

struct ControllerRow : RowBase {
    double vref = kNaN();  // referenceVoltage.nominal, NaN when absent
    std::string category;  // function.category
    std::vector<std::string> topologies;  // normalized HS short names
    bool integrated_fet = false;
    bool integrated_driver = false;
    bool has_vref() const { return present(vref); }
    // CTAS carries no Vin/fsw ranges -> permissive window (matches selector.py).
    double vin_min() const { return 0.0; }
    double vin_max() const { return 1e12; }
    double fsw_min_khz() const { return 0.0; }
    double fsw_max_khz() const { return 1e12; }

    // v38 (Shannon D23, the gate-driver selector) — the CTAS electrical.gateDrive output stage
    // and the isolation a driver states, read verbatim. NaN / "" / empty = the record does not
    // state it; the selector EXCLUDES a part lacking a field a filter needs, never reads it as 0.
    double gd_source_peak = kNaN();     // A, gateDrive.sourceCurrentPeak
    double gd_sink_peak = kNaN();       // A, gateDrive.sinkCurrentPeak
    // V, gateDrive.driveVoltage minimum / maximum: the positive output-side drive-rail range.
    // A nominal-only driveVoltage states no range and leaves both NaN (gd_drive_v_nominal keeps
    // it for display). electrical.supplyVoltage is NOT read as the rail: on an isolated driver
    // it is the input-side supply (UCC21710 3-5.5 V).
    double gd_drive_v_min = kNaN();
    double gd_drive_v_max = kNaN();
    double gd_drive_v_nominal = kNaN();
    double gd_negative_bias_min = kNaN();  // V (<= 0), gateDrive.negativeBiasMin
    double gd_propagation_delay = kNaN();  // s, gateDrive.propagationDelay
    std::string gd_channel_configuration;  // gateDrive.channelConfiguration (CTAS enum)
    // gateDrive.outputLevels[].kind and [].output.kind, one entry per driven output.
    std::vector<std::string> gd_output_levels_kinds;
    std::vector<std::string> gd_output_kinds;
    double channel_count = kNaN();  // function.channelCount
    // function.isolation (CTAS controllerIsolation enum), "" = not stated.
    std::string isolation;
    // electrical.isolation (PEAS isolationRating) is present: by the schema the block is
    // "absent on non-isolated parts", so its presence states an isolated part.
    bool has_isolation_rating = false;
    std::string isolation_type;                 // electrical.isolation.isolationType
    double isolation_withstand_rms = kNaN();    // V rms, electrical.isolation.withstandVoltageRms
    double isolation_working_voltage = kNaN();  // V peak, electrical.isolation.workingVoltage
    double isolation_working_voltage_rms = kNaN();  // V rms, electrical.isolation.workingVoltageRms
    // Distributor unit-cost quotes, as MosfetRow::price_quotes ("" when none).
    std::string price_quotes;
};

// The families whose row can hold a second transistor (v37, ABT #2453): Row::other_die.
template <class Row> inline constexpr bool row_has_other_die = false;
template <> inline constexpr bool row_has_other_die<MosfetRow> = true;
template <> inline constexpr bool row_has_other_die<BjtRow> = true;
// Families whose rows carry measured curves, i.e. whose shard comes with a curve shard (v23).
template <class Row> inline constexpr bool row_has_curves = false;
template <> inline constexpr bool row_has_curves<MosfetRow> = true;
template <> inline constexpr bool row_has_curves<DiodeRow> = true;
template <> inline constexpr bool row_has_curves<CapacitorRow> = true;
template <> inline constexpr bool row_has_curves<MagneticRow> = true;
template <> inline constexpr bool row_has_curves<ConnectorRow> = true;

}  // namespace kelvin
