// The smallest capacitors for a place in ANY circuit, from the current through them at every
// operating point (Alf 2026-12-30: Shannon's topology search makes every part choice here). The
// twin of WaveformSelect.hpp, with the datasheet rules of CapacitorLoss.hpp: ESR at the
// frequency, capacitance at the DC voltage, ripple-current rating at the frequency and ambient.
//
// As many equal parts in parallel as it takes, one type. They suit when the voltage they may
// swing holds what the charge and the current's step make on capacitance and ESR,
// charge / (n Ceff) + swing ESR / n, and the ripple rating carries their share of the current.
// Of parts that suit the smallest are given: a capacitor's loss is small beside its size.
//
// Refused: a part with no stated body size, capacitance at the voltage, or ESR at the frequency or
// below it (ESR falls with frequency, so that one is an upper bound). A ceramic with no stated ripple
// rating is offered and marked, any other refused: hardly any ceramic record states one.
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "Index.hpp"

namespace kelvin::waveform {

struct CapacitorDuty {
    double voltage;     // [V] its mean, >= 0
    double peak;        // [V] the largest magnitude
    double rms;         // [A]
    double frequency;   // [Hz]
    double charge;      // [C] between the least and the most it holds in a period
    double swing;       // [A] between the least and the largest current
    double ripple;      // [V] that its voltage may swing
    double ambient;     // [degC]
    bool bothWays;      // its voltage changes sign: no polarised part
};

// Of a resonant tank: the capacitance itself is asked for, of all parts together, and how far its voltage swings is not limited.
struct CapacitanceWindow { double least, most; };   // [F]

struct CapacitorChoice {
    std::string mpn, manufacturer, technology;
    bool statusStated;         // false: its record does not say whether it is still produced
    bool rippleStated;         // false: a ceramic whose record states no ripple rating
    int devices;               // in parallel
    double volume;             // [m3] of all of them
    std::vector<double> watts; // at each operating point, of all of them
};

class CapacitorSelector {
   public:
    // The shard with its curves loaded; it is copied. excludeDiscontinued: as Selector.
    CapacitorSelector(const Shard<CapacitorRow>& shard, bool excludeDiscontinued);
    // The same place at each operating point; the share (0 to 1] of a part's rated voltage that may be used; the most parts in parallel.
    // The smallest first, then the one with less loss; fewer than `count` if fewer suit. LossError InputInvalid for a duty that is not one.
    std::vector<CapacitorChoice> best(const std::vector<CapacitorDuty>& duty, double voltageUse, int mostParallel, std::size_t count) const { return choose(duty, nullptr, voltageUse, mostParallel, count); }
    // With that capacitance: the duty's ripple is not looked at. No class II ceramic, whose capacitance changes with the voltage.
    std::vector<CapacitorChoice> best(const std::vector<CapacitorDuty>& duty, const CapacitanceWindow& window, double voltageUse, int mostParallel, std::size_t count) const { return choose(duty, &window, voltageUse, mostParallel, count); }

    std::size_t size() const { return parts_.size(); }
    const std::map<std::string, std::uint64_t>& refused() const { return refused_; }   // rows, by reason

   private:
    std::vector<CapacitorChoice> choose(const std::vector<CapacitorDuty>& duty, const CapacitanceWindow* window, double voltageUse, int mostParallel, std::size_t count) const;
    struct Entry { CapacitorRow row; double volume, mostCapacitance; bool polarised, ceramic, classTwo; };
    std::vector<Entry> parts_;   // by volume
    std::map<std::string, std::uint64_t> refused_;
};

}  // namespace kelvin::waveform
