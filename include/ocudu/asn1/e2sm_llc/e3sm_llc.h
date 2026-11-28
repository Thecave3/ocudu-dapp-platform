// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Containers of E3SM-LLC and their APER codec.
///
/// E3SM-LLC carries the information elements of E2SM-LLC over E3. Its grammar is module E3SM-LLC,
/// schemas/e3/e3sm-llc-v1.asn1: containers that hold, as OCTET STRINGs, what E2AP carries in separate fields of its
/// subscription request, of its indication and of its control request.

#pragma once

#include "ocudu/asn1/asn1_types.h"

namespace asn1 {
namespace e3sm_llc {

// E3LLC-SubscriptionData ::= SEQUENCE
struct e3_llc_subscription_data_s {
  /// Encoded E2SM-LLC-EventTrigger.
  unbounded_octstring<true> event_trigger;
  /// Encoded E2SM-LLC-ActionDefinition.
  unbounded_octstring<true> action_definition;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E3LLC-IndicationData ::= SEQUENCE
struct e3_llc_ind_data_s {
  /// Encoded E2SM-LLC-IndicationHeader.
  unbounded_octstring<true> ind_hdr;
  /// Encoded E2SM-LLC-IndicationMessage.
  unbounded_octstring<true> ind_msg;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

// E3LLC-ControlData ::= SEQUENCE
struct e3_llc_ctrl_data_s {
  /// Encoded E2SM-LLC-ControlHeader.
  unbounded_octstring<true> ctrl_hdr;
  /// Encoded E2SM-LLC-ControlMessage.
  unbounded_octstring<true> ctrl_msg;

  OCUDUASN_CODE pack(bit_ref& bref) const;
  OCUDUASN_CODE unpack(cbit_ref& bref);
};

} // namespace e3sm_llc
} // namespace asn1
