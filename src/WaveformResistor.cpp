#include "WaveformResistor.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "CrossRefClasses.hpp"
#include "WaveformLoss.hpp"

namespace kelvin::waveform {
namespace {

[[noreturn]] void bad(const char* what) { throw LossError(LossErrorReason::InputInvalid, "", what); }

// [W] that one part may burn at an ambient; 0 where its record does not say, which is above the
// temperature of its rating without a curve that reaches there.
double rated(const ResistorRow& r, double ambient) {
    const auto& t = r.derating_temperature;
    const auto& a = r.derating_amplitude;
    double share = ambient <= r.power_rating_temperature ? 1 : 0;
    if (!t.empty() && ambient > r.power_rating_temperature && ambient >= t.front() && ambient <= t.back()) {
        const auto next = std::upper_bound(t.begin(), t.end(), ambient);
        const std::size_t k = next == t.end() ? t.size() - 1 : static_cast<std::size_t>(next - t.begin());
        share = std::clamp(a[k - 1] + (a[k] - a[k - 1]) * (ambient - t[k - 1]) / (t[k] - t[k - 1]), 0.0, 1.0);
    }
    return share * r.power_rating;
}

}  // namespace

ResistorSelector::ResistorSelector(const Shard<ResistorRow>& shard, bool excludeDiscontinued) {
    for (const ResistorRow& row : shard.rows) {
        const auto refuse = [&](const char* why) { ++refused_[why]; };
        if (excludeDiscontinued && !row.status.empty() && row.status != "production") { refuse("discontinued"); continue; }
        if (row.current_sense) { refuse("current sense"); continue; }
        if (row.number_of_elements > 1 || !row.internal_connection.empty()) { refuse("network"); continue; }
        if (!(row.resistance > 0) || !(row.power_rating > 0) || std::isnan(row.power_rating_temperature)) { refuse("power rating"); continue; }
        if (!(row.max_voltage > 0)) { refuse("voltage rating"); continue; }
        const double volume = row.length_m * row.width_m * row.height_m;
        if (!(volume > 0)) { refuse("body size"); continue; }
        if (row.derating_temperature.size() != row.derating_amplitude.size() || row.derating_temperature.size() == 1 ||
            std::adjacent_find(row.derating_temperature.begin(), row.derating_temperature.end(), std::greater_equal<>()) != row.derating_temperature.end()) { refuse("derating curve"); continue; }
        parts_.push_back({row, volume});
    }
    std::stable_sort(parts_.begin(), parts_.end(), [](const Entry& a, const Entry& b) { return a.volume < b.volume; });
}

std::vector<ResistorChoice> ResistorSelector::best(const std::vector<ResistorDuty>& duty, const ResistanceWindow& window, double powerUse, double voltageUse, int mostParallel, std::size_t count) const {
    const auto share = [](double x) { return x > 0 && x <= 1; };
    if (duty.empty() || count == 0 || mostParallel < 1 || !share(powerUse) || !share(voltageUse)) bad("resistor: the question");
    if (!(window.least > 0) || !(window.most >= window.least) || !std::isfinite(window.most)) bad("resistor: the resistance");
    double voltage = 0;
    for (const ResistorDuty& d : duty) {
        if (!(d.watts > 0) || !std::isfinite(d.watts) || !(d.voltage >= 0) || !std::isfinite(d.voltage) || !std::isfinite(d.ambient)) bad("resistor: a power, voltage or ambient");
        voltage = std::max(voltage, d.voltage);
    }
    std::vector<ResistorChoice> out;
    const auto before = [](const ResistorChoice& a, const ResistorChoice& b) { return a.volume != b.volume ? a.volume < b.volume : a.powerUse < b.powerUse; };
    for (const Entry& e : parts_) {
        const double limit = out.size() < count ? std::numeric_limits<double>::infinity() : out.back().volume;
        if (e.volume > limit) break;   // so is every later one
        if (e.row.max_voltage * voltageUse < voltage) continue;
        // So many that they have the resistance, then that they bear the power.
        double devices = std::max(1.0, std::ceil(e.row.resistance / window.most * (1 - 1e-12))), used = 0;
        for (const ResistorDuty& d : duty) used = std::max(used, d.watts / rated(e.row, d.ambient));   // of one part's rating
        if (!std::isfinite(used)) continue;
        devices = std::max(devices, std::ceil(used / powerUse * (1 - 1e-12)));
        if (devices > mostParallel || devices * e.volume > limit || e.row.resistance / devices < window.least * (1 - 1e-12)) continue;
        if (crossref::declares_resistor_network(e.row.family, e.row.mpn, e.row.case_code)) continue;   // by its texts, so only of those that would be given
        ResistorChoice c{e.row.mpn, e.row.manufacturer, e.row.technology, !e.row.status.empty(), static_cast<int>(devices), e.row.resistance / devices, used / devices, devices * e.volume};
        if (out.size() == count) { if (!before(c, out.back())) continue; out.pop_back(); }
        out.insert(std::upper_bound(out.begin(), out.end(), c, before), std::move(c));
    }
    return out;
}

}  // namespace kelvin::waveform
