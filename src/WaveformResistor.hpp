// The smallest resistors that burn a power in ANY circuit, from what they burn and block at every
// operating point (Shannon's clamps, whose resistor empties the capacitor). The twin of
// WaveformCapacitor.hpp.
//
// As many equal parts in parallel as it takes, one type. They suit when together they have the
// resistance asked for, each bears its share of the power at the ambient and the voltage.
// The power rating holds up to the temperature that it is stated at; above it the record's
// derating curve says what is left.
//
// Refused: a part with no stated body size, power rating, temperature of that rating or voltage
// rating; a network; a current-sense resistor.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Index.hpp"

namespace kelvin::waveform {

struct ResistorDuty {
    double watts;     // [W] burnt, of all parts together
    double voltage;   // [V] the largest magnitude across them
    double ambient;   // [degC]
};

struct ResistanceWindow { double least, most; };   // [ohm], of all parts together

struct ResistorChoice {
    std::string mpn, manufacturer, technology;
    bool statusStated;   // false: its record does not say whether it is still produced
    int devices;         // in parallel
    double ohms;         // of all of them
    double powerUse;     // share of their rating at the ambient, at the worst operating point
    double volume;       // [m3] of all of them
};

class ResistorSelector {
   public:
    // excludeDiscontinued: as Selector.
    ResistorSelector(const Shard<ResistorRow>& shard, bool excludeDiscontinued);
    // The same place at each operating point; the shares (0 to 1] of a part's power and voltage ratings that may be used; the most parts in parallel.
    // The smallest first, then the one used least; fewer than `count` if fewer suit. LossError InputInvalid for a question that is not one.
    std::vector<ResistorChoice> best(const std::vector<ResistorDuty>& duty, const ResistanceWindow& window, double powerUse, double voltageUse, int mostParallel, std::size_t count) const;

    std::size_t size() const { return parts_.size(); }
    const std::map<std::string, std::uint64_t>& refused() const { return refused_; }   // rows, by reason

   private:
    struct Entry { ResistorRow row; double volume; };
    std::vector<Entry> parts_;   // by volume
    std::map<std::string, std::uint64_t> refused_;
};

}  // namespace kelvin::waveform
