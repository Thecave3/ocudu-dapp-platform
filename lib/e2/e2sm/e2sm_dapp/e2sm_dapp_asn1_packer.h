// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2sm/e2sm_dapp.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include "ocudu/ocudulog/ocudulog.h"

namespace ocudu {

struct e2ap_config;

/// Report styles of E2SM-DAPP.
enum class e2sm_dapp_report_style : uint8_t {
  /// Style 1: one indication per dApp report, with indication header and message of format 1.
  e3_data_report = 1,
  /// Style 2: one indication per change of the dApp E3 subscription map, with header and message of format 2.
  e3_subscription_map = 2
};

/// Identity of the E2 node in the indication headers of E2SM-DAPP.
struct e2sm_dapp_node_id {
  /// Type of the node: 2 for a gNB, 7 for a gNB-DU.
  uint8_t node_type = 0;
  /// PLMN identity, as the three octets of the 3GPP PLMN-Identity.
  std::array<uint8_t, 3> plmn_id = {};
  /// gNB identifier.
  uint32_t nb_id = 0;
  /// gNB-DU identifier of a gNB-DU.
  std::optional<uint64_t> cu_du_id;
};

/// Builds the identity that E2SM-DAPP reports from the configuration of the E2 agent.
e2sm_dapp_node_id make_e2sm_dapp_node_id(const e2ap_config& cfg);

/// Returns the realtime clock in nanoseconds since the Unix epoch, as the E2SM-DAPP timestamps count.
int64_t e2sm_dapp_realtime_ns();

/// Packer and unpacker of the E2SM-DAPP elements that E2AP carries.
class e2sm_dapp_asn1_packer : public e2sm_handler
{
public:
  static const std::string short_name;
  static const std::string oid;
  static const std::string func_description;
  static const uint32_t    ran_func_id;
  /// Revision that the E2 Setup Request announces first.
  static const uint32_t revision;

  static const std::string report_style_1_name;
  static const std::string report_style_2_name;
  static const std::string ctrl_style_1_name;

  explicit e2sm_dapp_asn1_packer(e2sm_dapp_e3_bridge& bridge_);

  // See interface for documentation.
  e2sm_action_definition   handle_packed_e2sm_action_definition(const byte_buffer& action_definition) override;
  e2sm_ric_control_request handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req) override;
  e2_ric_control_response  pack_ric_control_response(const e2sm_ric_control_response& e2sm_response) override;
  e2sm_event_trigger_definition
  handle_packed_event_trigger_definition(const byte_buffer& event_trigger_definition) override;
  asn1::unbounded_octstring<true> pack_ran_function_description() override;
  uint16_t                        get_ran_function_revision() override { return current_revision; }

  /// Advances the revision of the RAN function, which each change of its description does.
  void advance_revision();

  /// Unpacks the report style of an action definition. Returns no value if it does not decode.
  static std::optional<int64_t> unpack_report_style(const byte_buffer& action_definition);

  /// Builds the description of the RAN function with the given dApp E3 subscription map.
  static asn1::e2sm_dapp::e2sm_dapp_ran_function_definition_s
  make_ran_function_definition(const std::vector<e2sm_dapp_e3_subscription>& subscriptions);

  /// Fills a dApp E3 subscription list, bounded as the grammar bounds it.
  static void fill_subscription_list(asn1::e2sm_dapp::dapp_e3_subscription_list_l& list,
                                     const std::vector<e2sm_dapp_e3_subscription>& subscriptions);

  /// Packs the indication header and message of a dApp report (report style 1).
  static bool pack_e3_data_report(byte_buffer&               ind_hdr,
                                  byte_buffer&               ind_msg,
                                  const e2sm_dapp_node_id&   node,
                                  const e2sm_dapp_e3_report& report,
                                  int64_t                    timestamp_ns);

  /// Packs the indication header and message of the dApp E3 subscription map (report style 2).
  static bool pack_e3_subscription_map(byte_buffer&                                  ind_hdr,
                                       byte_buffer&                                  ind_msg,
                                       const e2sm_dapp_node_id&                      node,
                                       const std::vector<e2sm_dapp_e3_subscription>& subscriptions,
                                       int64_t                                       timestamp_ns);

private:
  ocudulog::basic_logger& logger;
  e2sm_dapp_e3_bridge&    bridge;
  uint16_t                current_revision;
};

} // namespace ocudu
