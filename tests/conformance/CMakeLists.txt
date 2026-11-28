# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

set_directory_properties(PROPERTIES LABELS "conformance")

find_program(CONFORMANCE_PYTHON_EXECUTABLE python3)
if (CONFORMANCE_PYTHON_EXECUTABLE)
  # Feature matrix against the tree: every spec item has an entry, and every implemented entry names a test.
  add_test(NAME conformance.inventory
    COMMAND ${CONFORMANCE_PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/conformance/inventory.py)
  add_test(NAME conformance.tooling
    COMMAND ${CONFORMANCE_PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/conformance/test_conformance.py)
  # The generated conformance pages are those the feature matrix yields.
  add_test(NAME conformance.report
    COMMAND ${CONFORMANCE_PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/conformance/report.py --check)
  set_tests_properties(conformance.inventory conformance.tooling conformance.report
    PROPERTIES TIMEOUT 60 LABELS "conformance;python")
else ()
  message(WARNING "python3 not found; the conformance inventory checks are unavailable")
endif ()

# Advertised = implemented: the RAN function definitions of the E2 agents against the feature matrix.
add_executable(advertised_vs_implemented_test advertised_vs_implemented_test.cpp)
target_link_libraries(advertised_vs_implemented_test
                      ocudu_e2
                      e2ap_asn1
                      e2sm_ccc_asn1
                      e2sm_llc_asn1
                      ocudu_llc_service
                      ocudu_slot_control
                      ocudu_seams
                      ocudu_ran
                      ocudu_support
                      ocudulog
                      e2_test_helpers
                      ocudu::yaml-cpp
                      GTest::gtest
                      GTest::gtest_main)
target_include_directories(advertised_vs_implemented_test PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_definitions(advertised_vs_implemented_test PRIVATE
                           CONFORMANCE_FEATURES_FILE="${PROJECT_SOURCE_DIR}/schemas/conformance/features.yaml")
gtest_discover_tests(advertised_vs_implemented_test PROPERTIES LABELS "conformance;e2ap")
