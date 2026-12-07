cmake_minimum_required(VERSION 3.15)
project(Kelvin VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if (NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# Match Kirchhoff's WASM exception recipe so libKelvin can share a worker with kirchhoff.wasm
# (native wasm EH, NOT the legacy JS -fexceptions — the two cannot be mixed in one module).
if (EMSCRIPTEN)
    add_compile_options(-fwasm-exceptions)
    add_link_options(-fwasm-exceptions -sSUPPORT_LONGJMP=wasm)
endif()

# Top-level vs embedded (add_subdirectory from Kirchhoff). When embedded, the parent already
# provides nlohmann_json / Catch2 / pybind11, and only the `kelvin` static lib is wanted.
if (CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(KELVIN_TOP TRUE)
else()
    set(KELVIN_TOP FALSE)
endif()

include(FetchContent)
if (NOT TARGET nlohmann_json::nlohmann_json)
    FetchContent_Declare(nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG v3.11.3)
    FetchContent_MakeAvailable(nlohmann_json)
endif()

# ---- core static lib -------------------------------------------------------
# KelvinApi.cpp is compiled separately into the pybind/embind targets (mirrors Kirchhoff:
# it can also go into a hidden-visibility shared lib without a duplicate symbol) — but it has
# no MAS-type clash, so we keep it in the core lib too for the native test binaries.
# PEAS provides the canonical resolve_dimensional_values (json overload). Header-only; a git
# submodule under deps/PEAS at deploy time. Overridable with -DKELVIN_PEAS_DIR for co-dev.
set(KELVIN_PEAS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/PEAS/src" CACHE PATH "PEAS headers (DimensionJson.hpp)")
if (NOT EXISTS "${KELVIN_PEAS_DIR}/DimensionJson.hpp")
    foreach(_cand "/home/alf/PSMA/PEAS/src" "${CMAKE_CURRENT_SOURCE_DIR}/../Kirchhoff/deps/PEAS/src")
        if (EXISTS "${_cand}/DimensionJson.hpp")
            set(KELVIN_PEAS_DIR "${_cand}")
            break()
        endif()
    endforeach()
endif()
if (NOT EXISTS "${KELVIN_PEAS_DIR}/DimensionJson.hpp")
    message(FATAL_ERROR "PEAS headers not found (need DimensionJson.hpp). Init deps/PEAS or set -DKELVIN_PEAS_DIR.")
endif()

# ---- extractor identity (ABT #426) -----------------------------------------
# A cached .kidx must record WHICH CODE produced its rows, not only which bytes it read
# from. Without that, changing an extract_* function silently has no effect on any part
# already indexed: the shard is reused verbatim for an unchanged catalogue, and reused for
# the whole prefix on an append. Hash the extractor sources and compile the digest in, so
# the cache invalidates itself exactly when that code changes.
#
# CMAKE_CONFIGURE_DEPENDS re-runs configure when one of these files is edited, so the
# digest cannot go stale behind a plain `make`. Deterministic for a given tree (unlike
# __DATE__/__TIME__), which keeps two builds of the same commit byte-identical.
#
# Index.cpp is in it for parse_region (retraction stamping, line numbers), CrossRefDimensions.hpp
# for normalize_mount / names_mount, CrossRefCurves.hpp for curve_at / kCurveLevelFraction, and
# the PEAS headers for the resolver behind every resolve_field (ABT #3942). CrossRefParams,
# CrossRefClasses and CrossRefScore come in through CrossRefCurves.hpp for its ranking half only;
# no row depends on them, so a ranking change there does not force every shard to be rebuilt.
set(KELVIN_EXTRACTOR_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Views.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Views.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Rows.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/TerminalForm.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Index.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Index.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/Hash.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/CrossRefDimensions.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/CrossRefCurves.hpp"
    "${KELVIN_PEAS_DIR}/DimensionJson.hpp"
    "${KELVIN_PEAS_DIR}/Dimension.hpp")
# A header newly included by the extractor must be added above, or the hash is blind to it.
set(_kelvin_extractor_names "")
foreach(_f IN LISTS KELVIN_EXTRACTOR_SOURCES)
    get_filename_component(_n "${_f}" NAME)
    list(APPEND _kelvin_extractor_names "${_n}")
endforeach()
foreach(_f src/Views.cpp src/Views.hpp src/Rows.hpp src/Index.cpp src/Index.hpp
        src/CrossRefDimensions.hpp)
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/${_f}" _incs REGEX "^#include \"")
    foreach(_inc IN LISTS _incs)
        string(REGEX REPLACE "^#include \"([^\"]+)\".*$" "\\1" _n "${_inc}")
        if (NOT _n IN_LIST _kelvin_extractor_names)
            message(FATAL_ERROR "${_f} includes ${_n}, which is not in KELVIN_EXTRACTOR_SOURCES: "
                "a change to it would leave old shards marked fresh. Add it there.")
        endif()
    endforeach()
endforeach()
set(_kelvin_extractor_digest "")
foreach(_f IN LISTS KELVIN_EXTRACTOR_SOURCES)
    file(SHA256 "${_f}" _h)
    string(APPEND _kelvin_extractor_digest "${_h}")
endforeach()
string(SHA256 _kelvin_extractor_digest "${_kelvin_extractor_digest}")
string(SUBSTRING "${_kelvin_extractor_digest}" 0 16 _kelvin_extractor_hash)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${KELVIN_EXTRACTOR_SOURCES})
message(STATUS "Kelvin extractor hash: 0x${_kelvin_extractor_hash}")

add_library(kelvin STATIC
    src/Views.cpp
    src/Index.cpp
    src/Requirements.cpp
    src/Select.cpp
    src/WaveformLoss.cpp
    src/WaveformSelect.cpp
    src/WaveformCapacitor.cpp
    src/WaveformResistor.cpp
    src/RecordFetcher.cpp
    src/KelvinApi.cpp)
target_include_directories(kelvin PUBLIC src)
target_include_directories(kelvin SYSTEM PUBLIC "${KELVIN_PEAS_DIR}")
target_link_libraries(kelvin PUBLIC nlohmann_json::nlohmann_json)
target_compile_definitions(kelvin PUBLIC _USE_MATH_DEFINES
    KELVIN_EXTRACTOR_HASH=0x${_kelvin_extractor_hash}ULL)
if (NOT MSVC)
    target_compile_options(kelvin PRIVATE -Wall -Wextra)
endif()

# ---- kelvin-index CLI (offline / nightly index builder) --------------------
if (NOT EMSCRIPTEN AND KELVIN_TOP)
    add_executable(kelvin-index tools/kelvin_index_main.cpp)
    target_link_libraries(kelvin-index PRIVATE kelvin)

    # ABT #806: a part number in, a SPICE model card out, or a refusal.
    add_executable(kelvin-spice-model tools/kelvin_spice_model_main.cpp)
    target_link_libraries(kelvin-spice-model PRIVATE kelvin)

    # ABT #822: refdes + part number in, component values out — for CAD
    # exports that carry part numbers and no values (Altium ODB++ does).
    add_executable(kelvin-values tools/kelvin_values_main.cpp)
    target_link_libraries(kelvin-values PRIVATE kelvin)
endif()

# ---- Catch2 tests ----------------------------------------------------------
option(KELVIN_BUILD_TESTS "Build the Catch2 test suite" ON)
if (KELVIN_BUILD_TESTS AND NOT EMSCRIPTEN AND KELVIN_TOP)
    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.8.1)
    FetchContent_MakeAvailable(Catch2)

    add_executable(test_kelvin
        tests/test_index.cpp
        tests/test_sas_timing_dimension.cpp
        tests/test_sas_cj_dimension.cpp
        tests/test_sas_rdson_dimension.cpp
        tests/test_current_points_reference.cpp
        tests/test_sas_vf_rth_dimension.cpp
        tests/test_select.cpp
        tests/test_requirements.cpp
        tests/test_requirements_strict.cpp
        tests/test_parity.cpp
        tests/test_determinism.cpp
        tests/test_components.cpp
        tests/test_phase5.cpp
        tests/test_crossref_score.cpp
        tests/test_crossref_curves.cpp
        tests/test_crossref_curves_ff.cpp
        tests/test_capacitor_curves.cpp
        tests/test_crossref_rank.cpp
        tests/test_crossref_dimensions.cpp
        tests/test_crossref_classes.cpp
        tests/test_crossref_fuzz.cpp
        tests/test_crossref_ranking_golden.cpp
        tests/test_crossref_golden.cpp
        tests/test_mfr_policy.cpp
        tests/test_browse.cpp
        tests/test_spice_model.cpp
        tests/test_review_spice.cpp
        tests/test_qarlos_fixes.cpp
        tests/test_magnetic_curves.cpp
        tests/test_mosfet_loss.cpp
        tests/test_diode_loss.cpp
        tests/test_magnetic_loss.cpp
        tests/test_capacitor_loss.cpp
        tests/test_curve_shards.cpp
        tests/test_verify_receipt.cpp
        tests/test_select_spec.cpp
        tests/test_select_status.cpp
        tests/test_qarlos_night_b.cpp
        tests/test_select_unstated_gates.cpp
        tests/test_qarlos_surge_dielectric.cpp
        tests/test_qarlos_snr_endurance.cpp
        tests/test_qarlos_footprint.cpp
        tests/test_qarlos_2653_2679.cpp
        tests/test_qarlos_2768_bridge.cpp
        tests/test_qarlos_1203_rules.cpp
        tests/test_xref_2611_vce_sat_basis.cpp
        tests/test_qarlos_r38_rank.cpp
        tests/test_xref_1945_unverified_order.cpp
        tests/test_xref_1945_all_families.cpp
        tests/test_qarlos_2827_2875.cpp
        tests/test_qarlos_w4b.cpp
        tests/test_qarlos_w5b.cpp
        tests/test_review_direction.cpp
        tests/test_review_tests.cpp
        tests/test_qarlos_1203_passives.cpp
        tests/test_qarlos_r38_footprint.cpp
        tests/test_xref_owner_1203.cpp
        tests/test_xref_2958_igbt_eoff.cpp
        tests/test_qarlos_r38_analog.cpp
        tests/test_qarlos_r39.cpp
        tests/test_qarlos_r40_magnetic.cpp
        tests/test_qarlos_r40.cpp
        tests/test_qarlos_r40_case.cpp
        tests/test_qarlos_r40_capacitor.cpp
        tests/test_orderable_codes.cpp
        tests/test_curve_families_price_breaks.cpp
        tests/test_qarlos_r40_connector.cpp
        tests/test_qarlos_w2_conn-mag-timing.cpp
        tests/test_qarlos_r40_diode.cpp
        tests/test_qarlos_r40_mosfet.cpp
        tests/test_qarlos_r40_bjt_igbt.cpp
        tests/test_qarlos_r40_analog.cpp
        tests/test_qarlos_w2_analog.cpp
        tests/test_qarlos_w3_analog.cpp
        tests/test_qarlos_r40_igbt.cpp
        tests/test_dropfix_ambient_dies.cpp
        tests/test_qarlos_w2_mosfet_diode.cpp
        tests/test_qarlos_w2_passives.cpp
        tests/test_qarlos_w2_bjt_igbt.cpp
        tests/test_qarlos_w3_igbt.cpp
        tests/test_qarlos_w3_mosfet-diode.cpp
        tests/test_qarlos_w3_passives.cpp
        tests/test_qarlos_w3_conn-timing-bjt.cpp
        tests/test_qarlos_w3_magnetic.cpp
        tests/test_qarlos_3649_magnetic.cpp
        tests/test_qarlos_w4a.cpp
        tests/test_qarlos_3736_rated_far.cpp
        tests/test_qarlos_w5a.cpp
        tests/test_qarlos_3761_isat_basis.cpp
        tests/test_qarlos_4064_isolation_class.cpp
        tests/test_w7_semi.cpp
        tests/test_w9_pairs.cpp
        tests/test_w9_capacitor_layout.cpp
        tests/test_w10_unit_labels.cpp
        tests/test_w7_bjt.cpp
        tests/test_w7_pass.cpp
        tests/test_w7_pass2.cpp
        tests/test_w7_mag.cpp
        tests/test_w7_range.cpp
        tests/test_w7_fet.cpp
        tests/test_w7_fet2.cpp
        tests/test_w7_analog.cpp
        tests/test_w7_order.cpp
        tests/test_w7_isat.cpp
        tests/test_w7_mag2.cpp
        tests/test_w7_case.cpp
        tests/test_w7_dac.cpp
        tests/test_w7_misc.cpp
        tests/test_w7_idlist.cpp
        tests/test_waveform.cpp
        tests/test_waveform_capacitor.cpp
        tests/test_waveform_resistor.cpp
        tests/test_review_index.cpp
        tests/test_review_exact.cpp
        tests/test_review_engine.cpp
        tests/test_review_decode.cpp
        tests/test_review_helpers.cpp
        tests/test_gate_driver.cpp)
    target_compile_definitions(test_kelvin PRIVATE
        KELVIN_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(test_kelvin PRIVATE kelvin Catch2::Catch2WithMain)
    if (NOT MSVC)
        target_compile_options(test_kelvin PRIVATE -Wall -Wextra)
    endif()
endif()

# ---- PyKelvin: pybind11 module (Heaviside consumes this) -------------------
option(KELVIN_BUILD_PYBIND "Build the PyKelvin pybind11 module" ON)
if (KELVIN_BUILD_PYBIND AND NOT EMSCRIPTEN AND KELVIN_TOP)
    FetchContent_Declare(pybind11
        GIT_REPOSITORY https://github.com/pybind/pybind11.git GIT_TAG v2.13.6)
    FetchContent_Declare(pybind11_json
        GIT_REPOSITORY https://github.com/pybind/pybind11_json.git GIT_TAG 0.2.15)
    FetchContent_MakeAvailable(pybind11 pybind11_json)
    pybind11_add_module(PyKelvin src/bindings.cpp)
    target_include_directories(PyKelvin PRIVATE "${pybind11_json_SOURCE_DIR}/include")
    target_link_libraries(PyKelvin PRIVATE kelvin)
endif()

# ---- libKelvin: the Emscripten/embind WASM module --------------------------
if (EMSCRIPTEN)
    add_executable(libKelvin src/libKelvin.cpp)
    target_link_libraries(libKelvin PRIVATE kelvin)
    set_target_properties(libKelvin PROPERTIES OUTPUT_NAME "kelvin")
    target_link_options(libKelvin PRIVATE
        "--bind"
        "-sMODULARIZE=1" "-sEXPORT_NAME=createKelvinModule"
        "-sENVIRONMENT=web,worker,node" "-sALLOW_MEMORY_GROWTH=1"
        # v23 (owner 2026-11-15): 4 GB ceiling (Kirchhoff's), a margin over the 2 GB default.
        "-sMAXIMUM_MEMORY=4gb"
        "-sEXPORT_ES6=1" "-sSINGLE_FILE=1")
endif()
