// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2_messages.h"
#include <optional>

namespace ocudu {

/// Contents of an ERROR INDICATION that the E2 node sends, as per O-RAN.WG3.TS.E2AP, Section 8.3.3.
struct e2ap_error_indication_info {
  std::optional<uint8_t>                        transaction_id;
  std::optional<asn1::e2ap::ric_request_id_s>   ric_request_id;
  std::optional<uint16_t>                       ran_function_id;
  std::optional<asn1::e2ap::cause_c>            cause;
  std::optional<asn1::e2ap::crit_diagnostics_s> crit_diagnostics;
};

/// Builds an ERROR INDICATION.
inline e2_message make_e2ap_error_indication(const e2ap_error_indication_info& info)
{
  using namespace asn1::e2ap;
  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_ERROR_IND);
  // The procedure is of class 2: its criticality is ignore.
  msg.pdu.init_msg().crit = asn1::crit_opts::ignore;
  error_ind_s& ind        = msg.pdu.init_msg().value.error_ind();
  if (info.transaction_id.has_value()) {
    ind->transaction_id_present = true;
    ind->transaction_id         = info.transaction_id.value();
  }
  if (info.ric_request_id.has_value()) {
    ind->ric_request_id_present = true;
    ind->ric_request_id         = info.ric_request_id.value();
  }
  if (info.ran_function_id.has_value()) {
    ind->ran_function_id_present = true;
    ind->ran_function_id         = info.ran_function_id.value();
  }
  if (info.cause.has_value()) {
    ind->cause_present = true;
    ind->cause         = info.cause.value();
  }
  if (info.crit_diagnostics.has_value()) {
    ind->crit_diagnostics_present = true;
    ind->crit_diagnostics         = info.crit_diagnostics.value();
  }
  return msg;
}

/// \brief Criticality Diagnostics of a received E2AP PDU: its procedure code, the type of the message and the
/// criticality of the procedure, as per O-RAN.WG3.TS.E2AP, Section 9.2.2.
inline asn1::e2ap::crit_diagnostics_s make_e2ap_crit_diagnostics(const asn1::e2ap::e2ap_pdu_c& pdu)
{
  using namespace asn1::e2ap;
  crit_diagnostics_s diag;
  switch (pdu.type().value) {
    case e2ap_pdu_c::types_opts::init_msg:
      diag.proc_code         = pdu.init_msg().proc_code;
      diag.proc_crit         = pdu.init_msg().crit;
      diag.trigger_msg.value = trigger_msg_opts::init_msg;
      break;
    case e2ap_pdu_c::types_opts::successful_outcome:
      diag.proc_code         = pdu.successful_outcome().proc_code;
      diag.proc_crit         = pdu.successful_outcome().crit;
      diag.trigger_msg.value = trigger_msg_opts::successful_outcome;
      break;
    case e2ap_pdu_c::types_opts::unsuccessful_outcome:
      diag.proc_code         = pdu.unsuccessful_outcome().proc_code;
      diag.proc_crit         = pdu.unsuccessful_outcome().crit;
      diag.trigger_msg.value = trigger_msg_opts::unsuccessfull_outcome;
      break;
    default:
      return diag;
  }
  diag.proc_code_present   = true;
  diag.proc_crit_present   = true;
  diag.trigger_msg_present = true;
  return diag;
}

/// Builds a cause of the protocol group.
inline asn1::e2ap::cause_c make_e2ap_protocol_cause(asn1::e2ap::cause_protocol_e::options value)
{
  asn1::e2ap::cause_c cause;
  cause.set_protocol().value = value;
  return cause;
}

} // namespace ocudu
