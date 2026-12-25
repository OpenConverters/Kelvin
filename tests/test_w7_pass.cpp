// Wave 7, group "pass" (capacitor / resistor / shared case tables): rule checks on the pure
// functions, on case strings and part numbers copied from the catalogue.
#include <catch2/catch_test_macros.hpp>

#include "CrossRefDecode.hpp"
#include "CrossRefDimensions.hpp"

using namespace kelvin::crossref;

// Fails on the old code: AUTO$ did not match a part number that goes on with a code after AUTO.
TEST_CASE("KEMET AUTO7210 / AUTO7411 capacitors are automotive", "[w7][abt4061]") {
    CHECK(is_automotive_grade("C0805C225K3RACAUTO7210", "KEMET", "capacitor"));
    CHECK(is_automotive_grade("C0805C225K3RACAUTO7411", "KEMET", "capacitor"));
    CHECK(is_automotive_grade("C0805C225K3RACAUTO", "KEMET", "capacitor"));
    // The packaging code alone names no grade, another maker's AUTO is not read, and a code not
    // looked up in KEMET's ordering table is not accepted.
    CHECK_FALSE(is_automotive_grade("C0805C225K3RAC7210", "KEMET", "capacitor"));
    CHECK_FALSE(is_automotive_grade("C0805C225K3RACAUTO7210", "TDK", "capacitor"));
    CHECK_FALSE(is_automotive_grade("C0805C225K3RACAUTO9999", "KEMET", "capacitor"));
}
