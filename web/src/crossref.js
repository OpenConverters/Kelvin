// The cross-reference model, shared by the UI and by anything else that must run
// the REAL cross-reference (Qarlos, the hourly auditor, drives this exact path).
//
// It used to live inside CrossRefView.vue, which meant the only way to exercise the
// production pipeline was to drive the browser. A second copy of this table would
// drift from it within a release, and an auditor comparing against a drifted copy
// audits a fiction — so there is one table, imported by both.
//
// Each entry mirrors CrossRef.hpp exactly: `spec` builds the flat spec block the
// ranker reads, `hardKeys` are the hard gates (reject edges), `accept`/`hardMin`
// pre-filter candidates at the ranker's OWN reject boundaries — the pre-gate never
// drops a part the ranker would have kept.
// The default engine is the browser one (WASM in a worker, shards over HTTP).
// It is INJECTABLE so a headless caller can supply the same WASM module loaded in
// Node with shards read off disk — same binary, same ranking, different transport.
// This seam is the whole reason the auditor can check the real pipeline instead of
// a re-implementation of it.
import * as browserEngine from './engine.js'

// Families the C++ ranker has a parameter model for (gates_for/primary_value_spec).
// Each entry mirrors CrossRef.hpp exactly: `spec` builds the flat spec block the
// ranker reads, `hardKeys` are the hard gates (reject edges), `accept`/`hardMin`
// pre-filters candidates at the ranker's OWN reject boundaries — the pre-gate
// never drops a part the ranker would have kept.
export const XREF = [
  {
    key: 'magnetic', label: 'Magnetics', category: 'magnetic',
    primary: { row: 'inductance', label: 'L', unit: 'H', acceptLo: 0.80, acceptHi: 1.25 },
    sameFacet: { f: 'device_type', label: 'device type' },
    hardKeys: ['saturation_current', 'rated_current'],
    // A ferrite bead lives in the magnetic catalogue but is not an inductor: it
    // has no inductance value at all, and is characterised by its impedance
    // CURVE. Ranking it against the inductor config would ask for a primary
    // value that does not exist, so the family adapts to the chosen original.
    variantFor: magneticVariantFor,
    // saturation_points is the record's WHOLE saturation table (v20 row field, built by the
    // engine's browse as [{current, percent_drop, temperature}], null criterion = not stated):
    // 10 % / 20 % / 30 % ratings are different numbers, the ranker compares them only at a
    // common criterion (ABT #2042), and an unknown-criterion Isat is held against the other
    // side's 10-30 % span — which needs every point, not the one nearest 20 % (Qarlos
    // 2026-11-08, BWVS00606045150T00 vs MSS6132T-123MLC). No table -> null, and the scalar is
    // compared as a basis-unknown value.
    // srf: the self-resonant frequency, compared like the bead's (Qarlos 2026-11-09).
    spec: (r) => ({ ...base(r), value_si: nz(r.inductance), saturation_current: nz(r.saturation_current),
      // The device type (inductor / transformer / ...): the both-unknown primary cap (owner
      // 2026-11-14, both_unknown_cap_applies) applies Isat / rated current to inductors only.
      device_type: r.device_type ?? '',
      saturation_points: Array.isArray(r.saturation_points) && r.saturation_points.length
        ? r.saturation_points : null,
      rated_current: nz(r.rated_current), dcr: nz(r.dcr), srf: nz(r.srf),
      // v34 (Alf 2026-12-24, ABT #2779): the maximum and the typical DCR the record states, null
      // when not that kind; the ranker compares the kind both records state.
      dcr_maximum: nz(r.dcr_maximum), dcr_typical: nz(r.dcr_typical),
      // v20 (Qarlos 2026-11-09): the operating range, which the substitute must cover at both
      // ends. Raw, NOT through nz(): a cold limit is negative and 0 degC is a real rating.
      // Absent -> null -> UNVERIFIED in the ranker.
      temp_min_C: r.temp_min_c ?? null, temp_max_C: r.temp_max_c ?? null,
      // v22 (owner 2026-11-13, R1): the inductance tolerance band the record states
      // (inductance minimum / maximum against the nominal), percent below / above. It narrows
      // the value PASS window; null = no band stated -> the +/-15 % window stands. Raw: a
      // 0 % side is a stated value, not absence.
      tolerance_minus_pct: r.inductance_tol_minus_pct ?? null,
      tolerance_plus_pct: r.inductance_tol_plus_pct ?? null,
      // v22 (owner 2026-11-13, Z5): the record's L(I) curve ({current: [A], ratio: [L/L0]}) and
      // whether the saturation table above was read off it. With a curve on both sides the
      // ranker compares the currents at the same inductance drop instead of the bare Isat.
      bias_curve: r.bias_curve && Array.isArray(r.bias_curve.current) ? r.bias_curve : null,
      saturation_from_curve: r.saturation_from_curve === true,
      // v22 (owner 2026-11-14): every L(I) curve the record states, per temperature
      // ([{x: [A], y: [H], temperature?}]), compared at each temperature both state.
      inductance_curves: r.inductance_curves ?? null,
      // v22 (owner 2026-11-14): the rated currents per temperature rise ({x: [K], y: [A],
      // temperature?: ambient degC}, one point or more); with both sides stating them the
      // rated current is compared at a common rise.
      rated_current_points: r.rated_current_points ?? null,
      // v22 (R2): the whole turnsRatios array (primary:secondary per secondary winding),
      // compared element-wise. null = not stated.
      turns_ratios: Array.isArray(r.turns_ratios) && r.turns_ratios.length ? r.turns_ratios : null,
      // v22 (W4): every wiring configuration's turnsRatios; the best-matching pair is credited.
      turns_ratio_configs: Array.isArray(r.turns_ratio_configs) && r.turns_ratio_configs.length
        ? r.turns_ratio_configs : null,
      // v26 (ABT #2665 follow-up): MAS part.shielded as 'yes' / 'no'; '' (unstated) -> null,
      // never 'no'. A shielded original against an unshielded substitute warns.
      shielded: r.shielded || null,
      // v29 (owner 2026-12-08, ABT #3199): MAS part.automotive as 'yes' / 'no'; '' (unstated)
      // -> null, never 'no'. A stated-automotive original is never 'recommended' against a
      // substitute not stated automotive.
      automotive: r.automotive || null,
      // v33 (owner 2026-12-21, ABT #3649): MAS part.application ('power' / 'signalProcessing' /
      // 'interferenceSuppression'), null when unstated. Two different stated applications are
      // major_review; one stated by a single record caps the pair below drop_in.
      application: r.application ?? null,
      // v34 (Alf 2026-12-25, ABT #4134): MAS part.numberOfWindings, null when unstated. Common-mode
      // chokes and transformers: two stated counts that differ are rejected.
      number_of_windings: nz(r.number_of_windings),
      ...magneticCurves(r) }),
    params: [
      { key: 'value', label: 'L', row: 'inductance', unit: 'H' },
      { key: 'turns_ratio', label: 'N', row: 'turns_ratio', unit: '' },
      { key: 'saturation_current', label: 'Isat', row: 'saturation_current', unit: 'A' },
      { key: 'rated_current', label: 'I rated', row: 'rated_current', unit: 'A' },
      { key: 'dcr', label: 'DCR', row: 'dcr', unit: 'Ω' },
      { key: 'srf', label: 'SRF', row: 'srf', unit: 'Hz' },
      { key: 'temp_max_C', label: 'T max', row: 'temp_max_c', unit: '°C' },
      { key: 'shielded', label: 'shielded', row: 'shielded', str: true },
      { key: 'application', label: 'application', row: 'application', str: true },
    ],
  },
  {
    key: 'capacitor', label: 'Capacitors', category: 'capacitor',
    primary: { row: 'capacitance', label: 'C', unit: 'F', acceptLo: 0.80, acceptHi: 4.00 },
    sameFacet: { f: 'technology', label: 'technology' },
    hardKeys: ['voltage'],
    // An AC-only original (line-safety X/Y) has no DC rating to gate on; its AC rating
    // stands in, and only then — a DC original is never gated on an AC figure.
    hardMin: [{ row: 'v_rated', factor: 0.9 }, { row: 'v_rated_ac', factor: 0.9, onlyWithout: 'v_rated' }],
    // `family` is the series name, and for a capacitor across the mains it was the
    // only place the IEC 60384-14 line-safety approval appeared until CAS gained
    // part.safetyClass (carried below as `safety_class`, v20, and read first by the
    // ranker); before that the vendors' own series names ("MKP-X1 R",
    // "MKP-X2", "MKP-Y2", "R47 X1 440 VAC") are the whole evidence base. Without it
    // the ranker compared a 560 V catalogue figure against 440 V and graded six X2
    // parts drop-in upgrades for an X1 original (ABT #557). The ranker reads it ONLY
    // when the ORIGINAL's series names a class, so nothing changes for the rest of
    // the catalogue.
    spec: (r) => ({ ...base(r), value_si: nz(r.capacitance), voltage: nz(r.v_rated), esr: nz(r.esr), ripple_current: nz(r.ripple_current_rms), technology: r.technology ?? '', dielectric_code: r.dielectric_code ?? '', family: r.family ?? '', voltage_ac: nz(r.v_rated_ac), esr_frequency: nz(r.esr_frequency), temp_min_C: r.temp_min_c, temp_max_C: r.temp_max_c,
      // v20 (Qarlos 2026-11-09): the frequency the ripple rating is stated at (a 100 Hz and a
      // 20 kHz rating are compared only on a common basis), and the IEC 60384-14 safety class
      // the record states (CAS part.safetyClass.class). Absent -> null, never a typical value.
      ripple_current_frequency: nz(r.ripple_current_frequency),
      // v22 (Qarlos r26): the temperature the ripple rating is stated at (85 vs 105 degC).
      ripple_current_temperature: r.ripple_current_temperature ?? null, safety_class: r.safety_class || null,
      // v22 (owner 2026-11-14): the measured curves, {x, y, temperature?, dc_bias?, frequency?} or
      // null — compared curve-vs-curve on their overlap (src/CrossRefCurves.hpp).
      esr_curve: r.esr_curve ?? null, impedance_curve: r.impedance_curve ?? null, capacitance_frequency_curve: r.capacitance_frequency_curve ?? null, esl_curve: r.esl_curve ?? null, capacitance_bias_curve: r.capacitance_bias_curve ?? null,
      // v22 (owner 2026-11-14): the ESR and its 100 kHz were read by Kelvin off the ESR curve,
      // not stated — the useful band of |Z| / ESL / ESR curves then starts at 1 MHz.
      esr_from_curve: r.esr_from_curve === true,
      // v22 (owner 2026-11-14): the ripple rating's own frequency / temperature tables, or null.
      ripple_f_curve: r.ripple_f_curve ?? null, ripple_t_curve: r.ripple_t_curve ?? null,
      // v20 (Qarlos 2026-11-09): the guaranteed capacitance band in farads, as the record states
      // its two ends (compared as farads, never turned into a percentage); the leaded form
      // (axial / radial, a land-pattern identity); and the qualified reliability level
      // (MIL / established reliability). Absent -> null, never a typical value.
      capacitance_min: nz(r.capacitance_min), capacitance_max: nz(r.capacitance_max),
      lead_form: r.lead_form || null,
      // ABT #3339 / #3406: the terminal form the record states ("leaded" / "snap-in" / "screw",
      // src/TerminalForm.hpp); null when it states none.
      terminal_form: r.terminal_form || null,
      // ABT #2783: the termination construction the record states ("standard" / "flexible"); null
      // when it states none, never read as standard.
      termination: r.termination ?? null,
      // ABT #3392: the automotive qualification the record states ("AEC-Q200" / "Automotive" /
      // "Non-automotive"; '' = not stated = an UNVERIFIED grade, never read as commercial).
      qualification: r.qualification ?? '',
      qualified_spec: r.qualified_spec || null, qualified_grade: r.qualified_grade || null,
      qualified_failure_rate: r.qualified_failure_rate ?? null,
      // v25 (owner 2026-11-21, C8): the body height's stated maximum (m); null unstated.
      height_max: nz(r.height_max),
      // v26 (ABT #2676): the rated endurance (h), graded higher-is-better on a common basis, the
      // rated (upper category) temperature temp_max_C; null when unstated (UNVERIFIED in the
      // ranker, never 0).
      endurance_h: nz(r.lifetime_endurance),
      // ABT #3217: the stated dissipation factor (tan delta, a fraction) and the frequency it is
      // stated at, compared lower-is-better on the ESR's frequency basis; null when unstated.
      dissipation_factor: nz(r.dissipation_factor),
      dissipation_factor_frequency: nz(r.dissipation_factor_frequency),
      // v32 (Alf ruling 193): true when the stated tan delta is a printed maximum only, false
      // when typical; a maximum compares with a maximum, a nominal with a nominal, mixed kinds
      // are UNVERIFIED (the engine throws when a stated tan delta comes without this flag).
      dissipation_factor_is_maximum: r.dissipation_factor_is_maximum }),
    params: [
      { key: 'value', label: 'C', row: 'capacitance', unit: 'F' },
      { key: 'voltage', label: 'V rated', row: 'v_rated', unit: 'V' },
      { key: 'voltage_ac', label: 'V rated AC', row: 'v_rated_ac', unit: 'V' },
      { key: 'esr', label: 'ESR', row: 'esr', unit: 'Ω' },
      { key: 'ripple_current', label: 'I ripple', row: 'ripple_current_rms', unit: 'A' },
      { key: 'endurance_h', label: 'endurance', row: 'lifetime_endurance', unit: 'h' },
      { key: 'dissipation_factor', label: 'tan δ', row: 'dissipation_factor', unit: '' },
    ],
  },
  {
    key: 'resistor', label: 'Resistors', category: 'resistor',
    primary: { row: 'resistance', label: 'R', unit: 'Ω', acceptLo: 0.95, acceptHi: 1.05 },
    sameFacet: null,
    hardKeys: [],
    // `family` is the device class: a chip resistor ARRAY ("Chip Resistor Array",
    // YAGEO YC/TC) is N isolated elements on 2N pads inside an ordinary chip
    // outline, so without it the ranker judged a 4-element array by body size
    // alone and called discrete 1206 chips drop-ins for it (ABT #481).
    // The power rating's temperature basis travels with it: a rating is stated AT an ambient
    // and derates along the record's curve above it, so the ranker compares the power each
    // part delivers at the ORIGINAL's rating temperature. Raw, NOT through nz(): 0 degC would
    // be a real temperature. Absent -> null, and the ranker reports the power UNVERIFIED
    // wherever the comparison needs the missing basis.
    spec: (r) => ({ ...base(r), value_si: nz(r.resistance), power_rating: nz(r.power_rating), tolerance_pct: r.tolerance != null && r.tolerance > 0 ? r.tolerance * 100 : null, family: r.family ?? '',
      power_rating_temperature: r.power_rating_temperature ?? null,
      derating_temperature: r.derating_temperature ?? null, derating_amplitude: r.derating_amplitude ?? null,
      // v19 (Qarlos 2026-11-08): the resistive element and the function the record states
      // (current sensing, pulse/surge withstanding) — a swap across either is not a drop-in;
      // the TCR, compared as a magnitude; and the operating range, which the substitute must
      // cover. Temperatures and TCR raw, NOT through nz(): 0 degC and a negative TCR are
      // stated values. Absent -> null -> UNVERIFIED in the ranker.
      technology: r.technology ?? '', tcr: r.tcr ?? null,
      temp_min_C: r.temp_min_c ?? null, temp_max_C: r.temp_max_c ?? null,
      current_sense: r.current_sense === true, pulse_withstanding: r.pulse_withstanding === true,
      // v21 (Qarlos r8/r10): the maximum continuous working voltage (RAS electrical.maxVoltage),
      // which the substitute must reach. Absent -> null -> UNVERIFIED in the ranker.
      max_voltage_V: nz(r.max_voltage),
      // ABT #3737: the maximum overload voltage (RAS electrical.maxOverloadVoltage), compared as
      // stated beside the working voltage. Absent -> null -> UNVERIFIED (one side) / no row.
      max_overload_voltage_V: nz(r.max_overload_voltage),
      // v22 (RAS 3ba21f6): the network structure the record states — element count
      // (electrical.numberOfElements, or the count of elements[]) and part.internalConnection.
      // Both graded as identities; null when unstated, never guessed.
      number_of_elements: nz(r.number_of_elements),
      internal_connection: r.internal_connection || null,
      // ABT #3327: the automotive qualification the record states ("AEC-Q200" / "Automotive";
      // '' = not stated = an UNVERIFIED grade, never read as commercial).
      qualification: r.qualification ?? '' }),
    params: [
      { key: 'value', label: 'R', row: 'resistance', unit: 'Ω' },
      { key: 'power_rating', label: 'P', row: 'power_rating', unit: 'W' },
      { key: 'tolerance_pct', label: 'tol', row: 'tolerance', unit: '%', scale: 100 },
      { key: 'tcr', label: 'TCR', row: 'tcr', unit: 'ppm/K' },
      { key: 'temp_max_C', label: 'T max', row: 'temp_max_c', unit: '°C' },
      { key: 'max_voltage_V', label: 'V max', row: 'max_voltage', unit: 'V' },
      { key: 'max_overload_voltage_V', label: 'V overload', row: 'max_overload_voltage', unit: 'V' },
    ],
  },
  {
    key: 'mosfet', label: 'MOSFETs', category: 'mosfet',
    // The pool is cut at the poolLimit parts nearest the original's primary rating (ABT #2965).
    poolNear: 'vds_rated',
    primary: null,
    sameFacet: { f: 'technology', label: 'technology' },
    hardKeys: ['vds'],
    hardMin: [{ row: 'vds_rated', factor: 0.9 }],
    // A P-channel part never substitutes for an N-channel one: keep the pool to the original's channel.
    sameStr: ['channel'],
    // A pair (an N- and a P-channel transistor in one package) is replaced by a pair only.
    sameBool: ['complementary_pair'],
    // vgs_threshold_typ (v20): the |typical| threshold, never read as a maximum — the ranker
    // uses it only to prove a substitute's maximum exceeds the original's (max >= typ).
    // qg_vgs: the Vgs the Qg is stated at; two Qg values are compared only on a common basis
    // (UNVERIFIED with a note when either states one the other does not match, ABT #3100).
    // coss_vds (v21): the Vds the Coss is stated at; the ranker compares two Coss values only
    // on a common basis (UNVERIFIED with a note otherwise).
    // die_configuration (v22): dual / complementary as stated; graded as an identity like the diode one.
    // internal_connection (v22): halfBridge / independent / commonDrain, graded the same way (owner 2026-11-13).
    spec: (r) => ({ ...base(r), vds: nz(r.vds_rated), id: nz(r.id_continuous), rds_on: nz(r.rds_on), qg: nz(r.qg_total), qg_vgs: nz(r.qg_vgs), coss: nz(r.coss), coss_vds: nz(r.coss_vds), vgs_threshold_max: nz(r.vgs_threshold_max), vgs_threshold_typ: nz(r.vgs_threshold_typ), rds_on_vgs: nz(r.rds_on_vgs), vgs_max: nz(r.vgs_max), technology: r.technology ?? '', qualification: r.qualification ?? '', channel: r.channel || null, die_configuration: r.die_configuration || null, internal_connection: r.internal_connection || null,
      // v22 (owner curve rule 2026-11-14): the measured curves and ambient ratings, as the row states them.
      ciss_curve: r.ciss_curve ?? null, coss_curve: r.coss_curve ?? null, crss_curve: r.crss_curve ?? null, rds_on_id_curve: r.rds_on_id_curve ?? null, rds_on_tj_curve: r.rds_on_tj_curve ?? null, qg_curve: r.qg_curve ?? null, id_ambient_curves: r.id_ambient_curves ?? null,
      // Maximum junction temperature (ABT #2679), graded like the diode's (kMosfet tj_max).
      // Raw, NOT through nz(): 0 degC would be a stated value. Absent -> null.
      tj_max: r.tj_max ?? null,
      // v27 (ABT #2845): the continuous power-dissipation rating (kMosfet power_dissipation,
      // the diode / BJT rating band). Absent -> null.
      power_dissipation: nz(r.power_dissipation),
      // Junction-to-case thermal resistance (ABT #3069, kMosfet rth_jc): higher WARNs, one side
      // stated -> unverified. Absent -> null.
      rth_jc: nz(r.rth_jc),
      // Body-diode reverse recovery (ABT #3133, kMosfet qrr / trr). Raw, NOT through nz(): a GaN
      // part's stated Qrr is 0. Absent -> null.
      qrr: r.qrr ?? null, trr: r.trr ?? null,
      // A T_A-only record's ambient-referred Id points (Alf 2026-12-09), raw arrays or null.
      // Never folded into `id`: the ranker compares them only with another record's ambient
      // ratings at a temperature both state.
      id_ambient_ta: r.id_ambient_ta ?? null, id_ambient_a: r.id_ambient_a ?? null,
      // v34 (ABT #4046): a record's time-limited Id and its ambient-only Pd, named in the notes
      // and never compared. Raw: 0 degC is a stated temperature.
      id_transient_ta: r.id_transient_ta ?? null, id_transient_a: r.id_transient_a ?? null,
      id_transient_s: r.id_transient_s ?? null, pd_ambient_ta: r.pd_ambient_ta ?? null,
      pd_ambient_w: r.pd_ambient_w ?? null, pd_ambient_limit_s: r.pd_ambient_limit_s ?? null,
      // v34 (ABT #4127): the pulsed drain current, read by the ranker only for a substitute that
      // states no continuous one. Never folded into `id`.
      id_pulsed: nz(r.id_pulsed),
      // v34 (ABT #4125): a Vds rating withdrawn with its source: named in a note, never compared.
      vds_withdrawn: nz(r.vds_withdrawn),
      // v34 (ABT #4196): every stated Id with its case temperature, raw arrays or null, and the
      // 100 degC rating beside a bare 25 degC one (compared only with a record stating points).
      id_points_tc: r.id_points_tc ?? null, id_points_a: r.id_points_a ?? null,
      id_100c: nz(r.id_100c) }),
    params: [
      { key: 'vds', label: 'Vds', row: 'vds_rated', unit: 'V' },
      { key: 'id', label: 'Id', row: 'id_continuous', unit: 'A' },
      { key: 'rds_on', label: 'Rds(on)', row: 'rds_on', unit: 'Ω' },
      { key: 'qg', label: 'Qg', row: 'qg_total', unit: 'C' },
      { key: 'tj_max', label: 'Tj max', row: 'tj_max', unit: '°C' },
      { key: 'power_dissipation', label: 'Pd', row: 'power_dissipation', unit: 'W' },
      { key: 'rth_jc', label: 'Rth(j-c)', row: 'rth_jc', unit: 'K/W' },
      { key: 'qrr', label: 'Qrr', row: 'qrr', unit: 'C' },
      { key: 'trr', label: 'trr', row: 'trr', unit: 's' },
    ],
  },
  {
    key: 'timing', label: 'Crystals', category: 'timeBase',
    // Frequency is the identity here, not a value to rank near — a 16 MHz part
    // is not a near-match for 12 MHz. The load-capacitance gate is the one that
    // matters most: a crystal is specified AT a CL, and the board's load network
    // is built for it.
    primary: null,
    sameFacet: { f: 'technology', label: 'technology',
      // The pool admits the technology crossings the ranker allows (timingTechnologiesAdmitted).
      values: (orig) => timingTechnologiesAdmitted(orig.technology) },
    // The frequency is the primary value: an oscillator without one is refused
    // (timingNeedsFrequency). primary stays null — the frequency is an exact identity
    // (exactNum below), not a value ranked by proximity.
    requiredPrimary: { key: 'frequency', label: 'frequency', applies: (orig) => timingNeedsFrequency(orig) },
    hardKeys: ['frequency', 'technology', 'load_capacitance'],
    // ... for a passive resonator only. An active oscillator (XO/TCXO/VCXO/OCXO/MEMS) carries
    // its own circuit and states no CL, and the ranker skips the CL gate for it; requiring
    // one marked every such original unverified for a field it cannot have (Qarlos r8 seed
    // 22460418, ATXAIG-H13-F-25.000MHZ-F25-T3).
    variantFor: timingVariantFor,
    // Equal within the representation epsilon (1e-9 = 0.001 ppm), never a band: the old
    // 1e-4 (100 ppm) pool let 25.00125 MHz and 24.9987 MHz parts in for a 25 MHz original,
    // and the ranker graded them 'pass' (Qarlos 2026-11-09). Matches the ranker's kTimeBase.
    exactNum: [{ row: 'frequency', tol: 1e-9 }],
    // A programmable original that states only its range takes candidates whose range covers
    // it; one that states a frequency also takes programmable blanks whose range contains it
    // (extraPool). Both mirror the ranker's programmable_frequency_fit (owner 2026-11-13).
    rangeFilters: timingProgrammableRangeFilters,
    extraPool: timingProgrammableBlankPool,
    spec: (r) => ({ ...base(r), subtype: r.device_type ?? '', technology: r.technology ?? '',
      device_type: r.device_type ?? '', frequency: nz(r.frequency),
      // v22: a programmable part's configurable span (TDAS electrical.frequencyRange), read by
      // the ranker between two programmable parts only.
      frequency_range_min: nz(r.frequency_min), frequency_range_max: nz(r.frequency_max),
      load_capacitance: nz(r.load_capacitance),
      load_capacitance_pF: r.load_capacitance != null ? r.load_capacitance * 1e12 : null,
      // v21: a three-terminal ceramic resonator's built-in load capacitors (TDAS
      // builtInCapacitance), compared by the ranker between two ceramic resonators.
      built_in_capacitance: nz(r.built_in_capacitance),
      // output_type and mode are hard identity keys in the ranker. Blank falls back to
      // null, NOT '': the ranker's ExactMatch counts '' as a stated value whenever the
      // other side states one, so an oscillator record with no outputType was REJECTED
      // as "an identity parameter differs" against an LVDS original — an unknown
      // reported as a mismatch, the same trap as the connector strings (ABT #505).
      esr: nz(r.esr), output_type: r.output_type || null, mode: r.mode || null,
      // v30 (ABT #3426): electrical.resonantImpedance, ohm, a ceramic resonator's ESR-equivalent:
      // a higher one warns; one side only is unverified with a note. null when unstated.
      resonant_impedance: nz(r.resonant_impedance),
      // v20: the control pin's function (none / outputEnable / standby / triState), a hard
      // identity key in the ranker; blank -> null for the same reason as output_type.
      enable_function: r.enable_function || null,
      // The supply range of an active oscillator: the substitute's must cover the
      // original's (the ranker REJECTS a shortfall at either end and skips the keys for a
      // passive crystal or resonator, which has no supply). Neither was passed, so a
      // 3.3 V-only and a 1.8 V-only XO ranked minor_review / upgrade for a 2.5 V original.
      supply_min_V: nz(r.vsupply_min), supply_max_V: nz(r.vsupply_max),
      // The steady-state supply current (TDAS supply.currentConsumption, A), compared by the
      // ranker's current_consumption spec (lower is better). It reached no row before v22, so
      // that comparison never ran (owner 2026-11-13, S3).
      current_consumption: nz(r.current_consumption),
      tolerance_ppm: r.frequency_tolerance != null ? r.frequency_tolerance * 1e6 : null,
      stability_ppm: r.frequency_stability != null ? r.frequency_stability * 1e6 : null,
      // An oscillator's RMS phase jitter (s), graded lower-is-better by the ranker (ABT #3115).
      // The row carried it since v22 but the spec never passed it. Null when unstated.
      rms_phase_jitter: nz(r.rms_phase_jitter),
      // v34 (ABT #3652): electrical.pullRange, the +/- fraction a VCXO / VCTCXO / DCXO can be
      // pulled: a lower one warns; one side only is unverified with a note. null when unstated.
      pull_range: nz(r.pull_range),
      // v34 (ABT #4143): electrical.spreadSpectrum, the modulation of a spread-spectrum clock: the
      // bandwidth as a fraction and the schema's mode string. null when the record states none.
      spread_bandwidth: nz(r.spread_bandwidth), spread_mode: r.spread_mode ?? null,
      // Raw, NOT through nz(): a cold limit is negative and 0 degC is a real rating. The
      // ranker's PARAM_SPECS compare both ends (ABT #2033, #2046).
      temp_min_C: r.temp_min_c ?? null, temp_max_C: r.temp_max_c ?? null }),
    params: [
      { key: 'frequency', label: 'f', row: 'frequency', unit: 'Hz' },
      { key: 'load_capacitance_pF', label: 'CL', row: 'load_capacitance', unit: 'F' },
      { key: 'built_in_capacitance', label: 'C built-in', row: 'built_in_capacitance', unit: 'F' },
      { key: 'esr', label: 'ESR', row: 'esr', unit: 'Ω' },
      { key: 'resonant_impedance', label: 'Z res', row: 'resonant_impedance', unit: 'Ω' },
      { key: 'tolerance_ppm', label: 'tol', row: 'frequency_tolerance', unit: 'ppm', scale: 1e6 },
      { key: 'supply_min_V', label: 'Vdd min', row: 'vsupply_min', unit: 'V' },
      { key: 'supply_max_V', label: 'Vdd max', row: 'vsupply_max', unit: 'V' },
      { key: 'current_consumption', label: 'Idd', row: 'current_consumption', unit: 'A' },
      { key: 'output_type', label: 'output', row: 'output_type', str: true },
      { key: 'enable_function', label: 'pin 1', row: 'enable_function', str: true },
      { key: 'stability_ppm', label: 'stab', row: 'frequency_stability', unit: 'ppm', scale: 1e6 },
      { key: 'rms_phase_jitter', label: 'jitter', row: 'rms_phase_jitter', unit: 's' },
      { key: 'pull_range', label: 'pull', row: 'pull_range', unit: 'ppm', scale: 1e6 },
      { key: 'spread_bandwidth', label: 'spread', row: 'spread_bandwidth', unit: '%', scale: 100 },
      { key: 'temp_min_C', label: 'T min', row: 'temp_min_c', unit: '°C' },
      { key: 'temp_max_C', label: 'T max', row: 'temp_max_c', unit: '°C' },
    ],
  },
  {
    key: 'connector', label: 'Connectors', category: 'connector',
    // The pool is cut at the poolLimit parts nearest the original's primary rating (ABT #2965).
    poolNear: 'rated_current',
    // Identity is family + position count; a 6-way terminal block is not a
    // 4-way one. Pitch is the land pattern — a connector record carries no body
    // outline, so it is the only footprint datum there is, and it must reach the
    // ranker: it was dropped here and a 2.54 mm part was graded a drop_in for a
    // 2.00 mm original (ABT #485). Contact plating, termination and mating cycles are
    // the rest of "does it mate", and the caveat used to declare all three absent from
    // the catalogue while 97,144 / 9,908 / 56,573 records stated them — the sentence
    // described what this file extracted, not what the records hold, so it told the
    // engineer a checkable gate was uncheckable (ABT #487).
    // The operating-temperature range is the other hard limit a connector record
    // states, and it was dropped the same way: a +105 degC substitute for a +125 degC
    // original came back "upgrade" on rated current alone, with no temperature row in
    // the verdict table at all (ABT #520).
    primary: null,
    sameFacet: { f: 'family', label: 'family' },
    hardKeys: ['family', 'positions', 'rated_current_A'],
    exactNum: [{ row: 'positions', tol: 1e-9 }],
    // What remains genuinely unchecked is the COUNTERPART, not the catalogue: 193,951
    // records name the series they mate with, but those lists are written per vendor and
    // no second source ever appears in one, so they cannot settle a cross-vendor swap.
    caveat: 'Board mount, contact pitch, plating, termination, mating-cycle rating, FPC actuator type and circular shell size, coding and coupling are compared where both records state one; the counterpart itself is NOT checked — no candidate is verified against the mating half already on your board. Confirm the pair mates before substituting.',
    // pitch_mm, not metres: the ranker's ParamSpec is keyed on it and an engineer
    // reads a connector pitch in millimetres. The shard stores SI metres. The
    // temperatures pass through raw, NOT through nz(): a cold limit is negative and
    // 0 degC is a real rating, so "positive" would discard both. EVERY optional identity
    // string falls back to null, NOT '': the ranker's ExactMatch counts '' as a stated
    // value and only treats it as unknown when BOTH sides are blank, so an original whose
    // record states no plating, polarity or interface FAILed every candidate that states
    // one — an unknown reported as a mismatch. polarity and interface_standard were still
    // passing '' when the RF interface started reaching them (ABT #505).
    spec: (r) => ({ ...base(r), family: r.family ?? '', positions: nz(r.positions),
      polarity: r.polarity || null, interface_standard: r.interface_standard || null,
      pitch_mm: r.pitch != null && r.pitch > 0 ? r.pitch * 1e3 : null,
      // mechanical.rows: positions / rows is the row the ranker's pin-field check runs
      // over (a small pitch difference adds up along a row). null when unstated.
      rows: nz(r.rows),
      rated_current_A: nz(r.rated_current), rated_voltage_V: nz(r.rated_voltage),
      // v22 (owner curve rule 2026-11-14): the per-contact current derating curve, as the row states it.
      current_ambient_curve: r.current_ambient_curve ?? null,
      temp_min_C: r.temp_min_c, temp_max_C: r.temp_max_c,
      contact_plating: r.contact_plating || null, termination: r.termination || null,
      // The board attach (mechanical.mountingStyle: smt / tht / pressFit / skedd / panel /
      // cable), under the key the ranker's shared mount gate reads for a connector
      // (compare_mount, which classifies press-fit, skedd, panel and cable as board
      // processes of their own). null when unstated: unverified, not refused.
      mounting: r.mount || null,
      // The mating-axis orientation (vertical / rightAngle / horizontal / mezzanine / edge /
      // cable): a vertical FPC connector for a right-angle original is a different
      // mechanical design. null when unstated: unverified with a note, never a match.
      orientation: r.orientation || null,
      // familyDetails.pluggable (terminal blocks): true = pluggable plug, false = fixed PCB
      // block, null = unstated. Tri-state on purpose: unstated is never 'fixed'.
      pluggable: r.pluggable === 'true' ? true : r.pluggable === 'false' ? false : null,
      // Family-variant identities (owner 2026-11-12, "Identity when stated"), straight from
      // the structured CONAS fields: familyFpcFfc.actuatorType and familyCircular.shellSize /
      // .coding / .couplingType. A stated difference rejects; one side only is unverified
      // with a note. null when unstated, never '' (an empty string would read as stated).
      actuator_type: r.actuator_type || null, shell_size: r.shell_size || null,
      coding: r.coding || null, coupling_type: r.coupling_type || null,
      mating_cycles: nz(r.mating_cycles),
      // v29 (ABT #3070): familyDetails.tailLength, m — a different solder-tail length warns
      // with both figures named; one side only is unverified with a note. null when unstated.
      tail_length_m: nz(r.tail_length),
      // v29 (ABT #3085): electrical.dielectricWithstandingVoltage, V — higher is better, a lower
      // one warns with both figures named. null when unstated.
      dielectric_withstanding_V: nz(r.dielectric_withstanding_voltage),
      // v29 (ABT #3101): familyDetails.levels, a terminal block's wiring decks — a different
      // count warns with both named; one side only is unverified with a note. null when unstated.
      levels: nz(r.levels),
      // v29 (ABT #3102): familyDetails.stackHeight, m — a different mated stack height warns
      // with both named; one side only is unverified with a note. null when unstated.
      stack_height_m: nz(r.stack_height),
      // v34 (ABT #3652): familyDetails.wireGaugeRange, m² and / or AWG numbers, never converted:
      // an end of the original's range the substitute does not cover warns; one side only is
      // unverified with a note. The AWG numbers pass raw, NOT through nz(): 0 is 1/0 and 4/0 is
      // -3. *_unusable: the record's range is reversed or impossible and was read as unstated.
      wire_area_min: nz(r.wire_area_min), wire_area_max: nz(r.wire_area_max),
      wire_awg_min: r.wire_awg_min ?? null, wire_awg_max: r.wire_awg_max ?? null,
      wire_area_unusable: r.wire_area_unusable === true,
      wire_awg_unusable: r.wire_awg_unusable === true,
      // v30 (ABT #3284): mating.matesWith[].matedHeight, m, the distinct mated heights per
      // counterpart: none in common fails, one side only is unverified with a note. null when
      // unstated.
      mated_heights_m: Array.isArray(r.mated_heights) && r.mated_heights.length ? r.mated_heights : null }),
    params: [
      { key: 'positions', label: 'pos', row: 'positions', unit: '' },
      { key: 'pitch_mm', label: 'pitch', row: 'pitch', unit: 'm' },
      { key: 'rated_current_A', label: 'I/contact', row: 'rated_current', unit: 'A' },
      { key: 'rated_voltage_V', label: 'V rated', row: 'rated_voltage', unit: 'V' },
      { key: 'temp_max_C', label: 'T max', row: 'temp_max_c', unit: '°C' },
      { key: 'contact_plating', label: 'plating', row: 'contact_plating', str: true },
      { key: 'mounting', label: 'mount', row: 'mount', str: true },
      { key: 'orientation', label: 'orientation', row: 'orientation', str: true },
      { key: 'tail_length_m', label: 'tail', row: 'tail_length', unit: 'm' },
      { key: 'dielectric_withstanding_V', label: 'DWV', row: 'dielectric_withstanding_voltage', unit: 'V' },
      { key: 'stack_height_m', label: 'stack', row: 'stack_height', unit: 'm' },
      { key: 'mated_height_m', label: 'mated h', row: 'mated_heights', unit: 'm', list: true },
    ],
  },
  {
    key: 'diode', label: 'Diodes', category: 'diode',
    // The pool is cut at the poolLimit parts nearest the original's primary rating (ABT #2965).
    poolNear: 'vrrm_rated',
    // vrrm compares the MARKED breakdown voltage. For a zener that is half the spec:
    // the A grade and the B grade of a BZX84-A3V6 are both marked 3.6 V and guarantee
    // 3.56-3.64 V and 3.42-3.78 V respectively. The band was dropped here, so every
    // candidate scored "vrrm: pass" on the nominal and nothing in the result said the
    // grade was wider — or, for a record that states none, unknown (ABT #488).
    primary: null,
    sameFacet: { f: 'technology', label: 'type' },
    hardKeys: ['vrrm'],
    hardMin: [{ row: 'vrrm_rated', factor: 0.9 }],
    // The bounds travel in volts (the note quotes them) and the grade as a percentage,
    // which is what the ranker's ParamSpec compares — the shard stores it as a fraction,
    // the way the resistor tolerance is stored. NOT through nz(): a 0 % band would be a
    // stated value, not an absence, and 'positive' would silently discard it.
    // Recovery is the same case, now that the shard tells the two apart (ABT #489): the
    // 260 records stating Qrr = 0 are sicSchottky/schottky, where zero is the measurement
    // — no minority charge to recover — and nz() would report the one class of diode
    // whose recovery IS its selling point as having no recovery data at all.
    // A zener's Vz is matched, not floored: the ranker rejects one whose Vz lies outside
    // the original's breakdown band (Qarlos 2026-11-08), so the pool is cut at that edge
    // instead of at 0.9x Vrrm — otherwise 800 rows of wrong-voltage zeners fill the pool
    // and the genuine equivalents never reach the ranker.
    variantFor: (orig) => (orig?.technology === 'zener' ? ZENER_VARIANT : null),
    // A bridge rectifier (internal_connection 'bridge') and a non-bridge diode are never
    // substitutes either way: the ranker rejects the pair (owner 2026-12-03, ABT #2768), so a
    // bridge original's pool is cut to stated bridges at that same edge. A non-bridge original
    // keeps its pool (browse has no exclusion filter); the ranker rejects the bridges in it.
    rangeFilters: (orig) => (orig?.internal_connection === 'bridge' ? { internal_connection: ['bridge'] } : {}),
    // vrrm_withdrawn: v34 (ABT #4125), a rating withdrawn with its source: named, never compared.
    spec: (r) => ({ ...base(r), vrrm: nz(r.vrrm_rated), if_avg: nz(r.if_avg_rated), vf: nz(r.vf_typ),
      vrrm_withdrawn: nz(r.vrrm_withdrawn),
      power_dissipation: nz(r.power_dissipation),
      qrr: r.qrr ?? null, trr: r.trr ?? null, technology: r.technology ?? '',
      // The stated die configuration fixes the basis of if_avg (a 'dual' package's
      // forwardCurrent is per leg): the ranker compares it only like with like and leaves
      // it UNVERIFIED when one side is multi-die and the other states no configuration.
      // null when unstated, never guessed from the MPN.
      die_configuration: r.die_configuration || null,
      internal_connection: r.internal_connection || null,
      // How many diodes the package holds (SAS electrical.numberOfElements, or the count of
      // dies[]), graded as an identity beside the die configuration. null when unstated.
      number_of_elements: nz(r.number_of_elements),
      vz_min_V: nz(r.vz_min), vz_max_V: nz(r.vz_max),
      vz_tolerance_pct: r.vz_tolerance != null ? r.vz_tolerance * 100 : null,
      // tvs / esd protection specs, each with the impulse it is stated at: the ranker
      // compares a surge rating only against one stated at the SAME waveform
      // (ABT #2036, #2040, #2041, #2048-#2051). Empty waveform = not stated.
      clamping_voltage: nz(r.clamping_voltage), clamping_current: nz(r.clamping_current),
      peak_pulse_power: nz(r.peak_pulse_power), peak_pulse_current: nz(r.peak_pulse_current),
      junction_capacitance: nz(r.junction_capacitance),
      // v21 (Qarlos r8 seed 22774605): the reverse voltage Cj is stated at — the ranker compares
      // two capacitances only on a common bias. Raw, NOT through nz(): 0 V is a real basis.
      junction_capacitance_vr: r.junction_capacitance_vr ?? null,
      // v22 (owner 2026-11-13, Y5): the forward current Vf is stated at — the ranker compares two
      // forward voltages only at a common test current.
      vf_test_current: nz(r.vf_test_current),
      // v22 (owner curve rule 2026-11-14): the measured Vf(If), Ir(Vr) and Cj(Vr) curves, as the row states them.
      vf_curve: r.vf_curve ?? null, ir_curve: r.ir_curve ?? null, cj_curve: r.cj_curve ?? null,
      clamping_waveform: r.clamping_waveform ?? '',
      peak_pulse_power_waveform: r.peak_pulse_power_waveform ?? '',
      peak_pulse_current_waveform: r.peak_pulse_current_waveform ?? '',
      // v25 (Qarlos r32): the record's stated TVS / ESD polarity ('unidirectional' |
      // 'bidirectional'); null when unstated. The ranker prefers it over the part-number decode.
      tvs_polarity: r.tvs_polarity || null,
      // v25 (owner 2026-11-21, C3): the zener test current Vz is stated at (A); null unstated.
      vz_test_current: nz(r.vz_test_current),
      // v26 (owner 2026-11-29, ABT #2609): the non-repetitive surge current I_FSM (A), graded
      // higher-is-better; null when unstated (UNVERIFIED in the ranker, never 0).
      surge_current: nz(r.surge_current),
      // ABT #3166 (lead 2026-12-08, R1): the reverse leakage current Ir (A), graded
      // lower-is-better (higher WARNs); null when unstated (UNVERIFIED in the ranker, never 0).
      reverse_leakage: nz(r.reverse_leakage),
      // v27 (owner 2026-12-03, ABT #2768): a bridge rectifier's rated OUTPUT current (A, SAS
      // electrical.rectifiedOutputCurrent), graded bridge-vs-bridge only; null when unstated,
      // never 0 and never read as a per-diode if_avg.
      rectified_output_current: nz(r.rectified_output_current),
      // v27 (ABT #2855): the IEC 61000-4-2 contact / air ESD withstand ratings (V), graded
      // higher-is-better; null when unstated (UNVERIFIED in the ranker, never 0).
      esd_voltage_contact: nz(r.esd_voltage_contact), esd_voltage_air: nz(r.esd_voltage_air),
      // v20 (Qarlos 2026-11-09): the junction temperature maximum, which the substitute must
      // reach (lower = FAIL), and the qualification the record states ('' = not stated =
      // UNKNOWN grade to the ranker, never "commercial").
      tj_max: r.tj_max ?? null, qualification: r.qualification ?? '' }),
    params: [
      { key: 'vrrm', label: 'Vrrm', row: 'vrrm_rated', unit: 'V' },
      { key: 'if_avg', label: 'If avg', row: 'if_avg_rated', unit: 'A' },
      { key: 'rectified_output_current', label: 'Io bridge', row: 'rectified_output_current', unit: 'A' },
      { key: 'vf', label: 'Vf', row: 'vf_typ', unit: 'V' },
      { key: 'qrr', label: 'Qrr', row: 'qrr', unit: 'C' },
      { key: 'trr', label: 'trr', row: 'trr', unit: 's' },
      { key: 'vz_tolerance_pct', label: 'Vbr tol', row: 'vz_tolerance', unit: '%', scale: 100 },
      { key: 'power_dissipation', label: 'Pd', row: 'power_dissipation', unit: 'W' },
      { key: 'clamping_voltage', label: 'Vc', row: 'clamping_voltage', unit: 'V' },
      { key: 'peak_pulse_power', label: 'Ppk', row: 'peak_pulse_power', unit: 'W' },
      { key: 'peak_pulse_current', label: 'Ipp', row: 'peak_pulse_current', unit: 'A' },
      { key: 'junction_capacitance', label: 'Cj', row: 'junction_capacitance', unit: 'F' },
      { key: 'surge_current', label: 'IFSM', row: 'surge_current', unit: 'A' },
      { key: 'reverse_leakage', label: 'Ir', row: 'reverse_leakage', unit: 'A' },
      { key: 'esd_voltage_contact', label: 'ESD contact', row: 'esd_voltage_contact', unit: 'V' },
      { key: 'esd_voltage_air', label: 'ESD air', row: 'esd_voltage_air', unit: 'V' },
    ],
  },
  {
    key: 'igbt', label: 'IGBTs', category: 'igbt',
    // The pool is cut at the poolLimit parts nearest the original's primary rating (ABT #2965).
    poolNear: 'vces_rated',
    // The ranker's IGBT model (owner 2026-11-15): Vces is the hard gate (below 0.9x
    // rejects), Ic a soft one (critical_ratings("igbt")), Vce(sat) lower-is-better — compared
    // only at a common stated collector current, UNVERIFIED otherwise (owner 2026-12-03) —
    // and Tj max must be reached (kIgbt), plus the Si / SiC process check shared with the
    // MOSFET and the diode.
    primary: null,
    sameFacet: { f: 'technology', label: 'technology' },
    hardKeys: ['vces'],
    hardMin: [{ row: 'vces_rated', factor: 0.9 }],
    spec: (r) => ({ ...base(r), vces: nz(r.vces_rated), ic: nz(r.ic_continuous),
      vce_sat: nz(r.vce_sat), vce_sat_ic: nz(r.vce_sat_ic), technology: r.technology ?? '',
      rth_jc: nz(r.rth_jc), eoff: nz(r.eoff),
      short_circuit_time: nz(r.short_circuit_time),
      // ABT #4011 (rule R1): gate voltage rating, gate charge, turn-on energy; a worse one WARNs.
      gate_voltage_max: nz(r.gate_voltage_max), qg: nz(r.qg), eon: nz(r.eon),
      // Rule R7 (ABT #3089): SAS part.antiParallelDiode as stated; null when the record states
      // neither (unknown, never read as "no diode").
      anti_parallel_diode: r.anti_parallel_diode_stated === true ? r.anti_parallel_diode === true : null,
      // ABT #3245: SAS part.isolatedPackage as stated, null when the record states neither, and
      // the tab isolation voltage (Vrms).
      isolated_package: r.isolated_package_stated === true ? r.isolated_package === true : null,
      isolation_voltage: nz(r.isolation_voltage),
      // ABT #3641: the built-in collector-emitter clamp of an ignition IGBT (V).
      clamp_voltage: nz(r.clamp_voltage),
      // Every stated Ic with its case temperature (ABT #3183), raw arrays or null.
      ic_points_tc: r.ic_points_tc ?? null, ic_points_a: r.ic_points_a ?? null,
      // Raw, NOT through nz(): 0 degC would be a stated value. Absent -> null.
      tj_max: r.tj_max ?? null }),
    params: [
      { key: 'vces', label: 'Vces', row: 'vces_rated', unit: 'V' },
      { key: 'ic', label: 'Ic', row: 'ic_continuous', unit: 'A' },
      { key: 'vce_sat', label: 'Vce(sat)', row: 'vce_sat', unit: 'V' },
      { key: 'tj_max', label: 'Tj max', row: 'tj_max', unit: '°C' },
      { key: 'rth_jc', label: 'Rth(j-c)', row: 'rth_jc', unit: 'K/W' },
      { key: 'eoff', label: 'Eoff', row: 'eoff', unit: 'J' },
      { key: 'eon', label: 'Eon', row: 'eon', unit: 'J' },
      { key: 'qg', label: 'Qg', row: 'qg', unit: 'C' },
      { key: 'gate_voltage_max', label: 'Vge max', row: 'gate_voltage_max', unit: 'V' },
      { key: 'short_circuit_time', label: 'tsc', row: 'short_circuit_time', unit: 's' },
      // statedRow: the row flag that says the boolean is stated (yes / no), else '—' (R7).
      { key: 'anti_parallel_diode', label: 'diode', row: 'anti_parallel_diode', statedRow: 'anti_parallel_diode_stated' },
      { key: 'isolated_package', label: 'isolated tab', row: 'isolated_package', statedRow: 'isolated_package_stated' },
      { key: 'isolation_voltage', label: 'Viso', row: 'isolation_voltage', unit: 'V' },
      { key: 'clamp_voltage', label: 'Vclamp', row: 'clamp_voltage', unit: 'V' },
    ],
  },
  {
    key: 'varistor', label: 'Varistors', category: 'varistor',
    // The varistor voltage is the primary value (primary_value_spec("varistor"): PASS within
    // +/-5 %, accept +/-10 %, the marking's own tolerance); the clamping voltage must not
    // rise, the surge current must not fall and the capacitance must not grow (kVaristor).
    // The maximum continuous DC and AC voltages are hard gates for every varistor, the energy
    // rating for a metal-oxide (disc / block) original only (owner 2026-11-15,
    // critical_ratings / varistor_energy_applies): any value below the original's rejects. They
    // are NOT pre-gated in the pool: a candidate whose record omits one is UNVERIFIED in the
    // ranker, not refused, and a range filter would drop it.
    primary: { row: 'varistor_voltage', label: 'V varistor', unit: 'V', acceptLo: 0.90, acceptHi: 1.10 },
    sameFacet: { f: 'technology', label: 'type' },
    hardKeys: ['max_continuous_dc_voltage', 'max_continuous_ac_voltage'],
    // The ranker's varistor_energy_applies: energy is a hard key for a metalOxide original only.
    // The key is the pulse the original states: its 2 ms figure when that is the only one
    // (ABT #4024), else the 10/1000 us one.
    variantFor: (orig) => (orig?.technology === 'metalOxide'
      ? { hardKeys: ['max_continuous_dc_voltage', 'max_continuous_ac_voltage',
          nz(orig.energy_absorption) == null && nz(orig.energy_absorption_2ms) != null
            ? 'energy_absorption_2ms' : 'energy_absorption'] }
      : null),
    spec: (r) => ({ ...base(r), value_si: nz(r.varistor_voltage),
      clamping_voltage: nz(r.clamping_voltage), peak_surge_current: nz(r.peak_surge_current),
      max_continuous_dc_voltage: nz(r.max_continuous_dc_voltage), capacitance: nz(r.capacitance),
      max_continuous_ac_voltage: nz(r.max_continuous_ac_voltage),
      energy_absorption: nz(r.energy_absorption),
      energy_absorption_2ms: nz(r.energy_absorption_2ms),  // v34 (ABT #4024)
      // v34 (ABT #4023): which figure the disc's diameter (length_m) is, 'nominal' / 'maximum' /
      // 'minimum' or null, and the minimum stated beside it: different kinds do not compare.
      diameter_kind: r.diameter_kind ?? null, diameter_min: nz(r.diameter_min),
      // v25 (Qarlos r32/r33): the impulse the surge current is rated at ('' = not stated) and
      // the current the clamping voltage is measured at; the ranker compares each rating only
      // on a common basis. The operating range, raw (0 degC is a stated value).
      surge_waveform: r.surge_waveform ?? '', clamping_current: nz(r.clamping_current),
      temp_min_C: r.temp_min_c ?? null, temp_max_C: r.temp_max_c ?? null,
      technology: r.technology ?? '' }),
    params: [
      { key: 'value', label: 'V varistor', row: 'varistor_voltage', unit: 'V' },
      { key: 'max_continuous_dc_voltage', label: 'V dc max', row: 'max_continuous_dc_voltage', unit: 'V' },
      { key: 'max_continuous_ac_voltage', label: 'V ac max', row: 'max_continuous_ac_voltage', unit: 'V' },
      { key: 'energy_absorption', label: 'E', row: 'energy_absorption', unit: 'J' },
      { key: 'energy_absorption_2ms', label: 'E 2 ms', row: 'energy_absorption_2ms', unit: 'J' },
      { key: 'clamping_voltage', label: 'V clamp', row: 'clamping_voltage', unit: 'V' },
      { key: 'peak_surge_current', label: 'I surge', row: 'peak_surge_current', unit: 'A' },
      { key: 'capacitance', label: 'C', row: 'capacitance', unit: 'F' },
      { key: 'temp_max_C', label: 'T max', row: 'temp_max_c', unit: '°C' },
    ],
  },
  {
    key: 'analog', label: 'Analog ICs', category: 'analog',
    // Device type (op-amp / comparator / ADC ...) and channel count are the ranker's
    // identities (is_hard_param("analog")): a dual is not a quad, so the pool is cut at the
    // channel count like the connector's positions. The rest is kAnalog: the supply range,
    // GBW / slew rate (higher), offset / drift / bias (lower, as magnitudes), CMRR, quiescent
    // current per channel, rail-to-rail input / output, a comparator's propagation delay and
    // output stage, resolution, sample rate and a switch's on-resistance. The package fit is
    // the shared footprint / mount gate on the case code (owner 2026-11-15).
    primary: null,
    sameFacet: { f: 'device_type', label: 'device type' },
    hardKeys: ['subtype', 'channels'],
    exactNum: [{ row: 'channels', tol: 1e-9 }],
    // subtype falls back to null, NOT '': ExactMatch reads '' as a stated value (ABT #505).
    // Offset and bias raw, NOT through nz(): a signed value is stated, and the ranker
    // compares them as magnitudes.
    spec: (r) => ({ ...base(r), subtype: r.device_type || null, channels: nz(r.channels),
      supply_min_V: nz(r.vsupply_min), supply_max_V: nz(r.vsupply_max),
      gbw: nz(r.gain_bandwidth), slew_rate: nz(r.slew_rate),
      input_offset_voltage: r.input_offset_voltage ?? null,
      input_bias_current: r.input_bias_current ?? null,
      cmrr_db: nz(r.cmrr), resolution: nz(r.resolution), sample_rate: nz(r.sample_rate),
      // v24 (owner 2026-11-15): the axes kAnalog compared but no row carried. The rail-to-rail
      // flags arrive as 'yes' / 'no' / '' (unstated) and the output stage as stated; '' -> null,
      // NOT '' (ExactMatch / ClassMatch read '' as a stated value, ABT #505).
      offset_drift: nz(r.offset_drift), quiescent_current: nz(r.quiescent_current),
      propagation_delay: nz(r.propagation_delay), on_resistance: nz(r.on_resistance),
      rail_to_rail_input: r.rail_to_rail_input || null,
      rail_to_rail_output: r.rail_to_rail_output || null,
      output_stage: r.output_stage || null,
      // An ADC's conversion architecture (SAR / deltaSigma / pipeline ...): an identity for an
      // ADC original (is_hard_param("analog"); Qarlos 2026-11-20). '' -> null, NOT '' (ABT #505).
      architecture: r.architecture || null,
      // A switch's pole/throw arrangement (SPST-NO / SPST-NC / SPDT ...) or a multiplexer's
      // ratio (8:1 / 4:1 x2 / Crosspoint/exchange ...): an identity for those two subtypes
      // (is_hard_param("analog"); Qarlos r32-33). '' -> null, NOT '' (ABT #505).
      configuration: r.configuration || null,
      // A digital isolator's channels per direction (owner 2026-11-21, B4): each an identity.
      // Raw, NOT through nz(): 0 reverse channels is a stated count; unstated arrives null.
      forward_channels: r.forward_channels ?? null,
      reverse_channels: r.reverse_channels ?? null,
      // An instrumentation amplifier's specified gain range, V/V (owner 2026-11-21, B5): the
      // substitute must cover it (kAnalog gain_min / gain_max).
      gain_min: nz(r.minimum_gain), gain_max: nz(r.maximum_gain),
      // A digital isolator's electricals (owner 2026-11-21, B7): the withstand isolation
      // voltage (V RMS) with its test duration; the ranker compares it for an isolator
      // original only.
      isolation_voltage_V: nz(r.isolation_voltage_rms),
      isolation_duration_s: nz(r.isolation_duration_s),
      // The operating range, compared for EVERY analog subtype (owner 2026-11-21, B11): both
      // ends covered, one-sided = note, no cap. Raw, NOT through nz(): a cold limit is negative
      // and 0 degC is a stated value; unstated arrives null.
      temp_min_C: r.temp_min_c ?? null,
      temp_max_C: r.temp_max_c ?? null,
      // A difference amplifier's fixed on-chip gain, V/V (owner 2026-11-21, B12): an identity.
      fixed_gain: nz(r.fixed_gain),
      // v26 (ABT #2660): a converter's signal-to-noise ratio (dB), graded higher-is-better, and
      // the input frequency it is specified at (Hz), its basis. Null when unstated (UNVERIFIED
      // in the ranker, never 0); the frequency raw, NOT through nz().
      snr_db: nz(r.snr), snr_frequency: r.snr_frequency ?? null,
      // v27 (ABT #2875): the qualification the record states, verbatim ('' = not stated =
      // UNKNOWN grade to the ranker, never "commercial"), as for the MOSFET / diode specs.
      qualification: r.qualification ?? '',
      // v27 (ABT #2933): a digital isolator's maximum data rate per channel (bit/s), graded
      // higher-is-better with the sample rate's rule. Null when unstated.
      data_rate: nz(r.data_rate),
      // v27 (ABT #2977): the -3 dB on-path bandwidth (Hz), graded higher-is-better with the
      // GBW's rule for a switch / multiplexer original. Null when unstated.
      bandwidth: nz(r.bandwidth),
      // v27 (ABT #2931): a switch's / multiplexer's charge injection (C), raw, NOT through nz():
      // signed as the datasheet prints it, and 0 is stated. Disclosed by the ranker, never
      // graded (no rule is set for it).
      charge_injection: r.charge_injection ?? null,
      // v27 (ABT #2932): a digital isolator's default output state ('high' / 'low'), '' -> null,
      // NOT '' (ABT #505). Two different stated levels WARN (owner 2026-12-05).
      default_output_state: r.default_output_state || null,
      // v27 (ABT #2949): the number of shutdown pins in a stated pinout, raw, NOT through nz():
      // 0 is a stated count (a pinout without shutdown); null when the record states no pinout.
      // An amplifier's enable / disable pins count too (ABT #3287).
      // A substitute with fewer than the original FAILs a feature row (owner 2026-12-05).
      shutdown_pins: r.shutdown_pins ?? null,
      // v27 (ABT #3146): a converter's SFDR (dB), on the SNR's measurementFrequency basis; a
      // lower one WARNs (rule R1). Null when unstated.
      sfdr_db: nz(r.sfdr),
      // v27 (ABT #3125): a stated pinout's contiguous 1..N pin count, raw; null when unstated.
      pinout_pins: r.pinout_pins ?? null,
      // v27 (ABT #3170): a digital isolator's output enable ('yes' / 'no'), '' -> null (ABT #505).
      output_enable: r.output_enable || null,
      // v27 (ABT #3169): a digital isolator's integrated isolated DC-DC: maximum output current
      // (A) and output-voltage window (V). Null when unstated.
      isolated_power_current: nz(r.isolated_power_current),
      isolated_power_vout_min: nz(r.isolated_power_vout_min),
      isolated_power_vout_max: nz(r.isolated_power_vout_max),
      // v27 (ABT #3171): a digital isolator's CMTI (V/s); a lower one WARNs (rule R1).
      cmti: nz(r.cmti),
      // ABT #3731: an op-amp's rated output current (A); a lower one WARNs (rule R1).
      output_current: nz(r.output_current),
      // v33 (Alf 2026-12-24, ABT #4064): the stated insulation class ('functional' / 'basic' /
      // 'supplementary' / 'double' / 'reinforced'), null when unstated. A lower one FAILs.
      isolation_class: r.isolation_class ?? null,
      // v34 (ABT #4065): a converter's INL in LSB; the ranker compares it as a fraction of full
      // scale (LSB / 2^resolution), a higher one WARNs (rule R1).
      integral_nonlinearity: nz(r.integral_nonlinearity),
      // v34 (ABT #3145): the digital interfaces the record states, a list of the AAS enum
      // strings, null when it states none. No common one FAILs.
      digital_interface: r.digital_interface ?? null,
      // v34 (ABT #3652): an isolator's surge isolation voltage (V), creepage and clearance (m); a
      // lower one WARNs (rule R1).
      surge_isolation_voltage: nz(r.surge_isolation_voltage),
      creepage_m: nz(r.creepage), clearance_m: nz(r.clearance),
      // v34 (ABT #4107): a digital potentiometer's end-to-end resistance (ohm; outside the
      // original's tolerance rejects), wiper positions (fewer FAILs), tolerance (a fraction),
      // temperature coefficient (ppm/K, signed, raw), configuration ('potentiometer' / 'rheostat').
      total_resistance: nz(r.total_resistance), wiper_positions: nz(r.wiper_positions),
      resistance_tolerance: nz(r.resistance_tolerance),
      temperature_coefficient: r.temperature_coefficient ?? null,
      potentiometer_configuration: r.potentiometer_configuration ?? null,
      // v34 (ABT #4108): a DAC's update rate (S/s; lower FAILs), settling time (s; longer FAILs)
      // and output stage (the AAS enum string; current against voltage rejects).
      update_rate: nz(r.update_rate), settling_time: nz(r.settling_time),
      dac_output_type: r.dac_output_type ?? null }),
    // For an ADC original the architecture is a hard key too, so an ADC that does not state it
    // is not a verified original (the FAE honesty rule); for a switch or a multiplexer the
    // configuration is. Other subtypes compare neither.
    variantFor: (orig) => (orig?.device_type === 'adc'
      ? { hardKeys: ['subtype', 'channels', 'architecture'] }
      : orig?.device_type === 'analogSwitch' || orig?.device_type === 'multiplexer'
        ? { hardKeys: ['subtype', 'channels', 'configuration'] }
        : orig?.device_type === 'digitalIsolator'
          ? { hardKeys: ['subtype', 'channels', 'forward_channels', 'reverse_channels'] }
          : orig?.device_type === 'differenceAmplifier'
            ? { hardKeys: ['subtype', 'channels', 'fixed_gain'] }
            : null),
    params: [
      { key: 'channels', label: 'ch', row: 'channels', unit: '' },
      { key: 'architecture', label: 'arch', row: 'architecture', str: true },
      { key: 'configuration', label: 'config', row: 'configuration', str: true },
      { key: 'forward_channels', label: 'fwd ch', row: 'forward_channels', unit: '' },
      { key: 'reverse_channels', label: 'rev ch', row: 'reverse_channels', unit: '' },
      { key: 'supply_min_V', label: 'Vsup min', row: 'vsupply_min', unit: 'V' },
      { key: 'supply_max_V', label: 'Vsup max', row: 'vsupply_max', unit: 'V' },
      { key: 'gbw', label: 'GBW', row: 'gain_bandwidth', unit: 'Hz' },
      { key: 'slew_rate', label: 'SR', row: 'slew_rate', unit: 'V/s' },
      { key: 'input_offset_voltage', label: 'Vos', row: 'input_offset_voltage', unit: 'V' },
      { key: 'input_bias_current', label: 'Ib', row: 'input_bias_current', unit: 'A' },
      { key: 'cmrr_db', label: 'CMRR', row: 'cmrr', unit: 'dB' },
      { key: 'offset_drift', label: 'Vos drift', row: 'offset_drift', unit: 'V/K' },
      { key: 'quiescent_current', label: 'Iq/ch', row: 'quiescent_current', unit: 'A' },
      { key: 'rail_to_rail_input', label: 'RRI', row: 'rail_to_rail_input', str: true },
      { key: 'rail_to_rail_output', label: 'RRO', row: 'rail_to_rail_output', str: true },
      { key: 'propagation_delay', label: 'tpd', row: 'propagation_delay', unit: 's' },
      { key: 'output_stage', label: 'output', row: 'output_stage', str: true },
      { key: 'resolution', label: 'bits', row: 'resolution', unit: '' },
      { key: 'sample_rate', label: 'fs', row: 'sample_rate', unit: 'S/s' },
      { key: 'on_resistance', label: 'Ron', row: 'on_resistance', unit: 'Ω' },
      { key: 'gain_min', label: 'G min', row: 'minimum_gain', unit: 'V/V' },
      { key: 'gain_max', label: 'G max', row: 'maximum_gain', unit: 'V/V' },
      { key: 'isolation_voltage_V', label: 'Viso', row: 'isolation_voltage_rms', unit: 'Vrms' },
      { key: 'temp_min_C', label: 'T min', row: 'temp_min_c', unit: '°C' },
      { key: 'temp_max_C', label: 'T max', row: 'temp_max_c', unit: '°C' },
      { key: 'fixed_gain', label: 'G', row: 'fixed_gain', unit: 'V/V' },
      { key: 'snr_db', label: 'SNR', row: 'snr', unit: 'dB' },
      { key: 'data_rate', label: 'data rate', row: 'data_rate', unit: 'bit/s' },
      { key: 'bandwidth', label: 'BW', row: 'bandwidth', unit: 'Hz' },
      { key: 'charge_injection', label: 'Qinj', row: 'charge_injection', unit: 'C' },
      { key: 'default_output_state', label: 'default out', row: 'default_output_state', str: true },
      { key: 'shutdown_pins', label: 'SHDN/EN pins', row: 'shutdown_pins', unit: '' },
      { key: 'sfdr_db', label: 'SFDR', row: 'sfdr', unit: 'dB' },
      { key: 'output_enable', label: 'OE', row: 'output_enable', str: true },
      { key: 'cmti', label: 'CMTI', row: 'cmti', unit: 'V/s' },
      { key: 'isolation_class', label: 'insulation', row: 'isolation_class', str: true },
      { key: 'output_current', label: 'Iout', row: 'output_current', unit: 'A' },
      { key: 'integral_nonlinearity', label: 'INL', row: 'integral_nonlinearity', unit: 'LSB' },
      { key: 'digital_interface', label: 'interface', row: 'digital_interface', str: true },
      { key: 'surge_isolation_voltage', label: 'Vsurge', row: 'surge_isolation_voltage', unit: 'V' },
      { key: 'creepage_m', label: 'creepage', row: 'creepage', unit: 'm' },
      { key: 'clearance_m', label: 'clearance', row: 'clearance', unit: 'm' },
      { key: 'update_rate', label: 'update rate', row: 'update_rate', unit: 'S/s' },
      { key: 'settling_time', label: 'tsettle', row: 'settling_time', unit: 's' },
      { key: 'dac_output_type', label: 'DAC out', row: 'dac_output_type', str: true },
      { key: 'total_resistance', label: 'Rab', row: 'total_resistance', unit: 'Ω' },
      { key: 'wiper_positions', label: 'positions', row: 'wiper_positions', unit: '' },
      { key: 'resistance_tolerance', label: 'Rab tol', row: 'resistance_tolerance', unit: '%', scale: 100 },
      { key: 'temperature_coefficient', label: 'Rab TC', row: 'temperature_coefficient', unit: 'ppm/K' },
      { key: 'potentiometer_configuration', label: 'pot config', row: 'potentiometer_configuration', str: true },
    ],
  },
  {
    key: 'bjt', label: 'BJTs', category: 'bjt',
    // The pool is cut at the poolLimit parts nearest the original's primary rating (ABT #2965).
    poolNear: 'vceo_rated',
    // The ranker's BJT model (owner 2026-11-15), on the IGBT / MOSFET pattern: Vceo is the
    // hard gate (below 0.9x rejects), Ic a soft one (critical_ratings("bjt")); the polarity is
    // an identity (an NPN never substitutes for a PNP), so the pool keeps to the original's;
    // the guaranteed minimum hFE, fT, the power rating, Vce(sat) (only at a common stated collector
    // current, owner 2026-12-03) and Tj max are graded (kBjt). The
    // package is the shared footprint / mount gate on the case code (owner 2026-11-15).
    primary: null,
    sameFacet: null,
    hardKeys: ['vceo'],
    hardMin: [{ row: 'vceo_rated', factor: 0.9 }],
    sameStr: ['polarity'],
    // Pre-biased ("digital") is an identity too (CrossRef.hpp fails plain vs pre-biased either
    // way), so it cuts the pool: otherwise the 800-row pool of a pre-biased original is filled
    // in file order by plain BJTs and the digital transistors with its R1 / R2 never reach the
    // ranker. Every browse row states it (BjtRow.prebiased is a bool set from the record's
    // biasResistors block, absent = plain), so no unstated row exists for the gate to drop; a
    // shard without the field throws on the unknown filter instead of silently ungating.
    // A pair (an NPN and a PNP in one package) is replaced by a pair only.
    sameBool: ['prebiased', 'complementary_pair'],
    spec: (r) => ({ ...base(r), vceo: nz(r.vceo_rated), ic: nz(r.ic_continuous),
      hfe_min: nz(r.hfe_min), hfe_ic: nz(r.hfe_ic), transition_frequency: nz(r.transition_frequency),
      power_dissipation: nz(r.power_dissipation), polarity: r.polarity || null,
      vce_sat: nz(r.vce_sat), vce_sat_ic: nz(r.vce_sat_ic),
      // Raw, NOT through nz(): 0 degC would be a stated value. Absent -> null.
      tj_max: r.tj_max ?? null,
      technology: r.technology ?? '',
      // v27 (ABT #2990): the qualification the record states, verbatim ('' = not stated = an
      // UNKNOWN grade to the ranker, never commercial), as for the MOSFET / diode / analog rows.
      qualification: r.qualification ?? '',
      // Built-in bias resistors (v25, ABT #2445): a pre-biased ("digital") transistor is not a
      // drop-in for a plain one, nor for one with other R1 / R2 (CrossRef.hpp). prebiased is
      // stated either way by the record (the block's presence); null only when the row carries
      // no such field. R1 / R2 null when unstated; an omitted R2 is OPEN (bias_r2_open).
      prebiased: typeof r.prebiased === 'boolean' ? r.prebiased : null,
      bias_r1: nz(r.bias_r1), bias_r2: nz(r.bias_r2),
      bias_r2_open: r.bias_r2_open === true,
      // v30 (ABT #3032): Darlington pair or single transistor as stated; null when the record
      // states neither (unknown, never read as single).
      darlington: r.darlington_stated === true ? r.darlington : null,
      // v27 (ABT #3093): the collector-base voltage rating V_CBO; null when unstated.
      vcbo: nz(r.vcbo_rated),
      // v27 (ABT #3187): the stated maximum hFE (the gain group's upper bound); null when unstated.
      hfe_max: nz(r.hfe_max),
      // v34 (ABT #4026): a pre-biased transistor's maximum forward / reverse input voltage, V;
      // null when unstated.
      input_voltage_max: nz(r.input_voltage_max),
      input_reverse_voltage_max: nz(r.input_reverse_voltage_max),
      // v34 (ABT #3652): a dual's total package power, W; null when unstated.
      package_power_dissipation: nz(r.package_power_dissipation),
      // v34 (ABT #3739): the basis power_dissipation is stated at ('case' / 'ambient' / 'board');
      // null when unstated. The ranker compares two ratings only on the same stated basis.
      power_dissipation_basis: r.power_dissipation_basis ?? null,
      // v29 (Alf 2026-12-09): dual / its internal connection as stated (a dual is read from its
      // identical dies); graded as identities like the MOSFET's. null when unstated.
      die_configuration: r.die_configuration || null,
      internal_connection: r.internal_connection || null }),
    params: [
      { key: 'vceo', label: 'Vceo', row: 'vceo_rated', unit: 'V' },
      { key: 'vcbo', label: 'Vcbo', row: 'vcbo_rated', unit: 'V' },
      { key: 'ic', label: 'Ic', row: 'ic_continuous', unit: 'A' },
      { key: 'hfe_min', label: 'hFE min', row: 'hfe_min', unit: '' },
      { key: 'hfe_max', label: 'hFE max', row: 'hfe_max', unit: '' },
      { key: 'transition_frequency', label: 'fT', row: 'transition_frequency', unit: 'Hz' },
      { key: 'power_dissipation', label: 'P', row: 'power_dissipation', unit: 'W' },
      { key: 'vce_sat', label: 'Vce(sat)', row: 'vce_sat', unit: 'V' },
      { key: 'tj_max', label: 'Tj max', row: 'tj_max', unit: '°C' },
      { key: 'polarity', label: 'polarity', row: 'polarity', str: true },
      { key: 'bias_r1', label: 'R1', row: 'bias_r1', unit: 'Ω' },
      // openRow: the row flag that says this resistor is stated OPEN (shown 'open', not '—').
      { key: 'bias_r2', label: 'R2', row: 'bias_r2', unit: 'Ω', openRow: 'bias_r2_open' },
      { key: 'input_voltage_max', label: 'Vin max', row: 'input_voltage_max', unit: 'V' },
      { key: 'input_reverse_voltage_max', label: 'Vin rev', row: 'input_reverse_voltage_max', unit: 'V' },
      { key: 'package_power_dissipation', label: 'P package', row: 'package_power_dissipation', unit: 'W' },
    ],
  },
]

// Zener view of the diode catalogue: same comparison model, but the pool is cut at the
// ranker's own zener-voltage reject edge (src/CrossRef.hpp, kZenerEdgeTol / kZenerPointTol):
// the substitute's Vz (vrrm_rated: its nominal, else its band midpoint) inside the
// original's stated band, or within 1 % of its Vz when it states no band. Nothing the
// ranker would keep is dropped.
const ZENER_EDGE_TOL = 1e-3
const ZENER_POINT_TOL = 0.01
const ZENER_VARIANT = {
  hardMin: [],
  rangeFilters: (orig) => {
    const lo = nz(orig.vz_min), hi = nz(orig.vz_max), v = nz(orig.vrrm_rated)
    if (lo != null && hi != null && hi >= lo) {
      return { vrrm_rated: { min: lo * (1 - ZENER_EDGE_TOL), max: hi * (1 + ZENER_EDGE_TOL) } }
    }
    if (v != null) return { vrrm_rated: { min: v * (1 - ZENER_POINT_TOL), max: v * (1 + ZENER_POINT_TOL) } }
    return {}
  },
}

// The measured curves a magnetic row carries (v22, owner 2026-11-14: "compare ALL existing
// graphs"), passed to the ranker as they come off the row (the shared curve shape {x, y,
// conditions...} as the capacitor's, plus mode on a CMC's |Z|; null when the record states none). The ranker compares each one both records carry, curve vs curve
// (src/CrossRefMagneticCurves.hpp). Shared by the inductor and the impedance (bead) models.
const MAGNETIC_CURVE_KEYS = ['impedance_curve', 'resistance_curve', 'reactance_curve',
  'dm_impedance_curve', 'cm_insertion_loss_curve', 'dm_insertion_loss_curve']
export function magneticCurves(r) {
  const out = {}
  for (const k of MAGNETIC_CURVE_KEYS) out[k] = r[k] ?? null
  // v29 (owner 2026-12-08, ABT #3077): a |Z| rating stated at ONE frequency away from 100 MHz
  // (742792901: 2900 ohm at 90 MHz) — no curve of its own, so the ranker reads the
  // substitute's |Z|(f) curve at that frequency. null = no such rating.
  out.impedance_spot = nz(r.impedance_spot)
  out.impedance_spot_freq = nz(r.impedance_spot_freq)
  return out
}

// Ferrite-bead view of the magnetic catalogue. Its primary axis is impedance at
// 100 MHz — the number the whole industry quotes — but the ranker also compares
// the peak of the measured curve and the frequency it occurs at, because parts
// with identical Z@100MHz routinely peak in completely different bands.
const BEAD_VARIANT = {
  category: 'chipBead',
  primary: null,
  // The pool is cut at the poolLimit parts nearest the original's |Z| at 100 MHz (ABT #2965).
  poolNear: 'impedance_100mhz',
  sameFacet: { f: 'device_type', label: 'device type' },
  hardKeys: [],
  spec: (r) => ({ ...base(r), impedance_100mhz: nz(r.impedance_100mhz),
    impedance_peak: nz(r.impedance_peak), impedance_peak_freq: nz(r.impedance_peak_freq),
    srf: nz(r.srf), dcr: nz(r.dcr), rated_current: nz(r.rated_current),
    // v34 (Alf 2026-12-24, ABT #2779): as on the inductor model.
    dcr_maximum: nz(r.dcr_maximum), dcr_typical: nz(r.dcr_typical),
    // The operating range, compared as for an inductor (the ranker's kChipBead carries the
    // magnetic rule): MFBA3V1608K-471-R (to 150 degC) took a 125 degC MMZ1608 as 'upgrade'
    // because the bead spec never passed it (Qarlos r9 seed 23088792). Raw, NOT through
    // nz(): a cold limit is negative and 0 degC is a real rating.
    temp_min_C: r.temp_min_c ?? null, temp_max_C: r.temp_max_c ?? null,
    // v22 (owner 2026-11-14): the device type (a signal CMC ranked by this model opens its
    // curves' useful band at 150 kHz, not 1 MHz) and the rated currents per temperature rise,
    // as on the inductor model.
    device_type: r.device_type ?? '',
    rated_current_points: r.rated_current_points ?? null,
    // v29 (owner 2026-12-08, ABT #3199): MAS part.automotive, as on the inductor model.
    automotive: r.automotive || null,
    // v33 (owner 2026-12-21, ABT #3649): MAS part.application, as on the inductor model.
    application: r.application ?? null,
    // v34 (Alf 2026-12-25, ABT #4134): the winding count, for a signal CMC ranked by this model.
    number_of_windings: nz(r.number_of_windings),
    ...magneticCurves(r) }),
  params: [
    { key: 'impedance_100mhz', label: 'Z@100M', row: 'impedance_100mhz', unit: 'Ω' },
    { key: 'impedance_peak', label: 'peak Z', row: 'impedance_peak', unit: 'Ω' },
    { key: 'impedance_peak_freq', label: 'peak @', row: 'impedance_peak_freq', unit: 'Hz' },
    { key: 'dcr', label: 'DCR', row: 'dcr', unit: 'Ω' },
    { key: 'rated_current', label: 'I rated', row: 'rated_current', unit: 'A' },
    { key: 'temp_min_C', label: 'T min', row: 'temp_min_c', unit: '°C' },
    { key: 'temp_max_C', label: 'T max', row: 'temp_max_c', unit: '°C' },
    { key: 'application', label: 'application', row: 'application', str: true },
  ],
}

// A common-mode choke is typed as one (MAS electrical[0].subtype 'commonModeChoke') and its
// `inductance` is its COMMON-MODE inductance. A power CMC states it and is ranked on it by
// the inductor model, within its own device type (sameFacet). A signal CMC states no
// inductance at all, only its common-mode |Z| curve ("160 ohm at 100 MHz" is its headline,
// MAS impedancePoints: "Common-mode impedance vs. frequency"), so the inductor model asked it
// for an L it does not have and refused it: ACM-21-161M-T, "no L value in the catalogue"
// (Qarlos 2026-11-09, seed 20889483; 383 CMC records state a |Z| curve and no inductance).
// Rule: a CMC with no inductance and a 100 MHz |Z| is ranked by the impedance model the
// bead uses, still within its own device type, so it is only ever compared with other CMCs.
// A CMC with neither stays on the inductor model and is refused for the missing L, honestly.
const CMC_IMPEDANCE_VARIANT = { ...BEAD_VARIANT }

// A cable core (MAS subtype 'cableCore': a clamp-on / sleeve ferrite on a cable, 597 records)
// states no inductance — its datasheet IS its |Z|(f) curve — so the inductor model refused
// every one for "no L value" and its impedance was never compared (graph inventory item 11,
// owner 2026-11-14). It takes the impedance model, within its own device type (sameFacet), so
// a cable core is only ever ranked against cable cores: the 100 MHz |Z| when the record
// samples near 100 MHz, and its |Z|(f) curve against the other's in the useful band. A cable
// core with no |Z| on record at all (no 100 MHz value, no curve of two samples) stays on the
// inductor model and is refused for the missing L, as a bare CMC is.
// Two axes of its own (owner 2026-11-14): the largest cable that passes through it
// (maximumCableOuterDiameter; the substitute must take at least the original's) and the
// number of cable passes its |Z| is stated for (numberTurns; must match). Not stated by the
// substitute while the original states it -> UNVERIFIED, capped at minor_review (ranker).
const CABLE_CORE_VARIANT = {
  ...BEAD_VARIANT,
  spec: (r) => ({ ...BEAD_VARIANT.spec(r),
    cable_max_diameter_m: nz(r.cable_max_diameter), number_turns: nz(r.number_turns),
    // v34 (Alf 2026-12-25, ABT #4138): 'solidRing' / 'snapOn' / 'split' / 'screwable', null when
    // unstated. Two different forms warn (at most minor_review).
    mounting_form: r.mounting_form ?? null }),
  params: [
    { key: 'cable_max_diameter_m', label: 'cable Ø max', row: 'cable_max_diameter', unit: 'm' },
    { key: 'number_turns', label: 'passes', row: 'number_turns', unit: '' },
    { key: 'mounting_form', label: 'form', row: 'mounting_form', str: true },
    ...BEAD_VARIANT.params,
  ],
}

export function magneticVariantFor(orig) {
  if (orig?.device_type === 'chipBead') return BEAD_VARIANT
  if (orig?.device_type === 'commonModeChoke' && nz(orig.inductance) == null &&
      nz(orig.impedance_100mhz) != null) return CMC_IMPEDANCE_VARIANT
  if (orig?.device_type === 'cableCore' && nz(orig.inductance) == null &&
      (nz(orig.impedance_100mhz) != null || Array.isArray(orig.impedance_curve?.x)))
    return CABLE_CORE_VARIANT
  return null
}

// The ranker's is_passive_resonator (CrossRefClasses.hpp), on the same two fields: the
// technology decides when stated, the device type otherwise. Keep the two in step.
export function isPassiveResonator(technology, deviceType) {
  const t = String(technology ?? '').toLowerCase()
  if (t) {
    if (['oscillator', 'tcxo', 'vcxo', 'ocxo', 'mems', 'programmable'].some((k) => t.includes(k))) return false
    return ['crystal', 'quartz', 'resonator'].some((k) => t.includes(k))
  }
  const d = String(deviceType ?? '').toLowerCase()
  return d.includes('crystal') || d.includes('resonator')
}

// The ranker's timing_technology_cross (CrossRefClasses.hpp), on the TDAS oscillatorTechnology
// enum strings: the technology is an identity except the two crossings the owner allowed
// (2026-11-13). 'memsQuartz': a MEMS oscillator and a quartz XO, either direction (the ranker
// caps it at major_review with a note). 'tcxoUpgrade': a TCXO for a quartz-XO original only
// (at most minor_review, an upgrade). 'same' for equal strings, null for every other pair.
// Keep the two in step.
export function timingTechnologyCross(original, substitute) {
  if (original === substitute) return 'same'
  const pair = (a, b) => original === a && substitute === b
  if (pair('mems', 'crystalOscillator') || pair('crystalOscillator', 'mems')) return 'memsQuartz'
  if (pair('crystalOscillator', 'tcxo')) return 'tcxoUpgrade'
  return null
}

// The technologies a timing original's candidate pool admits: its own, plus every value the
// ranker accepts across (timingTechnologyCross). Without this the pool pre-gate filtered on the
// original's technology alone and the ranker never saw an allowed crossing.
export const TIMING_TECHNOLOGIES = ['quartzCrystal', 'ceramicResonator', 'crystalOscillator',
  'tcxo', 'vcxo', 'ocxo', 'mems', 'siliconRC', 'programmable']
export function timingTechnologiesAdmitted(technology) {
  const out = [technology]
  for (const t of TIMING_TECHNOLOGIES) {
    if (t !== technology && timingTechnologyCross(technology, t) != null) out.push(t)
  }
  return out
}

// Frequency is a timing part's primary value (owner, 2026-11-13): an oscillator original with
// none on record is refused, as any family refuses an original missing its primary value. Not
// for a 555 timer (timeBase.timer), which has no frequency of its own. A 'programmable' blank
// is refused the same way unless it states its programmable range (TDAS
// electrical.frequencyRange, shard v22), which is then its frequency datum (owner 2026-11-13;
// this replaced a blanket exemption for programmable parts).
export function timingHasProgrammableRange(orig) {
  return orig?.technology === 'programmable' && nz(orig?.frequency_min) != null &&
    nz(orig?.frequency_max) != null
}
export function timingNeedsFrequency(orig) {
  return orig?.device_type === 'oscillator' && !timingHasProgrammableRange(orig)
}

// The ranker's programmable_frequency_fit, as pool filters. Range ends are widened by the
// representation epsilon the ranker compares them within (same_stated_value), so the pre-gate
// never drops a part the ranker would keep.
const RANGE_EPS = 1e-9
// A programmable original stating only a range: the candidate's range must cover it.
export function timingProgrammableRangeFilters(orig) {
  if (!timingHasProgrammableRange(orig) || nz(orig.frequency) != null) return {}
  return { frequency_min: { max: orig.frequency_min * (1 + RANGE_EPS) },
           frequency_max: { min: orig.frequency_max * (1 - RANGE_EPS) } }
}
// A programmable original stating a frequency: besides the exact-frequency pool, programmable
// BLANKS (no frequency of their own) whose range contains it. Returns the second pool's
// filters, derived from the first pool's, and the row predicate that keeps only blanks; null
// when it does not apply.
export function timingProgrammableBlankPool(orig, filters) {
  const f0 = nz(orig?.frequency)
  if (orig?.technology !== 'programmable' || f0 == null) return null
  const alt = { ...filters }
  delete alt.frequency
  alt.technology = ['programmable']
  alt.frequency_min = { max: f0 * (1 + RANGE_EPS) }
  alt.frequency_max = { min: f0 * (1 - RANGE_EPS) }
  return { filters: alt, keep: (r) => nz(r.frequency) == null }
}

const ACTIVE_TIMEBASE_VARIANT = { hardKeys: ['frequency', 'technology'] }
// A programmable blank original stating its range and no frequency: the range is the datum
// the comparison turns on, so its absence (not the frequency's) is what makes it unverified.
const PROGRAMMABLE_RANGE_VARIANT = { hardKeys: ['frequency_range_min', 'frequency_range_max', 'technology'] }

export function timingVariantFor(orig) {
  if (!orig || isPassiveResonator(orig.technology, orig.device_type)) return null
  if (timingHasProgrammableRange(orig) && nz(orig.frequency) == null) return PROGRAMMABLE_RANGE_VARIANT
  return ACTIVE_TIMEBASE_VARIANT
}

// Shard rows carry 0 (fixed fields) or null (nullable fields) for "not in the
// datasheet" — both mean UNKNOWN to the ranker, never a real datum.
export function nz(v) { return v != null && v > 0 ? v : null }

// Fields every category contributes regardless of its electrical parameters:
// identity (drives the AEC-Q / voltage MPN decode), physical size and case code
// (the footprint + mount-type gates), and lifecycle. Dimensions are metres, as
// the shard stores them; the engine falls back to resolving the case code when a
// record has no mechanical drawing.
export function base(r) {
  return {
    mpn: r.mpn,
    manufacturer: r.manufacturer, // the MPN decodes use this maker's numbering only (ABT #3932, #3933)
    length_m: nz(r.lengthM),
    width_m: nz(r.widthM),
    height_m: nz(r.heightM),
    case_code: r.caseCode ?? '',
    mount: r.mount ?? '',
    // A leaded body's lead pitch (m): its land pattern, which the body outline is not.
    // null when unstated — the footprint check then cannot pass a leaded part on its box.
    lead_pitch_m: nz(r.leadPitchM),
    is_production: r.is_production,
    // manufacturerInfo.status as stated (null = not stated; v24, owner 2026-11-15): the ranker
    // reads null as 'status not stated' (UNVERIFIED), a stated non-production status as a WARN.
    lifecycle_status: r.lifecycleStatus,
    // v34: the distinct statuses / packages the part's orderable codes state ('' among them when
    // some code states none). The ranker consults them when the part itself states no status
    // (ABT #4012) or no case (ABT #3642).
    order_code_statuses: Array.isArray(r.orderCodeStatuses) ? r.orderCodeStatuses : [],
    order_code_packages: Array.isArray(r.orderCodePackages) ? r.orderCodePackages : [],
    // Every provenance entry of the record is retracted: the ranker treats its data as
    // unverified (ABT #2035).
    provenance_retracted: r.provenanceRetracted === true,
    // v26 (owner 2026-11-29, ABT #2608): every provenance entry of the record is
    // 'inferredNotVerified' — nothing in it was read from the part's datasheet. The ranker gives
    // such a substitute a caveat note and caps it below drop_in.
    provenance_inferred_only: r.provenanceInferredOnly === true,
    // v22 (owner 2026-11-13): the datasheet fields resting ONLY on retracted provenance while
    // other fields have a live source ("electrical.reverseVoltage", ...). The ranker reads a
    // comparison drawn from one of them as UNVERIFIED and names the retraction.
    retracted_fields: Array.isArray(r.provenanceRetractedFields) ? r.provenanceRetractedFields : [],
    retraction_reason: r.provenanceRetractionReason ?? '',
    // A leaded L x W x T body with no height whose record does not say which of L and W
    // stands up from the board: the row carries no box and the ranker reports the
    // footprint UNVERIFIED with a note (v20).
    box_axes_ambiguous: r.boxAxesAmbiguous === true,
  }
}

// The second transistor of a complementary pair as a row of its own, null for every other part.
// A browse row holds the N-channel / NPN one in its own fields and the other's in other_die.
export function otherDieRow(r) {
  if (!r.other_die) return null
  const { other_die, matchedDies, ...part } = r
  return { ...part, ...other_die }
}

const DIE_LABEL = { nChannel: 'N', pChannel: 'P', npn: 'NPN', pnp: 'PNP' }
// A figure of a part as shown: one text, or for a pair each transistor's, named by its polarity,
// when they differ. text(row) reads it from one transistor's row.
export function perDie(r, text) {
  const other = r && otherDieRow(r)
  const own = text(r)
  if (!other || text(other) === own) return own
  return [r, other].map((d) => `${DIE_LABEL[d.channel ?? d.polarity]} ${text(d)}`).join(' / ')
}

// The verdict of one parameter: of a pair, the worse of its two rows.
const VERDICT_ORDER = ['pass', 'unverified', 'warn', 'fail']
export function worstVerdict(params, name) {
  const found = (params ?? []).filter((p) => p.name === name).map((p) => VERDICT_ORDER.indexOf(p.verdict))
  return found.length ? VERDICT_ORDER[Math.max(...found)] : 'unverified'
}

// What the ranker compares for a row: the family's projection, and for a pair the same projection
// of its second transistor.
export function specOf(f, r) {
  const spec = f.spec(r), other = otherDieRow(r)
  return other ? { ...spec, other_die: f.spec(other) } : spec
}

// Collision-proof row key: two vendors can ship the same MPN string, so the
// caller-side identity is manufacturer+mpn. It travels in `_key`, which the
// engine echoes verbatim — NOT in `mpn` (which must stay the real part number,
// because the AEC-Q and rated-voltage gates decode it) and NOT in `id`, which is
// the MOSFET DRAIN-CURRENT parameter. Using `id` silently overwrote the current
// and disabled that comparison entirely.
const SEP = '␟'
export const keyOf = (r) => `${r.manufacturer}${SEP}${r.mpn}`

// The FAE honesty rule (CrossRef.hpp): with the original's hard-gate specs
// unknown, no candidate may rank as a clean 'recommended'.
//
// The rule is expressed ONCE, over spec keys, and projected to display labels for
// prose. A consumer that must decide whether to present an unverified cross-reference
// at all has to match on something stable: 'saturation_current' survives someone
// improving the table, 'Isat' does not.
export function originalMissingKeys(f, spec) {
  const miss = []
  if (f.primary && spec.value_si == null) miss.push('value_si')
  for (const k of f.hardKeys) {
    if (spec[k] == null) miss.push(k)
  }
  return miss
}

// The same absences, named the way the comparison table names them.
export function originalMissing(f, spec) {
  return originalMissingKeys(f, spec).map((k) =>
    (k === 'value_si'
      ? (f.primary?.label ?? k)
      : (f.params.find((p) => p.key === k)?.label ?? k)))
}

// candidate pool cap: browse can hand back thousands; scoring is cheap but the
// pool is capped and the cap is REPORTED (no silent truncation).
export const POOL_LIMIT = 800

export const xrefByKey = (key) => XREF.find((f) => f.key === key) ?? XREF[0]

// The config actually in force: the family, with any per-original variant applied.
// `fam.key` stays the SHARD family (browse/drawer/pin key on it); only the
// comparison model changes.
export function famFor(familyKey, original) {
  const f = xrefByKey(familyKey)
  const v = f.variantFor?.(original)
  return v ? { ...f, ...v } : f
}

// The same catalogue row (by lineno) read again with its measured curves (v23).
async function withCurves(browse, family, row) {
  const page = await browse(family, { filters: { mpn: row.mpn, manufacturer: [row.manufacturer] },
                                      sort: { field: 'lineno', dir: 'asc' }, limit: 1000, curves: true })
  const hit = page.rows.find((r) => r.lineno === row.lineno)
  if (!hit) throw new Error(`${row.mpn} (${row.manufacturer}): row ${row.lineno} not found again to read its curves`)
  return hit
}

// Run the real cross-reference for one original against one or more target
// manufacturers. Returns exactly what the view renders — no UI state, no refs —
// so a headless caller gets the same verdicts a user sees.
export async function runCrossRef({ family, original, manufacturers, sameType = true,
                                    maxResults = 25, poolLimit = POOL_LIMIT,
                                    engine = browserEngine }) {
  const { browse, crossReference } = engine
  // v23 (owner 2026-11-15): the curve verdicts need every row's measured curves, which live in
  // the family's curve shard and come on a browse row only when asked for (curves: true). An
  // original picked off a plain browse carries "curvesOmitted": read it again with its curves,
  // the same row (lineno), rather than rank it as a record stating no curve.
  if (original?.curvesOmitted) original = await withCurves(browse, family, original)
  const f = famFor(family, original)
  const origSpec = specOf(f, original)
  if (f.primary && origSpec.value_si == null) {
    throw new Error(`${original.mpn} has no ${f.primary.label} value in the catalogue — cannot cross-reference without the primary value.`)
  }
  const req = f.requiredPrimary
  if (req && req.applies(original) && origSpec[req.key] == null) {
    throw new Error(`${original.mpn} has no ${req.label} value in the catalogue — cannot cross-reference without the primary value.`)
  }

  // Pre-gate candidates AT the ranker's own reject edges (accept window /
  // hard-gate floor against a known original) — nothing the ranker would
  // keep is dropped, and the pool stays scoreable.
  const filters = { manufacturer: manufacturers }
  if (f.primary) {
    filters[f.primary.row] = { min: origSpec.value_si * f.primary.acceptLo, max: origSpec.value_si * f.primary.acceptHi }
  }
  for (const h of f.hardMin ?? []) {
    if (h.onlyWithout && nz(original[h.onlyWithout]) != null) continue
    const o = nz(original[h.row])
    if (o != null) filters[h.row] = { min: o * h.factor }
  }
  Object.assign(filters, f.rangeFilters?.(original) ?? {})
  // IDENTITY parameters constrain the pool rather than just failing later: a
  // 25 MHz crystal is not a near-match for a 48 MHz one, so ranking it and
  // rejecting it fills the table with 25 rows of "no substitute" and buries
  // the parts that could actually work.
  for (const e of f.exactNum ?? []) {
    const v = nz(original[e.row])
    if (v != null) filters[e.row] = { min: v * (1 - e.tol), max: v * (1 + e.tol) }
  }
  for (const k of f.sameStr ?? []) {
    if (original[k]) filters[k] = [original[k]]
  }
  for (const k of f.sameBool ?? []) {
    if (typeof original[k] === 'boolean') filters[k] = original[k]
  }
  if (sameType && f.sameFacet && original[f.sameFacet.f]) {
    filters[f.sameFacet.f] = f.sameFacet.values ? f.sameFacet.values(original) : [original[f.sameFacet.f]]
  }

  // The pool is read WITHOUT curves (owner 2026-11-20): the ranker attaches each candidate's
  // curves itself from the curve shard, by row lineno (crossReference's `curves` argument).
  // The pool cut (ABT #2965, owner 2026-12-05). The poolLimit parts read are the ones NEAREST
  // the original (|ln(v / v0)|, ties in file order) on its value (capacitor, resistor,
  // magnetic, varistor: f.primary) or, for every other family, on its primary rating
  // (poolNear: Vds, Vces, Vceo, Vrrm, a connector's rated current, a bead's |Z| at 100 MHz;
  // the first axis of the ranker's is_primary_rating). Cut in file order, the 3,304 parts in
  // BFC237138184's 180 nF window kept the first 800, all 150 nF WIMA, and the in-tolerance
  // 180 nF TDK parts never reached the ranker. A family with no such axis (crystals: exact
  // frequency already; analog ICs) or an original that states none keeps file order: there is
  // no value to be near.
  const nearRow = f.primary?.row ?? f.poolNear
  const nearV = nearRow ? nz(original[nearRow]) : null
  const poolSort = nearV != null ? { field: nearRow, near: nearV } : { field: 'lineno', dir: 'asc' }
  const pool = await browse(f.key, { filters, sort: poolSort, limit: poolLimit })
  // A second pool a family adds beside the first (timing: programmable blanks whose range
  // holds a programmable original's frequency). Merged by key; its count is reported too.
  const extra = f.extraPool?.(original, filters)
  let poolRows = pool.rows
  let poolTotal = pool.total
  if (extra) {
    const more = await browse(f.key, { filters: extra.filters, sort: { field: 'lineno', dir: 'asc' }, limit: poolLimit })
    const seen = new Set(poolRows.map(keyOf))
    const add = more.rows.filter((r) => extra.keep(r) && !seen.has(keyOf(r)))
    poolRows = poolRows.concat(add)
    poolTotal += add.length
  }
  const rows = poolRows.filter((r) => !(r.mpn === original.mpn && r.manufacturer === original.manufacturer))
  const rowByKey = new Map(rows.map((r) => [keyOf(r), r]))
  const missing = originalMissing(f, origSpec)
  // An original whose every source is retracted is not a verified spec either (ABT #2035).
  const origVerified = missing.length === 0 && original.provenanceRetracted !== true
  const res = rows.length
    ? await crossReference(f.category, { ...origSpec, _key: keyOf(original) },
        rows.map((r) => ({ ...specOf(f, r), _key: keyOf(r) })),
        { original_verified: origVerified, max_results: Number(maxResults) },
        { family: f.key, linenos: rows.map((r) => r.lineno) })
    : { candidates: [] }
  const ranked = res.candidates
  // The ranked rows, with the curves the ranker attached (rowCurves): each is then the row a
  // browse with curves: true returns (keys in its order), for the view and the MCP's `row`.
  for (const c of ranked) {
    const curves = res.rowCurves?.[c._key]
    if (!curves) throw new Error(`${c._key}: the ranker returned no curves for this candidate's row`)
    const withOwn = (row, own) => {
      const { curvesOmitted, ...rest } = row
      return Object.fromEntries(Object.entries({ ...rest, ...own })
        .sort(([a], [b]) => (a < b ? -1 : a > b ? 1 : 0)))
    }
    const row = rowByKey.get(c._key)
    const { other_die: otherCurves, ...own } = curves
    if (otherCurves) own.other_die = withOwn(row.other_die, otherCurves)
    rowByKey.set(c._key, withOwn(row, own))
  }
  return { fam: f, origSpec, ranked, rowByKey, poolTotal,
           poolScored: rows.length, origVerified, missing,
           originalRetracted: original.provenanceRetracted === true }
}
