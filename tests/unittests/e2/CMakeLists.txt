# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.


set_directory_properties(PROPERTIES LABELS "e2ap")

set(SOURCES
    common/e2ap_asn1_packer.cpp
)
add_library(e2_test_helpers STATIC ${SOURCES})
target_link_libraries(e2_test_helpers ocudu_e2 e2ap_asn1 ocudu_support)

add_executable(e2_asn1_packer_test common/e2_asn1_packer_test.cpp)
target_link_libraries(e2_asn1_packer_test
                      ocudu_support
                      ocudu_e2
                      ocudulog
                      e2ap_asn1
                      ocudu_ran
                      e2_test_helpers 		
                      GTest::gtest
                      GTest::gtest_main)
target_include_directories(e2_asn1_packer_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_asn1_packer_test)

add_executable(e2_setup_procedure_test e2_setup_procedure_test.cpp)
target_link_libraries(e2_setup_procedure_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2_setup_procedure_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_setup_procedure_test)

add_executable(e2_entity_stop_test e2_entity_stop_test.cpp)
target_link_libraries(e2_entity_stop_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2_entity_stop_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_entity_stop_test)

add_executable(e2_setup_routine_test e2_setup_routine_test.cpp)
target_link_libraries(e2_setup_routine_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2_setup_routine_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_setup_routine_test)

add_executable(ric_reconnection_routine_test ric_reconnection_routine_test.cpp)
target_link_libraries(ric_reconnection_routine_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(ric_reconnection_routine_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(ric_reconnection_routine_test)

add_executable(ric_connection_loss_routine_test ric_connection_loss_routine_test.cpp)
target_link_libraries(ric_connection_loss_routine_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(ric_connection_loss_routine_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(ric_connection_loss_routine_test)

add_executable(ric_connection_setup_routine_test ric_connection_setup_routine_test.cpp)
target_link_libraries(ric_connection_setup_routine_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(ric_connection_setup_routine_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(ric_connection_setup_routine_test)

add_executable(e2_removal_procedure_test e2_removal_procedure_test.cpp)
target_link_libraries(e2_removal_procedure_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2_removal_procedure_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_removal_procedure_test)

add_executable(e2_subscription_setup_test e2_subscription_setup_test.cpp)
target_link_libraries(e2_subscription_setup_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2_subscription_setup_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_subscription_setup_test)

add_executable(e2_ric_control_procedure_test e2_ric_control_procedure_test.cpp)
target_link_libraries(e2_ric_control_procedure_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2_ric_control_procedure_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_ric_control_procedure_test)

add_executable(e2sm_rc_node_info_test e2sm_rc_node_info_test.cpp)
target_link_libraries(e2sm_rc_node_info_test ocudu_e2 ocudu_support ocudulog e2ap_asn1 f1ap_asn1 f1ap_test_doubles GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_rc_node_info_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_rc_node_info_test)

add_executable(e2ap_network_adapter_test e2ap_network_adapter_test.cpp dummy_ric.cpp)
target_link_libraries(e2ap_network_adapter_test ocudulog ocudu_e2 e2ap_asn1 ocudu_gateway ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2ap_network_adapter_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2ap_network_adapter_test PROPERTIES "LABELS;sctp")

add_executable(e2_tx_queue_test e2_tx_queue_test.cpp)
target_link_libraries(e2_tx_queue_test ocudulog ocudu_e2 e2ap_asn1 ocudu_gateway ocudu_support GTest::gtest GTest::gtest_main)
target_include_directories(e2_tx_queue_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_tx_queue_test PROPERTIES "LABELS;e2ap;sctp")

add_executable(e2sm_kpm_meas_provider_test e2sm_kpm_meas_provider_test.cpp)
target_link_libraries(e2sm_kpm_meas_provider_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_gateway ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2sm_kpm_meas_provider_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_kpm_meas_provider_test)

add_executable(e2sm_kpm_meas_provider_metrics_test e2sm_kpm_meas_provider_metrics_test.cpp)
target_link_libraries(e2sm_kpm_meas_provider_metrics_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_gateway ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2sm_kpm_meas_provider_metrics_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_kpm_meas_provider_metrics_test)

add_executable(e2sm_kpm_test e2sm_kpm_test.cpp)
target_link_libraries(e2sm_kpm_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_gateway ocudu_support e2_test_helpers f1ap_test_doubles GTest::gtest GTest::gtest_main
)
target_include_directories(e2sm_kpm_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_kpm_test)

add_executable(e2_conn_upd_procedure_test e2_conn_upd_procedure_test.cpp)
target_link_libraries(e2_conn_upd_procedure_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_gateway ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2_conn_upd_procedure_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_conn_upd_procedure_test)

add_executable(e2sm_ccc_schema_conformance_test e2sm_ccc_schema_conformance_test.cpp)
target_link_libraries(e2sm_ccc_schema_conformance_test e2sm_ccc_asn1 ocudulog ocudu_support GTest::gtest GTest::gtest_main)
gtest_discover_tests(e2sm_ccc_schema_conformance_test)

add_executable(asn1_e2sm_ccc_test asn1_e2sm_ccc_test.cpp)
target_link_libraries(asn1_e2sm_ccc_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(asn1_e2sm_ccc_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(asn1_e2sm_ccc_test)

add_executable(e2sm_ccc_control_executor_test e2sm_ccc_control_executor_test.cpp)
target_link_libraries(e2sm_ccc_control_executor_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main
)
target_include_directories(e2sm_ccc_control_executor_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_ccc_control_executor_test)

add_executable(e2sm_dapp_asn1_test e2sm_dapp_asn1_test.cpp)
target_link_libraries(e2sm_dapp_asn1_test e2ap_asn1 ocudulog ocudu_support GTest::gtest GTest::gtest_main)
gtest_discover_tests(e2sm_dapp_asn1_test)

add_executable(e2sm_dapp_test e2sm_dapp_test.cpp)
target_link_libraries(e2sm_dapp_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_gateway ocudu_support e2_test_helpers f1ap_test_doubles GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_dapp_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_dapp_test)

add_executable(e2sm_llc_asn1_test e2sm_llc_asn1_test.cpp)
target_link_libraries(e2sm_llc_asn1_test e2sm_llc_asn1 ocudulog ocudu_support GTest::gtest GTest::gtest_main)
gtest_discover_tests(e2sm_llc_asn1_test)

add_executable(e2sm_llc_test e2sm_llc_test.cpp)
target_link_libraries(e2sm_llc_test ocudulog ocudu_e2 e2ap_asn1 e2sm_llc_asn1 ocudu_llc_service ocudu_slot_control ocudu_seams ocudu_pcap ocudu_gateway ocudu_support e2_test_helpers f1ap_test_doubles GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_llc_test PRIVATE ${CMAKE_SOURCE_DIR})
if (TARGET ocudu_e2_bulk)
  target_link_libraries(e2sm_llc_test ocudu_e2_bulk)
  target_compile_definitions(e2sm_llc_test PRIVATE OCUDU_E2_BULK_TEST=1)
endif ()
gtest_discover_tests(e2sm_llc_test)

add_executable(e2sm_core_adapter_test e2sm_core_adapter_test.cpp)
target_link_libraries(e2sm_core_adapter_test ocudu_e2 ocudu_ran_function_core ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_core_adapter_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_core_adapter_test)

add_executable(e2ap_procedures_test e2ap_procedures_test.cpp)
target_link_libraries(e2ap_procedures_test ocudu_e2 ocudu_ran_function_core ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main)
target_include_directories(e2ap_procedures_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2ap_procedures_test)

add_executable(e2_multi_ric_test e2_multi_ric_test.cpp)
target_link_libraries(e2_multi_ric_test ocudu_e2 ocudu_ran_function_core ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main)
target_include_directories(e2_multi_ric_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_multi_ric_test PROPERTIES LABELS "e2ap")

add_executable(e2_ric_offer_test e2_ric_offer_test.cpp)
target_link_libraries(e2_ric_offer_test ocudu_e2 ocudu_support ocudulog GTest::gtest GTest::gtest_main)
target_include_directories(e2_ric_offer_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_ric_offer_test PROPERTIES LABELS "e2ap")

add_executable(e2_bulk_codec_test e2_bulk_codec_test.cpp)
target_link_libraries(e2_bulk_codec_test ocudu_e2 ocudu_support ocudulog GTest::gtest GTest::gtest_main)
target_include_directories(e2_bulk_codec_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_bulk_codec_test PROPERTIES LABELS "e2ap")

if (TARGET ocudu_e2_bulk)
  add_executable(e2_bulk_test e2_bulk_test.cpp)
  target_link_libraries(e2_bulk_test ocudu_e2 ocudu_e2_bulk ocudu_ran_function_core ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main)
  target_include_directories(e2_bulk_test PRIVATE ${CMAKE_SOURCE_DIR})
  gtest_discover_tests(e2_bulk_test PROPERTIES LABELS "e2ap")
endif ()

if (TARGET ocudu_e3_core_function)
  add_executable(kpm_function_core_test kpm_function_core_test.cpp)
  target_link_libraries(kpm_function_core_test ocudu_e2 ocudu_e3_core_function ocudu_ran_function_core ocudu_slot_control ocudu_support ocudulog e2ap_asn1 e2sm_llc_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main)
  target_include_directories(kpm_function_core_test PRIVATE ${CMAKE_SOURCE_DIR})
  gtest_discover_tests(kpm_function_core_test PROPERTIES LABELS "e2ap;dapp")

  add_executable(e2sm_kpm_labels_test e2sm_kpm_labels_test.cpp)
  target_link_libraries(e2sm_kpm_labels_test ocudu_e2 ocudu_e3_core_function ocudu_ran_function_core ocudu_seams
    ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main)
  target_include_directories(e2sm_kpm_labels_test PRIVATE ${CMAKE_SOURCE_DIR})
  gtest_discover_tests(e2sm_kpm_labels_test PROPERTIES LABELS "e2ap;dapp;seams")

  add_executable(rc_report_function_core_test rc_report_function_core_test.cpp)
  target_link_libraries(rc_report_function_core_test ocudu_e2 ocudu_e3_core_function ocudu_ran_function_core
    ocudu_seams ocudu_support ocudulog e2ap_asn1 ocudu_ran e2_test_helpers GTest::gtest GTest::gtest_main)
  target_include_directories(rc_report_function_core_test PRIVATE ${CMAKE_SOURCE_DIR})
  gtest_discover_tests(rc_report_function_core_test PROPERTIES LABELS "e2ap;dapp;rc")
endif ()

add_executable(e2sm_kpm_pdcp_measurements_test e2sm_kpm_pdcp_measurements_test.cpp)
target_link_libraries(e2sm_kpm_pdcp_measurements_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_gateway ocudu_seams ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_kpm_pdcp_measurements_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_kpm_pdcp_measurements_test PROPERTIES LABELS "e2ap;seams")

add_executable(e2sm_ccc_cfg_provider_test e2sm_ccc_cfg_provider_test.cpp)
target_link_libraries(e2sm_ccc_cfg_provider_test ocudulog ocudu_e2 ocudu_support GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_ccc_cfg_provider_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_ccc_cfg_provider_test)

add_executable(e2sm_ccc_decoder_robustness_test e2sm_ccc_decoder_robustness_test.cpp)
target_link_libraries(e2sm_ccc_decoder_robustness_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_ccc_decoder_robustness_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_ccc_decoder_robustness_test PROPERTIES LABELS "e2ap")

add_executable(e2_decoder_mutation_test e2_decoder_mutation_test.cpp)
target_link_libraries(e2_decoder_mutation_test ocudulog ocudu_e2 e2ap_asn1 e2sm_llc_asn1 ocudu_llc_service ocudu_slot_control ocudu_pcap ocudu_support e2_test_helpers GTest::gtest GTest::gtest_main)
target_include_directories(e2_decoder_mutation_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2_decoder_mutation_test PROPERTIES LABELS "e2ap")

add_executable(e2sm_ccc_change_report_test e2sm_ccc_change_report_test.cpp)
target_link_libraries(e2sm_ccc_change_report_test ocudulog ocudu_e2 ocudu_support GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_ccc_change_report_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_ccc_change_report_test PROPERTIES LABELS "e2ap")

add_executable(e2sm_ccc_cell_admin_control_test e2sm_ccc_cell_admin_control_test.cpp)
target_link_libraries(e2sm_ccc_cell_admin_control_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_support e2_test_helpers
                      GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_ccc_cell_admin_control_test PRIVATE ${CMAKE_SOURCE_DIR})
gtest_discover_tests(e2sm_ccc_cell_admin_control_test PROPERTIES LABELS "e2ap")

add_executable(e2sm_ccc_schema_validation_test e2sm_ccc_schema_validation_test.cpp)
target_link_libraries(e2sm_ccc_schema_validation_test ocudulog ocudu_e2 e2ap_asn1 ocudu_pcap ocudu_support e2_test_helpers
                      GTest::gtest GTest::gtest_main)
target_include_directories(e2sm_ccc_schema_validation_test PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_definitions(e2sm_ccc_schema_validation_test
                           PRIVATE E2SM_CCC_SCHEMA_PATH="${CMAKE_SOURCE_DIR}/schemas/e2/e2sm-ccc/o-ran-wg3-e2sm-ccc.json")
gtest_discover_tests(e2sm_ccc_schema_validation_test PROPERTIES LABELS "e2ap;conformance")
