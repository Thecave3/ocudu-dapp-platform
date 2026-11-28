// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/data_channel.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/support/io/unique_fd.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

using clock_type = std::chrono::steady_clock;
using token_type = std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES>;

/// Messages that may wait for one peer. A dApp holds few regions; a longer queue is a peer that does not read.
constexpr std::size_t maximum_pending_messages = 256;
/// Pause of the listening socket after the process ran out of descriptors.
constexpr std::chrono::milliseconds accept_pause{100};

/// One packet that waits for a peer.
struct outbound_message {
  std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_MAXIMUM_PACKET_BYTES> bytes{};
  std::size_t                                                     size{};
  /// Region whose descriptor travels with the packet.
  std::shared_ptr<const e3_shared_region> region;
};

outbound_message make_message(uint8_t type, const void* body, std::size_t body_bytes, const std::string& name = {})
{
  outbound_message             message;
  ocudu_e3_data_channel_header header{};
  header.magic      = OCUDU_E3_DATA_CHANNEL_MAGIC;
  header.version    = OCUDU_E3_DATA_CHANNEL_VERSION;
  header.type       = type;
  header.body_bytes = static_cast<uint16_t>(body_bytes + name.size());
  std::memcpy(message.bytes.data(), &header, sizeof(header));
  std::memcpy(message.bytes.data() + sizeof(header), body, body_bytes);
  std::memcpy(message.bytes.data() + sizeof(header) + body_bytes, name.data(), name.size());
  message.size = sizeof(header) + body_bytes + name.size();
  return message;
}

outbound_message make_bye(uint8_t reason)
{
  ocudu_e3_data_channel_bye body{};
  body.reason = reason;
  return make_message(OCUDU_E3_DATA_CHANNEL_BYE, &body, sizeof(body));
}

outbound_message make_region(std::shared_ptr<const e3_shared_region> region)
{
  const auto                   descriptor = region->descriptor();
  ocudu_e3_data_channel_region body{};
  body.region_bytes     = descriptor.region_bytes;
  body.row_bytes        = descriptor.row_bytes;
  body.header_bytes     = descriptor.header_bytes;
  body.row_header_bytes = 64;
  body.nof_rows         = descriptor.nof_rows;
  body.layout_version   = descriptor.layout_version;
  body.name_bytes       = static_cast<uint8_t>(region->name().size());
  auto message          = make_message(OCUDU_E3_DATA_CHANNEL_REGION, &body, sizeof(body), region->name());
  message.region        = std::move(region);
  return message;
}

/// Compares two tokens in a time that does not depend on where they differ.
bool same_token(const token_type& left, const uint8_t* right) noexcept
{
  volatile uint8_t difference = 0;
  for (std::size_t index = 0; index != left.size(); ++index) {
    difference = difference | static_cast<uint8_t>(left[index] ^ right[index]);
  }
  return difference == 0;
}

bool random_token(token_type& token) noexcept
{
  std::size_t filled = 0;
  while (filled != token.size()) {
    const ssize_t got = ::getrandom(token.data() + filled, token.size() - filled, 0);
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    filled += static_cast<std::size_t>(got);
  }
  return true;
}

/// Session of one dApp, from its setup to the end of its association.
struct peer_state {
  uint16_t dapp_id{};
  /// Token that admits the next connection of the dApp.
  std::optional<token_type> token;
  /// End of the validity of the token. Absent for the token of a resumption.
  std::optional<clock_type::time_point> token_expiry;
  /// User that the connection of the dApp must run as, beyond the rule of the channel.
  std::optional<uid_t> required_uid;
  /// Socket of the authenticated connection, or -1.
  int connection{-1};
  /// Regions granted, in the order of the grants.
  std::vector<std::shared_ptr<const e3_shared_region>> regions;
};

struct connection_state {
  ocudu::unique_fd             socket;
  bool                         authenticated{};
  uint64_t                     association_id{};
  clock_type::time_point       opened;
  ucred                        credentials{};
  std::deque<outbound_message> pending;
  /// Time since which the peer has not taken the first pending message.
  std::optional<clock_type::time_point> blocked_since;
  bool                                  wants_write{};
};

} // namespace

struct e3_data_channel::implementation {
  e3_data_channel_config config;
  std::string            advertised;
  ocudu::unique_fd       listener;
  ocudu::unique_fd       poller;
  /// Device and inode of the socket in the file system, to remove that file and no other.
  std::optional<std::pair<dev_t, ino_t>> bound_file;
  bool                                   listener_armed{};
  clock_type::time_point                 rearm_at;

  std::map<uint64_t, peer_state>  peers;
  std::map<int, connection_state> connections;

  std::atomic<uint64_t> connections_accepted{0};
  std::atomic<uint64_t> connections_authenticated{0};
  std::atomic<uint64_t> tokens_refused{0};
  std::atomic<uint64_t> credentials_refused{0};
  std::atomic<uint64_t> malformed_messages{0};
  std::atomic<uint64_t> timeouts{0};
  std::atomic<uint64_t> connections_refused{0};
  std::atomic<uint64_t> descriptors_exhausted{0};
  std::atomic<uint64_t> regions_sent{0};
  std::atomic<uint64_t> revocations_sent{0};
  std::atomic<uint64_t> send_failures{0};
  std::atomic<uint32_t> live_connections{0};

  /// Copy of the authenticated peers for readers on other threads.
  mutable std::mutex                snapshot_mutex;
  std::vector<e3_data_channel_peer> snapshot;

  void publish_snapshot()
  {
    std::vector<e3_data_channel_peer> current;
    for (const auto& [association_id, peer] : peers) {
      const auto found = connections.find(peer.connection);
      if (peer.connection < 0 || found == connections.end()) {
        continue;
      }
      e3_data_channel_peer item;
      item.association_id = association_id;
      item.dapp_id        = peer.dapp_id;
      item.pid            = found->second.credentials.pid;
      item.uid            = found->second.credentials.uid;
      item.gid            = found->second.credentials.gid;
      item.regions        = static_cast<uint32_t>(peer.regions.size());
      current.push_back(item);
    }
    std::lock_guard<std::mutex> lock(snapshot_mutex);
    snapshot = std::move(current);
  }

  void arm_listener() noexcept
  {
    if (listener_armed || !listener.is_open()) {
      return;
    }
    epoll_event event{};
    event.events   = EPOLLIN;
    event.data.fd  = listener.value();
    listener_armed = ::epoll_ctl(poller.value(), EPOLL_CTL_ADD, listener.value(), &event) == 0;
  }

  void disarm_listener() noexcept
  {
    if (!listener_armed) {
      return;
    }
    ::epoll_ctl(poller.value(), EPOLL_CTL_DEL, listener.value(), nullptr);
    listener_armed = false;
    rearm_at       = clock_type::now() + accept_pause;
  }

  void watch(connection_state& connection, bool write) noexcept
  {
    epoll_event event{};
    event.events  = EPOLLIN | EPOLLRDHUP | (write ? EPOLLOUT : 0U);
    event.data.fd = connection.socket.value();
    ::epoll_ctl(poller.value(), EPOLL_CTL_MOD, connection.socket.value(), &event);
    connection.wants_write = write;
  }

  /// Sends one packet now, or not at all. Returns the result of sendmsg.
  static ssize_t send_now(int socket, const outbound_message& message) noexcept
  {
    iovec  vector{const_cast<uint8_t*>(message.bytes.data()), message.size};
    msghdr header{};
    header.msg_iov    = &vector;
    header.msg_iovlen = 1;
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> control{};
    if (message.region) {
      header.msg_control    = control.data();
      header.msg_controllen = control.size();
      cmsghdr* item         = CMSG_FIRSTHDR(&header);
      item->cmsg_level      = SOL_SOCKET;
      item->cmsg_type       = SCM_RIGHTS;
      item->cmsg_len        = CMSG_LEN(sizeof(int));
      const int descriptor  = message.region->consumer_descriptor();
      std::memcpy(CMSG_DATA(item), &descriptor, sizeof(descriptor));
    }
    ssize_t sent = 0;
    do {
      sent = ::sendmsg(socket, &header, MSG_DONTWAIT | MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    return sent;
  }

  /// Tells a peer why its connection ends, if it takes the packet at once.
  static void say_bye(int socket, uint8_t reason) noexcept
  {
    static_cast<void>(send_now(socket, make_bye(reason)));
    // A socket that is closed with input unread resets the peer, which then loses the packet above. What the peer
    // sent so far is taken off the socket first.
    std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_MAXIMUM_PACKET_BYTES> discarded{};
    for (unsigned round = 0; round != 4; ++round) {
      if (::recv(socket, discarded.data(), discarded.size(), MSG_DONTWAIT) <= 0) {
        break;
      }
    }
  }

  /// Closes a connection. With \p reason the peer is told first, if it takes the packet at once.
  void close_connection(int socket, std::optional<uint8_t> reason = std::nullopt) noexcept
  {
    const auto found = connections.find(socket);
    if (found == connections.end()) {
      return;
    }
    if (reason) {
      say_bye(socket, *reason);
    }
    if (found->second.authenticated) {
      const auto peer = peers.find(found->second.association_id);
      if (peer != peers.end() && peer->second.connection == socket) {
        peer->second.connection = -1;
      }
    }
    ::epoll_ctl(poller.value(), EPOLL_CTL_DEL, socket, nullptr);
    connections.erase(found);
    live_connections.store(static_cast<uint32_t>(connections.size()), std::memory_order_relaxed);
  }

  /// Sends what waits for the peer. Returns false if the connection was closed.
  bool flush(connection_state& connection) noexcept
  {
    const int socket = connection.socket.value();
    while (!connection.pending.empty()) {
      const auto&   message = connection.pending.front();
      const ssize_t sent    = send_now(socket, message);
      if (sent < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          if (!connection.blocked_since) {
            connection.blocked_since = clock_type::now();
          }
          if (!connection.wants_write) {
            watch(connection, true);
          }
          return true;
        }
        send_failures.fetch_add(1, std::memory_order_relaxed);
        close_connection(socket);
        return false;
      }
      const uint8_t type = message.bytes[offsetof(ocudu_e3_data_channel_header, type)];
      if (type == OCUDU_E3_DATA_CHANNEL_REGION) {
        regions_sent.fetch_add(1, std::memory_order_relaxed);
      } else if (type == OCUDU_E3_DATA_CHANNEL_REVOKE) {
        revocations_sent.fetch_add(1, std::memory_order_relaxed);
      }
      connection.pending.pop_front();
    }
    connection.blocked_since.reset();
    if (connection.wants_write) {
      watch(connection, false);
    }
    return true;
  }

  /// Queues a packet for a peer and sends what it takes. Returns false if the connection was closed.
  bool enqueue(connection_state& connection, outbound_message message) noexcept
  {
    try {
      if (connection.pending.size() >= maximum_pending_messages) {
        timeouts.fetch_add(1, std::memory_order_relaxed);
        close_connection(connection.socket.value());
        return false;
      }
      connection.pending.push_back(std::move(message));
    } catch (...) {
      close_connection(connection.socket.value());
      return false;
    }
    return flush(connection);
  }

  void accept_pending() noexcept
  {
    for (unsigned round = 0; round != 16; ++round) {
      ocudu::unique_fd socket(::accept4(listener.value(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
      if (!socket.is_open()) {
        if (errno == EINTR || errno == ECONNABORTED) {
          continue;
        }
        if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
          // The connection stays in the backlog. Without a pause the listening socket would stay readable and the
          // worker would spin on it.
          descriptors_exhausted.fetch_add(1, std::memory_order_relaxed);
          disarm_listener();
        }
        return;
      }
      connections_accepted.fetch_add(1, std::memory_order_relaxed);
      ucred     credentials{};
      socklen_t length = sizeof(credentials);
      if (::getsockopt(socket.value(), SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0 ||
          (config.allowed_uid && credentials.uid != *config.allowed_uid)) {
        credentials_refused.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      const auto pending = static_cast<std::size_t>(std::count_if(
          connections.begin(), connections.end(), [](const auto& item) { return !item.second.authenticated; }));
      // A connection is expected only while a dApp holds a token.
      if (peers.empty() || connections.size() >= config.maximum_connections ||
          pending >= config.maximum_pending_connections) {
        connections_refused.fetch_add(1, std::memory_order_relaxed);
        say_bye(socket.value(), OCUDU_E3_DATA_CHANNEL_BYE_OVERLOADED);
        continue;
      }
      if (config.send_buffer_bytes != 0) {
        const int sndbuf = static_cast<int>(
            std::min<uint32_t>(config.send_buffer_bytes, static_cast<uint32_t>(std::numeric_limits<int>::max())));
        static_cast<void>(::setsockopt(socket.value(), SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)));
      }
      epoll_event event{};
      event.events  = EPOLLIN | EPOLLRDHUP;
      event.data.fd = socket.value();
      if (::epoll_ctl(poller.value(), EPOLL_CTL_ADD, socket.value(), &event) != 0) {
        continue;
      }
      try {
        const int        key = socket.value();
        connection_state connection;
        connection.socket      = std::move(socket);
        connection.opened      = clock_type::now();
        connection.credentials = credentials;
        connections.emplace(key, std::move(connection));
      } catch (...) {
        continue;
      }
      live_connections.store(static_cast<uint32_t>(connections.size()), std::memory_order_relaxed);
    }
  }

  /// Tells the agent that the connection of the dApp of an association was refused.
  void notify_refused(uint64_t association_id, const char* reason) noexcept
  {
    if (config.on_refused) {
      try {
        config.on_refused(association_id, reason);
      } catch (...) {
        // The refusal stands whether or not the agent hears of it.
      }
    }
  }

  void refuse_hello(connection_state& connection) noexcept
  {
    tokens_refused.fetch_add(1, std::memory_order_relaxed);
    ocudu_e3_data_channel_hello_ack body{};
    body.status = OCUDU_E3_DATA_CHANNEL_STATUS_REFUSED;
    static_cast<void>(
        send_now(connection.socket.value(), make_message(OCUDU_E3_DATA_CHANNEL_HELLO_ACK, &body, sizeof(body))));
    close_connection(connection.socket.value());
  }

  void handle_hello(connection_state& connection, const ocudu_e3_data_channel_hello& hello) noexcept
  {
    const auto now   = clock_type::now();
    auto       match = peers.end();
    // Every session is compared, so that the time taken does not tell which token came close.
    for (auto it = peers.begin(); it != peers.end(); ++it) {
      if (it->second.token && same_token(*it->second.token, hello.token) && match == peers.end()) {
        match = it;
      }
    }
    if (match == peers.end()) {
      refuse_hello(connection);
      return;
    }
    const uint64_t association_id = match->first;
    if (hello.reserved != 0 || hello.dapp_identifier != match->second.dapp_id ||
        (match->second.token_expiry && now >= *match->second.token_expiry)) {
      refuse_hello(connection);
      notify_refused(association_id, "data channel token expired or presented for another dApp identifier");
      return;
    }
    if (match->second.required_uid && connection.credentials.uid != *match->second.required_uid) {
      // The token is right and the process is not the one that the role of the dApp names.
      credentials_refused.fetch_add(1, std::memory_order_relaxed);
      tokens_refused.fetch_sub(1, std::memory_order_relaxed);
      refuse_hello(connection);
      notify_refused(association_id, "data channel connection runs as a user that the role of the dApp does not name");
      return;
    }
    auto& peer = match->second;
    // The token is spent whatever happens next.
    peer.token.reset();
    peer.token_expiry.reset();
    token_type resume{};
    if (!random_token(resume)) {
      refuse_hello(connection);
      return;
    }
    if (peer.connection >= 0) {
      // The dApp reconnected before the end of its earlier connection was seen.
      close_connection(peer.connection, OCUDU_E3_DATA_CHANNEL_BYE_SESSION_ENDED);
    }
    peer.token                = resume;
    peer.connection           = connection.socket.value();
    connection.authenticated  = true;
    connection.association_id = match->first;
    connections_authenticated.fetch_add(1, std::memory_order_relaxed);
    ocudu_e3_data_channel_hello_ack body{};
    body.status = OCUDU_E3_DATA_CHANNEL_STATUS_ACCEPTED;
    std::memcpy(body.resume_token, resume.data(), resume.size());
    if (!enqueue(connection, make_message(OCUDU_E3_DATA_CHANNEL_HELLO_ACK, &body, sizeof(body)))) {
      return;
    }
    const int socket = connection.socket.value();
    for (const auto& region : peer.regions) {
      // The connection is looked up again: a failed send closes and removes it.
      const auto found = connections.find(socket);
      if (found == connections.end() || !enqueue(found->second, make_region(region))) {
        return;
      }
    }
  }

  void malformed(connection_state& connection) noexcept
  {
    malformed_messages.fetch_add(1, std::memory_order_relaxed);
    close_connection(connection.socket.value(), OCUDU_E3_DATA_CHANNEL_BYE_PROTOCOL_ERROR);
  }

  void read(int socket) noexcept
  {
    for (unsigned round = 0; round != 4; ++round) {
      const auto found = connections.find(socket);
      if (found == connections.end()) {
        return;
      }
      auto& connection = found->second;
      // No control buffer: descriptors that a peer sends are closed by the kernel and never enter this process.
      std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_MAXIMUM_PACKET_BYTES> packet{};
      const ssize_t size = ::recv(socket, packet.data(), packet.size(), MSG_DONTWAIT | MSG_TRUNC);
      if (size < 0) {
        if (errno == EINTR) {
          continue;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
          close_connection(socket);
        }
        return;
      }
      if (size == 0) {
        close_connection(socket);
        return;
      }
      ocudu_e3_data_channel_header header{};
      if (static_cast<std::size_t>(size) < sizeof(header) || static_cast<std::size_t>(size) > packet.size()) {
        malformed(connection);
        return;
      }
      std::memcpy(&header, packet.data(), sizeof(header));
      if (header.magic != OCUDU_E3_DATA_CHANNEL_MAGIC || header.version != OCUDU_E3_DATA_CHANNEL_VERSION ||
          header.body_bytes != static_cast<std::size_t>(size) - sizeof(header)) {
        malformed(connection);
        return;
      }
      if (header.type == OCUDU_E3_DATA_CHANNEL_BYE && header.body_bytes == sizeof(ocudu_e3_data_channel_bye)) {
        close_connection(socket);
        return;
      }
      if (header.type != OCUDU_E3_DATA_CHANNEL_HELLO || connection.authenticated ||
          header.body_bytes != sizeof(ocudu_e3_data_channel_hello)) {
        malformed(connection);
        return;
      }
      ocudu_e3_data_channel_hello hello{};
      std::memcpy(&hello, packet.data() + sizeof(header), sizeof(hello));
      handle_hello(connection, hello);
    }
  }

  void service() noexcept
  {
    if (!poller.is_open()) {
      return;
    }
    const auto now = clock_type::now();
    if (!listener_armed && now >= rearm_at) {
      arm_listener();
    }
    bool changed = false;
    for (unsigned round = 0; round != 8; ++round) {
      std::array<epoll_event, 32> events{};
      const int ready = ::epoll_wait(poller.value(), events.data(), static_cast<int>(events.size()), 0);
      if (ready <= 0) {
        break;
      }
      changed = true;
      for (int index = 0; index != ready; ++index) {
        const int socket = events[index].data.fd;
        if (socket == listener.value()) {
          accept_pending();
          continue;
        }
        if ((events[index].events & EPOLLIN) != 0) {
          read(socket);
        }
        auto found = connections.find(socket);
        if (found != connections.end() && (events[index].events & EPOLLOUT) != 0) {
          static_cast<void>(flush(found->second));
        }
        found = connections.find(socket);
        if (found != connections.end() && (events[index].events & (EPOLLHUP | EPOLLERR | EPOLLRDHUP)) != 0) {
          close_connection(socket);
        }
      }
    }
    for (auto it = connections.begin(); it != connections.end();) {
      const auto& connection = it->second;
      const int   socket     = it->first;
      ++it;
      if ((!connection.authenticated && now - connection.opened > config.hello_timeout) ||
          (connection.blocked_since && now - *connection.blocked_since > config.send_timeout)) {
        timeouts.fetch_add(1, std::memory_order_relaxed);
        close_connection(socket, OCUDU_E3_DATA_CHANNEL_BYE_TIMEOUT);
        changed = true;
      }
    }
    if (changed) {
      try {
        publish_snapshot();
      } catch (...) {
      }
    }
  }

  void stop() noexcept
  {
    while (!connections.empty()) {
      close_connection(connections.begin()->first, OCUDU_E3_DATA_CHANNEL_BYE_SESSION_ENDED);
    }
    peers.clear();
    if (listener.is_open()) {
      disarm_listener();
      static_cast<void>(listener.close());
    }
    if (bound_file) {
      struct stat info{};
      if (::lstat(config.path.c_str(), &info) == 0 && info.st_dev == bound_file->first &&
          info.st_ino == bound_file->second) {
        ::unlink(config.path.c_str());
      }
      bound_file.reset();
    }
    std::lock_guard<std::mutex> lock(snapshot_mutex);
    snapshot.clear();
  }
};

std::pair<std::unique_ptr<e3_data_channel>, std::string> e3_data_channel::create(e3_data_channel_config config) noexcept
{
  try {
    auto state = std::make_unique<implementation>();
    if (config.path.empty()) {
      token_type suffix{};
      if (!random_token(suffix)) {
        return {nullptr, "no random bytes for the data channel address"};
      }
      static constexpr char digits[] = "0123456789abcdef";
      config.path                    = "@ocudu-e3-data-" + std::to_string(::getpid()) + "-";
      for (std::size_t index = 0; index != 4; ++index) {
        config.path.push_back(digits[suffix[index] >> 4]);
        config.path.push_back(digits[suffix[index] & 0x0f]);
      }
    }
    if (config.maximum_connections == 0 || config.maximum_pending_connections == 0 ||
        config.token_lifetime.count() <= 0 || config.hello_timeout.count() <= 0 || config.send_timeout.count() <= 0) {
      return {nullptr, "invalid data channel bounds"};
    }
    sockaddr_un address{};
    address.sun_family         = AF_UNIX;
    const bool        abstract = config.path.front() == '@';
    const std::size_t len      = config.path.size();
    if (len < 2 || len >= sizeof(address.sun_path) || config.path.find('\0') != std::string::npos) {
      return {nullptr, "data channel path is empty or too long"};
    }
    socklen_t address_bytes = 0;
    if (abstract) {
      std::memcpy(address.sun_path + 1, config.path.data() + 1, len - 1);
      address_bytes = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + len);
    } else {
      std::memcpy(address.sun_path, config.path.data(), len);
      address_bytes = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + len + 1);
      struct stat info{};
      if (::lstat(config.path.c_str(), &info) == 0) {
        if (!S_ISSOCK(info.st_mode)) {
          return {nullptr, "data channel path exists and is not a socket"};
        }
        // A socket file that nobody listens on is what a killed process left: it is replaced. A live one is kept.
        ocudu::unique_fd probe(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
        if (!probe.is_open() ||
            ::connect(probe.value(), reinterpret_cast<const sockaddr*>(&address), address_bytes) == 0 ||
            errno != ECONNREFUSED) {
          return {nullptr, "data channel path is in use"};
        }
        ::unlink(config.path.c_str());
      }
    }
    state->listener = ocudu::unique_fd(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    state->poller   = ocudu::unique_fd(::epoll_create1(EPOLL_CLOEXEC));
    if (!state->listener.is_open() || !state->poller.is_open()) {
      return {nullptr, std::string("cannot create the data channel socket: ") + std::strerror(errno)};
    }
    if (::bind(state->listener.value(), reinterpret_cast<const sockaddr*>(&address), address_bytes) != 0) {
      return {nullptr, std::string("cannot bind the data channel to ") + config.path + ": " + std::strerror(errno)};
    }
    if (!abstract) {
      struct stat info{};
      if (::chmod(config.path.c_str(), config.mode) != 0 || ::lstat(config.path.c_str(), &info) != 0) {
        const std::string detail =
            std::string("cannot set the mode of the data channel socket: ") + std::strerror(errno);
        ::unlink(config.path.c_str());
        return {nullptr, detail};
      }
      state->bound_file = std::make_pair(info.st_dev, info.st_ino);
    }
    state->advertised = config.path;
    state->config     = std::move(config);
    if (::listen(state->listener.value(), 16) != 0) {
      const std::string detail = std::string("cannot listen on the data channel: ") + std::strerror(errno);
      state->stop();
      return {nullptr, detail};
    }
    state->arm_listener();
    if (!state->listener_armed) {
      state->stop();
      return {nullptr, "cannot watch the data channel socket"};
    }
    return {std::unique_ptr<e3_data_channel>(new e3_data_channel(std::move(state))), std::string{}};
  } catch (const std::exception& exception) {
    return {nullptr, exception.what()};
  } catch (...) {
    return {nullptr, "unknown data channel construction failure"};
  }
}

e3_data_channel::e3_data_channel(std::unique_ptr<implementation> state_) : state(std::move(state_)) {}

e3_data_channel::~e3_data_channel()
{
  state->stop();
}

const std::string& e3_data_channel::path() const noexcept
{
  return state->advertised;
}

int e3_data_channel::event_descriptor() const noexcept
{
  return state->poller.value();
}

std::optional<management::identifier>
e3_data_channel::issue_token(uint64_t association_id, uint16_t dapp_id, std::optional<uid_t> required_uid) noexcept
{
  token_type token{};
  if (!state->listener.is_open() || !random_token(token)) {
    return std::nullopt;
  }
  try {
    auto& peer = state->peers[association_id];
    if (peer.connection >= 0) {
      state->close_connection(peer.connection, OCUDU_E3_DATA_CHANNEL_BYE_SESSION_ENDED);
    }
    peer.dapp_id      = dapp_id;
    peer.required_uid = required_uid;
    peer.token        = token;
    peer.token_expiry = clock_type::now() + state->config.token_lifetime;
  } catch (...) {
    return std::nullopt;
  }
  management::identifier result;
  result.bytes = token;
  return result;
}

bool e3_data_channel::connected(uint64_t association_id) const noexcept
{
  const auto found = state->peers.find(association_id);
  return found != state->peers.end() && found->second.connection >= 0;
}

bool e3_data_channel::grant(uint64_t association_id, std::shared_ptr<const e3_shared_region> region) noexcept
{
  const auto found = state->peers.find(association_id);
  if (found == state->peers.end() || found->second.connection < 0 || !region) {
    return false;
  }
  auto&      peer = found->second;
  const auto held = std::find_if(
      peer.regions.begin(), peer.regions.end(), [&region](const auto& item) { return item->name() == region->name(); });
  if (held != peer.regions.end()) {
    return true;
  }
  try {
    peer.regions.push_back(region);
  } catch (...) {
    return false;
  }
  const auto connection = state->connections.find(peer.connection);
  // A connection that closes here leaves the grant in place: the dApp gets the region when it reconnects.
  if (connection != state->connections.end()) {
    static_cast<void>(state->enqueue(connection->second, make_region(std::move(region))));
  }
  try {
    state->publish_snapshot();
  } catch (...) {
  }
  return true;
}

void e3_data_channel::revoke(uint64_t association_id, const std::string& region_name) noexcept
{
  const auto found = state->peers.find(association_id);
  if (found == state->peers.end()) {
    return;
  }
  auto&      peer = found->second;
  const auto held = std::find_if(peer.regions.begin(), peer.regions.end(), [&region_name](const auto& item) {
    return item->name() == region_name;
  });
  if (held == peer.regions.end()) {
    return;
  }
  peer.regions.erase(held);
  const auto connection = state->connections.find(peer.connection);
  if (peer.connection >= 0 && connection != state->connections.end() &&
      region_name.size() <= OCUDU_E3_DATA_CHANNEL_MAXIMUM_NAME_BYTES) {
    ocudu_e3_data_channel_revoke body{};
    body.name_bytes = static_cast<uint8_t>(region_name.size());
    static_cast<void>(state->enqueue(connection->second,
                                     make_message(OCUDU_E3_DATA_CHANNEL_REVOKE, &body, sizeof(body), region_name)));
  }
}

void e3_data_channel::close_peer(uint64_t association_id) noexcept
{
  const auto found = state->peers.find(association_id);
  if (found == state->peers.end()) {
    return;
  }
  if (found->second.connection >= 0) {
    state->close_connection(found->second.connection, OCUDU_E3_DATA_CHANNEL_BYE_SESSION_ENDED);
  }
  state->peers.erase(found);
  try {
    state->publish_snapshot();
  } catch (...) {
  }
}

void e3_data_channel::service() noexcept
{
  state->service();
}

void e3_data_channel::stop() noexcept
{
  state->stop();
}

e3_data_channel_metrics e3_data_channel::metrics() const noexcept
{
  e3_data_channel_metrics result;
  result.connections_accepted      = state->connections_accepted.load(std::memory_order_relaxed);
  result.connections_authenticated = state->connections_authenticated.load(std::memory_order_relaxed);
  result.tokens_refused            = state->tokens_refused.load(std::memory_order_relaxed);
  result.credentials_refused       = state->credentials_refused.load(std::memory_order_relaxed);
  result.malformed_messages        = state->malformed_messages.load(std::memory_order_relaxed);
  result.timeouts                  = state->timeouts.load(std::memory_order_relaxed);
  result.connections_refused       = state->connections_refused.load(std::memory_order_relaxed);
  result.descriptors_exhausted     = state->descriptors_exhausted.load(std::memory_order_relaxed);
  result.regions_sent              = state->regions_sent.load(std::memory_order_relaxed);
  result.revocations_sent          = state->revocations_sent.load(std::memory_order_relaxed);
  result.send_failures             = state->send_failures.load(std::memory_order_relaxed);
  result.live_connections          = state->live_connections.load(std::memory_order_relaxed);
  return result;
}

std::vector<e3_data_channel_peer> e3_data_channel::peers() const
{
  std::lock_guard<std::mutex> lock(state->snapshot_mutex);
  return state->snapshot;
}
