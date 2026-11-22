# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

set_directory_properties(PROPERTIES LABELS "ran_functions")

add_executable(llc_service_test llc/llc_service_test.cpp)
target_link_libraries(llc_service_test
        ocudu_llc_service
        e2sm_llc_asn1
        ocudu_slot_control
        ocudu_seams
        ocudu_support
        ocudulog
        GTest::gtest
        ocudu_gtest_main)
target_include_directories(llc_service_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(llc_service_test PROPERTIES LABELS "e2ap;dapp")

add_executable(llc_srs_copy_test llc/llc_srs_copy_test.cpp)
target_link_libraries(llc_srs_copy_test
        ocudu_llc_service
        e2sm_llc_asn1
        ocudu_ofh_compression
        ocudu_srs_estimator
        ocudu_phy_support
        ocudu_seams
        ocudu_support
        ocudulog
        GTest::gtest
        ocudu_gtest_main)
target_include_directories(llc_srs_copy_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(llc_srs_copy_test PROPERTIES LABELS "e2ap;dapp")

add_executable(llc_control_test llc/llc_control_test.cpp)
target_link_libraries(llc_control_test
        ocudu_llc_service
        e2sm_llc_asn1
        ocudu_slot_control
        ocudu_seams
        ocudu_support
        ocudulog
        GTest::gtest
        ocudu_gtest_main)
target_include_directories(llc_control_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(llc_control_test PROPERTIES LABELS "e2ap;dapp")
if (TARGET ocudu_e3_core_function)
  add_executable(ran_function_core_test core/ran_function_core_test.cpp)
  target_link_libraries(ran_function_core_test
          ocudu_e3_core_function
          ocudu_llc_function_core
          ocudu_e3sm_llc
          e2sm_llc_asn1
          ocudu_slot_control
          ocudu_seams
          ocudu_support
          ocudulog
          GTest::gtest
          ocudu_gtest_main)
  target_include_directories(ran_function_core_test PRIVATE ${CMAKE_SOURCE_DIR})
  gtest_discover_tests(ran_function_core_test PROPERTIES LABELS "e2ap;dapp")
endif ()

add_executable(function_counters_test core/function_counters_test.cpp)
target_link_libraries(function_counters_test ocudu_ran_function_core GTest::gtest ocudu_gtest_main)
target_include_directories(function_counters_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(function_counters_test PROPERTIES LABELS "e2ap;dapp")

add_executable(authority_test core/authority_test.cpp)
target_link_libraries(authority_test ocudu_ran_function_core ocudulog GTest::gtest ocudu_gtest_main)
target_include_directories(authority_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(authority_test PROPERTIES LABELS "e2ap;dapp")
