// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include "ocudu/ocudulog/ocudulog.h"
#include <cstdint>

namespace ocudu {

/// \brief REPORT Service Style 2, Cell-Level Configuration, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 7.4.3.
///
/// At every period of the event trigger, the service reports every instance of the cell-level RAN Configuration
/// Structures that the action definition asks for, with the attributes that it lists.
class e2sm_ccc_report_service_style2 : public e2sm_report_service
{
public:
  e2sm_ccc_report_service_style2(asn1::e2sm_ccc::e2sm_ccc_action_definition_format2_s action_def_,
                                 e2sm_ccc_cfg_provider&                               cfg_provider_);

  // See interface for documentation.
  bool        collect_measurements() override;
  bool        is_ind_msg_ready() override;
  byte_buffer get_indication_message() override;
  byte_buffer get_indication_header() override;

private:
  ocudulog::basic_logger& logger;
  /// Action definition of the subscription.
  const asn1::e2sm_ccc::e2sm_ccc_action_definition_format2_s action_def;
  e2sm_ccc_cfg_provider&                                     cfg_provider;
  /// Indication message of the last collection, empty when it has nothing to report.
  byte_buffer ind_msg_bytes;
  /// Time of the last collection, as a 64-bit NTP timestamp.
  uint64_t event_time = 0;
};

/// \brief REPORT Service Style 1, Node-Level Configuration, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 7.4.2.
///
/// At every period of the event trigger, the service reports every instance of the node-level RAN Configuration
/// Structures that the action definition asks for, with the attributes that it lists, in Indication Message Format 1.
class e2sm_ccc_report_service_style1 : public e2sm_report_service
{
public:
  e2sm_ccc_report_service_style1(asn1::e2sm_ccc::e2sm_ccc_action_definition_format1_s action_def_,
                                 e2sm_ccc_cfg_provider&                               cfg_provider_);

  // See interface for documentation.
  bool        collect_measurements() override;
  bool        is_ind_msg_ready() override;
  byte_buffer get_indication_message() override;
  byte_buffer get_indication_header() override;

private:
  ocudulog::basic_logger&                                    logger;
  const asn1::e2sm_ccc::e2sm_ccc_action_definition_format1_s action_def;
  e2sm_ccc_cfg_provider&                                     cfg_provider;
  /// Indication message of the last collection, empty when it has nothing to report.
  byte_buffer ind_msg_bytes;
  /// Time of the last collection, as a 64-bit NTP timestamp.
  uint64_t event_time = 0;
};

} // namespace ocudu
