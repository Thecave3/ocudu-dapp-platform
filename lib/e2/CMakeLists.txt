# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.


set(SOURCES
        procedures/e2ap_setup_procedure.cpp
        procedures/e2_setup_routine.cpp
        procedures/ric_reconnection_routine.cpp
        procedures/ric_connection_loss_routine.cpp
        procedures/ric_connection_setup_routine.cpp
        procedures/e2ap_removal_procedure.cpp
        procedures/ric_connection_removal_routine.cpp
        procedures/e2ap_subscription_setup_procedure.cpp
        procedures/e2ap_subscription_delete_procedure.cpp
        procedures/e2ap_indication_procedure.cpp
        procedures/e2ap_ric_control_procedure.cpp
        procedures/e2ap_connection_update_procedure.cpp
        procedures/e2ap_ric_service_update_procedure.cpp
        procedures/e2ap_reset_procedure.cpp
        procedures/e2ap_e2_node_configuration_update_procedure.cpp
        procedures/e2ap_subscription_modification_required_procedure.cpp
        common/e2_connection_handler.cpp
        common/e2_node_component_config_collector.cpp
        common/e2_cu_cp_factory.cpp
        common/e2_cu_up_factory.cpp
        common/e2_du_factory.cpp
        common/e2_impl.cpp
        common/e2ap_pdu_length_check.cpp
        common/e2_association_set.cpp
        common/e2_bulk_codec.cpp
        common/e2_bulk_link.cpp
        common/e2_entity.cpp
        common/e2_multi_ric_agent.cpp
        common/e2_subscription_manager_impl.cpp
        common/e2_du_metrics_connector.cpp
        common/e2_cu_metrics_connector.cpp
        e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.cpp
        e2sm/e2sm_ccc/e2sm_ccc_impl.cpp
        e2sm/e2sm_ccc/e2sm_ccc_report_service.cpp
        e2sm/e2sm_ccc/e2sm_ccc_control_service_impl.cpp
        e2sm/e2sm_ccc/e2sm_ccc_control_action_du_executor.cpp
        e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.cpp
        e2sm/e2sm_ccc/e2sm_ccc_cfg_provider_view.cpp
        e2sm/e2sm_ccc/e2sm_ccc_report_service_impl.cpp
        e2sm/e2sm_ccc/e2sm_ccc_utils.cpp
        e2sm/e2sm_dapp/e2sm_dapp_asn1_packer.cpp
        e2sm/e2sm_dapp/e2sm_dapp_impl.cpp
        e2sm/e2sm_dapp/e2sm_dapp_control_service_impl.cpp
        e2sm/e2sm_dapp/e2sm_dapp_factory.cpp
        e2sm/e2sm_dapp/e2sm_dapp_bridge_relay.cpp
        e2sm/e2sm_core/e2sm_core_adapter.cpp
        e2sm/e2sm_llc/e2sm_llc_asn1_packer.cpp
        e2sm/e2sm_llc/e2sm_llc_impl.cpp
        e2sm/e2sm_kpm/e2sm_kpm_impl.cpp
        e2sm/e2sm_kpm/kpm_function_core.cpp
        e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.cpp
        e2sm/e2sm_rc/e2sm_rc_asn1_packer.cpp
        e2sm/e2sm_rc/e2sm_rc_impl.cpp
        e2sm/e2sm_rc/e2sm_rc_control_service_impl.cpp
        e2sm/e2sm_rc/e2sm_rc_control_action_du_executor.cpp
        e2sm/e2sm_rc/e2sm_rc_control_action_ue_rrc_du_executor.cpp
        e2sm/e2sm_rc/e2sm_rc_control_action_cu_executor.cpp
        e2sm/e2sm_rc/rc_report_function_core.cpp
        e2sm/e2sm_rc/e2sm_rc_node_info.cpp
        e2sm/e2sm_rc/e2sm_rc_node_info_report.cpp
        e2sm/e2sm_rc/e2sm_rc_query.cpp
        e2sm/e2sm_manager.cpp
        e2sm/e2sm_slice_policy.cpp
        e2sm/e2sm_kpm/e2sm_kpm_utils.cpp
        e2sm/e2sm_kpm/e2sm_kpm_report_service_impl.cpp
        e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.cpp
        e2sm/e2sm_kpm/e2sm_kpm_slot_aggregator.cpp
        e2sm/e2sm_kpm/e2sm_kpm_l2_aggregator.cpp
        e2sm/e2sm_kpm/e2sm_kpm_cu_meas_provider_impl.cpp
        gateways/e2_network_client_factory.cpp
        gateways/e2_tx_queue.cpp
)

add_library(ocudu_e2 STATIC ${SOURCES})
target_link_libraries(ocudu_e2 e2ap_asn1 e2sm_ccc_asn1 f1ap_asn1 ocudu_llc_service ocudu_ran_function_core ocudu_slice_policy ocudu_slot_control ocudu_seams ocudu_support)

target_include_directories(ocudu_e2 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Bulk plane of the E2 agent for co-located Near-RT RICs: the regions and the data channel of the dApp library.
if (ENABLE_DAPP)
  add_library(ocudu_e2_bulk STATIC bulk/e2_bulk_plane.cpp)
  target_link_libraries(ocudu_e2_bulk ocudu_dapp_data_channel ocudu_support)
endif ()
