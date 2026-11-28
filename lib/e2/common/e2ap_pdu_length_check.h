// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/ocudulog/logger.h"
#include <cstdint>

namespace ocudu {

/// \brief [Implementation-defined] Length of a packed E2AP PDU above which older Near-RT RICs may not read it.
///
/// The E2 termination of the O-RAN SC Near-RT RIC reads a message into a buffer of 8 KiB up to release 6.0.8.
constexpr uint32_t e2ap_legacy_ric_max_pdu_length = 8192;

/// \brief Checks that a request the E2 node sends whole fits the connection to the Near-RT RIC.
///
/// A request longer than \c max_pdu_length is logged as an error that names its length, the limit and the remedy:
/// the SCTP gateway would refuse it, and the procedure would wait for an answer that never comes. A request longer
/// than \c e2ap_legacy_ric_max_pdu_length is logged as a warning: older Near-RT RICs do not read it.
/// \param[in] pdu Request to check, as it is sent.
/// \param[in] max_pdu_length Largest PDU that the connection sends.
/// \param[in] what Name of the request, for the log.
/// \param[in] logger Logger of the E2 agent.
/// \return True if the request fits, false if it is not to be sent.
bool check_e2ap_request_length(const asn1::e2ap::e2ap_pdu_c& pdu,
                               uint32_t                      max_pdu_length,
                               const char*                   what,
                               ocudulog::basic_logger&       logger);

} // namespace ocudu
