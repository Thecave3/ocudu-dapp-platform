// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_pdu_length_check.h"
#include "ocudu/adt/byte_buffer.h"
#include "ocudu/gateways/sctp_network_gateway.h"

using namespace ocudu;

bool ocudu::check_e2ap_request_length(const asn1::e2ap::e2ap_pdu_c& pdu,
                                      uint32_t                      max_pdu_length,
                                      const char*                   what,
                                      ocudulog::basic_logger&       logger)
{
  // The PDU is packed as the gateway packs it: the length is the one that SCTP sends.
  byte_buffer   packed{byte_buffer::fallback_allocation_tag{}};
  asn1::bit_ref bref(packed);
  if (asn1::pack(bref, pdu) != asn1::OCUDUASN_SUCCESS) {
    // The gateway reports the failure to pack when it sends the PDU.
    return true;
  }
  const size_t length = packed.length();
  if (length > max_pdu_length) {
    const char* transport = max_pdu_length <= SCTP_DTLS_MAX_PDU_LENGTH ? "SCTP over DTLS" : "SCTP";
    logger.error("{} of {} bytes exceeds the maximum PDU length of {} bytes of {} and is not sent. Offer fewer RAN "
                 "functions to the RIC (e2.functions, e2.rics[].functions) or, if E2SM-CCC lists the cells, set "
                 "e2.e2sm_ccc_cell_structures: false to announce O-RRMPolicyRatio alone",
                 what,
                 length,
                 max_pdu_length,
                 transport);
    fmt::print("{} of {} bytes exceeds the maximum PDU length of {} bytes of {} and is not sent. Offer fewer RAN "
               "functions to the RIC (e2.functions, e2.rics[].functions) or, if E2SM-CCC lists the cells, set "
               "e2.e2sm_ccc_cell_structures: false\n",
               what,
               length,
               max_pdu_length,
               transport);
    return false;
  }
  if (length > e2ap_legacy_ric_max_pdu_length) {
    logger.warning(
        "{} of {} bytes exceeds {} bytes: the E2 termination of older Near-RT RICs (O-RAN SC e2term up to "
        "6.0.8) does not read it. Offer fewer RAN functions to such a RIC (e2.functions, e2.rics[].functions) or, "
        "if E2SM-CCC lists the cells, set e2.e2sm_ccc_cell_structures: false",
        what,
        length,
        e2ap_legacy_ric_max_pdu_length);
  }
  return true;
}
