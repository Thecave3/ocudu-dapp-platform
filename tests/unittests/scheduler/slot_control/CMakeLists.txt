# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

add_executable(slot_cell_control_test slot_cell_control_test.cpp slot_mailbox_test.cpp)
target_link_libraries(slot_cell_control_test ocudu_slot_control ocudu_support ocudulog GTest::gtest ocudu_gtest_main)
gtest_discover_tests(slot_cell_control_test PROPERTIES LABELS "tsan")

add_executable(scheduler_slot_control_test scheduler_slot_snapshot_test.cpp scheduler_slot_mailbox_test.cpp
        scheduler_lc_delegation_test.cpp scheduler_dl_grant_test.cpp
        scheduler_lower_layers_snapshot_test.cpp scheduler_seams_test.cpp)
target_link_libraries(scheduler_slot_control_test
        ocudu_sched
        ocudu_slot_control
        sched_config
        scheduler_test_suite
        scheduler_test_utils
        sched_test_doubles
        sched_rrm
        ocudu_du_config_validators
        gtest
        ocudu_gtest_main)
gtest_discover_tests(scheduler_slot_control_test)

# The scheduler of the test bench behind the E3 agent: slot-aligned snapshots and slot-targeted slice control, seen
# from a dApp on SCTP.
if (TARGET ocudu_dapp_e3_sctp)
  add_executable(scheduler_e3_slot_control_test scheduler_e3_slot_control_test.cpp)
  target_link_libraries(scheduler_e3_slot_control_test
          ocudu_dapp_e3_sctp
          ocudu_dapp_runtime
          ocudu_sched
          ocudu_slot_control
          ocudu_seams
          sched_config
          scheduler_test_suite
          scheduler_test_utils
          sched_test_doubles
          sched_rrm
          ocudu_du_config_validators
          gtest
          ocudu_gtest_main)
  gtest_discover_tests(scheduler_e3_slot_control_test PROPERTIES LABELS "sched;dapp;e3")

  # The Lower Layers Control REPORT services of the scheduler of the test bench, served by one core to a scripted RIC
  # over E2 and to a dApp on SCTP over E3.
  add_executable(scheduler_llc_e2_e3_test scheduler_llc_e2_e3_test.cpp scheduler_llc_control_test.cpp)
  target_link_libraries(scheduler_llc_e2_e3_test
          ocudu_e3sm_llc
          ocudu_llc_service
          e2sm_llc_asn1
          ocudu_e2
          e2ap_asn1
          e2_test_helpers
          f1ap_test_doubles
          ocudu_dapp_e3_sctp
          ocudu_dapp_runtime
          ocudu_sched
          ocudu_slot_control
          ocudu_seams
          sched_config
          scheduler_test_suite
          scheduler_test_utils
          sched_test_doubles
          sched_rrm
          ocudu_du_config_validators
          ocudu_pcap
          ocudu_gateway
          gtest
          ocudu_gtest_main)
  target_include_directories(scheduler_llc_e2_e3_test PRIVATE ${CMAKE_SOURCE_DIR})
  gtest_discover_tests(scheduler_llc_e2_e3_test PROPERTIES LABELS "sched;dapp;e3;e2ap")

  # The slice policy core on the scheduler of the test bench, behind its E2SM-RC, E2SM-CCC and E3SM-RC adapters.
  add_executable(scheduler_slice_policy_test scheduler_slice_policy_test.cpp)
  target_link_libraries(scheduler_slice_policy_test
          ocudu_slice_policy
          ocudu_e2
          e2ap_asn1
          e2_test_helpers
          f1ap_test_doubles
          ocudu_dapp_e3_sctp
          ocudu_dapp_runtime
          ocudu_sched
          ocudu_slot_control
          ocudu_seams
          sched_config
          scheduler_test_suite
          scheduler_test_utils
          sched_test_doubles
          sched_rrm
          ocudu_du_config_validators
          ocudu_pcap
          ocudu_gateway
          gtest
          ocudu_gtest_main)
  target_include_directories(scheduler_slice_policy_test PRIVATE ${CMAKE_SOURCE_DIR})
  gtest_discover_tests(scheduler_slice_policy_test PROPERTIES LABELS "sched;dapp;e3;e2ap")

  # The slot-granularity E2SM-KPM measurements of the DU on the scheduler of the test bench: PRB usage from the slot
  # snapshots and transport block counts from seam sched.harq, served over E2 and E3.
  if (TARGET ocudu_e3_core_function)
    add_executable(scheduler_kpm_slot_measurements_test scheduler_kpm_slot_measurements_test.cpp)
    target_link_libraries(scheduler_kpm_slot_measurements_test
            ocudu_e2
            e2ap_asn1
            e2_test_helpers
            f1ap_test_doubles
            ocudu_e3_core_function
            ocudu_ran_function_core
            ocudu_sched
            ocudu_slot_control
            ocudu_seams
            sched_config
            scheduler_test_suite
            scheduler_test_utils
            sched_test_doubles
            sched_rrm
            ocudu_du_config_validators
            ocudu_pcap
            ocudu_gateway
            gtest
            ocudu_gtest_main)
    target_include_directories(scheduler_kpm_slot_measurements_test PRIVATE ${CMAKE_SOURCE_DIR})
    gtest_discover_tests(scheduler_kpm_slot_measurements_test PROPERTIES LABELS "sched;dapp;e3;e2ap")
  endif ()
endif ()
