// The parts that lose least in a switch position, for a caller that states the position's waveform
// at every operating point (Alf 2026-12-29, ABT #4247). Made for a search that asks hundreds of
// thousands of times: the parts are read from the shards, refused or kept once; a question then
// costs a fraction of a millisecond.
//
// A MOSFET is offered in every position, a Schottky diode where the current only runs its way.
// Ranked by the loss at the part's worst operating point. A part whose production status is not
// stated is ranked like any other and marked (Alf 2026-12-29: "drop old, mark unknown").
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Index.hpp"
#include "WaveformLoss.hpp"

namespace kelvin::waveform {

struct Choice {
    enum class Family { Mosfet, Schottky } family;
    std::string mpn, manufacturer;
    bool statusStated;  // false: its record does not say whether it is still produced
    int devices;        // 2: two in series, source to source
    std::vector<double> watts;  // at each operating point, of all devices
    double worst;               // the largest of them
    Recovery recovery;          // a mark, not a rank: its recovery loss may be more than stated
};

class Selector {
   public:
    // Both shards with their curves loaded. `most`: the largest number of parts a question may ask
    // for. excludeDiscontinued: a part whose stated status is any but production is refused.
    Selector(const Shard<MosfetRow>& mosfets, const Shard<DiodeRow>& diodes, const Drive& drive,
             std::size_t most, bool excludeDiscontinued);
    // The same position at each operating point, and the share (0 to 1] of a part's rated voltage
    // that may be used. The least loss first; fewer than `count` if fewer parts suit, none if none
    // does. LossError InputInvalid for a position that is not one.
    // Offer::Diodes: for a place that has to conduct by itself, such as a clamp's.
    enum class Offer { All, Diodes };
    std::vector<Choice> best(const std::vector<Position>& position, double voltageUse, std::size_t count,
                             Offer offer = Offer::All) const;

    std::size_t mosfets() const { return mosfets_.size(); }
    std::size_t schottkys() const { return schottkys_.size(); }
    const Mosfet& mosfet(const std::string& mpn, const std::string& manufacturer) const;      // of those kept;
    const Schottky& schottky(const std::string& mpn, const std::string& manufacturer) const;  // std::out_of_range
    // How many rows were refused, by reason: "discontinued", "not for this drive", "beaten" (no
    // position could want it: at least `most` others are as good in everything a loss is made of),
    // or the field or curve that is missing or invalid.
    const std::map<std::string, std::uint64_t>& refused() const { return refused_; }

   private:
    template <class Part>
    struct Entry {
        Part part;
        std::string manufacturer;
        bool statusStated;
    };
    void drop_beaten();
    Drive drive_;
    std::size_t most_;
    std::vector<Entry<Mosfet>> mosfets_;  // by rated voltage
    std::vector<Entry<Schottky>> schottkys_;
    std::map<std::string, std::uint64_t> refused_;
};

}  // namespace kelvin::waveform
