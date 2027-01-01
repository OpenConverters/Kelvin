#include "WaveformLoss.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace kelvin::waveform {
namespace {

[[noreturn]] void fail(LossErrorReason reason, const std::string& field, const std::string& message) {
    throw LossError(reason, field, field.empty() ? message : field + ": " + message);
}

double positive(double value, const char* field) {
    if (!present(value)) fail(LossErrorReason::FieldMissing, field, "not stated");
    if (!(value > 0) || !std::isfinite(value)) fail(LossErrorReason::FieldInvalid, field, "must be > 0");
    return value;
}

Curve curve_of(const CurvePts& single, const std::vector<CurvePts>& family, const char* field) {
    // One curve, or one for each of several temperatures: then that at room temperature.
    const CurvePts* one = family.empty() ? &single : nullptr;
    for (const CurvePts& c : family) {
        if (!(c.temperature >= 20 && c.temperature <= 25)) continue;
        if (one) fail(LossErrorReason::FieldInvalid, field, "two curves at room temperature");
        one = &c;
    }
    if (!one) fail(LossErrorReason::FieldMissing, field, "no curve at 20 to 25 degC");
    if (one->empty() || !one->y)
        fail(LossErrorReason::FieldMissing, field, one->unit_unstated ? "its units are not confirmed" : "not stated");
    Curve out{{one->x->begin(), one->x->end()}, {one->y->begin(), one->y->end()}};
    if (out.x.size() < 2 || out.x.size() != out.y.size()) fail(LossErrorReason::FieldInvalid, field, "fewer than two points, or not as many of x as of y");
    for (std::size_t i = 0; i < out.x.size(); ++i)
        if (out.x[i] < 0 || out.y[i] < 0 || (i > 0 && out.x[i] <= out.x[i - 1])) fail(LossErrorReason::FieldInvalid, field, "x does not ascend, or a value is < 0");
    return out;
}

void single_die(const std::string& configuration) {
    if (!configuration.empty() && configuration != "single") fail(LossErrorReason::PartUnsuitable, "die_configuration", "more than one device in the package");
}

double switched_energy(const Curve& c, double from, double to) {
    const Stored a = stored(c, from), b = stored(c, to);
    return to * (b.charge - a.charge) - (b.energy - a.energy);
}
double capacitance_loss(const Curve& c, const Position& p) {
    double sum = 0;
    for (std::size_t i = 0; i < p.stretches.size(); ++i)
        if (p.hard[i]) sum += switched_energy(c, std::abs(p.stretches[(i + p.stretches.size() - 1) % p.stretches.size()].voltage), std::abs(p.stretches[i].voltage));
    return sum / p.period;
}

}  // namespace

const char* to_string(LossErrorReason reason) {
    switch (reason) {
        case LossErrorReason::FieldMissing: return "FieldMissing";
        case LossErrorReason::FieldInvalid: return "FieldInvalid";
        case LossErrorReason::CurveRange: return "CurveRange";
        case LossErrorReason::PartUnsuitable: return "PartUnsuitable";
        case LossErrorReason::PositionUnsuitable: return "PositionUnsuitable";
        case LossErrorReason::InputInvalid: return "InputInvalid";
    }
    throw std::logic_error("LossErrorReason: value without a name");
}

double Curve::at(double v) const {
    if (x.empty() || v < x.front() || v > x.back()) fail(LossErrorReason::CurveRange, "", "a curve does not reach " + std::to_string(v));
    const auto after = std::lower_bound(x.begin(), x.end(), v);
    if (after == x.begin()) return y.front();
    const auto i = static_cast<std::size_t>(after - x.begin());
    return y[i - 1] + (y[i] - y[i - 1]) * (v - x[i - 1]) / (x[i] - x[i - 1]);
}

Stored stored(const Curve& c, double voltage) {
    if (voltage < 0 || c.x.empty() || c.x.front() > 1 || voltage > c.x.back()) fail(LossErrorReason::CurveRange, "coss_curve", "a capacitance curve does not reach from 1 V or less to " + std::to_string(voltage) + " V");
    Stored s{0, 0};
    const auto add = [&](double from, double to, double cFrom, double cTo) {   // C straight between: Q = mean C times dV, E = integral of C V
        const double d = to - from;
        s.charge += (cFrom + cTo) / 2 * d;
        s.energy += d / 6 * (cFrom * (2 * from + to) + cTo * (from + 2 * to));
    };
    const double first = std::min(voltage, c.x.front());
    add(0, first, c.y.front(), c.y.front());
    for (std::size_t i = 1; i < c.x.size() && c.x[i - 1] < voltage; ++i) {
        const double to = std::min(voltage, c.x[i]);
        add(c.x[i - 1], to, c.y[i - 1], c.at(to));
    }
    return s;
}

Mosfet mosfet_of(const MosfetRow& row) {
    if (row.channel != "nChannel") fail(LossErrorReason::PartUnsuitable, "channel", "not n-channel");
    single_die(row.complementary_pair() ? "complementary" : row.die_configuration);
    Mosfet m;
    m.reference = row.mpn;
    m.ratedVoltage = positive(row.vds_rated, "vds_rated");
    m.onResistance = positive(row.rds_on, "rds_on");
    m.onResistanceDrive = positive(row.rds_on_vgs, "rds_on_vgs");
    m.gateCharge = positive(row.qg_total, "qg_total");
    m.gateChargeDrive = positive(row.qg_vgs, "qg_vgs");
    m.gateSourceCharge = positive(row.qgs, "qgs");
    m.gateDrainCharge = positive(row.qgd, "qgd");
    m.gateResistance = positive(row.gate_resistance, "gate_resistance");
    m.threshold = positive(row.vgs_threshold, "vgs_threshold");
    m.plateau = positive(row.vgs_plateau, "vgs_plateau");
    m.gateLimit = positive(row.vgs_max, "vgs_max");
    m.bodyDiodeVoltage = positive(row.vsd, "vsd");
    if (present(row.qrr) && present(row.qrr_didt)) {
        m.recoveryCharge = row.qrr;
        if (present(row.qrr_current)) m.recoveryTestCurrent = row.qrr_current;
    }
    m.outputCapacitance = curve_of(row.curves->coss_curve, row.curves->coss_family, "coss_curve");
    // The threshold's stated range can lie about the plateau of a typical part.
    if (m.threshold >= m.plateau) fail(LossErrorReason::FieldInvalid, "vgs_plateau", "not above the threshold");
    return m;
}

Schottky schottky_of(const DiodeRow& row) {
    if (row.technology != "schottky" && row.technology != "sicSchottky") fail(LossErrorReason::PartUnsuitable, "technology", "not a Schottky diode");
    single_die(row.die_configuration);
    if (present(row.number_of_elements) && row.number_of_elements != 1) fail(LossErrorReason::PartUnsuitable, "number_of_elements", "more than one diode");
    return {row.mpn, positive(row.vrrm_rated, "vrrm_rated"), curve_of(row.curves->vf_curve, row.curves->vf_family, "vf_curve"),
            curve_of(row.curves->cj_curve, row.curves->cj_family, "cj_curve")};
}

double discharge_time(const Mosfet& part, const Position& p) {
    double current = 0;
    const std::size_t count = p.stretches.size();
    for (std::size_t i = 0; i < count; ++i)
        if (p.stretches[i].on && !p.stretches[(i + 1) % count].on) current = std::max(current, p.stretches[i].end);
    if (!(current > 0)) return std::numeric_limits<double>::infinity();
    return 2 * stored(part.outputCapacitance, p.blocked).charge / current;
}

MosfetLoss loss(const Mosfet& m, const Position& p, const Drive& drive) {
    if (!(drive.voltage > 0) || !(drive.resistance >= 0) || !(drive.deadTime >= 0)) fail(LossErrorReason::InputInvalid, "", "drive");
    if (drive.voltage < m.onResistanceDrive) fail(LossErrorReason::PartUnsuitable, "rds_on_vgs", "the drive is below the voltage at which RDS(on) is stated");
    if (drive.voltage > m.gateLimit) fail(LossErrorReason::PartUnsuitable, "vgs_max", "the drive is above the gate's limit");
    const double devices = p.bothWays ? 2 : 1, resistance = drive.resistance + m.gateResistance;
    const double charge = m.gateSourceCharge * (1 - m.threshold / m.plateau) + m.gateDrainCharge;
    const double rising = charge * resistance / (drive.voltage - m.plateau), falling = charge * resistance / m.plateau;
    if (rising <= 0) fail(LossErrorReason::PartUnsuitable, "vgs_plateau", "the drive does not reach the plateau");
    MosfetLoss l{devices * p.rms * p.rms * m.onResistance, 0, capacitance_loss(m.outputCapacitance, p), 0, 0, 0};
    bool switches = false;
    const std::size_t count = p.stretches.size();
    for (std::size_t i = 0; i < count; ++i) {
        const Position::Stretch &before = p.stretches[(i + count - 1) % count], &now = p.stretches[i];
        if (before.on == now.on) continue;
        switches = true;
        const double voltage = now.on ? before.voltage : now.voltage, current = now.on ? now.start : before.end;
        if (voltage * current > 0) l.overlap += voltage * current / 2 * (now.on ? rising : falling) / p.period;
        else if (!p.bothWays && current < 0) {   // the body diode has the current before the channel opens and after it closes
            l.deadTime += std::abs(current) * m.bodyDiodeVoltage * drive.deadTime / p.period;
            if (!now.on && p.hard[i] && voltage > 0) {
                if (!m.recoveryCharge) fail(LossErrorReason::FieldMissing, "qrr", "not stated with its test's current slope");
                l.recovery += voltage * *m.recoveryCharge / p.period;
            }
        }
    }
    if (switches) l.gate = devices * m.gateCharge / m.gateChargeDrive * drive.voltage * drive.voltage / p.period;
    return l;
}

const char* to_string(Recovery r) {
    switch (r) {
        case Recovery::None: return "None";
        case Recovery::WithinTest: return "WithinTest";
        case Recovery::AboveTest: return "AboveTest";
        case Recovery::TestCurrentNotStated: return "TestCurrentNotStated";
    }
    throw std::logic_error("Recovery: value without a name");
}

Recovery recovery(const Mosfet& m, const std::vector<Position>& position) {
    double most = 0;
    for (const Position& p : position) {
        if (p.bothWays) continue;
        const std::size_t count = p.stretches.size();
        for (std::size_t i = 0; i < count; ++i) {
            const Position::Stretch &before = p.stretches[(i + count - 1) % count], &now = p.stretches[i];
            if (before.on && !now.on && p.hard[i] && now.voltage > 0) most = std::max(most, -before.end);
        }
    }
    if (most == 0) return Recovery::None;
    if (!m.recoveryCharge) fail(LossErrorReason::FieldMissing, "qrr", "not stated with its test's current slope");
    if (*m.recoveryCharge == 0) return Recovery::None;
    if (!m.recoveryTestCurrent) return Recovery::TestCurrentNotStated;
    return most > *m.recoveryTestCurrent ? Recovery::AboveTest : Recovery::WithinTest;
}

bool runs_as_diode(const Position& p) {
    if (p.bothWays) return false;
    double peak = 0, against = 0;
    for (const Position::Stretch& s : p.stretches) {
        peak = std::max({peak, std::abs(s.start), std::abs(s.end)});
        against = std::max({against, s.start, s.end});
    }
    return against <= 1e-9 * peak;
}

SchottkyLoss loss(const Schottky& part, const Position& p) {
    if (!runs_as_diode(p)) fail(LossErrorReason::PositionUnsuitable, "", "it blocks both ways, or conducts against a diode's direction");
    // A half sine given by its two ends alone carries nothing, and a diode would seem to lose nothing.
    double squares = 0;
    for (const Position::Stretch& s : p.stretches) squares += (s.start * s.start + s.start * s.end + s.end * s.end) / 3 * s.duration;
    if (std::abs(std::sqrt(squares / p.period) - p.rms) > 0.01 * p.rms) fail(LossErrorReason::InputInvalid, "", "position: its stretches do not carry its rms current");
    SchottkyLoss l{0, capacitance_loss(part.capacitance, p)};
    for (const Position::Stretch& s : p.stretches) {
        // The forward power along a straight current, by Simpson's rule. Below the curve's first point its voltage is that point's: a little too much.
        const auto power = [&](double i) { return i <= 0 ? 0 : i * part.forward.at(std::max(i, part.forward.x.front())); };
        l.conduction += (power(-s.start) + 4 * power(-(s.start + s.end) / 2) + power(-s.end)) / 6 * s.duration / p.period;
    }
    return l;
}

}  // namespace kelvin::waveform
