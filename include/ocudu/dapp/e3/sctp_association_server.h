// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/ran_functions/authority.h"
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu::dapp::e3 {

/// DTLS over SCTP (RFC 6083) with mutual authentication.
struct sctp_dtls_server_config {
  /// Certificate of the endpoint, PEM.
  std::string certificate;
  /// Private key of the endpoint, PEM.
  std::string private_key;
  /// Certificates of the authorities that sign the certificates of the peers, PEM. A peer must present a certificate
  /// that chains to one of them and is valid now.
  std::string ca_certificates;
  /// Time that a new association has to complete the handshake.
  std::chrono::milliseconds handshake_timeout{5000};
};

/// [Implementation-defined] Largest E3AP message on a DTLS association, the bound of the DTLS sessions of the SCTP
/// gateways.
inline constexpr std::size_t sctp_dtls_maximum_message_bytes = 9100;

/// Transport policy shared by every SCTP E3 carrier.
struct sctp_server_config {
  /// Literal IPv4/IPv6 address to bind. Loopback by default; anything else
  /// exposes the endpoint to the network and needs an external boundary.
  std::string bind_address{"127.0.0.1"};
  /// Zero selects an ephemeral port (tests); \ref sctp_association_server::port reports it.
  uint16_t port{};
  /// Optional exact peer addresses admitted after accept; empty admits all.
  /// An address filter, not authentication: with \c dtls it is a second factor.
  std::vector<std::string> allowed_peers;
  /// DTLS with mutual authentication. Absent: the associations are neither authenticated nor encrypted, and the
  /// identity of a peer is its address.
  std::optional<sctp_dtls_server_config> dtls;
  /// Concurrent associations; further accepts are rejected.
  uint32_t maximum_associations{16};
  /// Associations quiet for longer than this are closed unless the carrier
  /// retains an idle, fully drained association (e.g. a valid subscription).
  std::chrono::milliseconds idle_timeout{30000};
  /// How long a gracefully closing association may keep undelivered output
  /// before its slot is reclaimed anyway.
  std::chrono::milliseconds close_grace{2000};
  /// Cadence of \ref sctp_carrier::on_timer while any association exists.
  std::chrono::milliseconds timer_period{5};
  /// Largest complete inbound or outbound message.
  std::size_t maximum_message_bytes{2U * 1024U * 1024U};
  /// Bounded per-association outbound queue in messages.
  std::size_t maximum_queued_messages{512};
  /// Outbound/inbound SCTP streams requested per association.
  uint16_t nof_streams{2};
  /// Payload protocol identifier stamped on every outbound message.
  uint32_t payload_protocol_id{};
  /// Socket buffer size requested at accept; the kernel may clamp it.
  std::size_t socket_buffer_bytes{2U * 1024U * 1024U};
};

struct sctp_server_metrics {
  uint64_t accepted_associations{};
  uint64_t rejected_associations{};
  uint64_t closed_associations{};
  uint64_t idle_closures{};
  uint64_t oversize_closures{};
  uint64_t messages_received{};
  uint64_t messages_sent{};
  uint64_t send_queue_drops{};
  uint64_t transport_failures{};
  uint32_t live_associations{};
  /// DTLS handshakes that failed or timed out: no certificate, a certificate that does not chain to the CA, an
  /// expired one.
  uint64_t authentication_failures{};
  /// Messages refused because they exceed the bound of the transport (DTLS).
  uint64_t oversize_messages_refused{};
};

/// One accepted SCTP association as seen by a carrier. Only valid inside
/// carrier callbacks on the server thread.
class sctp_association
{
public:
  virtual ~sctp_association() = default;

  virtual uint64_t           id() const noexcept           = 0;
  virtual const std::string& peer_address() const noexcept = 0;
  /// Identity of the peer: its certificate on a DTLS association, its address otherwise.
  virtual const ran_functions::peer_identity& identity() const noexcept;
  /// Largest message that \ref send takes.
  virtual std::size_t maximum_message_bytes() const noexcept { return SIZE_MAX; }
  /// Effective kernel send-buffer size; single messages must fit inside it.
  virtual std::size_t send_buffer_bytes() const noexcept = 0;

  /// Queues one complete message on the given SCTP stream. Returns false when
  /// the bounded queue is full or the message exceeds the transport bound.
  virtual bool send(std::vector<uint8_t> message, uint16_t stream) noexcept = 0;
  /// Messages that can still be queued before \ref send starts refusing.
  virtual std::size_t queue_capacity_remaining() const noexcept = 0;

  /// Requests an orderly close after the queued messages are flushed.
  virtual void close() noexcept = 0;

  /// Carrier-owned per-association state.
  virtual void  set_context(std::shared_ptr<void> context) noexcept = 0;
  virtual void* context() const noexcept                            = 0;
};

/// Message-level protocol handler plugged into the transport core. All
/// callbacks run on the server thread and must not block.
class sctp_carrier
{
public:
  virtual ~sctp_carrier() = default;

  virtual void on_opened(sctp_association& association) { static_cast<void>(association); }
  /// Called when the transport refuses an association before it opens: an address that is not admitted, a failed
  /// DTLS handshake, no free slot. \p kind sorts the refusal for the counters of the peer.
  virtual void
  on_refused(const ran_functions::peer_identity& peer, const std::string& reason, ran_functions::audit_refusal kind)
  {
    static_cast<void>(peer);
    static_cast<void>(reason);
    static_cast<void>(kind);
  }
  virtual void on_message(sctp_association& association, ocudu::span<const uint8_t> message) = 0;
  virtual void on_closed(sctp_association& association) { static_cast<void>(association); }
  /// Called at idle timeout only when the SCTP send queue is empty. A carrier
  /// may retain an association with valid application work even without data.
  /// Does not override transport failure, stalled-output timeout or close().
  /// ZMQ has no per-peer SCTP liveness and does not use this exemption.
  virtual bool retain_idle_association(sctp_association& association) noexcept
  {
    static_cast<void>(association);
    return false;
  }
  /// Periodic hook while associations exist; used for publication draining.
  virtual void on_timer(std::vector<sctp_association*>& associations) { static_cast<void>(associations); }
  /// Asked before every wait: the longest the carrier wants to wait for its next \ref on_timer, when that is
  /// shorter than the configured timer period (work with a deadline is pending). Zero keeps the timer period.
  virtual std::chrono::microseconds wanted_timer_interval() noexcept { return std::chrono::microseconds(0); }
  /// Returns a descriptor that the server thread watches for input on behalf of the carrier, or -1. It is asked once,
  /// when the server starts.
  virtual int event_descriptor() noexcept { return -1; }
  /// Called on the server thread when the event descriptor is readable.
  virtual void on_event() {}
};

class sctp_association_server;

struct sctp_association_server_create_result {
  std::unique_ptr<sctp_association_server> server;
  std::string                              detail;
  explicit                                 operator bool() const noexcept { return server != nullptr; }
};

/// Single-threaded SCTP one-to-one association server with message framing by
/// SCTP boundaries (MSG_EOR), bounded queues, peer filtering, and idle close.
class sctp_association_server
{
public:
  static sctp_association_server_create_result create(sctp_carrier& carrier, sctp_server_config config) noexcept;

  ~sctp_association_server();
  sctp_association_server(const sctp_association_server&)            = delete;
  sctp_association_server& operator=(const sctp_association_server&) = delete;

  void                stop() noexcept;
  uint16_t            port() const noexcept;
  sctp_server_metrics metrics() const noexcept;
  /// Makes the server thread run \ref sctp_carrier::on_timer now instead of at its next tick. Callable from any
  /// thread that may make a system call (never a radio thread): one write to an eventfd.
  void wake() noexcept;

private:
  struct implementation;
  explicit sctp_association_server(std::unique_ptr<implementation> state_);
  std::unique_ptr<implementation> state;
};

} // namespace ocudu::dapp::e3
