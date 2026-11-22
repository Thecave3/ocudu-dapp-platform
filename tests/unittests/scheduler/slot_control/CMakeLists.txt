# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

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
endif ()
