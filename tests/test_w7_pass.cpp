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

// Fails on the old code: the vendor table held 6432 alone, so each string stayed as written, and
// wide_terminal_chip_code matched the whole string only, so its mount read "not stated".
TEST_CASE("Walsin dual wide-terminal codes settle and read as SMD", "[w7][abt4062]") {
    CHECK(canonical_chip_case("1225(3264)") == "1225");
    CHECK(canonical_chip_case("0612(1632)") == "0612");
    CHECK(canonical_chip_case("1020(2550)") == "1020");
    CHECK(mount_class("", "1225(3264)") == "smd");
    CHECK(compare_mount("", "tht", "1225(3264)", "Axial") == MountMatch::Incompatible);
    // No evidence on file for these pairs: left as written.
    CHECK(canonical_chip_case("1218(3248)") == "12183248");
    CHECK(canonical_chip_case("1225(3263)") == "12253263");
    CHECK(mount_class("", "1218(3248)").empty());
}
