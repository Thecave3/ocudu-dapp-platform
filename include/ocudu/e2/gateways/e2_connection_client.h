// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/gateways/sctp_network_gateway.h"
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace ocudu {

/// Interface used by the E2 agent to establish a new connection with a ORAN Near Real-Time RIC.
class e2_connection_client
{
public:
  virtual ~e2_connection_client() = default;

  /// Establish a new connection with a Near Real-Time RIC.
  ///
  /// \param e2ap_rx_pdu_notifier Notifier that will be used to forward the E2AP PDUs sent by the RIC to the E2 Agent.
  /// \return Notifier that the E2 Agent can use to send E2AP Tx PDUs to the RIC it connected to.
  virtual std::unique_ptr<e2_message_notifier>
  handle_e2_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier) = 0;

  /// \brief Largest packed E2AP PDU that the connection sends as one message.
  ///
  /// The E2 agent checks the requests it sends whole, such as E2 SETUP REQUEST and RIC SERVICE UPDATE, against it,
  /// so that a request the connection refuses fails visibly. A client over SCTP without DTLS takes 65535 bytes.
  virtual uint32_t max_pdu_length() const { return SCTP_MAX_PDU_LENGTH; }

  /// \brief Number of Near-RT RICs that the client connects to.
  ///
  /// Each RIC has a connection of its own, which \c ric_client() returns. A client of one RIC is its own connection.
  virtual unsigned nof_rics() const { return 1; }

  /// \brief Returns the connection to the Near-RT RIC of the given index, from zero to \c nof_rics() - 1.
  ///
  /// The connection of index zero is the client itself for a client of one RIC.
  virtual e2_connection_client& ric_client(unsigned index) { return *this; }

  /// \brief Returns the local address from which the client connects, when it binds one: the E2 node endpoint of the
  /// TNL associations of the client.
  virtual std::optional<std::string> local_address() const { return std::nullopt; }

  /// \brief Establishes an additional TNL association to the Near-RT RIC of this connection, at the transport address
  /// that an E2 CONNECTION UPDATE names (O-RAN.WG3.TS.E2AP, Section 8.3.6).
  ///
  /// \param e2_rx_pdu_notifier Receiver of the E2AP PDUs that the RIC sends on the new association.
  /// \param address            IPv4 or IPv6 address of the RIC endpoint, in text form.
  /// \param port               SCTP port of the RIC endpoint, or the port of the first association when absent.
  /// \return Notifier to send on the new association, or nullptr when it cannot be established.
  virtual std::unique_ptr<e2_message_notifier>
  handle_e2_additional_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier,
                                          const std::string&                   address,
                                          std::optional<uint16_t>              port)
  {
    return nullptr;
  }
};

} // namespace ocudu
