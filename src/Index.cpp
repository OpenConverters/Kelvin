#include "Index.hpp"

#include <cstring>
#include <cstdio>
#ifdef _WIN32
#include <process.h>          // _getpid: MSVC has no <unistd.h>
#else
#include <unistd.h>
#endif
#include <algorithm>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "Hash.hpp"
#include "Views.hpp"

namespace kelvin {
namespace {

using json = nlohmann::json;

static_assert(sizeof(double) == 8, "double must be 8 bytes");

constexpr char kMagic[8] = {'K', 'E', 'L', 'V', 'I', 'D', 'X', '\1'};
// v2 added RowBase dimensions (length/width/height, case code, mount type) for
// the cross-reference footprint and mount-type checks.
// v3 added the substitution-condition fields: Rds(on) test Vgs, Vgs max and
// qualification on MOSFETs; ESR measurement frequency and operating temperature
// range on capacitors. These are the CONDITIONS under which a headline number
// was measured — without them, comparing the numbers manufactures a verdict.
// An older shard is rejected rather than read leniently: the field offsets
// moved, so a lenient read would silently mis-parse every row.
// v4 added chip-bead impedance-curve summaries (Z@100MHz, peak |Z| and its
// frequency) derived from the measured curve — parameters no vendor tabulates.
// v5 added extractor_hash: WHICH CODE produced the rows, not just which bytes
// they came from. See the comment on kExtractorHash below.
// v6 added the resistor family/series string — the device class, i.e. whether the
// part is a discrete two-terminal chip or a multi-element array/network. Without it
// the cross-reference compared body outlines only and graded discrete 1206 chips as
// drop-ins for a 4-element 3.2 x 1.6 mm array (ABT #481).
// v7 added the connector pitch — the only land-pattern datum a connector record carries.
// Without it the cross-reference had nothing to compare and graded a 5.00 mm-pitch part a
// drop_in for a 2.00 mm one, with the caveat asserting the catalogue had no pitch at all
// while every raw record held it (ABT #485).
// v8 added the connector operating-temperature range — the environmental limit 365,680 of
// the 391,073 records state. Without it the cross-reference had no temperature verdict at
// all and called a +105 degC part an "upgrade" over a +125 degC original (ABT #520).
// v9 added the three mating fields the connector family caveat asserted the catalogue did
// not hold: contact plating (97,144 records), termination (9,908) and mating cycles
// (56,573). The caveat was written to describe what the extractor read, not what the
// records say, so it told the engineer a checkable gate was uncheckable (ABT #487).
// v10 added the diode breakdown-voltage band (both bounds + the grade they define). The
// extractor collapsed breakdownVoltage to its nominal, so the window 3,728 zeners and
// 137 TVS guarantee was dropped and a nominal-only candidate scored "vrrm: pass" against
// a 1.11 % original with nothing said about the grade (ABT #488).
// v11 added the capacitor family/series string — the ONLY evidence a TAS capacitor
// record carries of an IEC 60384-14 line-safety approval (X1/X2/X3, Y1/Y2/Y3/Y4);
// the schema has no safety-class field at all (ABT #677) and the vendors write the
// class into the series name. Without it the cross-reference had only voltages to
// compare and graded six KEMET R46 (X2, 275 VAC) parts 'recommended' / 'drop_in' /
// 'upgrade' against a WIMA MKP-X1 R mains capacitor, voltage "pass", notes null —
// a safety-approval downgrade presented as a clean upgrade (ABT #557).
// v12 added the capacitor's equivalent series INDUCTANCE (CAS modelParams.ls).
// It is the one quantity a layout cannot supply and a package name cannot stand
// in for — inside a single 0402 the real spread is 120 to 1392 pH, so Faraday's
// "0402 -> 0.4 nH" table was not an approximation of it. 3,544 Wuerth parts
// carry a per-part figure as of TAS 3589b2e; before that 745 records shared one
// value and no ceramic had one at all (ABT #1122).
// v14 reads P-channel MOSFET and PNP ratings as magnitudes and records the polarity
// (MosfetRow.channel, BjtRow.polarity), and indexes AC-only capacitors with their AC
// rating (CapacitorRow.v_rated_ac; v_rated absent). Before it, 919 signed P-channel
// MOSFETs, 571 PNP transistors and 2,275 AC-only capacitors were unreadable rows, and
// the 493 P-channel MOSFETs stored with positive ratings were indexed as if N-channel
// (ABT #1749).
// v15 records the inductance-drop criterion of a magnetic's headline Isat
// (MagneticRow.saturation_percent_drop), so the ranker can refuse to compare a 30 %-drop
// rating against a 10 %-drop one as if they were the same number (ABT #2042).
// v16 carries a timing device's operating-temperature range (TimingRow.temp_min_c /
// temp_max_c), which the cross-reference compares (ABT #2033, #2046).
// v17 carries a tvs/esd diode's surge, clamp and capacitance specs with their stated
// waveforms (ABT #2036, #2040, #2041, #2048-#2051), and on EVERY family's row whether all of
// the record's provenance is retracted (RowBase.provenance_retracted, ABT #2035).
// v18 carries a diode's continuous power-dissipation rating (DiodeRow.power_dissipation),
// which the cross-reference compares, and reads a zener's vrrm_rated from its breakdown
// voltage (its Vz) only, never from reverseVoltage (Qarlos 2026-11-08).
// v18 carries a resistor's power-rating temperature and its stated derating curve
// (ResistorRow.power_rating_temperature / derating_temperature / derating_amplitude), so the
// cross-reference compares power at the original's rating temperature.
// v19 carries a connector's mating-axis orientation (ConnectorRow.orientation) and, on EVERY
// family's row, the lead pitch of a leaded part (RowBase.lead_pitch_m) — the land datum of a
// through-hole body, which the cross-reference footprint check compares (Qarlos 2026-11-08).
// v19 carries a diode's stated die configuration and internal connection
// (DiodeRow.die_configuration / internal_connection), the basis of its forward current: a
// dual package's forwardCurrent is per leg (Qarlos 2026-11-08).
// v19 carries a resistor's resistive-element technology, TCR, operating-temperature range
// and stated function (ResistorRow.technology / tcr / temp_min_c / temp_max_c /
// current_sense / pulse_withstanding), which the cross-reference compares (Qarlos
// 2026-11-08: a 175 C metal film took 155 C parts as pass, a current-sense chip took
// general-purpose thick film as drop_in, a 4x worse TCR went unmentioned).
// v20 carries a connector's row count (ConnectorRow.rows, mechanical.rows): positions / rows
// is the row length the cross-reference's pin-field check runs over (Qarlos 2026-11-08: a
// 24-way 5.00 mm strip passed against a 5.08 mm original, end pin 1.84 mm off its hole),
// and a terminal block's pluggable / fixed form (ConnectorRow.pluggable, tri-state).
// v20 carries a capacitor's stated safety class (CapacitorRow.safety_class, CAS
// part.safetyClass.class) and the frequency its ripple current is stated at
// (CapacitorRow.ripple_current_frequency), and a magnetic's operating-temperature range
// (MagneticRow.temp_min_c / temp_max_c), all of which the cross-reference compares (Qarlos
// 2026-11-09: an X2 original took non-safety parts, a 100 Hz ripple rating was failed against a
// 20 kHz one, a 200 degC inductor took 125 degC parts with no caveat).
// v20 also carries a capacitor's guaranteed capacitance band (CapacitorRow.capacitance_min /
// capacitance_max, farads), its leaded form (CapacitorRow.lead_form: axial / radial) and its
// qualified reliability level (CapacitorRow.qualified_spec / qualified_grade /
// qualified_failure_rate), all compared by the cross-reference (Qarlos 2026-11-09: a +/-5 %
// part took a +/-1 % original's grade, axial parts were offered for a radial original, a
// MIL-PRF-55681 grade S original took commercial parts with no caveat).
// v20 carries a timing device's control-pin function (TimingRow.enable_function, TDAS
// electrical.enableFunction), which the cross-reference compares as pinout identity (Qarlos
// 2026-11-09: an output-enable XO took standby parts as drop_in).
// v20 carries a magnetic's whole saturation table (MagneticRow.sat_table_current /
// sat_table_percent_drop / sat_table_temperature), not only the point nearest 20 %, so an
// unknown-criterion Isat is held against the substitute's 10-30 % curve (Qarlos 2026-11-08).
// v20 carries RowBase.box_axes_ambiguous: a leaded L x W x T body with no height whose record
// does not say which of L and W stands up from the board (vendors' drawings disagree), so
// the cross-reference reports its footprint UNVERIFIED instead of guessing (2026-11-09).
// v21 carries a resistor's maximum working voltage (ResistorRow.max_voltage, RAS
// electrical.maxVoltage) and the reverse voltage a diode's junction capacitance is stated at
// (DiodeRow.junction_capacitance_vr), both compared by the cross-reference (Qarlos r8/r10:
// an 800 V HV chip resistor took parts with no voltage check; a Schottky's 250 pF @ 1 V was
// passed against 170 pF @ 48 V).
// v21 also carries the drain-source voltage a MOSFET's capacitances are stated at
// (MosfetRow.coss_vds, SAS electrical.capacitanceMeasurementVds), the basis of its Coss
// (Qarlos r11: a 5 pF Coss read near 400 V was passed against 53 pF at 25 V).
// v21 also carries a ceramic resonator's built-in load capacitors (TimingRow.built_in_capacitance,
// TDAS electrical.builtInCapacitance), compared by the cross-reference (Qarlos r11/r13: a
// 15 pF resonator took 22 pF and capacitor-less parts with no verdict).
// v22 carries a timing device's programmable frequency range (TimingRow.frequency_min /
// frequency_max, TDAS electrical.frequencyRange, ab9f3c4): a programmable blank is admitted
// for a programmable original only when its range contains the original's frequency, or
// covers the original's range (owner 2026-11-13). A new TimingRow field changes what a shard
// row serialises, so every v21 shard must be rebuilt and both engines redeployed together.
// v22 (not yet deployed when added, so no bump) also carries a timing device's supply current
// (TimingRow.current_consumption, TDAS electrical.supply.currentConsumption; owner 2026-11-13),
// and a capacitor's ripple-rating temperature (CapacitorRow.ripple_current_temperature, CAS
// electrical.rippleCurrentTemperature; Qarlos r26), and (owner 2026-11-14, capacitor
// operating-point selector) a capacitor's distributor price quotes and its dissipation factor
// with the frequency it is stated at.
// v23 (owner 2026-11-15) moves every row's measured curves (CurvePts: a capacitor's ESR / |Z| /
// C(f) / ESL / DC-bias / ripple tables, a magnetic's L(I) / |Z| / R / X / CMC curves and rated
// points, a MOSFET's capacitance / Rds(on) / gate-charge / ambient-rating curves, a diode's
// Vf / Ir / Cj curves, a connector's derating) out of <family>.kidx into a separate curve shard
// <family>.curves.kidx, keyed by row index, which the browser fetches only when something reads
// curves. The base header gains the curve shard's build id (so the base build id covers it) and
// the curve shard's header names the base build id: a curve shard of another build is refused.
// The curve shard's own magic, so a base shard handed to the curve loader (or the reverse) is
// refused by its first 8 bytes rather than misparsed.
constexpr char kCurveMagic[8] = {'K', 'E', 'L', 'V', 'C', 'R', 'V', '\1'};
// v24 carries a BJT's transition frequency and saturation voltage (BjtRow.transition_frequency,
// vce_sat; tj_max is now filled), an IGBT's Vce(sat) test current (IgbtRow.vce_sat_ic), a
// varistor's AC working voltage and energy rating (VaristorRow.max_continuous_ac_voltage,
// energy_absorption) and the analog fields the cross-reference's kAnalog table already
// compared but no row carried (AnalogRow.offset_drift, quiescent_current, propagation_delay,
// rail_to_rail_input / _output, output_stage; owner 2026-11-15).
// v24 also carries the lifecycle status every record states (RowBase.status,
// manufacturerInfo.status; "" when none; owner 2026-11-15): under excludeDiscontinued every
// selector keeps a part with no stated status (one more UNVERIFIED item) and drops only a
// stated non-production one, which is_production cannot tell apart. Numbered 24: one above the v23
// curve-shard format; every v23 shard must be rebuilt and both engines redeployed together.
// v25 carries a BJT's built-in bias resistors (BjtRow.prebiased, bias_r1, bias_r2,
// bias_r2_open; SAS bjt.json electrical.biasResistors; ABT #2445): a pre-biased ("digital")
// transistor is not a drop-in for a plain one, nor for one with other resistors. Every v24 shard
// must be rebuilt and both engines (Kelvin, Kirchhoff's deps/Kelvin) redeployed together.
// v25 also carries an analog switch's / multiplexer's arrangement (AnalogRow.configuration:
// switchConfiguration / multiplexerConfiguration; Qarlos r32-33), before v25 shipped.
// v26 carries a diode's non-repetitive surge current I_FSM (DiodeRow.surge_current; SAS diode.json
// electrical.surgeCurrent; owner 2026-11-29, ABT #2609), which the ranker grades higher-is-better.
// Every v25 shard must be rebuilt and both engines (Kelvin, Kirchhoff's deps/Kelvin) redeployed
// together.
// v26 also carries, on EVERY family's row, whether all of the record's provenance is
// 'inferredNotVerified' (RowBase.provenance_inferred_only; owner 2026-11-29, ABT #2608), before
// v26 shipped.
// v26 also carries a converter's signal-to-noise ratio and the input frequency it is specified at
// (AnalogRow.snr_db / snr_frequency; AAS electrical.dynamics; ABT #2660), before v26 shipped.
// v26 also carries a capacitor's rated endurance (CapacitorRow.lifetime_endurance; CAS
// lifetime.lifetimeEndurance; ABT #2676), before v26 shipped.
// v26 also carries a magnetic's stated shielding (MagneticRow.shielded, MAS part.shielded,
// "yes" / "no" / "" unstated; ABT #2665 follow-up), before v26 shipped.
// v27 carries a bridge rectifier's rated output current (DiodeRow.rectified_output_current; SAS
// fc2d13a electrical.rectifiedOutputCurrent; owner 2026-12-03, ABT #2768): TAS 533b921 (ABT
// #2709) tagged 729 bridges part.internalConnection 'bridge' and moved their printed current out
// of forwardCurrent, so a v26 extractor read none of them. Every v26 shard must be rebuilt and
// all six consumers released together.
// v27 also carries a MOSFET's continuous power-dissipation rating (MosfetRow.power_dissipation;
// SAS electrical.powerDissipation; ABT #2845), before v27 shipped.
// v27 also carries a diode's IEC 61000-4-2 contact / air ESD withstand ratings
// (DiodeRow.esd_voltage_contact / esd_voltage_air; SAS electrical.esdVoltageContact /
// esdVoltageAir; ABT #2855), before v27 shipped.
// v27 also carries an analog IC's stated qualification (AnalogRow.qualification; PEAS
// part.qualification; ABT #2875), before v27 shipped.
// v27 also carries a BJT's stated qualification (BjtRow.qualification; PEAS part.qualification;
// ABT #2990), before v27 shipped.
// v27 also carries an IGBT's turn-off energy (IgbtRow.eoff; SAS electrical.turnOffEnergy; owner
// 2026-12-05, ABT #2958), appended to the IGBT row.
// v27 also carries a digital isolator's maximum data rate (AnalogRow.data_rate; AAS
// electrical.maximumDataRate; ABT #2933): every v27 shard built before it must be rebuilt.
// v27 also carries the -3 dB on-path bandwidth (AnalogRow.bandwidth; AAS electrical.bandwidth;
// ABT #2977), in the same unreleased v27 revision.
// v27 also carries a switch's / multiplexer's charge injection (AnalogRow.charge_injection; AAS
// electrical.chargeInjection; ABT #2931), in the same unreleased v27 revision.
// v27 also carries a digital isolator's default output state (AnalogRow.default_output_state;
// AAS electrical.defaultOutputState; ABT #2932), in the same unreleased v27 revision.
// v27 also carries the number of shutdown pins in a stated pinout (AnalogRow.shutdown_pins;
// PEAS datasheetInfo.pinout; ABT #2949), in the same unreleased v27 revision.
// v28 carries, on EVERY family's row, the orderable codes the maker lists under the part
// (RowBase.order_codes; PEAS manufacturerInfo.orderableCodes[].code, exactly as printed; Alf
// approved 2026-12-06, TAS docs/proposals/orderable_codes_2026-12-05). The browse mpn filter and
// the MCP part_details find a part by one of its codes. Every v27 shard must be rebuilt and all
// consumers (Kelvin web, Kirchhoff's deps/Kelvin, the MCPs) released together.
// v29 (owner 2026-12-07) carries the SAS curve families (PEAS curveOrFamily: a curve slot holding
// a list of >= 2 conditioned curves; MosfetCurveSet / DiodeCurveSet *_family, in the curve
// shard) and every priced family's quantity price tiers (MosfetRow / DiodeRow / CapacitorRow /
// MagneticRow price_breaks; PEAS distributorInfo.priceBreaks[]). Every v28 shard must be
// rebuilt and every engine (Kelvin, Kirchhoff's deps/Kelvin) redeployed together.
// v29 also carries a connector's solder-tail length (ConnectorRow.tail_length; CONAS
// familyDetails.tailLength; ABT #3070), in the same unreleased v29 revision.
// v29 also carries a connector's dielectric withstanding voltage
// (ConnectorRow.dielectric_withstanding_voltage; CONAS electrical.dielectricWithstandingVoltage;
// ABT #3085), in the same unreleased v29 revision.
// v29 also carries a terminal block's number of wiring levels (ConnectorRow.levels; CONAS
// familyDetails.levels; ABT #3101), in the same unreleased v29 revision.
// v29 also carries a board-to-board connector's mated stack height (ConnectorRow.stack_height;
// CONAS familyDetails.stackHeight; ABT #3102), in the same unreleased v29 revision.
// v29 also carries a magnetic's |Z| rating stated at one frequency away from 100 MHz
// (MagneticRow.impedance_spot / impedance_spot_freq; owner 2026-12-08, ABT #3077), in the same
// unreleased v29 revision, and its stated part.automotive (MagneticRow.automotive, tri-state;
// ABT #3199).
// v29 also carries a BJT's collector-base voltage rating V_CBO (BjtRow.vcbo_rated; SAS bjt.json
// electrical.collectorBaseVoltage; ABT #3093), in the same unreleased v29 revision.
// v29 also carries a BJT's stated maximum DC current gain (BjtRow.hfe_max; SAS bjt.json
// electrical.dcCurrentGain.maximum; ABT #3187), in the same unreleased v29 revision.
// v29 also carries a converter's SFDR (AnalogRow.sfdr_db; ABT #3146), a stated pinout's pin count
// (AnalogRow.pinout_pins; ABT #3125), and a digital isolator's output enable, integrated isolated
// power and CMTI (AnalogRow.output_enable / isolated_power_* / cmti; ABT #3169-#3171), in the
// same unreleased v29 revision.
// v29 also carries a MOSFET's body-diode reverse recovery charge and time (MosfetRow.qrr / trr;
// SAS mosfet.json electrical.reverseRecoveryCharge / reverseRecoveryTime; ABT #3133), in the same
// unreleased v29 revision.
// v29 also carries an IGBT's continuous collector current points (IgbtRow.ic_points_tc /
// ic_points_a; SAS igbt.json continuousCollectorCurrent [{value, temperature}]; ABT #3183), in
// the same unreleased v29 revision.
// v29 also carries a T_A-only MOSFET's ambient-referred drain currents with their ambient
// temperatures (MosfetRow.id_ambient_ta / id_ambient_a; SAS mosfet.json
// electrical.ambientRatings[].points[]; Alf 2026-12-09), in the same unreleased v29 revision.
// v29 also carries a BJT's part.dieConfiguration / internalConnection (BjtRow), and reads a
// dual stored as identical dies[] (Alf 2026-12-09), in the same unreleased v29 revision.
// v30 (Qarlos wave 2, 2026-12-13): a resonator's resonant impedance (TimingRow.resonant_impedance;
// ABT #3426), a board-to-board connector's mated heights (ConnectorRow.mated_heights; CONAS
// mating.matesWith[].matedHeight; ABT #3284), a capacitor's terminal form and stated qualification
// (CapacitorRow.terminal_form / qualification; ABT #3339, #3406, #3392) and an IGBT's short-circuit
// withstand time (IgbtRow.short_circuit_time; SAS igbt.json electrical.shortCircuitTime; ABT #3285),
// and whether a BJT is a Darlington pair (BjtRow.darlington / darlington_stated; SAS bjt.json
// part.darlington; ABT #3032), in the same unreleased v30 revision.
// v29 shards are live, so every one must be rebuilt and every engine redeployed together.
// v31 (Qarlos wave 3, 2026-12-19): an IGBT's built-in anti-parallel diode
// (IgbtRow.anti_parallel_diode / anti_parallel_diode_stated; SAS igbt.json part.antiParallelDiode,
// SAS 89b88be; ABT #2850). v30 shards are live, so every one must be rebuilt and every engine
// redeployed together.
// v32 (Alf ruling 193, 2026-12-20): CAS electrical.dissipationFactor is a dimensionWithTolerance;
// the extractor resolves it with PEAS::resolve_dimensional_values and the row carries whether the
// record states it as a printed maximum only (CapacitorRow.dissipation_factor_is_maximum; ruling
// 189: an upper bound, not a typical value). v31 shards may be live, so every one must be rebuilt
// and every engine redeployed together.
// v33 (Qarlos wave 4 + ABT #3649, 2026-12-22): a magnetic's stated application
// (MagneticRow.application, the MagneticApplication enum as u32; MAS magneticDatasheetPart
// part.application: power / signalProcessing / interferenceSuppression; owner 2026-12-21,
// ABT #3649), an op-amp / analog part's output current (AnalogRow.output_current; AAS
// electrical.outputCurrent; ABT #3731) and a resistor's maximum overload voltage
// (ResistorRow.max_overload_voltage; RAS electrical.maxOverloadVoltage; ABT #3737). v32 keeps
// its meaning above (capacitor dissipation factor). v32 shards are live, so every one must be
// rebuilt and every engine redeployed together.
// v33 also carries an analog part's stated insulation class (AnalogRow.isolation_class, the
// IsolationClass enum as u32; PEAS isolationRating.isolationType; Alf 2026-12-24, ABT #4064), in
// the same unreleased v33 revision.
// v34 (Qarlos r50/r51 fix wave, 2026-12-25), each appended at the end of its row: every family, the
// status and package its orderable codes state (ABT #4012, #3642); mosfet, time-limited current
// and ambient-only power (#4046); capacitor termination (#2783); resistor qualification (#3327);
// igbt gate voltage limit, Qg, Eon, isolated package, clamp voltage (#4011, #3245, #3641); bjt
// input voltage limits, package power, power rating basis (#4026, #3652, #3739); varistor 2 ms
// energy (#4024), diameter kind and minimum (#4023); analog INL, digital interface, surge voltage, creepage, clearance (#4065, #3145,
// #3652); timing pull range and connector wire range (#3652) and spread-spectrum bandwidth and mode
// (#4143); magnetic typical DCR (#2779), winding count (#4134) and cable-core mounting form
// (#4138); analog potentiometer resistance, positions, tolerance, tempco and configuration (#4107),
// DAC update rate, settling time and output type (#4108); mosfet pulsed current and withdrawn
// ratings (#4127, #4125) and case-referred current points (#4196); varistor diameter kind
// (#4023). v33 shards are live, so every one must be rebuilt and every engine redeployed together.
// v35 (Alf 2026-12-29, ABT #4247): mosfet gate resistance, threshold, plateau, body-diode voltage and
// the current slope of the recovery charge, for the losses of a switch's waveform. v34 shards may be
// live, so every one must be rebuilt and every engine redeployed together.
// v36 (Alf 2026-12-30): mosfet forward current of the recovery charge's test, so that a converter
// whose current is above it can be marked. Every shard must be rebuilt and every engine redeployed
// together.
// v37 (Alf 2027-01-01, ABT #2453): mosfet and bjt rows hold the second transistor of a complementary
// package, and the mosfet curve shard its curves. Every shard must be rebuilt and every engine
// redeployed together.
// v38 carries a controller's gate-drive output stage and isolation (ControllerRow.gd_* /
// channel_count / isolation*; CTAS electrical.gateDrive, function.channelCount,
// function.isolation, electrical.isolation) and its distributor quotes, for the gate-driver
// selector (Shannon proposal D23). Every
// shard must be rebuilt with a v38 kelvin-index and every consumer released together.
constexpr uint32_t kFormatVersion = 38;

// Identity of the code that produces rows, so a cached shard can be recognised as
// having been built by a DIFFERENT extractor than the one running now (ABT #426).
//
// Both cache paths keyed on the source bytes alone and said nothing about the code:
//   * load_or_build() returns a cached shard verbatim when the NDJSON has not changed,
//     so an extractor fix on an unchanged catalogue was a total no-op;
//   * build_generic()'s incremental tail build reuses prev's rows for the whole prefix
//     and parses only appended lines with the new extractor.
// Concretely: extract_diode was fixed to index zener/tvs/esd, the rebuild reported
// 'diode: rows=7148 unreadable=10918' byte-identical to before, and the buildId changed
// (it is recomputed), so nothing looked stale. Only deleting diode.kidx by hand revealed
// the real result, rows=18066 unreadable=0.
//
// The value is a hash of the extractor SOURCES (KELVIN_EXTRACTOR_SOURCES in CMakeLists.txt, this
// file included), computed by CMake and re-computed whenever those files change. That is deliberate over the two
// obvious alternatives: a hand-bumped constant relies on remembering — the exact failure
// this is meant to end — and __DATE__/__TIME__ would make two builds of the same commit
// produce different bytes, which breaks the byte-for-byte deploy verification.
//
// There is NO default. A build that does not define it is a build whose cache would be
// silently dishonest again, so it fails to compile instead.
#ifndef KELVIN_EXTRACTOR_HASH
#error "KELVIN_EXTRACTOR_HASH is not defined -- configure via CMake (see CMakeLists.txt). \
Without it a cached shard cannot be told apart from one built by different extractor code."
#endif
constexpr uint64_t kExtractorHash = KELVIN_EXTRACTOR_HASH;

// ---- string pool -----------------------------------------------------------
class StringPool {
   public:
    StringPool() { intern(std::string()); }  // "" always at ref 0
    uint32_t intern(const std::string& s) {
        auto it = map_.find(s);
        if (it != map_.end()) return it->second;
        uint32_t ref = static_cast<uint32_t>(blob_.size());
        uint32_t len = static_cast<uint32_t>(s.size());
        blob_.append(reinterpret_cast<const char*>(&len), 4);
        blob_.append(s);
        map_.emplace(s, ref);
        return ref;
    }
    const std::string& blob() const { return blob_; }

   private:
    std::string blob_;
    std::unordered_map<std::string, uint32_t> map_;
};

std::string pool_read(const char* base, size_t size, uint32_t ref) {
    // By subtraction: `ref + 4` in 32 bits wraps for a ref near 2^32 and passes the check.
    if (size < 4 || ref > size - 4)
        throw ShardError(ShardFault::StringOutOfBounds, "kelvin: corrupt shard (string ref OOB)");
    uint32_t len;
    std::memcpy(&len, base + ref, 4);
    if (len > size - 4 - ref)
        throw ShardError(ShardFault::StringOutOfBounds, "kelvin: corrupt shard (string len OOB)");
    return std::string(base + ref + 4, len);
}

// ---- archives --------------------------------------------------------------
struct WriteAr {
    std::string* buf;
    StringPool* pool;
    static constexpr bool writing = true;
    void u32(uint32_t& v) { buf->append(reinterpret_cast<const char*>(&v), 4); }
    void u64(uint64_t& v) { buf->append(reinterpret_cast<const char*>(&v), 8); }
    void dbl(double& v) { buf->append(reinterpret_cast<const char*>(&v), 8); }
    void str(std::string& s) {
        uint32_t ref = pool->intern(s);
        u32(ref);
    }
    void boolean(bool& b) {
        uint32_t v = b ? 1u : 0u;
        u32(v);
    }
    void strvec(std::vector<std::string>& v) {
        uint32_t n = static_cast<uint32_t>(v.size());
        u32(n);
        for (auto& s : v) str(s);
    }
    void dblvec(std::vector<double>& v) {  // v18
        uint32_t n = static_cast<uint32_t>(v.size());
        u32(n);
        for (auto& d : v) dbl(d);
    }
    void dblvecvec(std::vector<std::vector<double>>& v) {  // v22
        uint32_t n = static_cast<uint32_t>(v.size());
        u32(n);
        for (auto& x : v) dblvec(x);
    }
    // A float vector as a pooled blob (v22, curves): identical vectors are stored once.
    void fltvec(std::shared_ptr<const std::vector<float>>& v) {
        std::string blob;
        if (v && !v->empty())
            blob.assign(reinterpret_cast<const char*>(v->data()), v->size() * sizeof(float));
        str(blob);
    }
    void curve(CurvePts& c) {  // v22 (owner 2026-11-14)
        fltvec(c.x);
        fltvec(c.y);
        dbl(c.temperature);
        dbl(c.dc_bias);
        dbl(c.frequency);
        strvec(c.cond_keys);  // further conditions (MOSFET / diode / connector curves)
        dblvec(c.cond_vals);
        str(c.cond_text);
        boolean(c.unit_unstated);
        boolean(c.unit_inferred);
        str(c.unit_note);
    }
};

struct ReadAr {
    const char* rows_base;
    size_t rows_size;
    size_t pos = 0;
    const char* pool_base;
    size_t pool_size;
    static constexpr bool writing = false;
    // pos <= rows_size always holds, so the subtraction cannot wrap. uint64_t, not size_t: the
    // element counts multiplied by callers overflow WASM's 32-bit size_t.
    void need(uint64_t n) {
        if (n > rows_size - pos)
            throw ShardError(ShardFault::RowDataOutOfBounds, "kelvin: corrupt shard (row data OOB)");
    }
    void u32(uint32_t& v) {
        need(4);
        std::memcpy(&v, rows_base + pos, 4);
        pos += 4;
    }
    void u64(uint64_t& v) {
        need(8);
        std::memcpy(&v, rows_base + pos, 8);
        pos += 8;
    }
    void dbl(double& v) {
        need(8);
        std::memcpy(&v, rows_base + pos, 8);
        pos += 8;
    }
    void str(std::string& s) {
        uint32_t ref;
        u32(ref);
        s = pool_read(pool_base, pool_size, ref);
    }
    void boolean(bool& b) {
        uint32_t v;
        u32(v);
        b = v != 0;
    }
    void strvec(std::vector<std::string>& v) {
        uint32_t n;
        u32(n);
        need(uint64_t{n} * 4);  // one pool ref each
        v.resize(n);
        for (auto& s : v) str(s);
    }
    void dblvec(std::vector<double>& v) {  // v18
        uint32_t n;
        u32(n);
        need(uint64_t{n} * 8);
        v.resize(n);
        for (auto& d : v) dbl(d);
    }
    void dblvecvec(std::vector<std::vector<double>>& v) {  // v22
        uint32_t n;
        u32(n);
        need(uint64_t{n} * 4);  // each inner array carries at least its count
        v.resize(n);
        for (auto& x : v) dblvec(x);
    }
    // Pooled float vectors decoded once per pool ref and shared between rows.
    std::unordered_map<uint32_t, std::shared_ptr<const std::vector<float>>> flt_cache{};
    void fltvec(std::shared_ptr<const std::vector<float>>& v) {
        uint32_t ref;
        u32(ref);
        if (ref == 0) {  // "" (ref 0): no curve
            v.reset();
            return;
        }
        if (auto it = flt_cache.find(ref); it != flt_cache.end()) {
            v = it->second;
            return;
        }
        const std::string blob = pool_read(pool_base, pool_size, ref);
        if (blob.size() % sizeof(float) != 0)
            throw ShardError(ShardFault::BadValue, "kelvin: corrupt shard (float vector size)");
        auto out = std::make_shared<std::vector<float>>(blob.size() / sizeof(float));
        std::memcpy(out->data(), blob.data(), blob.size());
        v = out;
        flt_cache.emplace(ref, v);
    }
    void curve(CurvePts& c) {  // v22 (owner 2026-11-14)
        fltvec(c.x);
        fltvec(c.y);
        dbl(c.temperature);
        dbl(c.dc_bias);
        dbl(c.frequency);
        strvec(c.cond_keys);  // further conditions (MOSFET / diode / connector curves)
        dblvec(c.cond_vals);
        str(c.cond_text);
        boolean(c.unit_unstated);
        boolean(c.unit_inferred);
        str(c.unit_note);
    }
};

// A list of curves (v22): a MOSFET's ambient ratings (one per mounting / time base / Vgs), a
// magnetic's L(I) curves (one per stated temperature).
template <class Ar>
void curves(Ar& ar, std::vector<CurvePts>& v) {
    uint32_t n = static_cast<uint32_t>(v.size());
    ar.u32(n);
    if constexpr (!Ar::writing) {
        ar.need(uint64_t{n} * 4);  // each curve carries at least one pool ref
        v.resize(n);
    }
    for (auto& c : v) ar.curve(c);
}

template <class Ar>
void io_base(Ar& ar, RowBase& r) {
    ar.u32(r.lineno);
    ar.u64(r.src_offset);
    ar.u32(r.src_length);
    ar.str(r.mpn);
    ar.str(r.manufacturer);
    ar.dbl(r.length_m);
    ar.dbl(r.width_m);
    ar.dbl(r.height_m);
    ar.str(r.case_code);
    ar.str(r.mount);
    ar.boolean(r.provenance_retracted);  // v17
    ar.dbl(r.lead_pitch_m);              // v19
    ar.boolean(r.box_axes_ambiguous);    // v20
    ar.strvec(r.retracted_fields);       // v22 (owner 2026-11-13, S1)
    ar.str(r.retraction_reason);         // v22
    ar.str(r.status);                    // v24 (owner 2026-11-15, every family)
    ar.boolean(r.provenance_inferred_only);  // v26 (owner 2026-11-29, ABT #2608)
    ar.strvec(r.order_codes);                // v28 (Alf 2026-12-06, orderableCodes)
}

// v34 (ABT #4012, #3642): what the orderable codes state, the last field of every row. Nothing
// is written for a row without order codes; one word says which of the two lists follow.
template <class Ar>
void io_order_code_facts(Ar& ar, RowBase& r) {
    if (r.order_codes.empty()) return;
    uint32_t has = (r.order_code_statuses.empty() ? 0u : 1u) |
                   (r.order_code_packages.empty() ? 0u : 2u);
    ar.u32(has);
    if (has & 1u) ar.strvec(r.order_code_statuses);
    if (has & 2u) ar.strvec(r.order_code_packages);
}

template <class Ar>
void transistor_io(Ar& ar, MosfetRow& r);
template <class Ar>
void transistor_io(Ar& ar, BjtRow& r);

// v37 (ABT #2453): whether the row holds a second transistor, then that transistor's own fields.
// transistor_io writes no such flag, so a second transistor cannot hold a third.
template <class Ar, class Row>
void io_other_die(Ar& ar, Row& r) {
    bool pair = r.other_die != nullptr;
    ar.boolean(pair);
    if (!pair) return;
    if constexpr (Ar::writing) {
        if (r.other_die->other_die)
            throw std::logic_error("kelvin: " + r.mpn + ": a second transistor holds another one");
        Row other = *r.other_die;
        transistor_io(ar, other);
    } else {
        auto other = std::make_shared<Row>();
        transistor_io(ar, *other);
        other->second_of_pair = true;
        r.other_die = std::move(other);
    }
}

template <class Ar>
void transistor_io(Ar& ar, MosfetRow& r) {
    io_base(ar, r);
    ar.dbl(r.vds_rated);
    ar.dbl(r.id_continuous);
    ar.dbl(r.rds_on);
    ar.dbl(r.qg_total);
    ar.dbl(r.coss);
    ar.dbl(r.vgs_threshold_max);
    ar.dbl(r.rds_on_vgs);
    ar.dbl(r.vgs_max);
    ar.str(r.qualification);
    ar.dbl(r.rth_ja);
    ar.dbl(r.rth_jc);
    ar.dbl(r.tj_max);
    ar.str(r.technology);
    ar.str(r.channel);      // v14
    ar.dbl(r.vgs_threshold_typ);  // v20
    ar.dbl(r.coss_vds);           // v21
    ar.str(r.die_configuration);  // v22
    ar.str(r.internal_connection);  // v22 (owner 2026-11-13, V2)
    ar.dbl(r.qgs);                  // v22 (owner 2026-11-14, operating-point loss)
    ar.dbl(r.qgd);
    ar.dbl(r.qg_vgs);
    ar.str(r.price_quotes);       // v22 (owner 2026-11-14, price)
    ar.str(r.price_breaks);  // v29 (owner 2026-12-07: distributorInfo.priceBreaks[])
    ar.dbl(r.power_dissipation);  // v27 (ABT #2845: electrical.powerDissipation)
    ar.dbl(r.qrr);                // v29 (ABT #3133: body-diode reverse recovery)
    ar.dbl(r.trr);
    ar.boolean(r.is_production);
    ar.boolean(r.datasheet_usable);
    ar.dblvec(r.id_ambient_ta);  // v29 (Alf 2026-12-09: ambient-referred Id of a T_A-only record)
    ar.dblvec(r.id_ambient_a);   // v29
    ar.dbl(r.id_transient_ta);     // v34 (ABT #4046: time-limited Id, ambient-only Pd)
    ar.dbl(r.id_transient_a);      // v34
    ar.dbl(r.id_transient_s);      // v34
    ar.dbl(r.pd_ambient_ta);       // v34
    ar.dbl(r.pd_ambient_w);        // v34
    ar.dbl(r.pd_ambient_limit_s);  // v34
    ar.dbl(r.id_pulsed);           // v34 (ABT #4127)
    ar.dbl(r.vds_withdrawn);       // v34 (ABT #4125)
    ar.dblvec(r.id_points_tc);     // v34 (ABT #4196: continuousDrainCurrent points)
    ar.dblvec(r.id_points_a);      // v34
    ar.dbl(r.id_100c);             // v34 (ABT #4196: continuousDrainCurrentAt100C)
    ar.dbl(r.gate_resistance);     // v35 (ABT #4247: losses of a waveform)
    ar.dbl(r.vgs_threshold);       // v35
    ar.dbl(r.vgs_plateau);         // v35
    ar.dbl(r.vsd);                 // v35
    ar.dbl(r.qrr_didt);            // v35
    ar.dbl(r.qrr_current);         // v36 (the current of the recovery charge's test)
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, MosfetRow& r) {
    transistor_io(ar, r);
    io_other_die(ar, r);  // v37
}

template <class Ar>
void row_io(Ar& ar, DiodeRow& r) {
    io_base(ar, r);
    ar.dbl(r.vrrm_rated);
    ar.dbl(r.if_avg_rated);
    ar.dbl(r.vf_typ);
    ar.dbl(r.qrr);
    ar.dbl(r.trr);
    ar.dbl(r.vz_min);
    ar.dbl(r.vz_max);
    ar.dbl(r.vz_tolerance);
    ar.dbl(r.power_dissipation);       // v18
    ar.dbl(r.rth_ja);
    ar.dbl(r.rth_jc);
    ar.dbl(r.tj_max);
    ar.str(r.technology);
    ar.str(r.die_configuration);       // v19
    ar.str(r.internal_connection);     // v19
    ar.dbl(r.clamping_voltage);        // v17
    ar.dbl(r.clamping_current);        // v17
    ar.dbl(r.peak_pulse_power);        // v17
    ar.dbl(r.peak_pulse_current);      // v17
    ar.dbl(r.junction_capacitance);    // v17
    ar.str(r.clamping_waveform);       // v17
    ar.str(r.peak_pulse_power_waveform);    // v17
    ar.str(r.peak_pulse_current_waveform);  // v17
    ar.str(r.qualification);           // v20
    ar.dbl(r.junction_capacitance_vr); // v21
    ar.dbl(r.number_of_elements);      // v22 (SAS bcc7a93)
    ar.dbl(r.vf_test_current);         // v22
    ar.dbl(r.reverse_leakage);         // v22 (owner 2026-11-14, operating-point loss)
    ar.str(r.price_quotes);            // v22 (owner 2026-11-14, price)
    ar.str(r.price_breaks);  // v29 (owner 2026-12-07: distributorInfo.priceBreaks[])
    ar.str(r.tvs_polarity);            // v25 (Qarlos r32: electrical.polarity)
    ar.dbl(r.vz_test_current);         // v25 (owner 2026-11-21, C3: electrical.zenerTestCurrent)
    ar.dbl(r.surge_current);           // v26 (owner 2026-11-29, ABT #2609: electrical.surgeCurrent)
    ar.dbl(r.rectified_output_current);  // v27 (ABT #2768: electrical.rectifiedOutputCurrent)
    ar.dbl(r.esd_voltage_contact);     // v27 (ABT #2855: electrical.esdVoltageContact)
    ar.dbl(r.esd_voltage_air);         // v27 (ABT #2855: electrical.esdVoltageAir)
    ar.boolean(r.is_production);
    ar.dbl(r.vrrm_withdrawn);          // v34 (ABT #4125)
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, CapacitorRow& r) {
    io_base(ar, r);
    ar.dbl(r.capacitance);
    ar.dbl(r.v_rated);
    ar.dbl(r.ripple_current_rms);
    ar.dbl(r.esr);
    ar.dbl(r.rth);
    ar.str(r.technology);
    ar.str(r.dielectric_code);
    ar.str(r.family);
    ar.dbl(r.esr_frequency);
    ar.dbl(r.esl);          // v12
    ar.dbl(r.temp_min_c);
    ar.dbl(r.temp_max_c);
    ar.dbl(r.v_rated_ac);   // v14
    ar.str(r.safety_class);              // v20
    ar.dbl(r.ripple_current_frequency);  // v20
    ar.dbl(r.capacitance_min);           // v20
    ar.dbl(r.capacitance_max);           // v20
    ar.str(r.lead_form);                 // v20
    ar.str(r.qualified_spec);            // v20
    ar.str(r.qualified_grade);           // v20
    ar.dbl(r.qualified_failure_rate);    // v20
    ar.boolean(r.is_production);
    ar.dbl(r.ripple_current_temperature);  // v22 (Qarlos r26)
    ar.boolean(r.esr_from_curve);          // v22 (owner 2026-11-14, useful band)
    ar.str(r.price_quotes);                // v22 (owner 2026-11-14, capacitor price)
    ar.str(r.price_breaks);  // v29 (owner 2026-12-07: distributorInfo.priceBreaks[])
    ar.dbl(r.dissipation_factor);          // v22 (owner 2026-11-14, ESR from tan delta)
    ar.dbl(r.dissipation_factor_frequency);
    ar.dbl(r.height_max);                  // v25 (owner 2026-11-21, C8: stated maximum height)
    ar.dbl(r.lifetime_endurance);          // v26 (ABT #2676: lifetime.lifetimeEndurance, h)
    uint32_t terminal_form = static_cast<uint32_t>(r.terminal_form);
    ar.u32(terminal_form);  // NEW FIELD (ABT #3339 / #3406), needs the next format version
    r.terminal_form = terminal_form_from_u32(terminal_form);
    ar.str(r.qualification);  // NEW FIELD (ABT #3392), needs the next format version
    ar.boolean(r.dissipation_factor_is_maximum);  // v32 (Alf ruling 193, 2026-12-20)
    {  // NEW FIELD (ABT #2783: CAS part.termination, CapacitorTermination as u32), needs the next
       // format version
        uint32_t termination = static_cast<uint32_t>(r.termination);
        ar.u32(termination);
        if constexpr (!Ar::writing) {
            if (termination > kCapacitorTerminationMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (capacitor termination out of range)");
            r.termination = static_cast<CapacitorTermination>(termination);
        }
    }
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, ResistorRow& r) {
    io_base(ar, r);
    ar.dbl(r.resistance);
    ar.dbl(r.tolerance);
    ar.dbl(r.power_rating);
    ar.str(r.family);
    ar.boolean(r.is_production);
    ar.dbl(r.power_rating_temperature);  // v18
    ar.dblvec(r.derating_temperature);   // v18
    ar.dblvec(r.derating_amplitude);     // v18
    ar.str(r.technology);                // v19
    ar.dbl(r.tcr);                       // v19
    ar.dbl(r.temp_min_c);                // v19
    ar.dbl(r.temp_max_c);                // v19
    ar.boolean(r.current_sense);         // v19
    ar.boolean(r.pulse_withstanding);    // v19
    ar.dbl(r.max_voltage);               // v21
    ar.dbl(r.number_of_elements);        // v22 (RAS 3ba21f6)
    ar.str(r.internal_connection);       // v22 (RAS 3ba21f6)
    ar.dbl(r.max_overload_voltage);      // v33 (ABT #3737)
    ar.str(r.qualification);  // NEW FIELD (ABT #3327), needs the next format version
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, IgbtRow& r) {
    io_base(ar, r);
    ar.dbl(r.vces_rated);
    ar.dbl(r.ic_continuous);
    ar.dbl(r.vce_sat);
    ar.dbl(r.rth_jc);
    ar.dbl(r.tj_max);
    ar.str(r.technology);
    ar.dbl(r.vce_sat_ic);  // v24
    ar.boolean(r.is_production);
    ar.dbl(r.eoff);  // v27 (ABT #2958)
    ar.dblvec(r.ic_points_tc);  // v29 (ABT #3183: continuousCollectorCurrent points)
    ar.dblvec(r.ic_points_a);   // v29
    ar.dbl(r.short_circuit_time);  // next format after v29 (ABT #3285)
    ar.boolean(r.anti_parallel_diode);         // next format after v30 (R7, ABT #3089)
    ar.boolean(r.anti_parallel_diode_stated);  // next format after v30
    ar.dbl(r.gate_voltage_max);  // next format after v33 (ABT #4011)
    ar.dbl(r.qg);                // next format after v33 (ABT #4011)
    ar.dbl(r.eon);               // next format after v33 (ABT #4011)
    ar.boolean(r.isolated_package);         // next format after v33 (ABT #3245)
    ar.boolean(r.isolated_package_stated);  // next format after v33 (ABT #3245)
    ar.dbl(r.isolation_voltage);            // next format after v33 (ABT #3245)
    ar.dbl(r.clamp_voltage);                // next format after v33 (ABT #3641)
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void transistor_io(Ar& ar, BjtRow& r) {
    io_base(ar, r);
    ar.dbl(r.vceo_rated);
    ar.dbl(r.ic_continuous);
    ar.dbl(r.hfe_min);
    ar.dbl(r.power_dissipation);
    ar.dbl(r.tj_max);
    ar.str(r.technology);
    ar.str(r.polarity);     // v14
    ar.dbl(r.transition_frequency);  // v24
    ar.dbl(r.vce_sat);               // v24
    ar.dbl(r.vce_sat_ic);            // v24
    ar.dbl(r.hfe_ic);                // v24
    ar.boolean(r.prebiased);         // v25 (ABT #2445)
    ar.dbl(r.bias_r1);               // v25
    ar.dbl(r.bias_r2);               // v25
    ar.boolean(r.bias_r2_open);      // v25
    ar.str(r.qualification);         // v27 (ABT #2990: part.qualification)
    ar.dbl(r.vcbo_rated);            // v29 (ABT #3093: electrical.collectorBaseVoltage)
    ar.dbl(r.hfe_max);               // v29 (ABT #3187: electrical.dcCurrentGain.maximum)
    ar.boolean(r.is_production);
    ar.str(r.die_configuration);     // v29 (Alf 2026-12-09: duals read from their dies)
    ar.str(r.internal_connection);   // v29
    ar.boolean(r.darlington);        // v30 (ABT #3032: part.darlington)
    ar.boolean(r.darlington_stated); // v30
    ar.dbl(r.input_voltage_max);          // v34 (ABT #4026: electrical.inputVoltageMax)
    ar.dbl(r.input_reverse_voltage_max);  // v34 (ABT #4026)
    ar.dbl(r.package_power_dissipation);  // v34 (ABT #3652: packagePowerDissipation)
    {  // v34 (ABT #3739: electrical.powerDissipationBasis, PowerBasis as u32)
        uint32_t basis = static_cast<uint32_t>(r.power_dissipation_basis);
        ar.u32(basis);
        if constexpr (!Ar::writing) {
            if (basis > kPowerBasisMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (power rating basis out of range)");
            r.power_dissipation_basis = static_cast<PowerBasis>(basis);
        }
    }
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, BjtRow& r) {
    transistor_io(ar, r);
    io_other_die(ar, r);  // v37
}

template <class Ar>
void row_io(Ar& ar, VaristorRow& r) {
    io_base(ar, r);
    ar.dbl(r.varistor_voltage);
    ar.dbl(r.clamping_voltage);
    ar.dbl(r.peak_surge_current);
    ar.dbl(r.max_continuous_dc_voltage);
    ar.dbl(r.capacitance);
    ar.str(r.technology);
    ar.dbl(r.max_continuous_ac_voltage);  // v24
    ar.dbl(r.energy_absorption);          // v24
    ar.str(r.surge_waveform);             // v25 (Qarlos r32/r33)
    ar.dbl(r.clamping_current);           // v25
    ar.dbl(r.temp_min_c);                 // v25
    ar.dbl(r.temp_max_c);                 // v25
    ar.boolean(r.is_production);
    ar.dbl(r.energy_absorption_2ms);      // v34 (ABT #4024)
    {  // v34 (ABT #4023: the kind of figure the diameter is, DiameterKind as u32)
        uint32_t kind = static_cast<uint32_t>(r.diameter_kind);
        ar.u32(kind);
        if constexpr (!Ar::writing) {
            if (kind > kDiameterKindMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (diameter kind out of range)");
            r.diameter_kind = static_cast<DiameterKind>(kind);
        }
    }
    ar.dbl(r.diameter_min);               // v34 (ABT #4023)
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, MagneticRow& r) {
    io_base(ar, r);
    ar.dbl(r.inductance);
    ar.dbl(r.saturation_current);
    ar.dbl(r.saturation_percent_drop);  // v15
    ar.dbl(r.rated_current);
    ar.dbl(r.dcr);
    ar.dbl(r.srf);
    ar.dbl(r.turns_ratio);
    ar.u32(r.secondary_counts);
    ar.dbl(r.impedance_100mhz);
    ar.dbl(r.impedance_peak);
    ar.dbl(r.impedance_peak_freq);
    ar.str(r.device_type);
    ar.str(r.family);
    ar.dbl(r.temp_min_c);  // v20
    ar.dbl(r.temp_max_c);  // v20
    ar.dblvec(r.sat_table_current);       // v20
    ar.dblvec(r.sat_table_percent_drop);  // v20
    ar.dblvec(r.sat_table_temperature);   // v20
    ar.dblvec(r.turns_ratios);             // v22
    ar.dblvecvec(r.turns_ratio_configs);   // v22 (W4)
    ar.dbl(r.inductance_tol_minus_pct);    // v22
    ar.dbl(r.inductance_tol_plus_pct);     // v22
    ar.dblvec(r.bias_curve_current);       // v22 (Z5)
    ar.dblvec(r.bias_curve_ratio);         // v22 (Z5)
    ar.dbl(r.bias_curve_temperature);      // v22 (curves)
    ar.boolean(r.sat_table_from_curve);    // v22 (Z5)
    ar.boolean(r.dcr_is_maximum);          // v22 (owner 2026-11-14, operating-point loss)
    ar.str(r.price_quotes);                // v22 (owner 2026-11-14, price)
    ar.str(r.price_breaks);  // v29 (owner 2026-12-07: distributorInfo.priceBreaks[])
    ar.dbl(r.dm_impedance_100mhz);         // v22 (curves, CMC DM mode)
    ar.dbl(r.dm_impedance_peak);           // v22
    ar.dbl(r.dm_impedance_peak_freq);      // v22
    ar.dbl(r.cable_max_diameter);          // v22 (cable cores, owner 2026-11-14)
    ar.dbl(r.number_turns);                // v22
    ar.str(r.shielded);                    // v26 (part.shielded, tri-state)
    ar.dbl(r.impedance_spot);       // v29 (owner 2026-12-08, ABT #3077: |Z| at one frequency)
    ar.dbl(r.impedance_spot_freq);  // v29
    ar.str(r.automotive);           // v29 (owner 2026-12-08, ABT #3199: part.automotive)
    {  // v33 (owner 2026-12-21, ABT #3649: part.application, MagneticApplication as u32)
        uint32_t app = static_cast<uint32_t>(r.application);
        ar.u32(app);
        if constexpr (!Ar::writing) {
            if (app > kMagneticApplicationMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (magnetic application out of range)");
            r.application = static_cast<MagneticApplication>(app);
        }
    }
    ar.boolean(r.is_production);
    ar.dbl(r.dcr_typical);  // v34 (Alf 2026-12-24, ABT #2779)
    ar.dbl(r.number_of_windings);  // v34 (Alf 2026-12-25, ABT #4134)
    {  // v34 (Alf 2026-12-25, ABT #4138: a cable core's CableCoreMountingForm as u32)
        uint32_t form = static_cast<uint32_t>(r.mounting_form);
        ar.u32(form);
        if constexpr (!Ar::writing) {
            if (form > kCableCoreMountingFormMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (cable core mounting form out of range)");
            r.mounting_form = static_cast<CableCoreMountingForm>(form);
        }
    }
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, AnalogRow& r) {
    io_base(ar, r);
    ar.dbl(r.channels);
    ar.dbl(r.input_offset_voltage);
    ar.dbl(r.input_bias_current);
    ar.dbl(r.gain_bandwidth);
    ar.dbl(r.slew_rate);
    ar.dbl(r.cmrr);
    ar.dbl(r.vsupply_min);
    ar.dbl(r.vsupply_max);
    ar.dbl(r.resolution);
    ar.dbl(r.sample_rate);
    ar.dbl(r.on_resistance);
    ar.str(r.device_type);
    ar.str(r.architecture);
    ar.str(r.input_stage);
    ar.dbl(r.offset_drift);          // v24
    ar.dbl(r.quiescent_current);     // v24
    ar.dbl(r.propagation_delay);     // v24
    ar.str(r.rail_to_rail_input);    // v24
    ar.str(r.rail_to_rail_output);   // v24
    ar.str(r.output_stage);          // v24
    ar.str(r.configuration);         // v25 (Qarlos r32-33)
    ar.dbl(r.forward_channels);      // v25 (owner 2026-11-21, B4)
    ar.dbl(r.reverse_channels);      // v25 (owner 2026-11-21, B4)
    ar.dbl(r.minimum_gain);          // v25 (owner 2026-11-21, B5)
    ar.dbl(r.maximum_gain);          // v25 (owner 2026-11-21, B5)
    ar.dbl(r.isolation_voltage_rms); // v25 (owner 2026-11-21, B7)
    ar.dbl(r.isolation_duration_s);  // v25 (owner 2026-11-21, B7)
    ar.dbl(r.temp_min_c);            // v25 (owner 2026-11-21, B7)
    ar.dbl(r.temp_max_c);            // v25 (owner 2026-11-21, B7)
    ar.dbl(r.fixed_gain);            // v25 (owner 2026-11-21, B12)
    ar.dbl(r.snr_db);                // v26 (ABT #2660: electrical.dynamics.signalToNoiseRatio)
    ar.dbl(r.snr_frequency);         // v26 (ABT #2660: dynamics.measurementFrequency)
    ar.str(r.qualification);         // v27 (ABT #2875: part.qualification)
    ar.dbl(r.data_rate);             // v27 (ABT #2933: electrical.maximumDataRate)
    ar.dbl(r.bandwidth);             // v27 (ABT #2977: electrical.bandwidth)
    ar.dbl(r.charge_injection);      // v27 (ABT #2931: electrical.chargeInjection)
    ar.str(r.default_output_state);  // v27 (ABT #2932: electrical.defaultOutputState)
    ar.dbl(r.shutdown_pins);         // v27 (ABT #2949: pinout[].function == "shutdown")
    ar.dbl(r.sfdr_db);               // v29 (ABT #3146: dynamics.spuriousFreeDynamicRange)
    ar.dbl(r.pinout_pins);           // v29 (ABT #3125: pinout[].pin, contiguous 1..N)
    ar.str(r.output_enable);         // v29 (ABT #3170: electrical.outputEnable)
    ar.dbl(r.isolated_power_current);   // v29 (ABT #3169: integratedIsolatedPower)
    ar.dbl(r.isolated_power_vout_min);  // v29 (ABT #3169)
    ar.dbl(r.isolated_power_vout_max);  // v29 (ABT #3169)
    ar.dbl(r.cmti);                  // v29 (ABT #3171: electrical.isolation.cmti)
    ar.dbl(r.output_current);        // v33 (ABT #3731: electrical.outputCurrent)
    {  // v33 (ABT #4064: electrical.isolation.isolationType, IsolationClass as u32)
        uint32_t cls = static_cast<uint32_t>(r.isolation_class);
        ar.u32(cls);
        if constexpr (!Ar::writing) {
            if (cls > kIsolationClassMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (isolation class out of range)");
            r.isolation_class = static_cast<IsolationClass>(cls);
        }
    }
    ar.boolean(r.is_production);
    ar.dbl(r.integral_nonlinearity);  // v34 (ABT #4065: electrical.integralNonlinearity, LSB)
    ar.u32(r.digital_interface);      // v34 (ABT #3145: electrical.digitalInterface, a bit set)
    if constexpr (!Ar::writing) {
        if (r.digital_interface & ~kDigitalInterfaceMask)
            throw ShardError(ShardFault::BadValue,
                             "kelvin: corrupt shard (digital interface out of range)");
    }
    ar.dbl(r.surge_isolation_voltage);  // v34 (ABT #3652: electrical.isolation.surgeVoltage)
    ar.dbl(r.creepage);                 // v34 (ABT #3652: electrical.isolation.creepage)
    ar.dbl(r.clearance);                // v34 (ABT #3652: electrical.isolation.clearance)
    ar.dbl(r.total_resistance);         // v34 (ABT #4107: electrical.totalResistance)
    ar.dbl(r.wiper_positions);          // v34 (ABT #4107: electrical.numberOfPositions)
    ar.dbl(r.resistance_tolerance);     // v34 (ABT #4107: electrical.resistanceTolerance)
    ar.dbl(r.temperature_coefficient);  // v34 (ABT #4107: electrical.temperatureCoefficient)
    {  // v34 (ABT #4107: electrical.configuration, PotentiometerConfiguration as u32)
        uint32_t cfg = static_cast<uint32_t>(r.potentiometer_configuration);
        ar.u32(cfg);
        if constexpr (!Ar::writing) {
            if (cfg > kPotentiometerConfigurationMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (potentiometer configuration out of range)");
            r.potentiometer_configuration = static_cast<PotentiometerConfiguration>(cfg);
        }
    }
    ar.dbl(r.update_rate);    // v34 (ABT #4108: dac electrical.updateRate)
    ar.dbl(r.settling_time);  // v34 (ABT #4108: dac electrical.settlingTime)
    {  // v34 (ABT #4108: dac electrical.outputType, DacOutputType as u32)
        uint32_t out = static_cast<uint32_t>(r.dac_output_type);
        ar.u32(out);
        if constexpr (!Ar::writing) {
            if (out > kDacOutputTypeMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (DAC output type out of range)");
            r.dac_output_type = static_cast<DacOutputType>(out);
        }
    }
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, TimingRow& r) {
    io_base(ar, r);
    ar.dbl(r.frequency);
    ar.dbl(r.frequency_tolerance);
    ar.dbl(r.frequency_stability);
    ar.dbl(r.load_capacitance);
    ar.dbl(r.esr);
    ar.dbl(r.rms_phase_jitter);
    ar.dbl(r.vsupply_min);
    ar.dbl(r.vsupply_max);
    ar.str(r.device_type);
    ar.str(r.technology);
    ar.str(r.output_type);
    ar.str(r.mode);
    ar.dbl(r.temp_min_c);   // v16
    ar.dbl(r.temp_max_c);   // v16
    ar.str(r.enable_function);  // v20
    ar.dbl(r.built_in_capacitance);  // v21
    ar.dbl(r.frequency_min);  // v22
    ar.dbl(r.frequency_max);  // v22
    ar.dbl(r.current_consumption);  // v22 (owner 2026-11-13, S3)
    ar.dbl(r.resonant_impedance);   // v30 (ABT #3426: electrical.resonantImpedance)
    ar.boolean(r.is_production);
    ar.dbl(r.pull_range);           // v34 (ABT #3652: electrical.pullRange)
    ar.dbl(r.spread_bandwidth);     // v34 (ABT #4143: electrical.spreadSpectrum.bandwidth)
    {  // v34 (ABT #4143: electrical.spreadSpectrum.mode, SpreadMode as u32)
        uint32_t mode = static_cast<uint32_t>(r.spread_mode);
        ar.u32(mode);
        if constexpr (!Ar::writing) {
            if (mode > kSpreadModeMax)
                throw ShardError(ShardFault::BadValue,
                                 "kelvin: corrupt shard (spread-spectrum mode out of range)");
            r.spread_mode = static_cast<SpreadMode>(mode);
        }
    }
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, ConnectorRow& r) {
    io_base(ar, r);
    ar.dbl(r.rated_current);
    ar.dbl(r.rated_voltage);
    ar.dbl(r.positions);
    ar.dbl(r.pitch);
    ar.dbl(r.temp_min_c);
    ar.dbl(r.temp_max_c);
    ar.dbl(r.mating_cycles);
    ar.str(r.family);
    ar.str(r.interface_standard);
    ar.str(r.polarity);
    ar.str(r.series);
    ar.str(r.contact_plating);
    ar.str(r.termination);
    ar.str(r.orientation);  // v19
    ar.dbl(r.rows);         // v20
    ar.str(r.pluggable);    // v20
    ar.str(r.actuator_type);  // v21
    ar.str(r.shell_size);     // v21
    ar.str(r.coding);         // v21
    ar.str(r.coupling_type);  // v21
    ar.dbl(r.tail_length);    // v29 (ABT #3070: familyDetails.tailLength)
    ar.dbl(r.dielectric_withstanding_voltage);  // v29 (ABT #3085)
    ar.dbl(r.levels);         // v29 (ABT #3101: familyDetails.levels)
    ar.dbl(r.stack_height);   // v29 (ABT #3102: familyDetails.stackHeight)
    ar.dblvec(r.mated_heights);  // v30 (ABT #3284: mating.matesWith[].matedHeight)
    ar.boolean(r.is_production);
    ar.dbl(r.wire_area_min);     // v34 (ABT #3652: familyDetails.wireGaugeRange)
    ar.dbl(r.wire_area_max);     // v34
    ar.dbl(r.wire_awg_min);      // v34
    ar.dbl(r.wire_awg_max);      // v34
    ar.boolean(r.wire_area_unusable);  // v34
    ar.boolean(r.wire_awg_unusable);   // v34
    io_order_code_facts(ar, r);  // v34, keep last
}

template <class Ar>
void row_io(Ar& ar, ControllerRow& r) {
    io_base(ar, r);
    ar.dbl(r.vref);
    ar.str(r.category);
    ar.strvec(r.topologies);
    ar.boolean(r.integrated_fet);
    ar.boolean(r.integrated_driver);
    // v38 (Shannon D23, gate-driver selector)
    ar.dbl(r.gd_source_peak);
    ar.dbl(r.gd_sink_peak);
    ar.dbl(r.gd_drive_v_min);
    ar.dbl(r.gd_drive_v_max);
    ar.dbl(r.gd_drive_v_nominal);
    ar.dbl(r.gd_negative_bias_min);
    ar.dbl(r.gd_propagation_delay);
    ar.str(r.gd_channel_configuration);
    ar.strvec(r.gd_output_levels_kinds);
    ar.strvec(r.gd_output_kinds);
    ar.dbl(r.channel_count);
    ar.str(r.isolation);
    ar.boolean(r.has_isolation_rating);
    ar.str(r.isolation_type);
    ar.dbl(r.isolation_withstand_rms);
    ar.dbl(r.isolation_working_voltage);
    ar.dbl(r.isolation_working_voltage_rms);
    ar.str(r.price_quotes);
    io_order_code_facts(ar, r);  // v34, keep last
}

// ---- curve sets (v23: the curve shard's records) ---------------------------
template <class Ar>
void curves_io(Ar& ar, MosfetCurveSet& c) {
    ar.curve(c.ciss_curve);       // v22 (owner curve rule 2026-11-14)
    ar.curve(c.coss_curve);       // v22 (also read by the operating-point loss, MosfetLoss.hpp)
    ar.curve(c.crss_curve);       // v22
    ar.curve(c.rds_on_id_curve);  // v22
    ar.curve(c.rds_on_tj_curve);  // v22 (also read by the operating-point loss)
    ar.curve(c.qg_curve);         // v22 (also read by the operating-point loss)
    curves(ar, c.id_ambient_curves);  // v22
    // v29 (owner 2026-12-07, PEAS curveOrFamily): each slot's family (empty when it states one
    // curve or none).
    curves(ar, c.ciss_family);
    curves(ar, c.coss_family);
    curves(ar, c.crss_family);
    curves(ar, c.rds_on_id_family);
    curves(ar, c.rds_on_tj_family);
    curves(ar, c.qg_family);
}
template <class Ar>
void curves_io(Ar& ar, DiodeCurveSet& c) {
    ar.curve(c.vf_curve);  // v22 (owner curve rule 2026-11-14)
    ar.curve(c.ir_curve);
    ar.curve(c.cj_curve);
    curves(ar, c.vf_family);  // v29 (owner 2026-12-07, PEAS curveOrFamily)
    curves(ar, c.ir_family);
    curves(ar, c.cj_family);
}
template <class Ar>
void curves_io(Ar& ar, CapacitorCurveSet& c) {
    ar.curve(c.esr_curve);  // v22 (owner 2026-11-14, curves)
    ar.curve(c.z_curve);
    ar.curve(c.cf_curve);
    ar.curve(c.esl_curve);
    ar.curve(c.bias_curve);
    ar.curve(c.ripple_f_curve);  // v22 (owner 2026-11-14, ripple tables)
    ar.curve(c.ripple_t_curve);
}
template <class Ar>
void curves_io(Ar& ar, MagneticCurveSet& c) {
    curves(ar, c.l_curves);    // v22 (curves)
    ar.curve(c.rated_points);  // v22 (curves, rated current per rise)
    ar.curve(c.z_curve);       // v22 curves
    ar.curve(c.r_curve);
    ar.curve(c.x_curve);
    ar.curve(c.dm_z_curve);    // v22 curves (CMC)
    ar.curve(c.cm_il_curve);
    ar.curve(c.dm_il_curve);
}
template <class Ar>
void curves_io(Ar& ar, ConnectorCurveSet& c) {
    ar.curve(c.current_ambient_curve);  // v22 (owner curve rule 2026-11-14)
}

// ---- header (fixed 112 bytes, all little-endian) ---------------------------
#pragma pack(push, 1)
struct Header {
    char magic[8];
    uint32_t format_version;
    uint32_t family_id;
    uint64_t source_size;
    uint64_t content_hash;
    uint64_t extractor_hash;  // v5: identity of the code that produced the rows
    uint64_t row_count;
    uint64_t unreadable_row_count;
    uint64_t source_line_count;
    uint64_t physical_line_count;
    uint64_t build_id;
    uint64_t pool_size;
    uint64_t rows_size;
    uint64_t curves_build_id;  // v23: build id of the curve shard paired with this base shard
    uint32_t has_curve_shard;  // v23: 1 when the family has a curve shard
    uint32_t reserved;         // v23: 0
};
// The curve shard's header (v23). base_build_id ties it to ONE base shard; curves_build_id is
// the hash of its own body, which the base header carries too.
struct CurveHeader {
    char magic[8];
    uint32_t format_version;
    uint32_t family_id;
    uint64_t base_build_id;
    uint64_t curves_build_id;
    uint64_t row_count;     // rows of the base shard
    uint64_t record_count;  // rows that state curves (one record each)
    uint64_t pool_size;
    uint64_t body_size;
};
#pragma pack(pop)
static_assert(sizeof(Header) == 112 && sizeof(CurveHeader) == 64, "shard header layout changed");

// ---- generic serialize -----------------------------------------------------
template <class Row>
void serialize_body(const Shard<Row>& shard, std::string& pool_blob, std::string& rows_buf) {
    StringPool pool;
    WriteAr war{&rows_buf, &pool};
    for (const auto& row : shard.rows) {
        Row copy = row;  // io takes non-const refs; a copy keeps this pure
        row_io(war, copy);
    }
    pool_blob = pool.blob();
}

// The curve shard body: one record per row that states curves, in row order:
// u32 row index, u32 lineno (a second check on the pairing), the family's curve set. When the
// second transistor of a pair states curves, both of its records are written (the first one's set
// may be empty): a second record of one row index is the second transistor's (v37).
template <class Row>
void serialize_curve_body(const Shard<Row>& shard, std::string& pool_blob, std::string& body,
                          uint64_t& records) {
    StringPool pool;
    WriteAr war{&body, &pool};
    records = 0;
    for (size_t i = 0; i < shard.rows.size(); ++i) {
        const auto* set = shard.rows[i].curves.stated();  // throws when the row is detached
        using Set = std::decay_t<decltype(*set)>;
        const Set* other = nullptr;
        if constexpr (row_has_other_die<Row>)
            if (shard.rows[i].other_die) other = shard.rows[i].other_die->curves.stated();
        if (!set && !other) continue;
        auto write = [&](const Set* s) {
            uint32_t idx = static_cast<uint32_t>(i);
            uint32_t lineno = shard.rows[i].lineno;
            war.u32(idx);
            war.u32(lineno);
            Set copy = s ? *s : Set{};
            curves_io(war, copy);
            ++records;
        };
        write(set);
        if (other) write(other);
    }
    pool_blob = pool.blob();
}

template <class Row>
bool rows_detached(const Shard<Row>& shard) {
    if constexpr (row_has_curves<Row>) {
        bool any = false, all = true;
        for (const auto& r : shard.rows) {
            any = any || r.curves.detached();
            all = all && r.curves.detached();
        }
        if (any && !all)
            throw std::runtime_error(std::string("kelvin: ") + family_name(shard.meta.family) +
                                     " shard mixes rows with and without loaded curves");
        return any;
    }
    return false;
}

// The base shard's curve-shard linkage: the curve body's hash, from the rows' own curves, or
// for a base-only shard (curves not attached) the one its header carried.
template <class Row>
uint64_t curves_build_id_of(const Shard<Row>& shard) {
    if constexpr (!row_has_curves<Row>) {
        return 0;  // not a hash input: has_curve_shard is 0 and the base build id skips it
    } else {
        if (rows_detached(shard)) {
            if (!shard.meta.has_curve_shard)
                throw std::runtime_error("kelvin: base-only shard carries no curve-shard linkage");
            return shard.meta.curves_build_id;
        }
        std::string pool_blob, body;
        uint64_t records = 0;
        serialize_curve_body(shard, pool_blob, body, records);
        return fnv1a64(body.data(), body.size(), fnv1a64(pool_blob.data(), pool_blob.size()));
    }
}

// The base build id hashes the base body and, for a family with curves, the curve shard's
// build id: a change to any curve changes the base shard's id (and URL) too.
uint64_t base_build_id(const char* pool, size_t pool_size, const char* rows, size_t rows_size,
                       bool has_curves, uint64_t curves_build_id) {
    uint64_t seed = fnv1a64(pool, pool_size);
    if (has_curves) seed = fnv1a64(&curves_build_id, sizeof curves_build_id, seed);
    return fnv1a64(rows, rows_size, seed);
}
uint64_t base_build_id(const std::string& pool_blob, const std::string& rows_buf,
                       bool has_curves, uint64_t curves_build_id) {
    return base_build_id(pool_blob.data(), pool_blob.size(), rows_buf.data(), rows_buf.size(),
                         has_curves, curves_build_id);
}

template <class Row>
void compute_build_ids(Shard<Row>& shard) {
    std::string pool_blob, rows_buf;
    serialize_body(shard, pool_blob, rows_buf);
    shard.meta.has_curve_shard = row_has_curves<Row>;
    shard.meta.curves_build_id = curves_build_id_of(shard);
    shard.meta.build_id =
        base_build_id(pool_blob, rows_buf, row_has_curves<Row>, shard.meta.curves_build_id);
}

// The builder counts every non-blank line exactly once, as a row or as unreadable.
bool line_counts_agree(uint64_t rows, uint64_t unreadable, uint64_t source_lines,
                       uint64_t physical_lines) {
    return rows <= source_lines && source_lines - rows == unreadable &&
           source_lines <= physical_lines;
}

// Bytes of the smallest possible row (every string "", every list empty): a row is a fixed
// sequence of fields, so no stored row is shorter. Bounds a row count before it is trusted.
template <class Row>
uint64_t min_row_bytes() {
    std::string buf;
    StringPool pool;
    WriteAr war{&buf, &pool};
    Row row{};
    row_io(war, row);
    return buf.size();
}
// The same for one curve-shard record: row index, line number, an empty curve set.
template <class Set>
uint64_t min_curve_record_bytes() {
    std::string buf;
    StringPool pool;
    WriteAr war{&buf, &pool};
    Set set{};
    curves_io(war, set);
    return 8 + buf.size();
}

template <class Row>
std::string serialize_impl(const Shard<Row>& shard) {
    // Never write what the reader refuses.
    if (shard.meta.row_count != shard.rows.size() ||
        !line_counts_agree(shard.meta.row_count, shard.meta.unreadable_row_count,
                           shard.meta.source_line_count, shard.meta.physical_line_count))
        throw ShardError(ShardFault::HeaderInconsistent,
                         std::string("kelvin: cannot serialize the ") +
                             family_name(shard.meta.family) +
                             " shard: its row and line counts do not match its rows");
    std::string pool_blob, rows_buf;
    serialize_body(shard, pool_blob, rows_buf);
    const uint64_t curves_id = curves_build_id_of(shard);
    const uint64_t build_id = base_build_id(pool_blob, rows_buf, row_has_curves<Row>, curves_id);

    Header h{};
    std::memcpy(h.magic, kMagic, 8);
    h.format_version = kFormatVersion;
    h.family_id = static_cast<uint32_t>(shard.meta.family);
    h.source_size = shard.meta.source_size;
    h.content_hash = shard.meta.content_hash;
    h.extractor_hash = shard.meta.extractor_hash;
    h.row_count = shard.meta.row_count;
    h.unreadable_row_count = shard.meta.unreadable_row_count;
    h.source_line_count = shard.meta.source_line_count;
    h.physical_line_count = shard.meta.physical_line_count;
    h.build_id = build_id;
    h.pool_size = pool_blob.size();
    h.rows_size = rows_buf.size();
    h.curves_build_id = curves_id;
    h.has_curve_shard = row_has_curves<Row> ? 1u : 0u;
    h.reserved = 0;

    std::string out;
    out.reserve(sizeof(Header) + pool_blob.size() + rows_buf.size());
    out.append(reinterpret_cast<const char*>(&h), sizeof(Header));
    out.append(pool_blob);
    out.append(rows_buf);
    return out;
}

template <class Row>
std::string serialize_curve_impl(const Shard<Row>& shard) {
    if (rows_detached(shard))
        throw CurvesNotLoaded(std::string("kelvin: cannot write the ") +
                              family_name(shard.meta.family) +
                              " curve shard: the rows' curves are not loaded");
    std::string pool_blob, body;
    uint64_t records = 0;
    serialize_curve_body(shard, pool_blob, body, records);
    std::string base_pool, base_rows;
    serialize_body(shard, base_pool, base_rows);
    const uint64_t curves_id =
        fnv1a64(body.data(), body.size(), fnv1a64(pool_blob.data(), pool_blob.size()));

    CurveHeader h{};
    std::memcpy(h.magic, kCurveMagic, 8);
    h.format_version = kFormatVersion;
    h.family_id = static_cast<uint32_t>(shard.meta.family);
    h.base_build_id = base_build_id(base_pool, base_rows, true, curves_id);
    h.curves_build_id = curves_id;
    h.row_count = shard.rows.size();
    h.record_count = records;
    h.pool_size = pool_blob.size();
    h.body_size = body.size();

    std::string out;
    out.reserve(sizeof(CurveHeader) + pool_blob.size() + body.size());
    out.append(reinterpret_cast<const char*>(&h), sizeof(CurveHeader));
    out.append(pool_blob);
    out.append(body);
    return out;
}

// Change a row's second transistor, if it has one. It is replaced, not written to: copies of the
// row share it.
template <class Row, class Edit>
void edit_other_die(Row& row, Edit&& edit) {
    if (!row.other_die) return;
    auto other = std::make_shared<Row>(*row.other_die);
    edit(*other);
    row.other_die = std::move(other);
}

// ---- generic deserialize ---------------------------------------------------
// The two sizes a header states must be exactly the bytes after it. Compared by subtraction in
// 64 bits: a sum wraps for a huge pool_size, passes, and the hash loop then reads out of bounds
// (SIGSEGV, ABT #3941).
void check_body_size(uint64_t available, uint64_t pool_size, uint64_t body_size,
                     const std::string& what) {
    if (pool_size > available || body_size > available - pool_size)
        throw ShardError(ShardFault::Truncated, what + " truncated");
    if (body_size != available - pool_size)
        throw ShardError(ShardFault::TrailingBytes, what + " has trailing bytes");
}

// The base shard only. A family with curves comes back with every row's curves DETACHED:
// reading one throws CurvesNotLoaded until attach_curve_impl() pairs the curve shard.
template <class Row>
Shard<Row> deserialize_impl(const std::string& bytes, Family expected) {
    if (bytes.size() < sizeof(Header))
        throw ShardError(ShardFault::TooSmall, "kelvin: shard too small for header");
    if (std::memcmp(bytes.data(), kCurveMagic, 8) == 0)
        throw ShardError(ShardFault::WrongKind, std::string("kelvin: this is a curve shard, not the ") +
                                 family_name(expected) + " base shard");
    Header h;
    std::memcpy(&h, bytes.data(), sizeof(Header));
    if (std::memcmp(h.magic, kMagic, 8) != 0)
        throw ShardError(ShardFault::BadMagic, "kelvin: bad shard magic");
    if (h.format_version != kFormatVersion)
        throw ShardError(ShardFault::UnsupportedFormat, "kelvin: unsupported shard format version " +
                                 std::to_string(h.format_version));
    if (h.family_id != static_cast<uint32_t>(expected))
        throw ShardError(ShardFault::WrongFamily, "kelvin: shard family mismatch");
    check_body_size(bytes.size() - sizeof(Header), h.pool_size, h.rows_size,
                    std::string("kelvin: ") + family_name(expected) + " shard");
    if (h.has_curve_shard != (row_has_curves<Row> ? 1u : 0u))
        throw ShardError(ShardFault::HeaderInconsistent, std::string("kelvin: ") + family_name(expected) +
                                 " shard header disagrees on whether the family has a curve shard");
    // build_id covers the body, not these header fields, so each is checked against what the
    // writer always produces. (Hashing them would refuse every shard already published.)
    if (h.reserved != 0 || (h.has_curve_shard == 0 && h.curves_build_id != 0) ||
        !line_counts_agree(h.row_count, h.unreadable_row_count, h.source_line_count,
                           h.physical_line_count))
        throw ShardError(ShardFault::HeaderInconsistent,
                         std::string("kelvin: ") + family_name(expected) +
                             " shard header contradicts itself (rows " +
                             std::to_string(h.row_count) + " + unreadable " +
                             std::to_string(h.unreadable_row_count) + ", source lines " +
                             std::to_string(h.source_line_count) + ", physical lines " +
                             std::to_string(h.physical_line_count) + ")");
    if (h.row_count > h.rows_size / min_row_bytes<Row>())
        throw ShardError(ShardFault::RowCountImpossible,
                         std::string("kelvin: ") + family_name(expected) + " shard states " +
                             std::to_string(h.row_count) + " rows in " +
                             std::to_string(h.rows_size) + " bytes of row data");

    const char* pool_base = bytes.data() + sizeof(Header);
    const char* rows_base = pool_base + h.pool_size;

    // Verify build_id (content integrity + determinism guard).
    const uint64_t expect_build =
        base_build_id(pool_base, static_cast<size_t>(h.pool_size), rows_base,
                      static_cast<size_t>(h.rows_size), h.has_curve_shard != 0, h.curves_build_id);
    if (expect_build != h.build_id)
        throw ShardError(ShardFault::ContentHashMismatch, "kelvin: shard build_id mismatch (corrupt or tampered)");

    Shard<Row> shard;
    shard.meta.family = expected;
    shard.meta.source_size = h.source_size;
    shard.meta.content_hash = h.content_hash;
    shard.meta.extractor_hash = h.extractor_hash;
    shard.meta.row_count = h.row_count;
    shard.meta.unreadable_row_count = h.unreadable_row_count;
    shard.meta.source_line_count = h.source_line_count;
    shard.meta.physical_line_count = h.physical_line_count;
    shard.meta.build_id = h.build_id;
    shard.meta.curves_build_id = h.curves_build_id;
    shard.meta.has_curve_shard = h.has_curve_shard != 0;

    ReadAr rar{rows_base, static_cast<size_t>(h.rows_size), 0, pool_base,
               static_cast<size_t>(h.pool_size)};
    shard.rows.resize(static_cast<size_t>(h.row_count));
    for (uint64_t i = 0; i < h.row_count; ++i) {
        row_io(rar, shard.rows[i]);
        if constexpr (row_has_curves<Row>) {
            shard.rows[i].curves.detach();
            if constexpr (row_has_other_die<Row>)
                edit_other_die(shard.rows[i], [](Row& other) { other.curves.detach(); });
        }
    }
    if (rar.pos != h.rows_size)
        throw ShardError(ShardFault::TrailingBytes,
                         std::string("kelvin: ") + family_name(expected) + " shard states " +
                             std::to_string(h.row_count) + " rows but holds more row data");
    return shard;
}

// Pair a curve shard with a loaded base shard. Every check is a throw: a curve shard of any
// other build, family or format is refused, never half-applied (records are parsed into a
// side vector first and attached only when the whole shard has been read).
template <class Row>
void attach_curve_impl(Shard<Row>& shard, const std::string& bytes) {
    static_assert(row_has_curves<Row>, "family has no curve shard");
    const std::string fam = family_name(shard.meta.family);
    if (bytes.size() < sizeof(CurveHeader))
        throw ShardError(ShardFault::TooSmall, "kelvin: " + fam + " curve shard too small for its header");
    CurveHeader h;
    std::memcpy(&h, bytes.data(), sizeof(CurveHeader));
    if (std::memcmp(h.magic, kCurveMagic, 8) != 0)
        throw ShardError(ShardFault::BadMagic, "kelvin: " + fam + " curve shard has a bad magic (not a curve shard)");
    if (h.format_version != kFormatVersion)
        throw ShardError(ShardFault::UnsupportedFormat, "kelvin: " + fam + " curve shard is format " +
                                 std::to_string(h.format_version) + ", this engine reads " +
                                 std::to_string(kFormatVersion));
    if (h.family_id != static_cast<uint32_t>(shard.meta.family))
        throw ShardError(ShardFault::WrongFamily, "kelvin: curve shard is for another family, not " + fam);
    if (!shard.meta.has_curve_shard)
        throw ShardError(ShardFault::CurvePairMismatch, "kelvin: the " + fam + " base shard names no curve shard");
    if (h.base_build_id != shard.meta.build_id || h.curves_build_id != shard.meta.curves_build_id)
        throw ShardError(ShardFault::CurvePairMismatch, 
            "kelvin: " + fam + " curve shard does not belong to the loaded base shard (curve "
            "shard pairs with base build " + std::to_string(h.base_build_id) + ", curves " +
            std::to_string(h.curves_build_id) + "; loaded base is build " +
            std::to_string(shard.meta.build_id) + ", curves " +
            std::to_string(shard.meta.curves_build_id) + ") — deploy the two from one build");
    if (h.row_count != shard.rows.size())
        throw ShardError(ShardFault::CurvePairMismatch, "kelvin: " + fam + " curve shard row count mismatch");
    check_body_size(bytes.size() - sizeof(CurveHeader), h.pool_size, h.body_size,
                    "kelvin: " + fam + " curve shard");
    const char* pool_base = bytes.data() + sizeof(CurveHeader);
    const char* body_base = pool_base + h.pool_size;
    if (fnv1a64(body_base, h.body_size, fnv1a64(pool_base, h.pool_size)) != h.curves_build_id)
        throw ShardError(ShardFault::ContentHashMismatch, "kelvin: " + fam + " curve shard content does not match its "
                                 "build id (corrupt or tampered)");

    using Set = std::decay_t<decltype(*shard.rows[0].curves)>;
    ReadAr rar{body_base, static_cast<size_t>(h.body_size), 0, pool_base,
               static_cast<size_t>(h.pool_size)};
    struct Record {
        uint32_t idx;
        bool other_die;
        std::shared_ptr<Set> set;
    };
    std::vector<Record> recs;
    uint64_t transistors = shard.rows.size();
    if constexpr (row_has_other_die<Row>)
        for (const auto& r : shard.rows) transistors += r.other_die ? 1 : 0;
    if (h.record_count > transistors ||
        h.record_count > h.body_size / min_curve_record_bytes<Set>())
        throw ShardError(ShardFault::RowCountImpossible,
                         "kelvin: " + fam + " curve shard states " +
                             std::to_string(h.record_count) + " records for " +
                             std::to_string(shard.rows.size()) + " rows in " +
                             std::to_string(h.body_size) + " bytes");
    recs.reserve(static_cast<size_t>(h.record_count));
    int64_t prev = -1;
    for (uint64_t k = 0; k < h.record_count; ++k) {
        uint32_t idx = 0, lineno = 0;
        rar.u32(idx);
        rar.u32(lineno);
        bool other_die = false;
        if constexpr (row_has_other_die<Row>)
            other_die = idx < shard.rows.size() && static_cast<int64_t>(idx) == prev &&
                        shard.rows[idx].other_die && !recs.back().other_die;
        if (idx >= shard.rows.size() || (static_cast<int64_t>(idx) <= prev && !other_die))
            throw ShardError(ShardFault::BadValue, "kelvin: " + fam + " curve shard record index out of order");
        if (shard.rows[idx].lineno != lineno)
            throw ShardError(ShardFault::CurvePairMismatch, "kelvin: " + fam + " curve shard record for row " +
                                     std::to_string(idx) + " names line " + std::to_string(lineno) +
                                     ", the base row is line " +
                                     std::to_string(shard.rows[idx].lineno));
        prev = idx;
        auto set = std::make_shared<Set>();
        curves_io(rar, *set);
        recs.push_back({idx, other_die, std::move(set)});
    }
    if (rar.pos != h.body_size)
        throw ShardError(ShardFault::TrailingBytes, "kelvin: " + fam + " curve shard has trailing bytes");
    for (auto& r : shard.rows) {
        r.curves.attach(nullptr);
        if constexpr (row_has_other_die<Row>)
            edit_other_die(r, [](Row& other) { other.curves.attach(nullptr); });
    }
    for (auto& rec : recs) {
        Row& row = shard.rows[rec.idx];
        if (!rec.other_die) {
            row.curves.attach(std::move(rec.set));
            continue;
        }
        if constexpr (row_has_other_die<Row>)
            edit_other_die(row, [&](Row& other) { other.curves.attach(std::move(rec.set)); });
    }
}

// ---- file helpers ----------------------------------------------------------
std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw DataError(path, 0, "TAS catalogue file does not exist");
    f.seekg(0, std::ios::end);
    std::streamoff sz = f.tellg();
    if (sz < 0) throw DataError(path, 0, "cannot read the size of the file");
    f.seekg(0, std::ios::beg);
    std::string buf;
    buf.resize(static_cast<size_t>(sz));
    // A file shortened between the two reads would otherwise come back padded with NUL bytes.
    // In blocks: one read of a whole multi-GB file fails on the WSL mount of a Windows drive
    // (read() returns ENOMEM, ABT #4003).
    constexpr std::streamoff block = std::streamoff{64} << 20;
    std::streamoff done = 0;
    while (done < sz && f.read(&buf[static_cast<size_t>(done)], std::min(block, sz - done)))
        done += f.gcount();
    if (done != sz)
        throw DataError(path, 0, "short read: " + std::to_string(done + f.gcount()) + " of " +
                                     std::to_string(sz) + " bytes");
    return buf;
}

// Trim ASCII whitespace (matches Python str.strip for the whitespace TAS lines carry).
void trim(const char*& s, size_t& n) {
    while (n > 0 && (s[0] == ' ' || s[0] == '\t' || s[0] == '\r' || s[0] == '\n' || s[0] == '\v' ||
                     s[0] == '\f')) {
        ++s;
        --n;
    }
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n' ||
                     s[n - 1] == '\v' || s[n - 1] == '\f')) {
        --n;
    }
}

// Parse the NDJSON region [begin,end) of `content`, calling extract() per non-blank line.
// start_physical_line: the 1-based physical line number of the first byte at `begin`.
template <class Row, class Extract>
void parse_region(const std::string& path, const std::string& content, size_t begin, size_t end,
                  uint32_t start_physical_line, Extract&& extract, Shard<Row>& out) {
    size_t i = begin;
    uint32_t phys = start_physical_line;
    while (i < end) {
        size_t nl = content.find('\n', i);
        size_t line_end = (nl == std::string::npos || nl > end) ? end : nl;
        const char* raw = content.data() + i;
        size_t raw_len = line_end - i;
        const char* s = raw;
        size_t n = raw_len;
        trim(s, n);
        if (n != 0) {
            out.meta.source_line_count += 1;
            json env;
            try {
                env = json::parse(s, s + n);
            } catch (const json::parse_error& e) {
                throw DataError(path, phys, std::string("JSON decode error: ") + e.what());
            }
            if (!env.is_object())
                throw DataError(path, phys, "top-level value is not an object");
            auto row = extract(env);
            if (row) {
                row->lineno = phys;
                row->src_offset = static_cast<uint64_t>(i);
                row->src_length = static_cast<uint32_t>(raw_len);
                row->provenance_retracted = all_provenance_retracted(env);
                row->provenance_inferred_only = all_provenance_inferred_not_verified(env);
                FieldRetraction fr = retracted_only_fields(env);
                row->retracted_fields = std::move(fr.fields);
                row->retraction_reason = std::move(fr.reason);
                // Owner 2026-11-13, Z1: a retracted-only primary rating is not stated.
                unstate_retracted_ratings(*row);
                // A wholly retracted record carries its reason too (Qarlos r26 31990757).
                if (row->provenance_retracted)
                    row->retraction_reason = all_provenance_retraction_reason(env);
                // The second transistor is of the same record: its line, span and provenance.
                if constexpr (row_has_other_die<Row>)
                    edit_other_die(*row, [&](Row& other) {
                        other.lineno = row->lineno;
                        other.src_offset = row->src_offset;
                        other.src_length = row->src_length;
                        other.provenance_retracted = row->provenance_retracted;
                        other.provenance_inferred_only = row->provenance_inferred_only;
                        other.retracted_fields = row->retracted_fields;
                        other.retraction_reason = row->retraction_reason;
                        unstate_retracted_ratings(other);
                    });
                out.rows.push_back(std::move(*row));
                out.meta.row_count += 1;
            } else {
                out.meta.unreadable_row_count += 1;
            }
        }
        if (nl == std::string::npos || nl >= end) break;
        i = nl + 1;
        phys += 1;
    }
}

uint32_t count_physical_lines(const std::string& content, size_t upto) {
    // Physical line count of content[0,upto): number of '\n' up to upto, +1 if the last byte
    // isn't a trailing newline (mirrors Python enumerate over the file's physical lines).
    uint32_t lines = 0;
    size_t i = 0;
    while (i < upto) {
        size_t nl = content.find('\n', i);
        if (nl == std::string::npos || nl >= upto) {
            lines += 1;  // final line without newline
            break;
        }
        lines += 1;
        i = nl + 1;
    }
    return lines;
}

template <class Row, class Extract>
Shard<Row> build_generic(Family fam, const std::string& path, Extract&& extract,
                         const Shard<Row>* prev) {
    std::string content = read_file(path);
    Shard<Row> shard;
    shard.meta.family = fam;
    shard.meta.source_size = content.size();
    shard.meta.content_hash = fnv1a64(content.data(), content.size());
    shard.meta.extractor_hash = kExtractorHash;

    // Incremental tail build: new file is an append-only extension of prev's source AND
    // prev's rows were produced by the extractor running now. Without the second
    // condition the reused prefix carries the OLD extractor's output forever (ABT #426).
    // The old source must also END a line: without its final newline the appended bytes start
    // by ending that line (or by continuing it), so a full rebuild is the only right parse.
    if (prev != nullptr && prev->meta.extractor_hash == kExtractorHash &&
        prev->meta.source_size > 0 && content.size() > prev->meta.source_size &&
        content[static_cast<size_t>(prev->meta.source_size) - 1] == '\n' &&
        fnv1a64(content.data(), prev->meta.source_size) == prev->meta.content_hash) {
        // The reused rows must carry their curves: a base-only prev would write a curve shard
        // missing every prefix row's curves (v23).
        if (rows_detached(*prev))
            throw CurvesNotLoaded(std::string("kelvin: incremental ") + family_name(fam) +
                                  " build needs the previous shard's curves attached");
        shard.rows = prev->rows;  // reuse prefix rows verbatim
        shard.meta.row_count = prev->meta.row_count;
        shard.meta.unreadable_row_count = prev->meta.unreadable_row_count;
        shard.meta.source_line_count = prev->meta.source_line_count;
        // prev ended exactly at a line boundary -> continue numbering after it. Counted from the
        // source, not taken from prev's header, whose line count nothing else verifies.
        const uint32_t start_line =
            count_physical_lines(content, static_cast<size_t>(prev->meta.source_size)) + 1;
        parse_region(path, content, prev->meta.source_size, content.size(), start_line,
                     std::forward<Extract>(extract), shard);
        shard.meta.physical_line_count = count_physical_lines(content, content.size());
        compute_build_ids(shard);
        return shard;
    }

    parse_region(path, content, 0, content.size(), 1, std::forward<Extract>(extract), shard);
    shard.meta.physical_line_count = count_physical_lines(content, content.size());
    compute_build_ids(shard);
    return shard;
}

}  // namespace

// ---- concrete wrappers -----------------------------------------------------
Shard<MosfetRow> build_mosfet_shard(const std::string& p, const Shard<MosfetRow>* prev) {
    return build_generic<MosfetRow>(Family::Mosfet, p, extract_mosfet, prev);
}
Shard<DiodeRow> build_diode_shard(const std::string& p, const Shard<DiodeRow>* prev) {
    return build_generic<DiodeRow>(Family::Diode, p, extract_diode, prev);
}
Shard<CapacitorRow> build_capacitor_shard(const std::string& p, const Shard<CapacitorRow>* prev) {
    return build_generic<CapacitorRow>(Family::Capacitor, p, extract_capacitor, prev);
}
Shard<ResistorRow> build_resistor_shard(const std::string& p, const Shard<ResistorRow>* prev) {
    return build_generic<ResistorRow>(Family::Resistor, p, extract_resistor, prev);
}
Shard<ControllerRow> build_controller_shard(const std::string& p, const Shard<ControllerRow>* prev) {
    return build_generic<ControllerRow>(Family::Controller, p, extract_controller, prev);
}
Shard<IgbtRow> build_igbt_shard(const std::string& p, const Shard<IgbtRow>* prev) {
    return build_generic<IgbtRow>(Family::Igbt, p, extract_igbt, prev);
}
Shard<BjtRow> build_bjt_shard(const std::string& p, const Shard<BjtRow>* prev) {
    return build_generic<BjtRow>(Family::Bjt, p, extract_bjt, prev);
}
Shard<VaristorRow> build_varistor_shard(const std::string& p, const Shard<VaristorRow>* prev) {
    return build_generic<VaristorRow>(Family::Varistor, p, extract_varistor, prev);
}
Shard<MagneticRow> build_magnetic_shard(const std::string& p, const Shard<MagneticRow>* prev) {
    return build_generic<MagneticRow>(Family::Magnetic, p, extract_magnetic, prev);
}
Shard<AnalogRow> build_analog_shard(const std::string& p, const Shard<AnalogRow>* prev) {
    return build_generic<AnalogRow>(Family::Analog, p, extract_analog, prev);
}
Shard<TimingRow> build_timing_shard(const std::string& p, const Shard<TimingRow>* prev) {
    return build_generic<TimingRow>(Family::Timing, p, extract_timing, prev);
}
Shard<ConnectorRow> build_connector_shard(const std::string& p, const Shard<ConnectorRow>* prev) {
    return build_generic<ConnectorRow>(Family::Connector, p, extract_connector, prev);
}

std::string serialize_shard(const Shard<MosfetRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<DiodeRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<CapacitorRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<ResistorRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<ControllerRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<IgbtRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<BjtRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<VaristorRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<MagneticRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<AnalogRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<TimingRow>& s) { return serialize_impl(s); }
std::string serialize_shard(const Shard<ConnectorRow>& s) { return serialize_impl(s); }

namespace {
void write_bytes(const std::string& path, const std::string& bytes) {
    // Write beside the target, then RENAME. Truncating the real file in place made
    // every reader of a shared cache directory a hazard to every writer: a second
    // process (another test run, another session on the same box) that opened the
    // shard mid-write got a truncated one, whose byte offsets then addressed the
    // NDJSON at nonsense positions. The failure surfaced far away, as a JSON parse
    // error from the middle of a record, in whichever test happened to be running —
    // reproducible only in the sense that something always broke, never the same
    // thing twice. rename() is atomic on POSIX: a reader sees the whole old file or
    // the whole new one.
    //
    // The temp name carries the pid so two writers cannot collide on it either, and
    // it sits in the SAME directory so the rename cannot cross a filesystem.
#ifdef _WIN32
    const std::string tmp = path + ".tmp." + std::to_string(::_getpid());
#else
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
#endif
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw std::runtime_error("kelvin: cannot open shard for writing: " + tmp);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        f.close();  // a full disk can fail only here, at the final flush
        if (!f) { std::remove(tmp.c_str()); throw std::runtime_error(
            "kelvin: short write building shard: " + tmp); }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        throw std::runtime_error("kelvin: cannot install shard at " + path);
    }
}
}  // namespace

namespace {
// v23: a family with curves writes its curve shard beside the base (<base>.curves.kidx) —
// curves first, so a reader that finds the new base finds its curves too.
template <class Row>
void write_impl(const std::string& p, const Shard<Row>& s) {
    if constexpr (row_has_curves<Row>) write_bytes(curve_shard_path(p), serialize_curve_impl(s));
    write_bytes(p, serialize_impl(s));
}
// Native readers load the curve shard eagerly beside the base (v23). A missing or mismatched
// curve shard throws: a base whose curves cannot be paired is not a usable shard here.
template <class Row>
Shard<Row> read_impl(const std::string& p, Shard<Row> base) {
    if constexpr (row_has_curves<Row>) {
        const std::string cp = curve_shard_path(p);
        std::ifstream probe(cp, std::ios::binary);
        if (!probe)
            throw std::runtime_error("kelvin: " + std::string(family_name(base.meta.family)) +
                                     " curve shard missing beside its base shard: " + cp);
        probe.close();
        attach_curve_impl(base, read_file(cp));
    }
    return base;
}
}  // namespace

std::string curve_shard_path(const std::string& base_path) {
    const std::string ext = ".kidx";
    if (base_path.size() >= ext.size() &&
        base_path.compare(base_path.size() - ext.size(), ext.size(), ext) == 0)
        return base_path.substr(0, base_path.size() - ext.size()) + ".curves.kidx";
    return base_path + ".curves";
}

#define KELVIN_CURVE_FAMILY(Row)                                                   \
    std::string serialize_curve_shard(const Shard<Row>& s) { return serialize_curve_impl(s); } \
    void attach_curve_shard(Shard<Row>& s, const std::string& b) { attach_curve_impl(s, b); }
KELVIN_CURVE_FAMILY(MosfetRow)
KELVIN_CURVE_FAMILY(DiodeRow)
KELVIN_CURVE_FAMILY(CapacitorRow)
KELVIN_CURVE_FAMILY(MagneticRow)
KELVIN_CURVE_FAMILY(ConnectorRow)
#undef KELVIN_CURVE_FAMILY

void write_shard(const std::string& p, const Shard<MosfetRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<DiodeRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<CapacitorRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<ResistorRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<ControllerRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<IgbtRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<BjtRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<VaristorRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<MagneticRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<AnalogRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<TimingRow>& s) { write_impl(p, s); }
void write_shard(const std::string& p, const Shard<ConnectorRow>& s) { write_impl(p, s); }

Shard<MosfetRow> deserialize_mosfet_shard(const std::string& b) { return deserialize_impl<MosfetRow>(b, Family::Mosfet); }
Shard<DiodeRow> deserialize_diode_shard(const std::string& b) { return deserialize_impl<DiodeRow>(b, Family::Diode); }
Shard<CapacitorRow> deserialize_capacitor_shard(const std::string& b) { return deserialize_impl<CapacitorRow>(b, Family::Capacitor); }
Shard<ResistorRow> deserialize_resistor_shard(const std::string& b) { return deserialize_impl<ResistorRow>(b, Family::Resistor); }
Shard<ControllerRow> deserialize_controller_shard(const std::string& b) { return deserialize_impl<ControllerRow>(b, Family::Controller); }
Shard<IgbtRow> deserialize_igbt_shard(const std::string& b) { return deserialize_impl<IgbtRow>(b, Family::Igbt); }
Shard<BjtRow> deserialize_bjt_shard(const std::string& b) { return deserialize_impl<BjtRow>(b, Family::Bjt); }
Shard<VaristorRow> deserialize_varistor_shard(const std::string& b) { return deserialize_impl<VaristorRow>(b, Family::Varistor); }
Shard<MagneticRow> deserialize_magnetic_shard(const std::string& b) { return deserialize_impl<MagneticRow>(b, Family::Magnetic); }
Shard<AnalogRow> deserialize_analog_shard(const std::string& b) { return deserialize_impl<AnalogRow>(b, Family::Analog); }
Shard<TimingRow> deserialize_timing_shard(const std::string& b) { return deserialize_impl<TimingRow>(b, Family::Timing); }
Shard<ConnectorRow> deserialize_connector_shard(const std::string& b) { return deserialize_impl<ConnectorRow>(b, Family::Connector); }

Shard<MosfetRow> read_mosfet_shard(const std::string& p) { return read_impl<MosfetRow>(p, deserialize_mosfet_shard(read_file(p))); }
Shard<DiodeRow> read_diode_shard(const std::string& p) { return read_impl<DiodeRow>(p, deserialize_diode_shard(read_file(p))); }
Shard<CapacitorRow> read_capacitor_shard(const std::string& p) { return read_impl<CapacitorRow>(p, deserialize_capacitor_shard(read_file(p))); }
Shard<ResistorRow> read_resistor_shard(const std::string& p) { return read_impl<ResistorRow>(p, deserialize_resistor_shard(read_file(p))); }
Shard<ControllerRow> read_controller_shard(const std::string& p) { return read_impl<ControllerRow>(p, deserialize_controller_shard(read_file(p))); }
Shard<IgbtRow> read_igbt_shard(const std::string& p) { return read_impl<IgbtRow>(p, deserialize_igbt_shard(read_file(p))); }
Shard<BjtRow> read_bjt_shard(const std::string& p) { return read_impl<BjtRow>(p, deserialize_bjt_shard(read_file(p))); }
Shard<VaristorRow> read_varistor_shard(const std::string& p) { return read_impl<VaristorRow>(p, deserialize_varistor_shard(read_file(p))); }
Shard<MagneticRow> read_magnetic_shard(const std::string& p) { return read_impl<MagneticRow>(p, deserialize_magnetic_shard(read_file(p))); }
Shard<AnalogRow> read_analog_shard(const std::string& p) { return read_impl<AnalogRow>(p, deserialize_analog_shard(read_file(p))); }
Shard<TimingRow> read_timing_shard(const std::string& p) { return read_impl<TimingRow>(p, deserialize_timing_shard(read_file(p))); }
Shard<ConnectorRow> read_connector_shard(const std::string& p) { return read_impl<ConnectorRow>(p, deserialize_connector_shard(read_file(p))); }

uint64_t extractor_version() { return kExtractorHash; }

std::optional<std::string> shard_stale_reason(const ShardMeta& meta,
                                              const std::string& ndjson_path) {
    // A shard built by different extractor code is stale even when every source byte is
    // identical — this is the path that made a working extractor fix look like a no-op,
    // because load_or_build() returns the cached shard verbatim when this says "fresh".
    if (meta.extractor_hash != kExtractorHash)
        return "it was built by different extractor code (shard " +
               std::to_string(meta.extractor_hash) + ", this binary " +
               std::to_string(kExtractorHash) + ")";
    std::ifstream f(ndjson_path, std::ios::binary | std::ios::ate);
    if (!f) return "its source " + ndjson_path + " cannot be opened";
    uint64_t size = static_cast<uint64_t>(f.tellg());
    if (size != meta.source_size)  // append/edit always changes size
        return "its source " + ndjson_path + " is " + std::to_string(size) +
               " bytes but the shard was built from " + std::to_string(meta.source_size);
    // Same size: confirm with a content hash (guards an in-place edit that preserved size).
    // STREAMED in fixed chunks, never read whole. The capacitor catalogue is 2.5 GB, and
    // reading it into one buffer to hash it put a 2.5 GB allocation on every cold load of the
    // family: under prod's 3 GB service cap that buffer went to swap on a spinning disk, and a
    // cold describe_family(capacitor) took 247-275 s with a perfectly valid cached shard
    // (2026-11-20). FNV-1a chains through its seed, so the chunked hash is bit-identical to
    // the one-shot hash the shard stores.
    f.seekg(0);
    constexpr uint64_t kChunk = uint64_t{8} << 20;
    std::string buf(static_cast<size_t>(std::min(size, kChunk)), '\0');
    uint64_t h = kFnvOffset;
    uint64_t done = 0;
    while (done < size) {
        const size_t n = static_cast<size_t>(std::min(size - done, kChunk));
        if (!f.read(&buf[0], static_cast<std::streamsize>(n)))
            return "its source " + ndjson_path + " could not be read to the end (" +
                   std::to_string(done) + " of " + std::to_string(size) + " bytes)";
        h = fnv1a64(buf.data(), n, h);
        done += n;
    }
    if (h != meta.content_hash)
        return "its source " + ndjson_path +
               " has the size the shard was built from but different content";
    return std::nullopt;
}

bool shard_is_stale(const ShardMeta& meta, const std::string& ndjson_path) {
    return shard_stale_reason(meta, ndjson_path).has_value();
}

uint32_t shard_format_version() { return kFormatVersion; }

}  // namespace kelvin
