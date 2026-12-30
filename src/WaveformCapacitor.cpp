#include "WaveformCapacitor.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "CapacitorLoss.hpp"
#include "WaveformLoss.hpp"

namespace kelvin::waveform {
namespace {

void check(const CapacitorDuty& d) {
    const auto bad = [](const char* what) { throw LossError(LossErrorReason::InputInvalid, "", what); };
    for (const double x : {d.voltage, d.peak, d.rms, d.charge, d.swing}) if (!(x >= 0) || !std::isfinite(x)) bad("capacitor: a voltage, current or charge");
    if (!(d.frequency > 0) || !std::isfinite(d.frequency) || !(d.ripple > 0) || !std::isfinite(d.ripple) || !std::isfinite(d.ambient)) bad("capacitor: frequency, ripple or ambient");
    if (d.peak < d.voltage) bad("capacitor: a mean above the peak");
    if (!(d.rms > 0) || !(d.charge > 0) || !(d.swing > 0)) bad("capacitor: it carries nothing");
}

// The datasheet rules are capacitor_loss()'s. It wants a buck; one with D = 1/2 and twice the current has this ripple current in its input capacitor.
CapacitorLossBreakdown values(const CapacitorRow& row, const CapacitorDuty& d) {
    CapacitorOperatingPoint op;
    op.position = CapacitorPosition::BuckInput;
    op.vin = std::max(d.voltage, 1e-6);   // a capacitor that rests at 0 V: its curves begin there
    op.vout = op.vin / 2;
    op.iout = 2 * d.rms;
    op.fsw = d.frequency;
    op.ambient = d.ambient;
    return capacitor_loss(row, op);
}

// Whether the ESR that the rules give holds at the frequency, or is more than the one there.
bool esr_holds(const CapacitorRow& row, const CapacitorLossBreakdown& v, double frequency) {
    if (!v.esr_at_fs) return false;
    const auto& curve = row.curves->esr_curve;
    if (v.esr_upper_bound || (!curve.empty() && curve.x->front() <= frequency && curve.x->back() >= frequency)) return true;
    return row.esr_frequency <= frequency * (1 + 1e-9);
}

}  // namespace

CapacitorSelector::CapacitorSelector(const Shard<CapacitorRow>& shard, bool excludeDiscontinued) {
    for (const CapacitorRow& row : shard.rows) {
        const auto refuse = [&](const char* why) { ++refused_[why]; };
        if (excludeDiscontinued && !row.status.empty() && row.status != "production") { refuse("discontinued"); continue; }
        if (!(row.v_rated > 0)) { refuse("no DC rating"); continue; }
        const double volume = row.length_m * row.width_m * row.height_m;
        if (!(volume > 0)) { refuse("body size"); continue; }
        if (std::isnan(row.esr) && row.curves->esr_curve.empty() && std::isnan(row.dissipation_factor)) { refuse("ESR"); continue; }
        const bool ceramic = row.technology.rfind("ceramic", 0) == 0, film = row.technology.rfind("film", 0) == 0;
        if (!ceramic && std::isnan(row.ripple_current_rms)) { refuse("ripple rating"); continue; }
        const bool classTwo = capacitor_loss_detail::class_ii_type(row);
        if (classTwo && row.curves->bias_curve.empty()) { refuse("capacitance under DC bias"); continue; }
        double most = row.capacitance;
        if (!row.curves->bias_curve.empty()) for (const float c : *row.curves->bias_curve.y) most = std::max(most, static_cast<double>(c));
        parts_.push_back({row, volume, most, !ceramic && !film, ceramic, classTwo});
    }
    std::stable_sort(parts_.begin(), parts_.end(), [](const Entry& a, const Entry& b) { return a.volume < b.volume; });
}

std::vector<CapacitorChoice> CapacitorSelector::choose(const std::vector<CapacitorDuty>& duty, const CapacitanceWindow* window, double voltageUse, int mostParallel, std::size_t count) const {
    if (duty.empty() || count == 0 || mostParallel < 1 || !(voltageUse > 0 && voltageUse <= 1)) throw LossError(LossErrorReason::InputInvalid, "", "capacitor: the question");
    if (window && !(window->least > 0 && window->most >= window->least && std::isfinite(window->most))) throw LossError(LossErrorReason::InputInvalid, "", "capacitor: the capacitance");
    double peak = 0, least = 0;
    bool bothWays = false;
    for (const CapacitorDuty& d : duty) {
        check(d);
        peak = std::max(peak, d.peak);
        least = window ? window->least : std::max(least, d.charge / d.ripple);
        bothWays = bothWays || d.bothWays;
    }
    std::vector<CapacitorChoice> out;
    const auto worst = [](const CapacitorChoice& c) { return *std::max_element(c.watts.begin(), c.watts.end()); };
    const auto before = [&](const CapacitorChoice& a, const CapacitorChoice& b) { return a.volume != b.volume ? a.volume < b.volume : worst(a) < worst(b); };
    for (const Entry& e : parts_) {
        const double limit = out.size() < count ? std::numeric_limits<double>::infinity() : out.back().volume;
        if (e.volume > limit) break;   // so is every later one
        if (e.row.v_rated * voltageUse < peak || (bothWays && e.polarised) || (window && e.classTwo)) continue;
        const double few = std::ceil(least / e.mostCapacitance * (1 - 1e-12));   // a quick way out before the curves are read
        if (few > mostParallel || few * e.volume > limit) continue;
        double devices = window ? few : 1;
        bool suits = true, stated = true;
        std::vector<double> ohms;
        for (const CapacitorDuty& d : duty) {
            const CapacitorLossBreakdown v = values(e.row, d);
            if (!esr_holds(e.row, v, d.frequency) || !v.c_eff.value || !(*v.c_eff.value > 0)) { suits = false; break; }
            if (!v.ripple_rating.value && !(e.ceramic && std::isnan(e.row.ripple_current_rms))) { suits = false; break; }
            stated = stated && v.ripple_rating.value.has_value();
            ohms.push_back(*v.esr_at_fs);
            if (!window) devices = std::max(devices, std::ceil((d.charge / *v.c_eff.value + d.swing * ohms.back()) / d.ripple * (1 - 1e-12)));
            if (v.ripple_rating.value) devices = std::max(devices, std::ceil(d.rms / *v.ripple_rating.value * (1 - 1e-12)));
            if (devices > mostParallel || devices * e.volume > limit) { suits = false; break; }
        }
        if (!suits || (window && devices * e.row.capacitance > window->most * (1 + 1e-12))) continue;
        CapacitorChoice c{e.row.mpn, e.row.manufacturer, e.row.technology, !e.row.status.empty(), stated, static_cast<int>(devices), devices * e.volume, {}};
        for (std::size_t i = 0; i < duty.size(); ++i) c.watts.push_back(duty[i].rms * duty[i].rms * ohms[i] / devices);
        if (out.size() == count) { if (!before(c, out.back())) continue; out.pop_back(); }
        out.insert(std::upper_bound(out.begin(), out.end(), c, before), std::move(c));
    }
    return out;
}

}  // namespace kelvin::waveform
