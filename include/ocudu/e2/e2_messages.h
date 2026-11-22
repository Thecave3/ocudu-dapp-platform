// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2_node_component_config.h"
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

namespace ran_functions {
class subscription_counter;
} // namespace ran_functions

/// \brief What the E2 transport needs to know to drop a RIC Indication rather than send it late.
///
/// A RIC Indication that carries it may be dropped by the transport, which then counts it, or counts it as sent once
/// it is sent. Any other E2AP PDU is never dropped by the transport.
struct e2_indication_delivery {
  /// When the service model made the report.
  std::chrono::steady_clock::time_point produced;
  /// Interval between two reports of the action, as measured or as configured. Zero if not known yet.
  std::chrono::microseconds period{0};
  /// Counters of the subscription of the indication.
  std::shared_ptr<ran_functions::subscription_counter> counter;
};

struct e2_message {
  asn1::e2ap::e2ap_pdu_c pdu;
  /// Present on a RIC Indication of a report, which the transport may drop when it cannot send it in time.
  std::optional<e2_indication_delivery> delivery;
};

/// \brief CU initiated E2 setup request.
struct e2_setup_request_message {
  asn1::e2ap::e2setup_request_s request;
  unsigned                      max_setup_retries = 5;
};

/// \brief Response to CU initiated E2 setup request.
struct e2_setup_response_message {
  asn1::e2ap::e2setup_resp_s response;
  /// E2 SETUP FAILURE of the RIC. Meaningful only if \c failure_present.
  asn1::e2ap::e2setup_fail_s failure;
  bool                       success = false;
  /// Whether the RIC answered the last E2 SETUP REQUEST with an E2 SETUP FAILURE.
  bool failure_present = false;
  /// Whether the RIC did not answer the last E2 SETUP REQUEST in time.
  bool no_answer = false;
  /// Whether the procedure ended before an answer because the TNL association went down or the E2 interface stopped.
  bool cancelled = false;
  /// Number of E2 SETUP REQUESTs sent, the first one included.
  unsigned nof_attempts = 0;
};

struct e2_subscribe_request_message {
  asn1::e2ap::ric_request_id_s  request_id;
  asn1::e2ap::ric_sub_details_s subscription;
};

struct e2_subscribe_reponse_message {
  asn1::e2ap::ric_request_id_s               request_id;
  uint16_t                                   ran_function_id = 0;
  std::optional<asn1::e2ap::cause_c>         cause;
  asn1::e2ap::ric_action_admitted_list_l     admitted_list;
  asn1::e2ap::ric_action_not_admitted_list_l not_admitted_list;
  bool                                       success = false;
};

struct e2_subscribe_delete_request_message {
  asn1::e2ap::ric_request_id_s         request_id;
  asn1::e2ap::ric_sub_delete_request_s subscription;
};

struct e2_subscribe_delete_response_message {
  asn1::e2ap::ric_request_id_s      request_id;
  asn1::e2ap::ric_sub_delete_resp_s response;
  asn1::e2ap::ric_sub_delete_fail_s failure;
  bool                              success = false;
};

/// Answer of the E2 node to a RIC SUBSCRIPTION MODIFICATION REQUEST.
struct e2_subscription_modification_outcome {
  asn1::e2ap::ric_sub_mod_resp_s response;
  asn1::e2ap::ric_sub_mod_fail_s failure;
  bool                           success = false;
};

/// Message that the E2 node owes the Near-RT RIC once it can no longer serve a subscription in full.
struct e2_subscription_required_message {
  enum class kind { none, modification, deletion };
  kind type = kind::none;
  /// RIC SUBSCRIPTION MODIFICATION REQUIRED, for a subscription that keeps some of its actions.
  asn1::e2ap::ric_sub_mod_required_s modification;
  /// RIC SUBSCRIPTION DELETE REQUIRED, for subscriptions that keep no action.
  asn1::e2ap::ric_sub_delete_required_s deletion;
};

struct e2_indication_message {
  asn1::e2ap::ric_request_id_s request_id;
  asn1::e2ap::ric_ind_s        indication;
};

/// RAN function whose description the E2 node modified.
struct e2_ran_function_update {
  uint16_t    ran_function_id = 0;
  uint16_t    revision        = 0;
  std::string oid;
  byte_buffer definition;
};

/// Identifier and revision of a RAN function.
struct e2_ran_function_id_revision {
  uint16_t ran_function_id = 0;
  uint16_t revision        = 0;
};

/// RIC Service Update initiated by the E2 node.
struct e2_ric_service_update_message {
  std::vector<e2_ran_function_update>      added;
  std::vector<e2_ran_function_update>      modified;
  std::vector<e2_ran_function_id_revision> deleted;
};

/// TNL association between the E2 node and the Near-RT RIC that the node removed or lost.
struct e2_tnl_association_removal {
  /// E2 node endpoint.
  asn1::e2ap::tnl_info_s node;
  /// Near-RT RIC endpoint.
  asn1::e2ap::tnl_info_s ric;
};

/// E2 Node Configuration Update initiated by the E2 node.
struct e2_node_configuration_update_message {
  std::vector<e2_node_component_config> additions;
  std::vector<e2_node_component_config> updates;
  std::vector<e2_node_component_config> removals;
  /// TNL associations to the RIC beyond the first that are gone, as per O-RAN.WG3.TS.E2AP, Section 8.3.5.
  std::vector<e2_tnl_association_removal> tnl_removals;
};

struct e2_ric_control_request {
  asn1::e2ap::ric_ctrl_request_s request;
};

struct e2_ric_control_response {
  asn1::e2ap::ric_ctrl_ack_s  ack;
  asn1::e2ap::ric_ctrl_fail_s failure;
  bool                        success = false;
};

} // namespace ocudu
