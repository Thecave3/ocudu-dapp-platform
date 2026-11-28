// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/data_channel_protocol.h"
#include "ocudu/dapp/management/types.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <sys/types.h>
#include <vector>

namespace ocudu::dapp::e3 {

class e3_shared_region;

/// Parameters of the E3 data channel.
struct e3_data_channel_config {
  /// \brief Address of the listening socket.
  ///
  /// A leading '@' names the abstract namespace of the network namespace of the agent. Any other value is a path in
  /// the file system. Empty selects an abstract name that is unique to the process.
  std::string path;
  /// File mode of a socket in the file system.
  mode_t mode{0660};
  /// User that a peer must run as. Absent admits every user that can reach the socket.
  std::optional<uid_t> allowed_uid;
  /// Time for which the token of a setup response is accepted.
  std::chrono::milliseconds token_lifetime{30000};
  /// Time that a connection has to present its token.
  std::chrono::milliseconds hello_timeout{2000};
  /// Time for which a message may wait for a peer that does not read.
  std::chrono::milliseconds send_timeout{2000};
  /// Kernel send buffer size (SO_SNDBUF) applied to each accepted AF_UNIX peer socket (0 keeps the OS default).
  /// Bounding SO_SNDBUF prevents large host-wide net.core.wmem_default settings (e.g. 32 MiB on 100GbE servers) from
  /// buffering thousands of unread region grants and defeating send_timeout backpressure.
  uint32_t send_buffer_bytes{65536};
  /// Connections served at once.
  uint32_t maximum_connections{64};
  /// Connections that have not presented a token yet. A connection beyond the bound is told that the channel is
  /// overloaded and may try again.
  uint32_t maximum_pending_connections{32};
  /// Called on the worker when the channel refuses the connection of a dApp whose token it knows: the token expired or
  /// names another dApp, or the process is not the user that the role of the dApp names.
  std::function<void(uint64_t association_id, const char* reason)> on_refused;
};

/// Counters of the E3 data channel.
struct e3_data_channel_metrics {
  uint64_t connections_accepted{};
  uint64_t connections_authenticated{};
  /// Connections closed for a token that is unknown, used, expired or bound to another dApp.
  uint64_t tokens_refused{};
  /// Connections closed because the peer runs as a user that is not admitted.
  uint64_t credentials_refused{};
  /// Connections closed for a message that the protocol does not allow.
  uint64_t malformed_messages{};
  /// Connections closed because the peer did not present a token, or did not read, in time.
  uint64_t timeouts{};
  /// Connections refused because the limits of the channel were reached.
  uint64_t connections_refused{};
  /// Times at which the process had no descriptor left for a connection.
  uint64_t descriptors_exhausted{};
  uint64_t regions_sent{};
  uint64_t revocations_sent{};
  uint64_t send_failures{};
  uint32_t live_connections{};
};

/// Credentials of the process at the other end of an authenticated connection.
struct e3_data_channel_peer {
  uint64_t association_id{};
  uint16_t dapp_id{};
  pid_t    pid{};
  uid_t    uid{};
  gid_t    gid{};
  /// Number of regions that the dApp holds.
  uint32_t regions{};
};

/// \brief Local socket on which dApps of the same host receive the descriptors of their shared regions.
///
/// The protocol is specified in docs/dapp/e3_data_channel.md. Every method runs on the worker of the agent and none
/// waits for a peer: the sockets do not block, and a message that a peer does not take is kept until the peer reads
/// it or the send timeout closes the connection.
class e3_data_channel
{
public:
  static std::pair<std::unique_ptr<e3_data_channel>, std::string> create(e3_data_channel_config config) noexcept;

  ~e3_data_channel();
  e3_data_channel(const e3_data_channel&)            = delete;
  e3_data_channel& operator=(const e3_data_channel&) = delete;

  /// Returns the address that the setup response states. A leading '@' names the abstract namespace.
  const std::string& path() const noexcept;

  /// Returns a descriptor that is readable when \c service() has work.
  int event_descriptor() const noexcept;

  /// \brief Issues the token of a dApp session.
  ///
  /// The token admits one connection of the dApp with the given identifier. It replaces the token and closes the
  /// connection that the association had.
  /// \p required_uid, when given, is the user that the connection must run as (\c SO_PEERCRED), beyond the rule of the
  /// channel.
  /// \return The token, or nullopt when the system gave no random bytes.
  std::optional<management::identifier>
  issue_token(uint64_t association_id, uint16_t dapp_id, std::optional<uid_t> required_uid = std::nullopt) noexcept;

  /// Returns true while the dApp of the association holds an authenticated connection.
  bool connected(uint64_t association_id) const noexcept;

  /// \brief Grants a region to the dApp of an association and sends its descriptor.
  ///
  /// The channel keeps the region alive until it is revoked, and sends it again when the dApp reconnects.
  /// \return False when the association has no authenticated connection.
  bool grant(uint64_t association_id, std::shared_ptr<const e3_shared_region> region) noexcept;

  /// Withdraws a region from the dApp of an association and tells it so.
  void revoke(uint64_t association_id, const std::string& region_name) noexcept;

  /// Ends the session of an association: its token, its connection and its grants.
  void close_peer(uint64_t association_id) noexcept;

  /// Accepts connections, reads what the peers sent, sends what waits and applies the timeouts.
  void service() noexcept;

  /// Closes every connection and the listening socket.
  void stop() noexcept;

  e3_data_channel_metrics           metrics() const noexcept;
  std::vector<e3_data_channel_peer> peers() const;

private:
  struct implementation;
  explicit e3_data_channel(std::unique_ptr<implementation> state_);
  std::unique_ptr<implementation> state;
};

} // namespace ocudu::dapp::e3
