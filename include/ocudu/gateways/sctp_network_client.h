// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include <chrono>
#include <memory>

namespace ocudu {

/// Outcome of an attempt to send an SDU without blocking.
enum class sctp_send_result {
  /// The SDU was handed to the SCTP association.
  sent,
  /// The send buffer of the association is full: the SDU was not sent and may be tried again.
  would_block,
  /// The SDU was not sent and trying again does not help (too long, or the association is closed).
  failed
};

/// Unidirectional notifier of SDUs for a given SCTP association.
class sctp_association_sdu_notifier
{
public:
  virtual ~sctp_association_sdu_notifier() = default;

  /// Forward a SDU.
  /// \return True if the SDU was successfully forwarded, false otherwise.
  virtual bool on_new_sdu(byte_buffer pdu) = 0;

  /// \brief Sends an SDU without blocking the caller when the peer does not take data.
  ///
  /// The default sends with \c on_new_sdu(), which may block. An SDU that is not sent stays with the caller.
  virtual sctp_send_result try_send(const byte_buffer& sdu)
  {
    return on_new_sdu(sdu.copy()) ? sctp_send_result::sent : sctp_send_result::failed;
  }

  /// \brief Waits until the association can take data again, at most \c timeout.
  ///
  /// It may be called from a thread other than the one that sends. The default returns at once.
  /// \return True if the association can take data, false on time out.
  virtual bool wait_writable(std::chrono::milliseconds timeout) { return true; }
};

class sctp_network_gateway_info
{
public:
  virtual ~sctp_network_gateway_info() = default;

  /// \brief Retrieve the SCTP network node opened socket file descriptor.
  virtual int get_socket_fd() const = 0;
};

/// SCTP network client interface, which can be used to initiate new SCTP associations to a remote SCTP server.
class sctp_network_client : public sctp_network_gateway_info
{
public:
  virtual ~sctp_network_client() = default;

  /// \brief Connect to remote SCTP server.
  [[nodiscard]] virtual std::unique_ptr<sctp_association_sdu_notifier>
  connect(std::unique_ptr<sctp_association_sdu_notifier> recv_handler) = 0;
};

} // namespace ocudu
