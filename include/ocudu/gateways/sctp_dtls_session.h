// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief DTLS over SCTP (RFC 6083) for a one-to-one SCTP socket that its owner polls, without OpenSSL in the
/// interface.
///
/// The endpoint holds the context of the SCTP gateways (certificate, key, CA, mutual verification); a session runs
/// on one association and never blocks.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/gateways/dtls_context_config.h"
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

/// Certificate that the peer proved in the handshake.
struct dtls_peer_certificate {
  /// Subject, one line (RFC 2253).
  std::string subject;
  /// Common name of the subject.
  std::string common_name;
  std::string issuer;
  /// Subject alternative names: "dns:<name>" and "uri:<uri>".
  std::vector<std::string> alt_names;
};

/// Result of an operation of a session.
enum class dtls_io_result : uint8_t {
  /// The operation completed.
  done,
  /// The operation waits for the socket to be readable.
  want_read,
  /// The operation waits for the socket to be writable. A write is repeated with the same message.
  want_write,
  /// The peer closed the session.
  closed,
  /// The session failed; \c sctp_dtls_session::last_error() says why.
  failed
};

/// DTLS session on one SCTP association.
class sctp_dtls_session
{
public:
  virtual ~sctp_dtls_session() = default;

  /// Advances the handshake. \c done once the peer is authenticated.
  virtual dtls_io_result handshake() = 0;

  /// Reads one message into \c buffer and sets \c length.
  virtual dtls_io_result read(span<uint8_t> buffer, size_t& length) = 0;

  /// Writes one message on an SCTP stream with a payload protocol identifier.
  virtual dtls_io_result write(span<const uint8_t> message, uint16_t stream, uint32_t ppid) = 0;

  /// Returns the certificate of the peer once the handshake is done.
  virtual std::optional<dtls_peer_certificate> peer_certificate() const = 0;

  /// Returns the reason of the last failure.
  virtual const std::string& last_error() const = 0;

  /// Sends the close notification.
  virtual void shutdown() = 0;
};

/// DTLS context of an SCTP endpoint.
class sctp_dtls_endpoint
{
public:
  virtual ~sctp_dtls_endpoint() = default;

  /// Creates the session of an association. \c socket is a one-to-one SCTP socket that does not block.
  virtual std::unique_ptr<sctp_dtls_session> create_session(int socket, dtls_mode mode, std::string& error) = 0;
};

/// Returns true when the build has OpenSSL with DTLS over SCTP.
bool sctp_dtls_supported() noexcept;

/// \brief Creates the DTLS context of an SCTP endpoint.
///
/// \c socket is the socket of the endpoint, before \c listen() or \c connect(): the context enables SCTP-AUTH on it,
/// which needs \c net.sctp.auth_enable=1.
/// \return The endpoint, or nullptr with the reason in \c error.
std::unique_ptr<sctp_dtls_endpoint>
create_sctp_dtls_endpoint(const dtls_context_config& config, int socket, std::string& error);

} // namespace ocudu
