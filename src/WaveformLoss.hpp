// What a semiconductor loses in a switch position of ANY circuit, from the position's own voltage
// and current waveform and the part's datasheet values (Alf 2026-12-29: Shannon's topology search
// makes every part choice here; ABT #4247). The formulas are Shannon's, moved; their tests with them.
//
// A value that is missing is an error with its reason and field, never a number. Values at 25 degC.
//
// Of a MOSFET:
//   conduction   Irms^2 RDS(on);
//   overlap      1/2 V I t at an edge where the channel takes over or ends a forward current
//                against voltage. t = charge / gate current: the current's rise or fall with the
//                part of QGS above the threshold, the voltage's with QGD, each at the plateau
//                voltage;
//   Coss         at an edge that is hard (below): its stored energy where its voltage falls, and as
//                much as the supply spends beyond it, V Q(V) - E(V), where it rises;
//   gate         QG VG f, QG in proportion to the drive voltage from the one it is stated at;
//   dead time    the body diode's forward voltage while a reverse current runs through it before
//                turn-on and after turn-off;
//   recovery     V Qrr where that diode is commutated hard.
// Of a Schottky diode: its forward curve at the current's own values, and the charge of its
// capacitance as above. No recovery (a fact of its kind).
//
// An edge is hard when some switch of the circuit takes over a forward current while it still
// blocks: that one discharges and charges every capacitance at once. At the others the currents do
// it without loss.
#pragma once
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Rows.hpp"

namespace kelvin::waveform {

enum class LossErrorReason {
    FieldMissing,        // the record does not state a value the kernel needs
    FieldInvalid,        // it states one that cannot be
    CurveRange,          // a curve does not reach the operating point
    PartUnsuitable,      // not one n-channel MOSFET, not one Schottky diode, or not for this drive
    PositionUnsuitable,  // the position asks for what the part cannot do: a diode where current runs both ways
    InputInvalid         // the drive or the waveform
};
const char* to_string(LossErrorReason reason);

class LossError : public std::runtime_error {
   public:
    LossError(LossErrorReason reason, std::string field, const std::string& message)
        : std::runtime_error(message), reason_(reason), field_(std::move(field)) {}
    LossErrorReason reason() const { return reason_; }
    const std::string& field() const { return field_; }  // of the row, or empty

   private:
    LossErrorReason reason_;
    std::string field_;
};

// Straight lines between points with x ascending. Nothing outside them.
struct Curve {
    std::vector<double> x, y;
    double at(double v) const;  // CurveRange
};
// The charge and the energy of a capacitance curve from 0 V up. A curve that begins at 1 V or less
// is level below its first point.
struct Stored {
    double charge, energy;
};
Stored stored(const Curve& capacitance, double voltage);  // CurveRange

struct Mosfet {
    std::string reference;
    double ratedVoltage, onResistance, onResistanceDrive;  // [V], [ohm], [V] of the gate at which it is stated
    double gateCharge, gateChargeDrive;                    // [C], [V]
    double gateSourceCharge, gateDrainCharge, gateResistance, threshold, plateau;
    double gateLimit;  // [V], the largest the gate bears
    double bodyDiodeVoltage;
    std::optional<double> recoveryCharge;  // [C], only if its test's current slope is stated as well
    Curve outputCapacitance;
    std::optional<double> recoveryTestCurrent;  // [A], the forward current of the test of recoveryCharge
};
struct Schottky {
    std::string reference;
    double ratedVoltage;
    Curve forward;      // [A] -> [V], of one element
    Curve capacitance;  // [V] -> [F]
};
// Of a row whose curves are loaded. The curve of a family is the one at 20 to 25 degC.
Mosfet mosfet_of(const MosfetRow& row);
Schottky schottky_of(const DiodeRow& row);

struct Drive {
    double voltage, resistance, deadTime;  // [V], [ohm] outside the part, [s]
};

// A switch position's waveform as a MOSFET sees it: voltage drain to source, current into the
// drain. The current of a synchronous rectifier is negative.
struct Position {
    double blocked;  // [V], the largest
    bool bothWays;   // it blocks both polarities: two MOSFETs in series, source to source; voltages are magnitudes
    double rms, period;
    struct Stretch {
        double duration, voltage, start, end;
        bool on;
    };
    std::vector<Stretch> stretches;  // one period
    std::vector<bool> hard;          // the edge at the start of each stretch
};

// How long the current that a switch turns off needs to charge it and to discharge its like in the
// same leg: a dead time that short makes the other turn on hard, though its position does not show
// it. Infinite if it turns off none.
double discharge_time(const Mosfet& part, const Position& position);  // CurveRange

struct MosfetLoss {
    double conduction, overlap, capacitance, gate, deadTime, recovery;
    double total() const { return conduction + overlap + capacitance + gate + deadTime + recovery; }
};
struct SchottkyLoss {
    double conduction, capacitance;
    double total() const { return conduction + capacitance; }
};
bool runs_as_diode(const Position& position);  // it blocks one way and its current only runs the other; else no diode suits
MosfetLoss loss(const Mosfet& part, const Position& position, const Drive& drive);  // of both with bothWays
// The recovery charge is the sheet's, unscaled (Alf 2026-12-30). It grows with the current, so how
// the current that the body diode has when it is commutated hard compares with that of the test:
enum class Recovery { None, WithinTest, AboveTest, TestCurrentNotStated };  // None: no body diode is commutated hard, or a stated charge of 0
const char* to_string(Recovery);
Recovery recovery(const Mosfet& part, const std::vector<Position>& position);  // the largest current of all operating points
SchottkyLoss loss(const Schottky& part, const Position& position);  // InputInvalid if the stretches do not carry the rms current, to 1 %

}  // namespace kelvin::waveform
