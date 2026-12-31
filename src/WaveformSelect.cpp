#include "WaveformSelect.hpp"

#include <type_traits>
#include <algorithm>
#include <cmath>
#include <limits>

namespace kelvin::waveform {
namespace {

bool usable(const Mosfet& m, const Drive& d) {
    return m.onResistanceDrive <= d.voltage && m.gateLimit >= d.voltage && m.plateau < d.voltage;
}

// Whether the kernel refused because this part does not suit the position. Anything else is a fault
// of the caller.
bool unsuitable(LossErrorReason reason) {
    switch (reason) {
        case LossErrorReason::FieldMissing:  // the recovery charge, where a body diode is commutated hard
        case LossErrorReason::CurveRange:
        case LossErrorReason::PartUnsuitable:
        case LossErrorReason::PositionUnsuitable: return true;
        case LossErrorReason::FieldInvalid:
        case LossErrorReason::InputInvalid: return false;
    }
    return false;
}

void check(const Position& p) {
    const auto bad = [](const char* what) { throw LossError(LossErrorReason::InputInvalid, "", what); };
    if (!(p.blocked >= 0) || !(p.rms >= 0) || !(p.period > 0)) bad("position: blocked voltage, rms current or period");
    if (p.stretches.empty() || p.hard.size() != p.stretches.size()) bad("position: no stretches, or not an edge for each");
    double time = 0;
    for (const auto& s : p.stretches) {
        if (!(s.duration >= 0) || !std::isfinite(s.voltage) || !std::isfinite(s.start) || !std::isfinite(s.end)) bad("position: a stretch");
        if (std::abs(s.voltage) > p.blocked * (1 + 1e-9)) bad("position: a stretch with more than the blocked voltage");
        time += s.duration;
    }
    if (std::abs(time - p.period) > 1e-6 * p.period) bad("position: the stretches are not one period");
}

}  // namespace

Selector::Selector(const Shard<MosfetRow>& mosfets, const Shard<DiodeRow>& diodes, const Drive& drive, std::size_t most, bool excludeDiscontinued)
    : drive_(drive), most_(most) {
    if (!(drive.voltage > 0) || !(drive.resistance >= 0) || !(drive.deadTime >= 0)) throw LossError(LossErrorReason::InputInvalid, "", "drive");
    if (most == 0) throw LossError(LossErrorReason::InputInvalid, "", "no parts asked for");
    const auto read = [&](const auto& row, auto& to, const auto& make) {
        if (excludeDiscontinued && !row.status.empty() && row.status != "production") { ++refused_["discontinued"]; return; }
        try {
            to.push_back({make(row), row.manufacturer, !row.status.empty()});
        } catch (const LossError& e) {
            ++refused_[e.field()];
        }
    };
    for (const MosfetRow& row : mosfets.rows) read(row, mosfets_, mosfet_of);
    for (const DiodeRow& row : diodes.rows) read(row, schottkys_, schottky_of);
    const std::size_t before = mosfets_.size();
    mosfets_.erase(std::remove_if(mosfets_.begin(), mosfets_.end(), [&](const auto& e) { return !usable(e.part, drive); }), mosfets_.end());
    if (before != mosfets_.size()) refused_["not for this drive"] = before - mosfets_.size();
    drop_beaten();
    std::stable_sort(mosfets_.begin(), mosfets_.end(), [](const auto& a, const auto& b) { return a.part.ratedVoltage < b.part.ratedVoltage; });
}

void Selector::drop_beaten() {
    // Everything a loss is made of beside the capacitance: the less the better.
    std::vector<std::vector<double>> of;
    for (const auto& e : mosfets_) {
        const Mosfet& m = e.part;
        const double charge = m.gateSourceCharge * (1 - m.threshold / m.plateau) + m.gateDrainCharge, resistance = drive_.resistance + m.gateResistance;
        of.push_back({m.onResistance, m.gateCharge / m.gateChargeDrive, charge * resistance / (drive_.voltage - m.plateau), charge * resistance / m.plateau,
                      m.bodyDiodeVoltage, m.recoveryCharge ? *m.recoveryCharge : std::numeric_limits<double>::infinity()});
    }
    // No more capacitance at any voltage up to where the other's is known: then no step between two voltages costs more. Both are straight between
    // their points, so the points decide.
    const auto no_more = [](const Curve& a, const Curve& b) {
        if (a.x.back() < b.x.back()) return false;
        if (a.x.front() > 1) return b.x.front() > 1 && a.x == b.x && a.y == b.y;   // unusable where capacitance counts
        if (b.x.front() > 1) return true;
        const auto at = [](const Curve& c, double v) { return v < c.x.front() ? c.y.front() : c.at(v); };
        for (const Curve* c : {&a, &b})
            for (const double v : c->x)
                if (v <= b.x.back() && at(a, v) > at(b, v)) return false;
        return true;
    };
    const auto as_good = [&](std::size_t i, std::size_t j) {
        if (mosfets_[i].part.ratedVoltage < mosfets_[j].part.ratedVoltage) return false;
        for (std::size_t k = 0; k < of[i].size(); ++k) if (of[i][k] > of[j][k]) return false;
        return no_more(mosfets_[i].part.outputCapacitance, mosfets_[j].part.outputCapacitance);
    };
    std::vector<bool> keep(of.size());
    for (std::size_t i = 0; i < of.size(); ++i) {
        std::size_t better = 0;   // of equals the earlier counts as better
        for (std::size_t j = 0; j < of.size() && better < most_; ++j) better += i != j && as_good(j, i) && (j < i || !as_good(i, j));
        keep[i] = better < most_;
    }
    std::vector<Entry<Mosfet>> kept;
    for (std::size_t i = 0; i < of.size(); ++i) if (keep[i]) kept.push_back(std::move(mosfets_[i]));
    if (kept.size() != mosfets_.size()) refused_["beaten"] = mosfets_.size() - kept.size();
    mosfets_ = std::move(kept);
}

std::vector<Choice> Selector::best(const std::vector<Position>& position, double voltageUse, std::size_t count, Offer offer) const {
    if (position.empty()) throw LossError(LossErrorReason::InputInvalid, "", "no operating point");
    if (count == 0 || count > most_) throw LossError(LossErrorReason::InputInvalid, "", "more parts asked for than the selector keeps, or none");
    if (!(voltageUse > 0 && voltageUse <= 1)) throw LossError(LossErrorReason::InputInvalid, "", "share of the rated voltage");
    double blocked = 0, rms = 0;
    for (const Position& p : position) {
        check(p);
        if (p.bothWays != position[0].bothWays) throw LossError(LossErrorReason::InputInvalid, "", "position: it blocks both ways at some operating points only");
        blocked = std::max(blocked, p.blocked);
        rms = std::max(rms, p.rms);
    }
    const int devices = position[0].bothWays ? 2 : 1;
    std::vector<Choice> out;
    const auto worst = [&] { return out.size() < count ? std::numeric_limits<double>::infinity() : out.back().worst; };
    const auto consider = [&](const auto& entry, Choice::Family family, const auto& watts_at) {
        std::vector<double> watts;
        try {
            for (const Position& p : position) {
                watts.push_back(watts_at(p));
                if (!(watts.back() < worst())) return;
            }
        } catch (const LossError& e) {
            if (!unsuitable(e.reason())) throw;
            return;
        }
        const double most = *std::max_element(watts.begin(), watts.end());
        if (out.size() == count) out.pop_back();
        Choice c{family, entry.part.reference, entry.manufacturer, entry.statusStated, devices, std::move(watts), most, Recovery::None};
        if constexpr (std::is_same_v<std::decay_t<decltype(entry.part)>, Mosfet>) c.recovery = recovery(entry.part, position);
        out.insert(std::upper_bound(out.begin(), out.end(), c, [](const Choice& a, const Choice& b) { return a.worst < b.worst; }), std::move(c));
    };
    // The capacitance must be known up to the blocked voltage even where it costs nothing: whoever
    // simulates the choice needs it.
    if (offer == Offer::All) for (const auto& e : mosfets_) {
        const Mosfet& m = e.part;
        if (m.ratedVoltage * voltageUse < blocked || m.outputCapacitance.x.back() < blocked || devices * rms * rms * m.onResistance >= worst()) continue;
        consider(e, Choice::Family::Mosfet, [&](const Position& p) { return loss(m, p, drive_).total(); });
    }
    // What the kernel would refuse, seen beforehand: an exception for each of hundreds of diodes took half the time of a search.
    if (!std::all_of(position.begin(), position.end(), runs_as_diode)) return out;
    double forward = 0;
    for (const Position& p : position) for (const auto& s : p.stretches) forward = std::max({forward, -s.start, -s.end});
    for (const auto& e : schottkys_) {
        const Schottky& d = e.part;
        if (d.ratedVoltage * voltageUse < blocked || d.capacitance.x.back() < blocked || d.forward.x.back() < forward) continue;
        consider(e, Choice::Family::Schottky, [&](const Position& p) { return loss(d, p).total(); });
    }
    return out;
}

const Mosfet& Selector::mosfet(const std::string& mpn, const std::string& manufacturer) const {
    for (const auto& e : mosfets_) if (e.part.reference == mpn && e.manufacturer == manufacturer) return e.part;
    throw std::out_of_range("no such MOSFET kept: " + manufacturer + " " + mpn);
}
const Schottky& Selector::schottky(const std::string& mpn, const std::string& manufacturer) const {
    for (const auto& e : schottkys_) if (e.part.reference == mpn && e.manufacturer == manufacturer) return e.part;
    throw std::out_of_range("no such diode kept: " + manufacturer + " " + mpn);
}

}  // namespace kelvin::waveform
