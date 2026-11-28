// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixtures/sanitized_build.h"
#include "fixtures/sctp_support.h"
#include "ocudu/adt/scope_exit.h"
#include "ocudu/dapp/e3/aper_codec.h"
#include "ocudu/dapp/e3/data_channel_client.h"
#include "ocudu/dapp/e3/e3_connection_registry.h"
#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include "ocudu/dapp/e3/e3ap_codec.h"
#include "ocudu/dapp/e3/e3ap_protobuf_codec.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/embedded_agent.h"
#include "ocudu/dapp/e3/management_service.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/dapp/e3/shared_region_layout.h"
#include "ocudu/dapp/e3/telemetry_publisher.h"
#include "ocudu/dapp/runtime/instance_manager.h"
#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/ran_functions/function_counters.h"
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <complex>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <set>
#include <sys/mman.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#ifdef OCUDU_TEST_HAVE_DTLS
#include "dtls_test_client.h"
#endif

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

/// The capabilities the agent grants.
e3ap_capabilities supported_capabilities()
{
  return {e3ap_capability::fragmentation,
          e3ap_capability::by_reference,
          e3ap_capability::data_channel,
          e3ap_capability::subscription_modification};
}

/// What the agent grants of a requested set: a region reaches a dApp over the data channel only, so byReference and
/// dataChannel are granted together or not at all.
e3ap_capabilities granted_of(e3ap_capabilities requested)
{
  auto granted = requested & supported_capabilities();
  if (granted.has(e3ap_capability::by_reference) != granted.has(e3ap_capability::data_channel)) {
    granted.reset(e3ap_capability::by_reference);
    granted.reset(e3ap_capability::data_channel);
  }
  return granted;
}

/// What a test client is: its encoding, and the capability set its setup request states. No set at
/// all is a peer of the root grammar (what an unpatched libe3 0.6 dApp sends).
struct peer_kind {
  const char*                      name;
  bool                             protobuf;
  std::optional<e3ap_capabilities> capabilities;

  bool shared_grammar() const { return capabilities.has_value(); }
};

peer_kind shared_aper()
{
  return {"shared grammar, APER", false, supported_capabilities()};
}
peer_kind shared_protobuf()
{
  return {"shared grammar, Protobuf", true, supported_capabilities()};
}
peer_kind root_aper()
{
  return {"root grammar, APER", false, std::nullopt};
}
peer_kind root_protobuf()
{
  return {"root grammar, Protobuf", true, std::nullopt};
}
/// A shared-grammar peer that states exactly the given capabilities.
peer_kind shared_with_exactly(e3ap_capabilities capabilities, bool protobuf = false)
{
  return {"shared grammar, chosen capabilities", protobuf, capabilities};
}
/// A shared-grammar peer that states the given capabilities, and dataChannel with byReference.
peer_kind shared_with(e3ap_capabilities capabilities, bool protobuf = false)
{
  if (capabilities.has(e3ap_capability::by_reference)) {
    capabilities.set(e3ap_capability::data_channel);
  }
  return shared_with_exactly(capabilities, protobuf);
}
std::vector<peer_kind> every_peer()
{
  return {shared_aper(), root_aper(), shared_protobuf(), root_protobuf()};
}

management::identifier instance_of(uint8_t tag)
{
  management::identifier id;
  id.bytes.fill(tag);
  return id;
}

struct setup_options {
  std::string                           version{e3ap_version_string};
  std::optional<management::identifier> instance;
  bool                                  stamp{true};
  std::string                           name{"test-dapp"};
  /// Connect the data channel that the setup response states.
  bool collect_data_channel{true};
};

/// Minimal blocking E3AP client over a one-to-one SCTP association.
class test_client
{
public:
  explicit test_client(uint16_t port, peer_kind kind_ = shared_aper()) : kind(std::move(kind_))
  {
    descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port   = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    // The receiver of bulk indications must acknowledge every chunk: with the
    // kernel's 200 ms delayed-SACK default the agent's sender stalls on every
    // multi-fragment object. Production clients (python/ocudu_e3/sctp.py) set
    // the same option.
    sctp_sack_info sack{};
    sack.sack_delay = 0;
    sack.sack_freq  = 1;
    ::setsockopt(descriptor, IPPROTO_SCTP, SCTP_DELAYED_SACK, &sack, sizeof(sack));
    // Buffers must be preset before connect(): the receive window is fixed
    // from the receive buffer at association setup, and the 16 KiB default
    // send buffer keeps one chunk in flight.
    const int buffer_bytes = 8 * 1024 * 1024;
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVBUF, &buffer_bytes, sizeof(buffer_bytes));
    ::setsockopt(descriptor, SOL_SOCKET, SO_SNDBUF, &buffer_bytes, sizeof(buffer_bytes));
    connected = descriptor >= 0 && ::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    // Longer than SCTP's initial retransmission timeout (3 s): the first
    // message of a fresh association occasionally arrives only on
    // retransmission (see test_server_config).
    timeval timeout{5, 0};
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  }
#ifdef OCUDU_TEST_HAVE_DTLS
  /// A client over DTLS with the given credentials.
  test_client(uint16_t port, peer_kind kind_, const test_helpers::dtls_client_options& options) : kind(std::move(kind_))
  {
    dtls      = std::make_unique<test_helpers::dtls_test_client>(port, options);
    connected = dtls->ok();
  }
  std::unique_ptr<test_helpers::dtls_test_client> dtls;
#endif
  ~test_client() { disconnect(); }
  test_client(const test_client&)            = delete;
  test_client& operator=(const test_client&) = delete;

  bool ok() const { return connected; }

  /// Connects the data channel of the last setup response with its token.
  std::string collect_data_channel()
  {
    return channel.connect(
        last_setup.data_channel->path, last_setup.data_channel->token.bytes, *last_setup.dapp_identifier);
  }

  /// Returns the mapping of a region that the agent sent on the data channel, or nullptr.
  const e3_region_mapping* region(const std::string& name)
  {
    channel.poll(0);
    return channel.region(name);
  }

  /// Vanishes without a release.
  void disconnect()
  {
    channel.close();
    if (descriptor >= 0) {
      ::close(descriptor);
      descriptor = -1;
    }
  }

  codec_result<std::vector<uint8_t>> encode(const e3ap_pdu& pdu) const
  {
    return kind.protobuf ? e3ap_protobuf_codec::encode(pdu) : e3ap_asn1_codec::encode(pdu);
  }

  bool send_bytes(const std::vector<uint8_t>& bytes)
  {
#ifdef OCUDU_TEST_HAVE_DTLS
    if (dtls) {
      return dtls->send(bytes);
    }
#endif
    return ::send(descriptor, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(bytes.size());
  }

  bool send(const e3ap_pdu& pdu)
  {
    auto encoded = encode(pdu);
    if (!encoded) {
      ADD_FAILURE() << "client cannot encode: " << encoded.detail;
      return false;
    }
    return send_bytes(*encoded.value);
  }

  /// Sends \p message under a fresh PDU identifier and returns that identifier (0 on failure).
  uint32_t post(e3ap_message message)
  {
    e3ap_pdu pdu;
    pdu.id      = next_pdu_id++;
    pdu.message = std::move(message);
    return send(pdu) ? pdu.id : 0;
  }

  /// The next PDU; nothing when the association closed (\ref closed) or stayed silent for 5 s.
  std::optional<e3ap_pdu> receive()
  {
    std::vector<uint8_t> message;
    std::vector<uint8_t> chunk(64 * 1024);
    bool                 from_dtls = false;
#ifdef OCUDU_TEST_HAVE_DTLS
    if (dtls) {
      auto received = dtls->receive();
      if (!received) {
        peer_closed = dtls->peer_closed();
        return std::nullopt;
      }
      message   = std::move(*received);
      from_dtls = true;
    }
#endif
    while (!from_dtls) {
      iovec  vector{chunk.data(), chunk.size()};
      msghdr header{};
      header.msg_iov         = &vector;
      header.msg_iovlen      = 1;
      const ssize_t received = ::recvmsg(descriptor, &header, 0);
      if (received <= 0) {
        peer_closed = received == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
        return std::nullopt;
      }
      if ((header.msg_flags & MSG_NOTIFICATION) != 0) {
        continue;
      }
      message.insert(message.end(), chunk.begin(), chunk.begin() + received);
      if ((header.msg_flags & MSG_EOR) != 0) {
        break;
      }
    }
    auto decoded = kind.protobuf ? e3ap_protobuf_codec::decode(message) : e3ap_asn1_codec::decode(message);
    if (!decoded) {
      ADD_FAILURE() << "client cannot decode: " << decoded.detail;
      return std::nullopt;
    }
    return *decoded.value;
  }

  /// The last \ref receive ended because the agent closed the association.
  bool closed() const { return peer_closed; }

  template <typename T>
  std::optional<T> receive_as()
  {
    while (auto pdu = receive()) {
      if (auto* body = std::get_if<T>(&pdu->message)) {
        last_pdu_id = pdu->id;
        return *body;
      }
    }
    return std::nullopt;
  }

  /// Sends \p message and returns the next message of type \p T.
  template <typename T>
  std::optional<T> request(e3ap_message message)
  {
    last_request_id = post(std::move(message));
    if (last_request_id == 0) {
      return std::nullopt;
    }
    return receive_as<T>();
  }

  /// True when the agent has nothing queued for this peer on the procedure stream: a marker
  /// request (deleting a subscription that cannot exist) is sent and its answer must be the very
  /// next PDU. Proves that an earlier message was not answered without waiting for a timeout.
  bool quiet()
  {
    const uint32_t marker = post(e3ap_subscription_delete{dapp_id == 0 ? uint16_t{1} : dapp_id, 65535});
    auto           next   = receive();
    if (!next) {
      return false;
    }
    const auto* reply = std::get_if<e3ap_subscription_response>(&next->message);
    if (reply == nullptr || reply->request_id != marker) {
      ADD_FAILURE() << "unexpected PDU of alternative " << next->message.index() << " before the marker's answer";
      return false;
    }
    return true;
  }

  /// Reads until the agent closes the association; returns what arrived before that, or nothing
  /// when the association stayed open.
  std::optional<std::vector<e3ap_pdu>> drain_until_closed()
  {
    std::vector<e3ap_pdu> seen;
    while (auto pdu = receive()) {
      seen.push_back(std::move(*pdu));
    }
    if (!peer_closed) {
      return std::nullopt;
    }
    return seen;
  }

  e3ap_setup_request setup_request(const setup_options& options = {}) const
  {
    e3ap_setup_request request;
    request.e3ap_protocol_version = options.version;
    request.dapp_name             = options.name;
    request.dapp_version          = "0.0.1";
    request.vendor                = "OCUDU";
    request.dapp_instance         = options.instance;
    request.capabilities          = kind.capabilities;
    return request;
  }

  /// Sends a setup request and stores the response in \ref last_setup; returns the assigned dApp
  /// identifier when the setup was accepted.
  std::optional<uint16_t> setup(const setup_options& options = {})
  {
    e3ap_pdu pdu;
    pdu.id = next_pdu_id++;
    if (options.stamp) {
      pdu.timestamp_ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
              .count();
    }
    pdu.message = setup_request(options);
    if (!send(pdu)) {
      return std::nullopt;
    }
    auto response = receive_as<e3ap_setup_response>();
    if (!response) {
      return std::nullopt;
    }
    EXPECT_EQ(response->request_id, pdu.id);
    last_setup = *response;
    if (response->response_code != e3ap_response_code::positive || !response->dapp_identifier) {
      return std::nullopt;
    }
    if (options.collect_data_channel && response->data_channel) {
      EXPECT_EQ(collect_data_channel(), "");
    }
    dapp_id = *response->dapp_identifier;
    return response->dapp_identifier;
  }

  /// A request for the PUSCH CRC stream at full rate (the stream default would thin test records).
  e3ap_subscription_request crc_request() const
  {
    e3ap_subscription_request request;
    request.dapp_identifier         = dapp_id;
    request.ran_function_identifier = e3ap_ran_function_telemetry;
    request.telemetry_identifiers   = {telemetry_id_pusch_crc};
    return request;
  }

  /// Sends a subscription procedure message and returns its E3-SubscriptionResponse, which must be
  /// the next PDU on the procedure stream and name the request.
  std::optional<e3ap_subscription_response> subscription_procedure(e3ap_message message)
  {
    auto response = request<e3ap_subscription_response>(std::move(message));
    if (response) {
      EXPECT_EQ(response->request_id, last_request_id);
      EXPECT_EQ(last_pdu_id, last_request_id);
    }
    return response;
  }
  std::optional<e3ap_subscription_response> subscribe(const e3ap_subscription_request& request)
  {
    return subscription_procedure(request);
  }
  std::optional<e3ap_subscription_response> remove(uint16_t subscription_id)
  {
    return subscription_procedure(e3ap_subscription_delete{dapp_id, subscription_id});
  }
  std::optional<e3ap_subscription_response> modify(const e3ap_subscription_modification& modification)
  {
    return subscription_procedure(modification);
  }

  /// One whole indication payload, reassembled when it travels in fragments (one stream only).
  struct object {
    e3ap_indication_message last;
    std::vector<uint8_t>    payload;
    uint32_t                fragments{};
  };
  std::optional<object> receive_object()
  {
    object result;
    while (true) {
      auto indication = receive_as<e3ap_indication_message>();
      if (!indication) {
        return std::nullopt;
      }
      EXPECT_EQ(indication->fragment_index, result.fragments);
      result.payload.insert(result.payload.end(), indication->protocol_data.begin(), indication->protocol_data.end());
      ++result.fragments;
      if (result.fragments >= indication->fragment_count) {
        result.last = std::move(*indication);
        return result;
      }
    }
  }

  peer_kind           kind;
  e3ap_setup_response last_setup;
  /// Data channel of the session, connected at setup when the agent granted it.
  e3_data_channel_client channel;
  uint16_t               dapp_id{};
  uint32_t               last_request_id{};
  /// PDU identifier of the message \ref receive_as returned last.
  uint32_t last_pdu_id{};

private:
  int      descriptor{-1};
  bool     connected{};
  bool     peer_closed{};
  uint32_t next_pdu_id{1};
};

std::unique_ptr<instance_manager> make_manager()
{
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  return std::make_unique<instance_manager>(DAPP_TEST_CATALOG, host, api, 32);
}

std::shared_ptr<portable_data_store> make_store()
{
  portable_data_store_config config;
  config.maximum_subscriptions  = 16;
  config.maximum_retained_bytes = 64 * 1024 * 1024;
  config.maximum_object_bytes   = 4 * 1024 * 1024;
  config.maximum_metadata_bytes = 64 * 1024;
  config.minimum_chunk_bytes    = 4 * 1024;
  config.maximum_chunk_bytes    = 64 * 1024;
  config.minimum_lease_us       = 100'000;
  config.maximum_lease_us       = 10'000'000;
  auto created                  = portable_data_store::create(config);
  EXPECT_TRUE(created.first) << created.second;
  return created.first;
}

e3ap_sctp_server_config test_server_config()
{
  e3ap_sctp_server_config config;
  config.transport.port         = 0;
  config.transport.idle_timeout = std::chrono::seconds(5);
  config.transport.timer_period = std::chrono::milliseconds(2);
  // The production default: a setup request that lands while accept() moves
  // the association off the listener can go unacknowledged in the kernel and
  // arrive only on retransmission, rto_initial (3 s) later; a shorter timeout
  // closes that client before its setup is read.
  config.setup_timeout         = std::chrono::milliseconds(5000);
  config.lease_us              = 2'000'000;
  config.maximum_payload_bytes = 4 * 1024 * 1024;
  return config;
}

struct fixture {
  fixture() :
    manager(make_manager()),
    agent(*manager, 8, 32),
    store(make_store()),
    connections(std::make_shared<e3_connection_registry>()),
    service(agent, store, connections)
  {
    telemetry_publisher_config publisher_config;
    publisher_config.store                          = store;
    publisher_config.pusch_symbols_minimum_interval = std::chrono::microseconds(0);
    publisher_config.pusch_crc_minimum_interval     = std::chrono::microseconds(0);
    auto created                                    = telemetry_publisher::create(publisher_config);
    publisher                                       = created.first;
  }

  std::unique_ptr<instance_manager>       manager;
  embedded_agent                          agent;
  std::shared_ptr<portable_data_store>    store;
  std::shared_ptr<e3_connection_registry> connections;
  management_service                      service;
  std::shared_ptr<telemetry_publisher>    publisher;
};

// The default outlasts SCTP's initial retransmission timeout (3 s): a chunk of
// a fresh or closing association occasionally arrives only on retransmission.
template <typename Predicate>
bool wait_until(Predicate&& ready, std::chrono::milliseconds limit = std::chrono::seconds(5))
{
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (ready()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return ready();
}

/// Publishes one PUSCH CRC record and retries until the store takes it. The store never blocks the
/// (real-time) producer: a publication that meets the agent's poll holding the subscription queue is
/// dropped as busy, which is right for a live stream but would lose a test's only record.
void publish_crc(telemetry_publisher& publisher, const pusch_crc_diagnostic& event)
{
  const uint64_t before = publisher.metrics().published;
  for (int attempt = 0; attempt != 200 && publisher.metrics().published == before; ++attempt) {
    publisher.on_pusch_crc(event);
    if (publisher.metrics().published == before) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  ASSERT_GT(publisher.metrics().published, before) << "the store never accepted the record";
}

/// The APER management request a control action carries.
std::vector<uint8_t> management_bytes(const management_request& request)
{
  auto encoded = aper_codec::encode(request);
  EXPECT_TRUE(encoded) << encoded.detail;
  return encoded ? *encoded.value : std::vector<uint8_t>{};
}

inventory_query inventory_request(uint8_t tag)
{
  inventory_query query;
  query.header.transaction_id.bytes[15] = tag;
  return query;
}

/// A management request the service refuses: no job has this identifier.
job_query failing_request(uint8_t tag)
{
  job_query query;
  query.header.transaction_id.bytes[15] = tag;
  query.action                          = job_query_action::get;
  query.job_id                          = instance_of(0xee);
  return query;
}

e3ap_dapp_control_action management_action(uint16_t dapp_id, const management_request& request, bool request_ack)
{
  e3ap_dapp_control_action action;
  action.dapp_identifier         = dapp_id;
  action.ran_function_identifier = e3ap_ran_function_management;
  action.control_identifier      = e3ap_management_control_request;
  action.action_data             = management_bytes(request);
  action.request_ack             = request_ack;
  return action;
}

/// Subscription data asking for one stream at the given per-stream interval.
std::vector<uint8_t> stream_interval_data(uint16_t telemetry_id, uint32_t interval_ms)
{
  telemetry_subscription_config stream;
  stream.telemetry_id        = telemetry_id;
  stream.minimum_interval_ms = interval_ms;
  telemetry_subscription_data data;
  data.configs.push_back(stream);
  auto encoded = e3ap_codec::encode(data);
  EXPECT_TRUE(encoded) << encoded.detail;
  return encoded ? *encoded.value : std::vector<uint8_t>{};
}

/// True while the dApp holds the region: the agent sent it on the data channel and has not revoked it.
bool region_exists(test_client& peer, const std::string& name)
{
  return peer.region(name) != nullptr;
}

/// Stream catalog whose PUSCH CRC stream has the given default and hard floor.
std::vector<telemetry_stream_record> streams_with_crc(std::optional<uint64_t> default_us,
                                                      std::optional<uint64_t> floor_us)
{
  auto streams = default_telemetry_streams();
  for (auto& stream : streams) {
    if (stream.telemetry_id == telemetry_id_pusch_crc) {
      stream.minimum_interval_us    = default_us;
      stream.hard_floor_interval_us = floor_us;
    }
  }
  return streams;
}

/// Server configuration whose PUSCH CRC stream is unthrottled, so every published record is emitted.
e3ap_sctp_server_config full_rate_config()
{
  auto config    = test_server_config();
  config.streams = streams_with_crc(0, std::nullopt);
  return config;
}

} // namespace

// ---------------------------------------------------------------------------
// Setup: versions, capabilities, encodings
// ---------------------------------------------------------------------------

TEST(dapp_e3ap_sctp_server, accepts_any_version_of_major_one_and_refuses_others_before_allocating_an_id)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port(), kind);
    ASSERT_TRUE(peer.ok());
    // Not "1" and not prefixed by "1.": another major, or text that only resembles one.
    unsigned refused = 0;
    for (const auto* version : {"2.0.0", "0.9.0", "10.0.0", "11", "1x", "1-0-0", "v1.0.0", " 1.0.0"}) {
      SCOPED_TRACE(version);
      setup_options options;
      options.version = version;
      EXPECT_FALSE(peer.setup(options));
      EXPECT_EQ(peer.last_setup.response_code, e3ap_response_code::negative);
      EXPECT_FALSE(peer.last_setup.dapp_identifier);
      EXPECT_EQ(peer.last_setup.cause, e3ap_cause::unsupported_protocol_version);
      EXPECT_FALSE(peer.last_setup.detail.empty());
      EXPECT_FALSE(peer.last_setup.capabilities);
      ++refused;
    }
    EXPECT_EQ(server.server->metrics().setups_completed, 0U);
    EXPECT_EQ(server.server->metrics().setups_rejected, refused);
    // A correction on the same association is allowed, and the refusals consumed no identifier.
    EXPECT_EQ(peer.setup(), std::optional<uint16_t>(1));
    EXPECT_EQ(server.server->metrics().setups_completed, 1U);

    // Every 1.x text is accepted, whatever follows the prefix; the response states the agent's version.
    uint16_t expected_id = 2;
    for (const auto* version : {"1", "1.", "1.0", "1.0.0", "1.0.1", "1.1.0", "1.99.7", "1.invalid"}) {
      SCOPED_TRACE(version);
      test_client   other(server.server->port(), kind);
      setup_options options;
      options.version = version;
      EXPECT_EQ(other.setup(options), std::optional<uint16_t>(expected_id++));
      EXPECT_EQ(other.last_setup.e3ap_protocol_version, std::optional<std::string>("1.0.0"));
    }
  }
}

TEST(dapp_e3ap_sctp_server, grants_the_requested_capabilities_that_the_agent_supports)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config                        = test_server_config();
  config.transport.maximum_associations = 32;
  auto server                           = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server) << server.detail;
  const e3ap_capabilities              every_declared{e3ap_capability::fragmentation,
                                         e3ap_capability::by_reference,
                                         e3ap_capability::radio_time,
                                         e3ap_capability::data_channel,
                                         e3ap_capability::subscription_modification,
                                         e3ap_capability::service_update};
  const std::vector<e3ap_capabilities> requests = {
      e3ap_capabilities{},
      e3ap_capabilities{e3ap_capability::fragmentation},
      e3ap_capabilities{e3ap_capability::by_reference},
      e3ap_capabilities{e3ap_capability::subscription_modification},
      e3ap_capabilities{e3ap_capability::radio_time, e3ap_capability::data_channel, e3ap_capability::service_update},
      e3ap_capabilities{e3ap_capability::by_reference, e3ap_capability::radio_time},
      supported_capabilities(),
      every_declared};
  uint64_t setups = 0;
  for (const bool protobuf : {false, true}) {
    for (const auto requested : requests) {
      SCOPED_TRACE(testing::Message() << (protobuf ? "Protobuf" : "APER") << " requested bits " << requested.to_bits());
      test_client peer(server.server->port(), shared_with_exactly(requested, protobuf));
      ASSERT_TRUE(peer.setup());
      ++setups;
      const auto& response = peer.last_setup;
      // Present even when empty: the agent says that it read the set.
      ASSERT_TRUE(response.capabilities);
      EXPECT_EQ(*response.capabilities, granted_of(requested));
      EXPECT_FALSE(response.capabilities->has(e3ap_capability::radio_time));
      EXPECT_FALSE(response.capabilities->has(e3ap_capability::service_update));
      // The data channel and its token go to the dApp that was granted it, and to no other.
      const bool channel = requested.has(e3ap_capability::by_reference) && requested.has(e3ap_capability::data_channel);
      EXPECT_EQ(response.capabilities->has(e3ap_capability::data_channel), channel);
      EXPECT_EQ(response.capabilities->has(e3ap_capability::by_reference), channel);
      ASSERT_EQ(response.data_channel.has_value(), channel);
      if (channel) {
        EXPECT_EQ(response.data_channel->path.front(), '@');
        EXPECT_FALSE(response.data_channel->token.is_zero());
        EXPECT_TRUE(peer.channel.connected());
      }
      // What the shared grammar adds to the setup response.
      EXPECT_TRUE(response.ran_instance);
      ASSERT_EQ(response.ran_functions.size(), 2U);
      EXPECT_EQ(response.ran_functions[0].ran_function_name, "E3SM-OCUDU-PHY-DATA");
      EXPECT_EQ(response.ran_functions[0].ran_function_version, "1.0.0");
      EXPECT_EQ(response.ran_functions[1].ran_function_name, "E3SM-DAPP-MGMT");
      // The fragment bounds are stated to a peer that takes fragments.
      const bool fragmentation = requested.has(e3ap_capability::fragmentation);
      EXPECT_EQ(response.maximum_fragment_bytes.has_value(), fragmentation);
      EXPECT_EQ(response.maximum_payload_bytes.has_value(), fragmentation);
      if (fragmentation) {
        EXPECT_EQ(response.maximum_fragment_bytes, std::optional<uint32_t>(e3ap_maximum_fragment_bytes));
        EXPECT_EQ(response.maximum_payload_bytes, std::optional<uint32_t>(config.maximum_payload_bytes));
      }
    }
  }
  EXPECT_EQ(server.server->metrics().setups_completed, setups);
  EXPECT_EQ(server.server->metrics().root_grammar_setups_completed, 0U);
  EXPECT_EQ(server.server->metrics().protobuf_setups_completed, setups / 2);
}

TEST(dapp_e3ap_sctp_server, root_grammar_peer_is_sent_only_what_its_grammar_has)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : {root_aper(), root_protobuf()}) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config());
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port(), kind);
    auto        id = peer.setup();
    ASSERT_TRUE(id);
    const auto& setup = peer.last_setup;
    EXPECT_FALSE(setup.capabilities);
    EXPECT_FALSE(setup.ran_instance);
    EXPECT_FALSE(setup.maximum_payload_bytes);
    EXPECT_FALSE(setup.maximum_fragment_bytes);
    EXPECT_FALSE(setup.data_channel);
    EXPECT_FALSE(setup.cause);
    EXPECT_EQ(setup.ran_identifier, "ocudu-gnb");
    EXPECT_EQ(setup.e3ap_protocol_version, std::optional<std::string>("1.0.0"));
    ASSERT_EQ(setup.ran_functions.size(), 2U);
    for (const auto& function : setup.ran_functions) {
      EXPECT_TRUE(function.ran_function_name.empty());
      EXPECT_TRUE(function.ran_function_version.empty());
      EXPECT_TRUE(function.ran_function_oid.empty());
      EXPECT_FALSE(function.ran_function_data.empty());
    }
    EXPECT_EQ(setup.ran_functions[0].telemetry_identifiers, (std::vector<uint16_t>{1, 2, 3, 4, 5, 8}));
    EXPECT_EQ(setup.ran_functions[1].control_identifiers, std::vector<uint16_t>{1});
    EXPECT_EQ(server.server->metrics().root_grammar_setups_completed, 1U);

    // libe3 0.4 and later read the function and the interval of a subscription response.
    auto granted = peer.subscribe(peer.crc_request());
    ASSERT_TRUE(granted);
    ASSERT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
    EXPECT_EQ(granted->ran_function_identifier, std::optional<uint16_t>(e3ap_ran_function_telemetry));
    EXPECT_EQ(granted->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(0)));
    EXPECT_FALSE(granted->shared_region);

    // An indication names the dApp and the function, nothing else.
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true});
    auto indication = peer.receive_as<e3ap_indication_message>();
    ASSERT_TRUE(indication);
    EXPECT_EQ(indication->dapp_identifier, *id);
    EXPECT_EQ(indication->ran_function_identifier, e3ap_ran_function_telemetry);
    EXPECT_FALSE(indication->subscription_id);
    EXPECT_FALSE(indication->telemetry_identifier);
    EXPECT_FALSE(indication->sequence);
    EXPECT_FALSE(indication->by_reference);
    EXPECT_FALSE(indication->radio_time);
    EXPECT_EQ(indication->fragment_count, 1U);
    EXPECT_EQ(indication->payload_bytes, std::optional<uint32_t>(indication->protocol_data.size()));
    auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
    ASSERT_TRUE(record) << record.detail;
    EXPECT_EQ(record.value->telemetry_id, telemetry_id_pusch_crc);

    // Causes and details are sent: a refusal reads the same for every peer.
    auto request                    = peer.crc_request();
    request.ran_function_identifier = 999;
    auto refused                    = peer.subscribe(request);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refused->cause, e3ap_cause::unsupported_ran_function);
    EXPECT_FALSE(refused->detail.empty());

    // What needs a capability is refused to a peer that stated none.
    request               = peer.crc_request();
    request.delivery_mode = e3ap_delivery_mode::by_reference;
    refused               = peer.subscribe(request);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
    e3ap_subscription_modification modification;
    modification.dapp_identifier = *id;
    modification.subscription_id = *granted->subscription_id;
    modification.periodicity     = std::chrono::microseconds(1000);
    refused                      = peer.modify(modification);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
    EXPECT_EQ(refused->subscription_id, granted->subscription_id);
    EXPECT_EQ(server.server->metrics().subscriptions_modified, 0U);
  }
}

TEST(dapp_e3ap_sctp_server, shared_grammar_peer_without_capabilities_gets_the_additions_that_need_none)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config());
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port(), shared_with(e3ap_capabilities{}, protobuf));
    auto        id = peer.setup();
    ASSERT_TRUE(id);
    EXPECT_EQ(peer.last_setup.capabilities, std::optional<e3ap_capabilities>(e3ap_capabilities{}));
    EXPECT_EQ(server.server->metrics().root_grammar_setups_completed, 0U);
    auto granted = peer.subscribe(peer.crc_request());
    ASSERT_TRUE(granted && granted->subscription_id);
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true});
    auto indication = peer.receive_as<e3ap_indication_message>();
    ASSERT_TRUE(indication);
    EXPECT_EQ(indication->subscription_id, granted->subscription_id);
    EXPECT_EQ(indication->telemetry_identifier, std::optional<uint16_t>(telemetry_id_pusch_crc));
    ASSERT_TRUE(indication->sequence);
    auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
    ASSERT_TRUE(record) << record.detail;
    // The number of the indication in its stream. The record carries the number that the producer gave the object.
    EXPECT_EQ(*indication->sequence, 1U);
    EXPECT_GE(record.value->sequence, 1U);
  }
}

TEST(dapp_e3ap_sctp_server, refused_setup_does_not_bind_the_encoding)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf_first : {false, true}) {
    SCOPED_TRACE(protobuf_first);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
    ASSERT_TRUE(server);
    test_client first(server.server->port(), shared_with(supported_capabilities(), protobuf_first));
    ASSERT_TRUE(first.ok());
    setup_options wrong;
    wrong.version = "2.0.0";
    EXPECT_FALSE(first.setup(wrong));
    EXPECT_EQ(first.last_setup.cause, e3ap_cause::unsupported_protocol_version);

    // The same association retries in the other encoding and is answered in it.
    e3ap_pdu pdu;
    pdu.id       = 2;
    pdu.message  = first.setup_request();
    auto encoded = protobuf_first ? e3ap_asn1_codec::encode(pdu) : e3ap_protobuf_codec::encode(pdu);
    ASSERT_TRUE(encoded) << encoded.detail;
    ASSERT_TRUE(first.send_bytes(*encoded.value));
    first.kind.protobuf = !protobuf_first;
    auto response       = first.receive_as<e3ap_setup_response>();
    ASSERT_TRUE(response && response->dapp_identifier);
    EXPECT_EQ(response->response_code, e3ap_response_code::positive);
    EXPECT_EQ(response->request_id, 2U);
    EXPECT_EQ(*response->dapp_identifier, 1U);
    first.dapp_id = *response->dapp_identifier;
    EXPECT_EQ(server.server->metrics().setups_rejected, 1U);
    EXPECT_EQ(server.server->metrics().setups_completed, 1U);
    EXPECT_EQ(server.server->metrics().protobuf_setups_completed, protobuf_first ? 0U : 1U);
    // The association now speaks the encoding of the accepted setup.
    auto granted = first.subscribe(first.crc_request());
    ASSERT_TRUE(granted);
    EXPECT_EQ(granted->response_code, e3ap_response_code::positive);
    EXPECT_EQ(server.server->metrics().protocol_errors, 0U);
  }
}

TEST(dapp_e3ap_sctp_server, protobuf_peer_is_not_served_when_the_encoding_is_disabled)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config       = test_server_config();
  config.protobuf      = false;
  config.setup_timeout = std::chrono::milliseconds(100);
  auto server          = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  test_client protobuf(server.server->port(), shared_protobuf());
  ASSERT_TRUE(protobuf.ok());
  e3ap_pdu pdu;
  pdu.message = protobuf.setup_request();
  ASSERT_TRUE(protobuf.send(pdu));
  // Whatever the bytes read as in APER, they are not a setup: no identifier is assigned, and the
  // association is closed (at the latest when the time for its setup is over).
  protobuf.kind.protobuf = false;
  auto seen              = protobuf.drain_until_closed();
  ASSERT_TRUE(seen) << "the association stayed open";
  for (const auto& answer : *seen) {
    EXPECT_FALSE(std::holds_alternative<e3ap_setup_response>(answer.message) &&
                 std::get<e3ap_setup_response>(answer.message).response_code == e3ap_response_code::positive);
  }
  EXPECT_EQ(server.server->metrics().setups_completed, 0U);
  test_client aper(server.server->port(), shared_aper());
  EXPECT_EQ(aper.setup(), std::optional<uint16_t>(1));
  EXPECT_EQ(server.server->metrics().protobuf_setups_completed, 0U);
}

TEST(dapp_e3ap_sctp_server, completes_setup_and_advertises_ran_functions)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;
  ASSERT_NE(server.server->port(), 0U);

  test_client client(server.server->port());
  ASSERT_TRUE(client.ok());
  auto dapp_id = client.setup();
  ASSERT_TRUE(dapp_id);
  EXPECT_EQ(client.last_setup.ran_identifier, "ocudu-gnb");
  ASSERT_EQ(client.last_setup.ran_functions.size(), 2U);
  const auto& telemetry = client.last_setup.ran_functions[0];
  EXPECT_EQ(telemetry.ran_function_identifier, e3ap_ran_function_telemetry);
  EXPECT_EQ(telemetry.telemetry_identifiers.size(), 6U);
  EXPECT_TRUE(telemetry.control_identifiers.empty());
  auto catalog = e3ap_codec::decode_telemetry_function(telemetry.ran_function_data);
  ASSERT_TRUE(catalog) << catalog.detail;
  EXPECT_EQ(catalog.value->streams.size(), 6U);
  const auto& management = client.last_setup.ran_functions[1];
  EXPECT_EQ(management.ran_function_identifier, e3ap_ran_function_management);
  EXPECT_EQ(management.control_identifiers, std::vector<uint16_t>{1});
  EXPECT_TRUE(management.telemetry_identifiers.empty());
  auto management_data = e3ap_codec::decode_management_function(management.ran_function_data);
  ASSERT_TRUE(management_data) << management_data.detail;
  EXPECT_EQ(management_data.value->schema_module, "E3SM-OCUDU-DAPP-MGMT-V1");

  // A second setup on the same association is refused without closing it, and changes nothing.
  EXPECT_FALSE(client.setup());
  EXPECT_EQ(client.last_setup.response_code, e3ap_response_code::negative);
  EXPECT_EQ(client.last_setup.cause, e3ap_cause::setup_already_complete);
  EXPECT_FALSE(client.last_setup.dapp_identifier);
  EXPECT_EQ(server.server->metrics().setups_rejected, 1U);
  client.dapp_id = *dapp_id;
  auto granted   = client.subscribe(client.crc_request());
  ASSERT_TRUE(granted);
  EXPECT_EQ(granted->response_code, e3ap_response_code::positive);
}

TEST(dapp_e3ap_sctp_server, serves_both_encodings_and_both_kinds_of_peer_on_one_port)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;

  // Four peers on one port: each association is bound to an encoding by its setup request.
  std::vector<std::unique_ptr<test_client>> peers;
  for (const auto& kind : every_peer()) {
    peers.push_back(std::make_unique<test_client>(server.server->port(), kind));
    ASSERT_TRUE(peers.back()->ok());
  }
  uint16_t expected_id = 1;
  for (auto& peer : peers) {
    SCOPED_TRACE(peer->kind.name);
    // One identifier pool for every peer.
    EXPECT_EQ(peer->setup(), std::optional<uint16_t>(expected_id++));
    EXPECT_EQ(peer->last_setup.capabilities.has_value(), peer->kind.shared_grammar());
    ASSERT_EQ(peer->last_setup.ran_functions.size(), 2U);
    EXPECT_EQ(peer->last_setup.ran_functions[0].ran_function_data,
              peers.front()->last_setup.ran_functions[0].ran_function_data);
  }
  EXPECT_EQ(server.server->metrics().setups_completed, 4U);
  EXPECT_EQ(server.server->metrics().root_grammar_setups_completed, 2U);
  EXPECT_EQ(server.server->metrics().protobuf_setups_completed, 2U);

  // Every peer subscribes to the CRC stream and is granted the same thing.
  std::vector<uint16_t> subscription_ids;
  for (auto& peer : peers) {
    SCOPED_TRACE(peer->kind.name);
    auto granted = peer->subscribe(peer->crc_request());
    ASSERT_TRUE(granted && granted->subscription_id);
    EXPECT_EQ(granted->response_code, e3ap_response_code::positive);
    EXPECT_EQ(granted->telemetry_identifiers,
              std::optional<std::vector<uint16_t>>(std::vector<uint16_t>{telemetry_id_pusch_crc}));
    EXPECT_EQ(granted->control_identifiers, std::optional<std::vector<uint16_t>>(std::vector<uint16_t>{}));
    subscription_ids.push_back(*granted->subscription_id);
  }
  ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_crc, 0x4602));
  // Four subscribers: a record one of them meets busy is lost to it alone, so publish a short burst.
  for (int burst = 0; burst != 8; ++burst) {
    publish_crc(*f.publisher, {0x4602, slot_point{1, 21, 3}, true});
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
  }
  for (std::size_t index = 0; index != peers.size(); ++index) {
    SCOPED_TRACE(peers[index]->kind.name);
    auto indication = peers[index]->receive_as<e3ap_indication_message>();
    ASSERT_TRUE(indication);
    auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
    ASSERT_TRUE(record) << record.detail;
    EXPECT_EQ(record.value->telemetry_id, telemetry_id_pusch_crc);
    EXPECT_TRUE(std::get<pusch_crc_record>(record.value->object).crc_ok);
    if (peers[index]->kind.shared_grammar()) {
      EXPECT_EQ(indication->subscription_id, std::optional<uint16_t>(subscription_ids[index]));
    } else {
      EXPECT_FALSE(indication->subscription_id);
    }
  }
  // Stop the stream before the procedures below, whose answers are read in order.
  for (std::size_t index = 0; index != peers.size(); ++index) {
    SCOPED_TRACE(peers[index]->kind.name);
    auto removed = peers[index]->remove(subscription_ids[index]);
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->response_code, e3ap_response_code::positive);
  }

  // A management control that asks for its answer gets one E3-ControlResponse, whoever asks.
  uint8_t tag = 0x40;
  for (auto& peer : peers) {
    SCOPED_TRACE(peer->kind.name);
    auto outcome =
        peer->request<e3ap_control_response>(management_action(peer->dapp_id, inventory_request(++tag), true));
    ASSERT_TRUE(outcome);
    EXPECT_EQ(outcome->request_id, peer->last_request_id);
    EXPECT_EQ(outcome->response_code, e3ap_response_code::positive) << outcome->detail;
    auto response = aper_codec::decode_response(outcome->control_outcome);
    ASSERT_TRUE(response) << response.detail;
    EXPECT_EQ(response.value->transaction_id.bytes[15], tag);
  }
  // A report from each peer reaches the agent.
  uint32_t sequence = 77;
  for (auto& peer : peers) {
    e3ap_dapp_report report;
    report.dapp_identifier         = peer->dapp_id;
    report.ran_function_identifier = e3ap_ran_function_telemetry;
    report.report_data             = {0x01};
    report.sequence_identifier     = sequence++;
    ASSERT_NE(peer->post(report), 0U);
  }
  EXPECT_TRUE(wait_until([&] { return server.server->metrics().reports_received == 4; }));
  EXPECT_EQ(server.server->metrics().protocol_errors, 0U);
}

TEST(dapp_e3ap_sctp_server, closes_associations_that_never_complete_setup_or_speak_garbage)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config       = test_server_config();
  config.setup_timeout = std::chrono::milliseconds(100);
  auto server          = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server) << server.detail;
  {
    // Never set up: closed without a release, which is only for dApps that have an identifier.
    test_client idle(server.server->port());
    ASSERT_TRUE(idle.ok());
    auto seen = idle.drain_until_closed();
    ASSERT_TRUE(seen);
    EXPECT_TRUE(seen->empty());
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().transport.closed_associations == 1; }));
    EXPECT_EQ(server.server->metrics().releases_sent, 0U);
  }
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    const uint64_t errors_before = server.server->metrics().protocol_errors;
    test_client    noisy(server.server->port(), kind);
    ASSERT_TRUE(noisy.ok());
    ASSERT_TRUE(noisy.setup());
    // Anything that does not decode as an E3-PDU is refused once, in the peer's encoding, and the
    // association closes.
    ASSERT_TRUE(noisy.send_bytes({0xde, 0xad, 0xbe, 0xef}));
    auto seen = noisy.drain_until_closed();
    ASSERT_TRUE(seen) << "the association stayed open";
    ASSERT_EQ(seen->size(), 1U);
    const auto* refusal = std::get_if<e3ap_message_ack>(&seen->front().message);
    ASSERT_NE(refusal, nullptr);
    EXPECT_EQ(refusal->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refusal->cause, e3ap_cause::protocol_error);
    EXPECT_EQ(server.server->metrics().protocol_errors, errors_before + 1);
  }
  EXPECT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
}

TEST(dapp_e3ap_sctp_server, refuses_messages_a_dapp_must_not_send)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), kind);
    auto        id = peer.setup();
    ASSERT_TRUE(id);
    e3ap_xapp_control_action from_ran;
    from_ran.dapp_identifier         = *id;
    from_ran.ran_function_identifier = e3ap_ran_function_telemetry;
    from_ran.xapp_control_data       = {1};
    from_ran.sequence_identifier     = 5;
    auto refusal                     = peer.request<e3ap_message_ack>(from_ran);
    ASSERT_TRUE(refusal);
    EXPECT_EQ(refusal->request_id, peer.last_request_id);
    EXPECT_EQ(refusal->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refusal->cause, e3ap_cause::protocol_error);
    EXPECT_EQ(server.server->metrics().protocol_errors, 1U);
    // An E3-MessageAck from a dApp (libe3 before 0.5 acknowledged everything) is ignored.
    e3ap_message_ack ack;
    ack.request_id    = 9;
    ack.response_code = e3ap_response_code::positive;
    ASSERT_NE(peer.post(ack), 0U);
    EXPECT_TRUE(peer.quiet());
    EXPECT_EQ(server.server->metrics().protocol_errors, 1U);
    EXPECT_EQ(server.server->metrics().transport.live_associations, 1U);
  }
}

TEST(dapp_e3ap_sctp_server, stamps_outbound_pdus_with_the_realtime_clock)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client client(server.server->port());
  ASSERT_TRUE(client.ok());
  e3ap_pdu pdu;
  pdu.id = 1;
  e3ap_setup_request request;
  request.dapp_name    = "ts-dapp";
  request.dapp_version = "1";
  request.vendor       = "OCUDU";
  pdu.message          = request;
  const auto before =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  pdu.timestamp_ns = before;
  ASSERT_TRUE(client.send(pdu));
  auto reply = client.receive();
  ASSERT_TRUE(reply);
  ASSERT_TRUE(std::holds_alternative<e3ap_setup_response>(reply->message));
  ASSERT_TRUE(reply->timestamp_ns) << "the agent must stamp every PDU to a peer that stamps";
  const auto after =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  EXPECT_GE(*reply->timestamp_ns, before);
  EXPECT_LE(*reply->timestamp_ns, after);

  // A peer built against the pre-timestamp module never stamps its setup and
  // cannot decode the field: the agent must answer it without timestamps.
  test_client legacy(server.server->port());
  ASSERT_TRUE(legacy.ok());
  e3ap_pdu legacy_pdu;
  legacy_pdu.id      = 1;
  legacy_pdu.message = request;
  ASSERT_TRUE(legacy.send(legacy_pdu));
  auto legacy_reply = legacy.receive();
  ASSERT_TRUE(legacy_reply);
  ASSERT_TRUE(std::holds_alternative<e3ap_setup_response>(legacy_reply->message));
  EXPECT_FALSE(legacy_reply->timestamp_ns) << "unstamped peers must get the pre-timestamp wire";
}

// ---------------------------------------------------------------------------
// dApp identifiers and returning dApps
// ---------------------------------------------------------------------------

TEST(dapp_e3ap_sctp_server, hands_out_fresh_identifiers_in_ascending_order_from_one_pool)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server);
  // A peer that stays, so the churn below cannot be handed its identifier.
  test_client resident(server.server->port(), root_protobuf());
  ASSERT_EQ(resident.setup(), std::optional<uint16_t>(1));
  const auto kinds    = every_peer();
  uint16_t   expected = 2;
  for (unsigned iteration = 0; iteration != 105; ++iteration) {
    SCOPED_TRACE(iteration);
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 1; }));
    test_client visitor(server.server->port(), kinds[iteration % kinds.size()]);
    auto        id = visitor.setup();
    // Freed identifiers are not handed out again while never-used ones remain.
    ASSERT_EQ(id, std::optional<uint16_t>(expected++));
    // A caller holding a stale association is refused before anything is queued.
    EXPECT_FALSE(server.server->send_xapp_control_action(*id, 10, {0}, UINT64_MAX));
    ASSERT_TRUE(server.server->send_xapp_control_action(*id, 10, {1, 2, 3}));
    auto action = visitor.receive_as<e3ap_xapp_control_action>();
    ASSERT_TRUE(action);
    EXPECT_EQ(action->dapp_identifier, *id);
    EXPECT_EQ(action->xapp_control_data, (std::vector<uint8_t>{1, 2, 3}));
  }
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 1; }));
  // A control for a dApp that left finds nobody: it is dropped, never delivered to another dApp.
  const uint64_t dropped_before = server.server->metrics().xapp_controls_dropped;
  ASSERT_TRUE(server.server->send_xapp_control_action(50, 10, {9}));
  EXPECT_TRUE(wait_until([&] { return server.server->metrics().xapp_controls_dropped == dropped_before + 1; }));
  ASSERT_TRUE(server.server->send_xapp_control_action(1, 10, {4, 5, 6}));
  auto action = resident.receive_as<e3ap_xapp_control_action>();
  ASSERT_TRUE(action);
  EXPECT_EQ(action->xapp_control_data, (std::vector<uint8_t>{4, 5, 6}));
}

namespace {

/// Takes every identifier of the pool that was never used, releasing each at once. Runs several
/// clients at a time: one association per identifier is what the pool costs.
void exhaust_fresh_identifiers(e3ap_sctp_server& server, uint32_t already_used)
{
  constexpr unsigned    workers = 8;
  std::atomic<uint32_t> remaining{65535U - already_used};
  std::atomic<bool>     failed{false};
  const uint16_t        port = server.port();
  const auto            work = [&] {
    while (!failed.load()) {
      uint32_t left = remaining.load();
      do {
        if (left == 0) {
          return;
        }
      } while (!remaining.compare_exchange_weak(left, left - 1));
      // An association the transport turned away for want of a slot is tried again.
      bool done = false;
      for (unsigned attempt = 0; attempt != 2000 && !done; ++attempt) {
        test_client client(port, root_aper());
        if (!client.ok()) {
          continue;
        }
        e3ap_pdu pdu;
        pdu.message = client.setup_request();
        auto bytes  = client.encode(pdu);
        if (!bytes || !client.send_bytes(*bytes.value)) {
          continue;
        }
        auto reply = client.receive();
        if (!reply) {
          continue;
        }
        const auto* response = std::get_if<e3ap_setup_response>(&reply->message);
        done = response != nullptr && response->response_code == e3ap_response_code::positive;
        if (!done) {
          failed.store(true);
          return;
        }
        e3ap_pdu release;
        release.id      = 2;
        release.message = e3ap_release_message{*response->dapp_identifier};
        auto goodbye    = client.encode(release);
        static_cast<void>(goodbye && client.send_bytes(*goodbye.value));
      }
      if (!done) {
        failed.store(true);
      }
    }
  };
  std::vector<std::thread> threads;
  for (unsigned index = 0; index != workers; ++index) {
    threads.emplace_back(work);
  }
  for (auto& thread : threads) {
    thread.join();
  }
  ASSERT_FALSE(failed.load()) << "a setup was refused before the pool was used up";
  ASSERT_TRUE(wait_until([&] { return server.metrics().transport.live_associations == 0; }));
}

} // namespace

// One association per identifier is what using up the pool costs (65535 of them, a few seconds):
// the two rules that only show afterwards are tested on two agents churned side by side.
TEST(dapp_e3ap_sctp_server, used_up_pool_reuses_the_identifier_freed_longest_ago_once_its_quarantine_is_over)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config                        = test_server_config();
  config.restore_grace                  = std::chrono::seconds(0);
  config.transport.maximum_associations = 64;
  config.identifier_quarantine          = std::chrono::seconds(0);
  auto reusing                          = e3ap_sctp_server::create(&f.service, f.store, config);
  config.identifier_quarantine          = std::chrono::seconds(3600);
  auto quarantining                     = e3ap_sctp_server::create(nullptr, f.store, config);
  ASSERT_TRUE(reusing && quarantining);
  // On the first agent identifiers 1 and 2 are freed in the order 2, 1, before any other.
  {
    test_client first(reusing.server->port());
    test_client second(reusing.server->port());
    ASSERT_EQ(first.setup(), std::optional<uint16_t>(1));
    ASSERT_EQ(second.setup(), std::optional<uint16_t>(2));
    second.disconnect();
    ASSERT_TRUE(wait_until([&] { return reusing.server->metrics().transport.live_associations == 1; }));
    first.disconnect();
    ASSERT_TRUE(wait_until([&] { return reusing.server->metrics().transport.live_associations == 0; }));
  }
  std::thread side([&] { exhaust_fresh_identifiers(*quarantining.server, 0); });
  exhaust_fresh_identifiers(*reusing.server, 2);
  side.join();
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  ASSERT_EQ(reusing.server->metrics().setups_completed, 65535U);
  ASSERT_EQ(quarantining.server->metrics().setups_completed, 65535U);

  // No quarantine: first in, first out by the time of release, not by value.
  test_client a(reusing.server->port());
  test_client b(reusing.server->port());
  EXPECT_EQ(a.setup(), std::optional<uint16_t>(2));
  EXPECT_EQ(b.setup(), std::optional<uint16_t>(1));
  // An identifier in use is not in the queue: the next ones are those the churn freed.
  test_client c(reusing.server->port());
  auto        third = c.setup();
  ASSERT_TRUE(third);
  EXPECT_GT(*third, 2U);
  EXPECT_EQ(reusing.server->metrics().setups_rejected, 0U);

  // An hour of quarantine: every identifier was used and freed moments ago, so none is handed out.
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    test_client late(quarantining.server->port(), kind);
    EXPECT_FALSE(late.setup());
    EXPECT_EQ(late.last_setup.response_code, e3ap_response_code::negative);
    EXPECT_EQ(late.last_setup.cause, e3ap_cause::resource_exhausted);
    EXPECT_FALSE(late.last_setup.dapp_identifier);
  }
  EXPECT_EQ(quarantining.server->metrics().setups_rejected, 4U);
  EXPECT_EQ(quarantining.server->metrics().setups_completed, 65535U);
}

TEST(dapp_e3ap_sctp_server, returning_dapp_instance_takes_up_its_identifiers_within_the_grace)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config(), f.connections);
    ASSERT_TRUE(server);
    setup_options options;
    options.instance = instance_of(0xa1);

    // Another dApp takes identifier 1, so that the instance's identifier is not the first fresh one.
    test_client bystander(server.server->port(), kind);
    ASSERT_EQ(bystander.setup(), std::optional<uint16_t>(1));

    e3ap_subscription_request crc;
    e3ap_subscription_request symbols;
    uint16_t                  crc_id     = 0;
    uint16_t                  symbols_id = 0;
    {
      test_client first(server.server->port(), kind);
      ASSERT_EQ(first.setup(options), std::optional<uint16_t>(2));
      // Subscription 1 is deleted, so the two that are kept are 2 and 3.
      auto scratch                  = first.crc_request();
      scratch.periodicity           = std::chrono::microseconds(123);
      auto scratch_granted          = first.subscribe(scratch);
      crc                           = first.crc_request();
      crc.subscription_time_s       = 300;
      auto crc_granted              = first.subscribe(crc);
      symbols                       = first.crc_request();
      symbols.telemetry_identifiers = {telemetry_id_pusch_symbols};
      auto symbols_granted          = first.subscribe(symbols);
      ASSERT_TRUE(scratch_granted && crc_granted && symbols_granted);
      ASSERT_TRUE(first.remove(*scratch_granted->subscription_id));
      crc_id     = *crc_granted->subscription_id;
      symbols_id = *symbols_granted->subscription_id;
      EXPECT_EQ(crc_id, 2U);
      EXPECT_EQ(symbols_id, 3U);
    } // vanishes without a release
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 1; }));
    // The RAN keeps the identifiers, not the subscriptions.
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
    EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
    // Nobody is behind a parked identifier: a control for it is refused at once.
    EXPECT_FALSE(server.server->send_xapp_control_action(2, 10, {1}));

    // A dApp without the instance, or with another one, gets a fresh identifier.
    test_client   stranger(server.server->port(), kind);
    setup_options other_instance;
    other_instance.instance = instance_of(0xa2);
    ASSERT_EQ(stranger.setup(other_instance), std::optional<uint16_t>(3));
    EXPECT_EQ(server.server->metrics().sessions_restored, 0U);

    test_client back(server.server->port(), kind);
    ASSERT_EQ(back.setup(options), std::optional<uint16_t>(2));
    EXPECT_EQ(server.server->metrics().sessions_restored, 1U);
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U) << "subscriptions are not recreated by the RAN";
    // A request it did not hold must not take an identifier that is kept for one it did.
    auto fresh         = back.crc_request();
    fresh.periodicity  = std::chrono::microseconds(456);
    auto fresh_granted = back.subscribe(fresh);
    ASSERT_TRUE(fresh_granted && fresh_granted->subscription_id);
    EXPECT_EQ(*fresh_granted->subscription_id, 1U);
    // Identical requests get the identifiers they had, in whatever order they come back; the
    // duration is not part of what makes a request the same.
    symbols.dapp_identifier = 2;
    crc.dapp_identifier     = 2;
    crc.subscription_time_s = 600;
    auto symbols_again      = back.subscribe(symbols);
    auto crc_again          = back.subscribe(crc);
    ASSERT_TRUE(symbols_again && crc_again);
    EXPECT_EQ(symbols_again->response_code, e3ap_response_code::positive) << symbols_again->detail;
    EXPECT_EQ(symbols_again->subscription_id, std::optional<uint16_t>(symbols_id));
    EXPECT_EQ(crc_again->subscription_id, std::optional<uint16_t>(crc_id));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 3U);
    EXPECT_EQ(server.server->metrics().subscriptions_repeated, 0U);
    // The next new subscription continues after the restored ones.
    fresh.periodicity = std::chrono::microseconds(789);
    fresh_granted     = back.subscribe(fresh);
    ASSERT_TRUE(fresh_granted && fresh_granted->subscription_id);
    EXPECT_EQ(*fresh_granted->subscription_id, 4U);
    // The restored session is live: the identifier reaches the new association.
    ASSERT_TRUE(server.server->send_xapp_control_action(2, 10, {7}));
    auto action = back.receive_as<e3ap_xapp_control_action>();
    ASSERT_TRUE(action);
    EXPECT_EQ(action->dapp_identifier, 2U);
  }
}

TEST(dapp_e3ap_sctp_server, refused_resubscription_does_not_forfeit_the_identifier_kept_for_it)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config               = test_server_config();
  config.maximum_payload_bytes = 65536;
  config.shared_region_rows    = 1;
  auto server                  = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  setup_options options;
  options.instance = instance_of(0xa7);
  e3ap_subscription_request held;
  {
    test_client first(server.server->port());
    ASSERT_EQ(first.setup(options), std::optional<uint16_t>(1));
    // Subscription 1 is deleted, so the one that is kept is 2.
    auto scratch         = first.crc_request();
    scratch.periodicity  = std::chrono::microseconds(123);
    auto scratch_granted = first.subscribe(scratch);
    ASSERT_TRUE(scratch_granted && scratch_granted->subscription_id);
    held               = first.crc_request();
    held.delivery_mode = e3ap_delivery_mode::by_reference;
    auto granted       = first.subscribe(held);
    ASSERT_TRUE(granted);
    ASSERT_EQ(granted->subscription_id, std::optional<uint16_t>(2));
    ASSERT_TRUE(first.remove(*scratch_granted->subscription_id));
  }
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
  // The dApp returns and asks again before it has collected its data channel: refused.
  test_client back(server.server->port());
  options.collect_data_channel = false;
  ASSERT_EQ(back.setup(options), std::optional<uint16_t>(1));
  auto refused = back.subscribe(held);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  EXPECT_EQ(server.server->metrics().subscriptions_without_data_channel, 1U);
  EXPECT_EQ(server.server->metrics().shared_regions, 0U);
  EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
  // With the channel connected the same request is still the subscription the dApp held.
  ASSERT_EQ(back.collect_data_channel(), "");
  auto granted = back.subscribe(held);
  ASSERT_TRUE(granted);
  EXPECT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
  EXPECT_EQ(granted->subscription_id, std::optional<uint16_t>(2));
}

TEST(dapp_e3ap_sctp_server, parked_identifier_is_freed_when_the_grace_expires)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config       = test_server_config();
  config.restore_grace = std::chrono::seconds(1);
  auto server          = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  setup_options options;
  options.instance = instance_of(0xb1);
  {
    test_client first(server.server->port());
    ASSERT_EQ(first.setup(options), std::optional<uint16_t>(1));
    ASSERT_TRUE(first.subscribe(first.crc_request()));
  }
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
  EXPECT_FALSE(server.server->send_xapp_control_action(1, 10, {1})) << "parked: nobody is behind the identifier";
  // No association is left, so no timer runs: the setup after the grace finds the record expired.
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  test_client back(server.server->port());
  EXPECT_EQ(back.setup(options), std::optional<uint16_t>(2)) << "a fresh identifier, the old one is quarantined";
  EXPECT_EQ(server.server->metrics().sessions_restored, 0U);
  // Nothing of the old session is left: its subscription identifier is not reserved.
  auto granted = back.subscribe(back.crc_request());
  ASSERT_TRUE(granted);
  EXPECT_EQ(granted->subscription_id, std::optional<uint16_t>(1));
}

TEST(dapp_e3ap_sctp_server, nothing_is_parked_when_the_grace_is_zero_or_the_dapp_states_no_instance)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config       = test_server_config();
  config.restore_grace = std::chrono::seconds(0);
  auto server          = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  setup_options options;
  options.instance = instance_of(0xc1);
  {
    test_client first(server.server->port());
    ASSERT_EQ(first.setup(options), std::optional<uint16_t>(1));
  }
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
  EXPECT_TRUE(server.server->send_xapp_control_action(1, 10, {1})) << "the identifier is free, not parked";
  test_client back(server.server->port());
  EXPECT_EQ(back.setup(options), std::optional<uint16_t>(2));
  EXPECT_EQ(server.server->metrics().sessions_restored, 0U);

  fixture g;
  auto    with_grace = e3ap_sctp_server::create(&g.service, g.store, test_server_config());
  ASSERT_TRUE(with_grace);
  {
    test_client anonymous(with_grace.server->port());
    ASSERT_EQ(anonymous.setup(), std::optional<uint16_t>(1));
  }
  ASSERT_TRUE(wait_until([&] { return with_grace.server->metrics().transport.live_associations == 0; }));
  EXPECT_TRUE(with_grace.server->send_xapp_control_action(1, 10, {1}));
  test_client next(with_grace.server->port());
  EXPECT_EQ(next.setup(), std::optional<uint16_t>(2));
  EXPECT_EQ(with_grace.server->metrics().sessions_restored, 0U);
}

TEST(dapp_e3ap_sctp_server, same_instance_on_a_second_association_supersedes_the_live_one)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server);
  setup_options options;
  options.instance = instance_of(0xd1);
  test_client old_link(server.server->port());
  ASSERT_EQ(old_link.setup(options), std::optional<uint16_t>(1));
  auto held = old_link.subscribe(old_link.crc_request());
  ASSERT_TRUE(held && held->subscription_id);

  auto new_link = std::make_unique<test_client>(server.server->port());
  // The old association is still open, so its identifier is not taken over: a fresh one.
  ASSERT_EQ(new_link->setup(options), std::optional<uint16_t>(2));
  EXPECT_EQ(server.server->metrics().sessions_restored, 0U);
  // The stale association is closed by the RAN and its subscription goes with it.
  auto seen = old_link.drain_until_closed();
  ASSERT_TRUE(seen) << "the superseded association stayed open";
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 1; }));
  EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
  EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
  // The new association is untouched, and its own subscription numbering starts over.
  auto granted = new_link->subscribe(new_link->crc_request());
  ASSERT_TRUE(granted);
  EXPECT_EQ(granted->response_code, e3ap_response_code::positive);
  EXPECT_EQ(granted->subscription_id, std::optional<uint16_t>(1));

  // Nothing was parked for the superseded association: when the new one vanishes, the instance
  // returns to the identifier of the new one.
  EXPECT_TRUE(server.server->send_xapp_control_action(1, 10, {1})) << "identifier 1 is free, not parked";
  new_link.reset();
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
  test_client back(server.server->port());
  EXPECT_EQ(back.setup(options), std::optional<uint16_t>(2));
  EXPECT_EQ(server.server->metrics().sessions_restored, 1U);
}

// ---------------------------------------------------------------------------
// Subscriptions
// ---------------------------------------------------------------------------

TEST(dapp_e3ap_sctp_server, periodicity_is_microseconds_and_the_response_states_what_the_ran_applies)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    config = test_server_config();
    config.streams = streams_with_crc(700, 0);
    auto server    = e3ap_sctp_server::create(&f.service, f.store, config);
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), kind);
    ASSERT_TRUE(peer.setup());
    auto request = peer.crc_request();
    using us     = std::chrono::microseconds;
    for (auto interval : {std::optional<us>{},
                          std::optional<us>{us(0)},
                          std::optional<us>{us(1)},
                          std::optional<us>{us(1000)},
                          std::optional<us>{us(60'000'000)}}) {
      request.periodicity = interval;
      auto response       = peer.subscribe(request);
      ASSERT_TRUE(response && response->subscription_id);
      ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
      // Absent: the stream default. Present: the request, in microseconds whatever the peer.
      const uint64_t expected = interval ? static_cast<uint64_t>(interval->count()) : 700;
      EXPECT_EQ(response->periodicity, std::optional<us>(us(expected)));
      EXPECT_EQ(response->ran_function_identifier, std::optional<uint16_t>(e3ap_ran_function_telemetry));
      EXPECT_EQ(f.store->demand(telemetry_stream_pusch_crc).fastest_requested_us, expected);
      auto removed = peer.remove(*response->subscription_id);
      ASSERT_TRUE(removed);
      EXPECT_EQ(removed->response_code, e3ap_response_code::positive);
    }
    // Prove the unit reaches emission filtering, not only the store's demand field: 1000 is 1 ms,
    // so records 20 ms apart are both emitted.
    request.periodicity = us(1000);
    ASSERT_TRUE(peer.subscribe(request));
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true});
    ASSERT_TRUE(peer.receive_as<e3ap_indication_message>());
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 4}, true});
    ASSERT_TRUE(peer.receive_as<e3ap_indication_message>());
    EXPECT_EQ(server.server->metrics().indications_sent, 2U);
    EXPECT_EQ(server.server->metrics().indications_filtered, 0U);
  }
}

TEST(dapp_e3ap_sctp_server, granted_interval_follows_stream_override_then_request_then_default_then_hard_floor)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config = test_server_config();
  config.streams = default_telemetry_streams();
  for (auto& stream : config.streams) {
    if (stream.telemetry_id == telemetry_id_pusch_crc) {
      stream.minimum_interval_us    = 700;
      stream.hard_floor_interval_us = 1500;
    }
    if (stream.telemetry_id == telemetry_id_srs_channel) {
      stream.minimum_interval_us    = 40'000;
      stream.hard_floor_interval_us = std::nullopt;
    }
  }
  auto server = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  using us = std::chrono::microseconds;
  struct scenario {
    const char*             what;
    std::vector<uint16_t>   telemetry;
    std::optional<us>       periodicity;
    std::optional<uint32_t> crc_override_ms;
    uint64_t                granted_us;
    uint64_t                crc_demand_us;
  };
  const std::vector<scenario> scenarios = {
      {"default below the floor is raised to it", {telemetry_id_pusch_crc}, std::nullopt, std::nullopt, 1500, 1500},
      {"request below the floor is raised to it", {telemetry_id_pusch_crc}, us(100), std::nullopt, 1500, 1500},
      {"zero (every event) is raised to the floor", {telemetry_id_pusch_crc}, us(0), std::nullopt, 1500, 1500},
      {"request above the floor is applied", {telemetry_id_pusch_crc}, us(2500), std::nullopt, 2500, 2500},
      {"per-stream override wins over the request", {telemetry_id_pusch_crc}, us(2500), 5, 5000, 5000},
      {"per-stream override below the floor is raised", {telemetry_id_pusch_crc}, us(2500), 1, 1500, 1500},
      {"per-stream override of zero is raised", {telemetry_id_pusch_crc}, std::nullopt, 0, 1500, 1500},
      {"slowest stream describes the subscription",
       {telemetry_id_pusch_crc, telemetry_id_srs_channel},
       std::nullopt,
       std::nullopt,
       40'000,
       1500},
      {"request applies to every stream without an override",
       {telemetry_id_pusch_crc, telemetry_id_srs_channel},
       us(9000),
       3,
       9000,
       3000},
  };
  for (const auto& item : scenarios) {
    SCOPED_TRACE(item.what);
    auto request                  = peer.crc_request();
    request.telemetry_identifiers = item.telemetry;
    request.periodicity           = item.periodicity;
    if (item.crc_override_ms) {
      request.subscription_data = stream_interval_data(telemetry_id_pusch_crc, *item.crc_override_ms);
    }
    auto response = peer.subscribe(request);
    ASSERT_TRUE(response && response->subscription_id);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    EXPECT_EQ(response->periodicity, std::optional<us>(us(item.granted_us)));
    EXPECT_EQ(response->ran_function_identifier, std::optional<uint16_t>(e3ap_ran_function_telemetry));
    EXPECT_EQ(response->telemetry_identifiers, std::optional<std::vector<uint16_t>>(item.telemetry));
    EXPECT_EQ(f.store->demand(telemetry_stream_pusch_crc).fastest_requested_us, item.crc_demand_us);
    ASSERT_TRUE(peer.remove(*response->subscription_id));
  }
  EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
}

TEST(dapp_e3ap_sctp_server, hard_floor_and_millisecond_overrides_survive_store_lease_recovery)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    for (const bool override_stream : {false, true}) {
      SCOPED_TRACE(testing::Message() << kind.name << " override " << override_stream);
      fixture f;
      auto    config = test_server_config();
      config.streams = streams_with_crc(std::nullopt, 1500);
      auto server    = e3ap_sctp_server::create(&f.service, f.store, config);
      ASSERT_TRUE(server);
      test_client peer(server.server->port(), kind);
      ASSERT_TRUE(peer.setup());
      auto request        = peer.crc_request();
      request.periodicity = std::chrono::microseconds(1);
      if (override_stream) {
        telemetry_subscription_config stream;
        stream.telemetry_id        = telemetry_id_pusch_crc;
        stream.minimum_interval_ms = 5;
        stream.cell_id             = 3;
        stream.sample_every_n      = 2;
        stream.drop_policy         = telemetry_drop_policy::drop_newest;
        telemetry_subscription_data data;
        data.configs.push_back(stream);
        auto encoded = e3ap_codec::encode(data);
        ASSERT_TRUE(encoded);
        request.subscription_data = *encoded.value;
      }
      auto granted = peer.subscribe(request);
      ASSERT_TRUE(granted);
      const uint64_t expected_us = override_stream ? 5000 : 1500;
      EXPECT_EQ(granted->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(expected_us)));
      EXPECT_EQ(f.store->demand(telemetry_stream_pusch_crc).fastest_requested_us, expected_us);
      auto before = f.store->subscriptions();
      ASSERT_EQ(before.subscriptions.size(), 1U);
      // Simulate a lost store lease while leaving the protocol subscription valid.
      ASSERT_TRUE(f.store->unsubscribe(before.subscriptions[0].request.subscription_id));
      ASSERT_TRUE(wait_until([&] { return f.store->demand(telemetry_stream_pusch_crc).active == 1; }));
      auto after = f.store->subscriptions();
      ASSERT_EQ(after.subscriptions.size(), 1U);
      const auto& restored = after.subscriptions[0].request;
      EXPECT_EQ(restored.requested_interval_us, expected_us);
      EXPECT_EQ(restored.cell_id, before.subscriptions[0].request.cell_id);
      EXPECT_EQ(restored.sample_every_n, before.subscriptions[0].request.sample_every_n);
      EXPECT_EQ(restored.drop_policy, before.subscriptions[0].request.drop_policy);
    }
  }
}

TEST(dapp_e3ap_sctp_server, subscription_expiry_reclaims_shared_memory_and_admission_budget)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config                        = test_server_config();
  config.maximum_payload_bytes          = 65536;
  config.shared_region_rows             = 1;
  config.maximum_subscriptions_per_dapp = 1;
  auto server                           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  auto request                = peer.crc_request();
  request.subscription_time_s = 1;
  request.delivery_mode       = e3ap_delivery_mode::by_reference;
  auto first                  = peer.subscribe(request);
  ASSERT_TRUE(first && first->shared_region);
  EXPECT_TRUE(region_exists(peer, first->shared_region->region_name));
  const auto* mapping = peer.region(first->shared_region->region_name);
  ASSERT_NE(mapping, nullptr);
  ocudu_e3_shared_region_header_v1 before;
  std::memcpy(&before, mapping->data(), sizeof(before));
  EXPECT_EQ(before.generation % 2, 0U);
  EXPECT_EQ(server.server->metrics().shared_region_bytes, first->shared_region->region_bytes);
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().subscriptions_expired == 1; }));
  // The region is retired before the dApp has even read the revocation: its mapping fails every read from here on.
  ocudu_e3_shared_region_header_v1 after;
  std::memcpy(&after, mapping->data(), sizeof(after));
  EXPECT_EQ(after.generation % 2, 1U);
  EXPECT_EQ(after.write_index, OCUDU_E3_SHARED_REGION_NO_ROW);
  EXPECT_TRUE(wait_until([&] { return !region_exists(peer, first->shared_region->region_name); }));
  EXPECT_EQ(server.server->metrics().shared_regions, 0U);
  EXPECT_EQ(server.server->metrics().shared_region_bytes, 0U);
  EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
  // The same request is a new subscription once the old one has expired: the memory of the region
  // and the limit of one subscription are both free again.
  request.subscription_time_s = 0;
  auto second                 = peer.subscribe(request);
  ASSERT_TRUE(second && second->shared_region);
  EXPECT_EQ(second->response_code, e3ap_response_code::positive);
  EXPECT_NE(second->subscription_id, first->subscription_id);
  EXPECT_NE(second->shared_region->region_name, first->shared_region->region_name);
  EXPECT_EQ(server.server->metrics().subscriptions_repeated, 0U);
}

TEST(dapp_e3ap_sctp_server, finite_subscription_expires_despite_continuous_store_lease_renewal)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    config = full_rate_config();
    // renewed by idle drains many times before the 1 s protocol lifetime
    config.lease_us = 100'000;
    auto server     = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), kind);
    ASSERT_TRUE(peer.setup());
    auto request                = peer.crc_request();
    request.subscription_time_s = 1;
    auto granted                = peer.subscribe(request);
    ASSERT_TRUE(granted && granted->subscription_id);
    // Traffic and store lease renewal must not extend the subscription duration.
    for (unsigned index = 0; index != 3; ++index) {
      publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true});
      ASSERT_TRUE(peer.receive_as<e3ap_indication_message>());
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    EXPECT_EQ(server.server->metrics().subscriptions_expired, 0U);
    ASSERT_TRUE(
        wait_until([&] { return server.server->metrics().subscriptions_expired == 1; }, std::chrono::seconds(3)));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
    EXPECT_EQ(server.server->metrics().subscriptions_removed, 1U);
    EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
    EXPECT_FALSE(f.store->has_active(telemetry_stream_pusch_crc));
    ASSERT_TRUE(wait_until([&] {
      auto records = f.connections->snapshot();
      return records.size() == 1 && records[0].subscriptions.empty();
    }));
    // Deleting an expired subscription is refused like any unknown one, by a subscription response.
    auto response = peer.remove(*granted->subscription_id);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->response_code, e3ap_response_code::negative);
    EXPECT_EQ(response->cause, e3ap_cause::not_found);
    EXPECT_EQ(response->subscription_id, granted->subscription_id);
  }
}

TEST(dapp_e3ap_sctp_server, quiet_subscription_survives_idle_until_expiry_or_peer_disconnect)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (auto duration : {std::optional<uint32_t>{}, std::optional<uint32_t>{0}, std::optional<uint32_t>{1}}) {
    fixture f;
    auto    config                = test_server_config();
    config.transport.idle_timeout = std::chrono::milliseconds(200);
    auto server                   = e3ap_sctp_server::create(&f.service, f.store, config);
    ASSERT_TRUE(server);
    {
      test_client peer(server.server->port());
      auto        id = peer.setup();
      ASSERT_TRUE(id);
      auto request                = peer.crc_request();
      request.subscription_time_s = duration;
      ASSERT_TRUE(peer.subscribe(request));
      std::this_thread::sleep_for(std::chrono::milliseconds(400));
      EXPECT_EQ(server.server->metrics().transport.live_associations, 1U);
      EXPECT_EQ(server.server->metrics().transport.idle_closures, 0U);
      EXPECT_EQ(server.server->metrics().live_subscriptions, 1U);
      EXPECT_EQ(server.server->metrics().releases_sent, 0U);
      if (duration.value_or(0) != 0) {
        // Once its last subscription has expired the association is idle like any other: the RAN
        // says that it ends the session, then closes.
        auto seen = peer.drain_until_closed();
        ASSERT_TRUE(seen);
        ASSERT_EQ(seen->size(), 1U);
        const auto* release = std::get_if<e3ap_release_message>(&seen->front().message);
        ASSERT_NE(release, nullptr);
        EXPECT_EQ(release->dapp_identifier, *id);
        ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
        EXPECT_EQ(server.server->metrics().subscriptions_expired, 1U);
        EXPECT_EQ(server.server->metrics().transport.idle_closures, 1U);
        EXPECT_EQ(server.server->metrics().releases_sent, 1U);
      }
    } // A real disconnect still reclaims an unlimited quiet subscription.
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().live_subscriptions == 0; }));
    EXPECT_FALSE(f.store->has_active(telemetry_stream_pusch_crc));
  }
}

TEST(dapp_e3ap_sctp_server, control_only_subscription_to_the_management_function_has_no_streams)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    config                = test_server_config();
    config.transport.idle_timeout = std::chrono::milliseconds(150);
    auto server                   = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), kind);
    ASSERT_TRUE(peer.setup());
    e3ap_subscription_request request;
    request.dapp_identifier         = peer.dapp_id;
    request.ran_function_identifier = e3ap_ran_function_management;
    request.control_identifiers     = {e3ap_management_control_request};
    auto granted                    = peer.subscribe(request);
    ASSERT_TRUE(granted && granted->subscription_id);
    ASSERT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
    EXPECT_EQ(granted->ran_function_identifier, std::optional<uint16_t>(e3ap_ran_function_management));
    EXPECT_EQ(granted->telemetry_identifiers, std::optional<std::vector<uint16_t>>(std::vector<uint16_t>{}));
    EXPECT_EQ(granted->control_identifiers,
              std::optional<std::vector<uint16_t>>(std::vector<uint16_t>{e3ap_management_control_request}));
    EXPECT_FALSE(granted->periodicity) << "no stream, no interval";
    EXPECT_FALSE(granted->shared_region);
    EXPECT_EQ(server.server->metrics().live_subscriptions, 1U);
    EXPECT_TRUE(f.store->subscriptions().subscriptions.empty()) << "nothing is reserved in the store";
    const auto records = f.connections->snapshot();
    ASSERT_EQ(records.size(), 1U);
    ASSERT_EQ(records[0].subscriptions.size(), 1U);
    EXPECT_EQ(records[0].subscriptions[0].ran_function_id, e3ap_ran_function_management);
    EXPECT_TRUE(records[0].subscriptions[0].telemetry_identifiers.empty());
    // It is a subscription like any other: it keeps the association from being closed as idle.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(server.server->metrics().transport.idle_closures, 0U);
    auto again = peer.subscribe(request);
    ASSERT_TRUE(again);
    EXPECT_EQ(again->subscription_id, granted->subscription_id);
    auto removed = peer.remove(*granted->subscription_id);
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->response_code, e3ap_response_code::positive);
    EXPECT_EQ(removed->ran_function_identifier, std::optional<uint16_t>(e3ap_ran_function_management));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
  }
}

// wineslab/libe3#84, #96 and #100: reject invalid selections for every peer, including a valid
// first stream followed by an invalid one (rollback coverage).
TEST(dapp_e3ap_sctp_server, refuses_invalid_subscriptions_with_a_cause_and_without_leaking_partial_admission)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), kind);
    auto        id = peer.setup();
    ASSERT_TRUE(id);
    const auto valid = peer.crc_request();
    struct scenario {
      const char*                                             what;
      std::function<void(e3ap_subscription_request& request)> change;
      e3ap_cause                                              cause;
    };
    const std::vector<scenario> scenarios = {
        {"unknown RAN function",
         [](auto& request) { request.ran_function_identifier = 999; },
         e3ap_cause::unsupported_ran_function},
        {"neither telemetry nor control",
         [](auto& request) { request.telemetry_identifiers.clear(); },
         e3ap_cause::invalid_request},
        {"unknown telemetry after a valid one",
         [](auto& request) { request.telemetry_identifiers.push_back(999); },
         e3ap_cause::unsupported_identifier},
        {"control the telemetry function does not have",
         [](auto& request) { request.control_identifiers = {e3ap_management_control_request}; },
         e3ap_cause::unsupported_identifier},
        {"telemetry repeated",
         [](auto& request) { request.telemetry_identifiers.push_back(telemetry_id_pusch_crc); },
         e3ap_cause::unsupported_identifier},
        {"another dApp's identifier",
         [&](auto& request) { request.dapp_identifier = *id == 1 ? 2 : 1; },
         e3ap_cause::invalid_request},
        {"telemetry the management function does not have",
         [](auto& request) {
           request.ran_function_identifier = e3ap_ran_function_management;
           request.control_identifiers     = {e3ap_management_control_request};
         },
         e3ap_cause::unsupported_identifier},
        {"unknown control of the management function",
         [](auto& request) {
           request.ran_function_identifier = e3ap_ran_function_management;
           request.telemetry_identifiers.clear();
           request.control_identifiers = {e3ap_management_control_request, 2};
         },
         e3ap_cause::unsupported_identifier},
        {"subscription data for a function that defines none",
         [](auto& request) {
           request.ran_function_identifier = e3ap_ran_function_management;
           request.telemetry_identifiers.clear();
           request.control_identifiers = {e3ap_management_control_request};
           request.subscription_data   = stream_interval_data(telemetry_id_pusch_crc, 1);
         },
         e3ap_cause::invalid_request},
        {"subscription data that does not decode",
         [](auto& request) { request.subscription_data = {0xff, 0xff, 0xff, 0xff}; },
         e3ap_cause::invalid_request},
        {"slot alignment before radioTime is implemented",
         [](auto& request) { request.time_alignment = e3ap_time_alignment{10, 0, std::nullopt}; },
         e3ap_cause::invalid_request},
    };
    for (const auto& item : scenarios) {
      SCOPED_TRACE(item.what);
      auto request = valid;
      item.change(request);
      auto reply = peer.subscribe(request);
      ASSERT_TRUE(reply);
      EXPECT_EQ(reply->response_code, e3ap_response_code::negative);
      EXPECT_FALSE(reply->subscription_id);
      EXPECT_EQ(reply->cause, item.cause);
      EXPECT_FALSE(reply->detail.empty());
      EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
      EXPECT_FALSE(f.store->has_active(telemetry_stream_pusch_crc));
      EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
    }
    EXPECT_EQ(server.server->metrics().subscriptions_created, 0U);
    // Rejection must not poison the association or consume its admission capacity.
    auto accepted = peer.subscribe(valid);
    ASSERT_TRUE(accepted);
    EXPECT_EQ(accepted->response_code, e3ap_response_code::positive);
    EXPECT_TRUE(f.store->has_active(telemetry_stream_pusch_crc));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 1U);
  }
}

TEST(dapp_e3ap_sctp_server, by_reference_delivery_needs_the_capability)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
  ASSERT_TRUE(server);
  test_client without(server.server->port(),
                      shared_with({e3ap_capability::fragmentation, e3ap_capability::subscription_modification}));
  ASSERT_TRUE(without.setup());
  auto request          = without.crc_request();
  request.delivery_mode = e3ap_delivery_mode::by_reference;
  auto refused          = without.subscribe(request);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
  // Asking for in-band delivery explicitly needs nothing.
  request.delivery_mode = e3ap_delivery_mode::in_band;
  auto in_band          = without.subscribe(request);
  ASSERT_TRUE(in_band && in_band->subscription_id);
  EXPECT_EQ(in_band->response_code, e3ap_response_code::positive);
  EXPECT_FALSE(in_band->shared_region);
  // Neither does a modification gain what the setup did not grant.
  e3ap_subscription_modification modification;
  modification.dapp_identifier = without.dapp_id;
  modification.subscription_id = *in_band->subscription_id;
  modification.delivery_mode   = e3ap_delivery_mode::by_reference;
  refused                      = without.modify(modification);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 1U);

  test_client with(server.server->port(), shared_with({e3ap_capability::by_reference}, true));
  ASSERT_TRUE(with.setup());
  request               = with.crc_request();
  request.delivery_mode = e3ap_delivery_mode::by_reference;
  auto granted          = with.subscribe(request);
  ASSERT_TRUE(granted);
  EXPECT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
  EXPECT_TRUE(granted->shared_region);
}

TEST(dapp_e3ap_sctp_server, modification_needs_the_capability)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
    ASSERT_TRUE(server);
    test_client peer(server.server->port(),
                     shared_with({e3ap_capability::fragmentation, e3ap_capability::by_reference}, protobuf));
    ASSERT_TRUE(peer.setup());
    auto request        = peer.crc_request();
    request.periodicity = std::chrono::microseconds(1000);
    auto granted        = peer.subscribe(request);
    ASSERT_TRUE(granted && granted->subscription_id);
    e3ap_subscription_modification modification;
    modification.dapp_identifier = peer.dapp_id;
    modification.subscription_id = *granted->subscription_id;
    modification.periodicity     = std::chrono::microseconds(2000);
    auto refused                 = peer.modify(modification);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
    EXPECT_EQ(refused->subscription_id, granted->subscription_id);
    EXPECT_FALSE(refused->detail.empty());
    EXPECT_EQ(server.server->metrics().subscriptions_modified, 0U);
    EXPECT_EQ(f.store->demand(telemetry_stream_pusch_crc).fastest_requested_us, 1000U);
    // The check comes before the subscription is looked up: an unknown one reads the same.
    modification.subscription_id = 4242;
    refused                      = peer.modify(modification);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  }
}

// wineslab/libe3#88 and #97: asking again for a subscription one holds returns it.
TEST(dapp_e3ap_sctp_server, repeated_request_returns_the_subscription_it_names_even_at_capacity)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    config                        = test_server_config();
    config.maximum_subscriptions_per_dapp = 2;
    auto server                           = e3ap_sctp_server::create(&f.service, f.store, config);
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), kind);
    ASSERT_TRUE(peer.setup());
    auto first_request         = peer.crc_request();
    auto second_request        = peer.crc_request();
    second_request.periodicity = std::chrono::microseconds(2000);
    auto first                 = peer.subscribe(first_request);
    ASSERT_TRUE(first && first->subscription_id);
    ASSERT_EQ(first->response_code, e3ap_response_code::positive);
    // The same request again: the same subscription, described as the first response described it.
    for (unsigned repeat = 0; repeat != 2; ++repeat) {
      auto again = peer.subscribe(first_request);
      ASSERT_TRUE(again);
      EXPECT_EQ(again->response_code, e3ap_response_code::positive);
      EXPECT_EQ(again->subscription_id, first->subscription_id);
      EXPECT_EQ(again->telemetry_identifiers, first->telemetry_identifiers);
      EXPECT_EQ(again->control_identifiers, first->control_identifiers);
      EXPECT_EQ(again->ran_function_identifier, first->ran_function_identifier);
      EXPECT_EQ(again->periodicity, first->periodicity);
    }
    EXPECT_EQ(server.server->metrics().subscriptions_repeated, 2U);
    EXPECT_EQ(server.server->metrics().subscriptions_created, 1U);
    EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 1U);
    auto second = peer.subscribe(second_request);
    ASSERT_TRUE(second && second->subscription_id);
    ASSERT_EQ(second->response_code, e3ap_response_code::positive);
    EXPECT_NE(second->subscription_id, first->subscription_id);
    EXPECT_EQ(second->telemetry_identifiers,
              std::optional<std::vector<uint16_t>>(second_request.telemetry_identifiers));
    EXPECT_EQ(second->control_identifiers, std::optional<std::vector<uint16_t>>(std::vector<uint16_t>{}));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 2U);
    // At the limit: a new request is refused, a held one is still answered with its subscription.
    auto third_request        = peer.crc_request();
    third_request.periodicity = std::chrono::microseconds(3000);
    auto third                = peer.subscribe(third_request);
    ASSERT_TRUE(third);
    EXPECT_EQ(third->response_code, e3ap_response_code::negative);
    EXPECT_FALSE(third->subscription_id);
    EXPECT_EQ(third->cause, e3ap_cause::resource_exhausted);
    auto first_again  = peer.subscribe(first_request);
    auto second_again = peer.subscribe(second_request);
    ASSERT_TRUE(first_again && second_again);
    EXPECT_EQ(first_again->response_code, e3ap_response_code::positive);
    EXPECT_EQ(first_again->subscription_id, first->subscription_id);
    EXPECT_EQ(second_again->subscription_id, second->subscription_id);
    EXPECT_EQ(second_again->periodicity, second->periodicity);
    EXPECT_EQ(server.server->metrics().subscriptions_repeated, 4U);
    EXPECT_EQ(server.server->metrics().live_subscriptions, 2U);
    EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 2U);
    for (auto id : {*first->subscription_id, *second->subscription_id}) {
      auto reply = peer.remove(id);
      ASSERT_TRUE(reply);
      EXPECT_EQ(reply->response_code, e3ap_response_code::positive);
      EXPECT_EQ(reply->subscription_id, std::optional<uint16_t>(id));
    }
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
    EXPECT_FALSE(f.store->has_active(telemetry_stream_pusch_crc));
    // A deleted subscription is not "held": the same request makes a new one.
    auto recreated = peer.subscribe(first_request);
    ASSERT_TRUE(recreated);
    EXPECT_EQ(recreated->response_code, e3ap_response_code::positive);
    EXPECT_NE(recreated->subscription_id, first->subscription_id);
    EXPECT_EQ(server.server->metrics().subscriptions_repeated, 4U);
  }
}

TEST(dapp_e3ap_sctp_server, request_differing_in_any_field_but_the_duration_is_a_new_subscription)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config                        = test_server_config();
  config.maximum_payload_bytes          = 65536;
  config.shared_region_rows             = 1;
  config.maximum_subscriptions_per_dapp = 16;
  auto server                           = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  const auto base    = peer.crc_request();
  auto       granted = peer.subscribe(base);
  ASSERT_TRUE(granted && granted->subscription_id);
  std::set<uint16_t> ids{*granted->subscription_id};

  // The duration is not part of what a subscription is: with or without it, the same one.
  for (auto duration : {std::optional<uint32_t>(0), std::optional<uint32_t>(30), std::optional<uint32_t>(86400)}) {
    auto request                = base;
    request.subscription_time_s = duration;
    auto again                  = peer.subscribe(request);
    ASSERT_TRUE(again);
    EXPECT_EQ(again->response_code, e3ap_response_code::positive);
    EXPECT_EQ(again->subscription_id, granted->subscription_id);
  }
  EXPECT_EQ(server.server->metrics().subscriptions_repeated, 3U);
  EXPECT_EQ(server.server->metrics().subscriptions_expired, 0U);

  struct variation {
    const char*                                             what;
    std::function<void(e3ap_subscription_request& request)> change;
  };
  const std::vector<variation> variations = {
      {"another telemetry list", [](auto& request) { request.telemetry_identifiers = {telemetry_id_srs_channel}; }},
      {"a longer telemetry list",
       [](auto& request) { request.telemetry_identifiers = {telemetry_id_pusch_crc, telemetry_id_srs_channel}; }},
      {"the same telemetry in another order",
       [](auto& request) { request.telemetry_identifiers = {telemetry_id_srs_channel, telemetry_id_pusch_crc}; }},
      {"subscription data", [](auto& request) { request.subscription_data = stream_interval_data(2, 7); }},
      {"other subscription data", [](auto& request) { request.subscription_data = stream_interval_data(2, 8); }},
      {"a periodicity", [](auto& request) { request.periodicity = std::chrono::microseconds(5000); }},
      {"a periodicity of zero", [](auto& request) { request.periodicity = std::chrono::microseconds(0); }},
      {"delivery mode stated", [](auto& request) { request.delivery_mode = e3ap_delivery_mode::in_band; }},
      {"delivery by reference", [](auto& request) { request.delivery_mode = e3ap_delivery_mode::by_reference; }},
      {"a by-reference threshold",
       [](auto& request) {
         request.delivery_mode              = e3ap_delivery_mode::by_reference;
         request.minimum_by_reference_bytes = 4096;
       }},
      {"a by-reference threshold of zero",
       [](auto& request) {
         request.delivery_mode              = e3ap_delivery_mode::by_reference;
         request.minimum_by_reference_bytes = 0;
       }},
  };
  for (const auto& item : variations) {
    SCOPED_TRACE(item.what);
    auto request = base;
    item.change(request);
    auto created = peer.subscribe(request);
    ASSERT_TRUE(created && created->subscription_id);
    ASSERT_EQ(created->response_code, e3ap_response_code::positive) << created->detail;
    EXPECT_TRUE(ids.insert(*created->subscription_id).second) << "took the identifier of another subscription";
    // And each of them is recognised when asked for again.
    auto again = peer.subscribe(request);
    ASSERT_TRUE(again);
    EXPECT_EQ(again->subscription_id, created->subscription_id);
  }
  EXPECT_EQ(server.server->metrics().subscriptions_created, 1U + variations.size());
  EXPECT_EQ(server.server->metrics().live_subscriptions, 1U + variations.size());
  EXPECT_EQ(server.server->metrics().subscriptions_repeated, 3U + variations.size());

  // The control list is part of it too (the management function has the only control).
  e3ap_subscription_request management;
  management.dapp_identifier         = peer.dapp_id;
  management.ran_function_identifier = e3ap_ran_function_management;
  management.control_identifiers     = {e3ap_management_control_request};
  auto control_only                  = peer.subscribe(management);
  ASSERT_TRUE(control_only && control_only->subscription_id);
  EXPECT_TRUE(ids.insert(*control_only->subscription_id).second);
}

TEST(dapp_e3ap_sctp_server, subscription_identifier_of_a_deleted_subscription_never_replaces_a_live_one)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server);
  test_client peer(server.server->port(), root_aper());
  ASSERT_TRUE(peer.setup());
  auto held = peer.subscribe(peer.crc_request());
  ASSERT_TRUE(held && held->subscription_id);
  auto churned        = peer.crc_request();
  churned.periodicity = std::chrono::microseconds(1000);
  std::set<uint16_t> seen{*held->subscription_id};
  for (unsigned iteration = 0; iteration != 105; ++iteration) {
    auto added = peer.subscribe(churned);
    ASSERT_TRUE(added && added->subscription_id);
    ASSERT_EQ(added->response_code, e3ap_response_code::positive);
    EXPECT_TRUE(seen.insert(*added->subscription_id).second) << "identifier handed out twice";
    ASSERT_TRUE(peer.remove(*added->subscription_id));
  }
  EXPECT_EQ(server.server->metrics().live_subscriptions, 1U);
  auto removed = peer.remove(*held->subscription_id);
  ASSERT_TRUE(removed);
  EXPECT_EQ(removed->response_code, e3ap_response_code::positive);
}

TEST(dapp_e3ap_sctp_server, delete_is_always_answered_by_a_subscription_response)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), kind);
    ASSERT_TRUE(peer.ok());
    const auto exchange = [&](uint16_t dapp_id, uint16_t subscription_id) {
      const uint32_t id    = peer.post(e3ap_subscription_delete{dapp_id, subscription_id});
      auto           reply = peer.receive();
      EXPECT_TRUE(reply);
      std::optional<e3ap_subscription_response> response;
      if (reply) {
        EXPECT_EQ(reply->id, id);
        const auto* body = std::get_if<e3ap_subscription_response>(&reply->message);
        EXPECT_NE(body, nullptr) << "a delete was answered by alternative " << reply->message.index();
        if (body != nullptr) {
          EXPECT_EQ(body->request_id, id);
          EXPECT_EQ(body->subscription_id, std::optional<uint16_t>(subscription_id));
          response = *body;
        }
      }
      return response;
    };
    // Before setup: answered in the encoding the peer wrote, although no setup has bound one.
    auto early = exchange(1, 1);
    ASSERT_TRUE(early);
    EXPECT_EQ(early->response_code, e3ap_response_code::negative);
    EXPECT_EQ(early->cause, e3ap_cause::setup_required);
    EXPECT_EQ(early->dapp_identifier, 1U);

    auto id = peer.setup();
    ASSERT_TRUE(id);
    auto granted = peer.subscribe(peer.crc_request());
    ASSERT_TRUE(granted && granted->subscription_id);
    // Naming another dApp: refused, and the subscription stays.
    auto foreign = exchange(static_cast<uint16_t>(*id + 1), *granted->subscription_id);
    ASSERT_TRUE(foreign);
    EXPECT_EQ(foreign->response_code, e3ap_response_code::negative);
    EXPECT_EQ(foreign->cause, e3ap_cause::invalid_request);
    EXPECT_EQ(foreign->dapp_identifier, *id);
    EXPECT_EQ(server.server->metrics().live_subscriptions, 1U);
    // A subscription that does not exist.
    auto unknown = exchange(*id, 4242);
    ASSERT_TRUE(unknown);
    EXPECT_EQ(unknown->response_code, e3ap_response_code::negative);
    EXPECT_EQ(unknown->cause, e3ap_cause::not_found);
    EXPECT_FALSE(unknown->ran_function_identifier);
    // The subscription itself: positive, naming its function.
    auto removed = exchange(*id, *granted->subscription_id);
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->response_code, e3ap_response_code::positive);
    EXPECT_EQ(removed->ran_function_identifier, std::optional<uint16_t>(e3ap_ran_function_telemetry));
    EXPECT_FALSE(removed->cause);
    EXPECT_EQ(removed->dapp_identifier, *id);
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
    EXPECT_EQ(server.server->metrics().subscriptions_removed, 1U);
    EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
    // Deleted twice: not found.
    auto twice = exchange(*id, *granted->subscription_id);
    ASSERT_TRUE(twice);
    EXPECT_EQ(twice->response_code, e3ap_response_code::negative);
    EXPECT_EQ(twice->cause, e3ap_cause::not_found);
    EXPECT_EQ(server.server->metrics().subscriptions_removed, 1U);
  }
}

// ---------------------------------------------------------------------------
// Subscription modification
// ---------------------------------------------------------------------------

TEST(dapp_e3ap_sctp_server, modification_replaces_the_fields_it_carries_and_keeps_the_others)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    fixture f;
    auto    config = test_server_config();
    config.streams = streams_with_crc(700, 0);
    auto server    = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server);
    test_client peer(server.server->port(), protobuf ? shared_protobuf() : shared_aper());
    ASSERT_TRUE(peer.setup());
    using us            = std::chrono::microseconds;
    auto request        = peer.crc_request();
    request.periodicity = us(2000);
    auto granted        = peer.subscribe(request);
    ASSERT_TRUE(granted && granted->subscription_id);
    EXPECT_EQ(granted->periodicity, std::optional<us>(us(2000)));
    const uint16_t subscription_id = *granted->subscription_id;
    const auto     blank           = [&] {
      e3ap_subscription_modification modification;
      modification.dapp_identifier = peer.dapp_id;
      modification.subscription_id = subscription_id;
      return modification;
    };
    uint64_t   modified = 0;
    const auto accepted = [&](const e3ap_subscription_modification& modification) {
      auto response = peer.modify(modification);
      EXPECT_TRUE(response);
      if (response) {
        // Answered like a new subscription's request, under the identifier it had.
        EXPECT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
        EXPECT_EQ(response->subscription_id, std::optional<uint16_t>(subscription_id));
        EXPECT_EQ(response->telemetry_identifiers, granted->telemetry_identifiers);
        EXPECT_EQ(response->control_identifiers, granted->control_identifiers);
        EXPECT_EQ(response->ran_function_identifier, std::optional<uint16_t>(e3ap_ran_function_telemetry));
        ++modified;
        EXPECT_EQ(server.server->metrics().subscriptions_modified, modified);
      }
      // One subscription before, one after: nothing of the old parameters stays in the store.
      EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 1U);
      EXPECT_EQ(f.store->demand(telemetry_stream_pusch_crc).active, 1U);
      EXPECT_EQ(server.server->metrics().live_subscriptions, 1U);
      EXPECT_EQ(server.server->metrics().subscriptions_created, 1U);
      EXPECT_EQ(server.server->metrics().subscriptions_removed, 0U);
      return response;
    };

    // periodicity
    auto modification        = blank();
    modification.periodicity = us(9000);
    auto response            = accepted(modification);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->periodicity, std::optional<us>(us(9000)));
    EXPECT_EQ(f.store->demand(telemetry_stream_pusch_crc).fastest_requested_us, 9000U);
    EXPECT_FALSE(response->shared_region);

    // subscriptionData: a per-stream interval and a cell filter; the periodicity given before stays
    // (and is overridden for this stream by the service-model parameters).
    telemetry_subscription_config stream;
    stream.telemetry_id        = telemetry_id_pusch_crc;
    stream.minimum_interval_ms = 4;
    stream.cell_id             = 7;
    telemetry_subscription_data data;
    data.configs.push_back(stream);
    auto encoded = e3ap_codec::encode(data);
    ASSERT_TRUE(encoded);
    modification                   = blank();
    modification.subscription_data = *encoded.value;
    response                       = accepted(modification);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->periodicity, std::optional<us>(us(4000)));
    auto stored = f.store->subscriptions();
    ASSERT_EQ(stored.subscriptions.size(), 1U);
    EXPECT_EQ(stored.subscriptions[0].request.cell_id, std::optional<uint32_t>(7));
    EXPECT_EQ(stored.subscriptions[0].request.requested_interval_us, 4000U);

    // deliveryMode: a region appears, and the subscription data given before stays.
    modification               = blank();
    modification.delivery_mode = e3ap_delivery_mode::by_reference;
    response                   = accepted(modification);
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->shared_region);
    const std::string region_name = response->shared_region->region_name;
    EXPECT_TRUE(region_exists(peer, region_name));
    EXPECT_EQ(response->periodicity, std::optional<us>(us(4000)));
    stored = f.store->subscriptions();
    ASSERT_EQ(stored.subscriptions.size(), 1U);
    EXPECT_EQ(stored.subscriptions[0].request.cell_id, std::optional<uint32_t>(7));

    // minimumByReferenceBytes: the region is kept, not made again.
    modification                            = blank();
    modification.minimum_by_reference_bytes = 16;
    response                                = accepted(modification);
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->shared_region);
    EXPECT_EQ(response->shared_region->region_name, region_name);
    EXPECT_TRUE(region_exists(peer, region_name));

    // deliveryMode back in band: the region goes.
    modification               = blank();
    modification.delivery_mode = e3ap_delivery_mode::in_band;
    response                   = accepted(modification);
    ASSERT_TRUE(response);
    EXPECT_FALSE(response->shared_region);
    EXPECT_FALSE(region_exists(peer, region_name));

    // Nothing at all: the subscription as it is.
    response = accepted(blank());
    ASSERT_TRUE(response);
    EXPECT_EQ(response->periodicity, std::optional<us>(us(4000)));

    // The request the subscription now stands for is recognised as a repeat; the original is not.
    auto current                       = request;
    current.periodicity                = us(9000);
    current.subscription_data          = *encoded.value;
    current.delivery_mode              = e3ap_delivery_mode::in_band;
    current.minimum_by_reference_bytes = 16;
    auto repeat                        = peer.subscribe(current);
    ASSERT_TRUE(repeat);
    EXPECT_EQ(repeat->subscription_id, std::optional<uint16_t>(subscription_id));
    EXPECT_EQ(server.server->metrics().subscriptions_repeated, 1U);
    auto original = peer.subscribe(request);
    ASSERT_TRUE(original && original->subscription_id);
    EXPECT_NE(*original->subscription_id, subscription_id);
    ASSERT_TRUE(peer.remove(*original->subscription_id));

    // subscriptionTime: the subscription now ends a second from the modification.
    modification                     = blank();
    modification.subscription_time_s = 1;
    const auto modified_at           = std::chrono::steady_clock::now();
    ASSERT_TRUE(peer.modify(modification));
    EXPECT_EQ(server.server->metrics().subscriptions_expired, 0U);
    ASSERT_TRUE(
        wait_until([&] { return server.server->metrics().subscriptions_expired == 1; }, std::chrono::seconds(3)));
    EXPECT_GE(std::chrono::steady_clock::now() - modified_at, std::chrono::milliseconds(950));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
    EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
  }
}

// Reading of "present fields replace, absent stay" for the duration, which the specification does
// not spell out: a modification without subscriptionTime leaves the deadline where it was. It does
// not start the duration again.
TEST(dapp_e3ap_sctp_server, modification_without_a_duration_keeps_the_deadline_of_the_subscription)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  auto request                = peer.crc_request();
  request.subscription_time_s = 2;
  const auto admitted_at      = std::chrono::steady_clock::now();
  auto       granted          = peer.subscribe(request);
  ASSERT_TRUE(granted && granted->subscription_id);
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *granted->subscription_id;
  modification.periodicity     = std::chrono::microseconds(5000);
  auto response                = peer.modify(modification);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  // Due two seconds after admission; a restarted duration would end at 3.5 s.
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().subscriptions_expired == 1; }, std::chrono::seconds(4)));
  const auto lived = std::chrono::steady_clock::now() - admitted_at;
  EXPECT_GE(lived, std::chrono::milliseconds(1950));
  EXPECT_LT(lived, std::chrono::milliseconds(3000));
}

TEST(dapp_e3ap_sctp_server, modification_is_refused_with_a_cause_and_leaves_the_subscription_as_it_was)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config               = test_server_config();
  config.streams               = streams_with_crc(0, std::nullopt);
  config.maximum_payload_bytes = 65536;
  config.shared_region_rows    = 1;
  auto server                  = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.ok());
  using us = std::chrono::microseconds;

  // Before setup.
  e3ap_subscription_modification early;
  early.dapp_identifier = 3;
  early.subscription_id = 9;
  early.periodicity     = us(1);
  auto refused          = peer.modify(early);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::setup_required);
  EXPECT_EQ(refused->subscription_id, std::optional<uint16_t>(9));
  EXPECT_EQ(refused->dapp_identifier, 3U);

  ASSERT_TRUE(peer.setup());
  auto first_request          = peer.crc_request();
  first_request.periodicity   = us(1000);
  first_request.delivery_mode = e3ap_delivery_mode::by_reference;
  auto second_request         = peer.crc_request();
  second_request.periodicity  = us(2000);
  auto first                  = peer.subscribe(first_request);
  auto second                 = peer.subscribe(second_request);
  ASSERT_TRUE(first && first->subscription_id && first->shared_region);
  ASSERT_TRUE(second && second->subscription_id);
  const std::string region_name = first->shared_region->region_name;
  const auto        untouched   = [&] {
    // Both subscriptions answer their own requests with what they were granted.
    auto first_again  = peer.subscribe(first_request);
    auto second_again = peer.subscribe(second_request);
    EXPECT_TRUE(first_again && second_again);
    if (first_again && second_again) {
      EXPECT_EQ(first_again->subscription_id, first->subscription_id);
      EXPECT_EQ(first_again->periodicity, first->periodicity);
      EXPECT_TRUE(first_again->shared_region);
      EXPECT_EQ(second_again->subscription_id, second->subscription_id);
      EXPECT_EQ(second_again->periodicity, second->periodicity);
      EXPECT_FALSE(second_again->shared_region);
    }
    EXPECT_TRUE(region_exists(peer, region_name));
    EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 2U);
    EXPECT_EQ(f.store->demand(telemetry_stream_pusch_crc).fastest_requested_us, 1000U);
    EXPECT_EQ(server.server->metrics().live_subscriptions, 2U);
    EXPECT_EQ(server.server->metrics().subscriptions_modified, 0U);
  };
  const auto of = [&](uint16_t subscription_id) {
    e3ap_subscription_modification modification;
    modification.dapp_identifier = peer.dapp_id;
    modification.subscription_id = subscription_id;
    return modification;
  };

  // Unknown subscription.
  auto modification        = of(4242);
  modification.periodicity = us(5);
  refused                  = peer.modify(modification);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::not_found);
  EXPECT_EQ(refused->subscription_id, std::optional<uint16_t>(4242));
  untouched();

  // Another dApp's identifier.
  modification                 = of(*first->subscription_id);
  modification.dapp_identifier = static_cast<uint16_t>(peer.dapp_id + 1);
  modification.periodicity     = us(5);
  refused                      = peer.modify(modification);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  EXPECT_EQ(refused->dapp_identifier, peer.dapp_id);
  untouched();

  // Parameters that another subscription of the dApp already has.
  modification               = of(*second->subscription_id);
  modification.periodicity   = us(1000);
  modification.delivery_mode = e3ap_delivery_mode::by_reference;
  refused                    = peer.modify(modification);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::duplicate);
  EXPECT_EQ(refused->subscription_id, second->subscription_id);
  untouched();

  // Parameters the function does not take: the by-reference subscription keeps its region.
  modification                   = of(*first->subscription_id);
  modification.subscription_data = {0xff, 0xff, 0xff, 0xff};
  refused                        = peer.modify(modification);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  untouched();
  modification                = of(*first->subscription_id);
  modification.time_alignment = e3ap_time_alignment{10, 0, std::nullopt};
  refused                     = peer.modify(modification);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  untouched();

  // The dApp lost its data channel: the in-band subscription stays in band, and the subscription by reference
  // goes on through the mapping that the dApp holds.
  peer.channel.disconnect();
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().data_channel.live_connections == 0; }));
  modification               = of(*second->subscription_id);
  modification.delivery_mode = e3ap_delivery_mode::by_reference;
  refused                    = peer.modify(modification);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  untouched();
  // It connects again with the token of its last connection and is sent the region it holds once more.
  const auto resume = peer.channel.resume_token();
  ASSERT_EQ(peer.channel.connect(peer.last_setup.data_channel->path, resume, peer.dapp_id), "");
  ASSERT_TRUE(peer.channel.poll(2000));
  untouched();

  // After all the refusals the by-reference subscription still delivers into its region.
  ASSERT_TRUE(peer.remove(*second->subscription_id));
  modification                            = of(*first->subscription_id);
  modification.minimum_by_reference_bytes = 0;
  auto accepted                           = peer.modify(modification);
  ASSERT_TRUE(accepted);
  ASSERT_EQ(accepted->response_code, e3ap_response_code::positive) << accepted->detail;
  ASSERT_TRUE(accepted->shared_region);
  EXPECT_EQ(accepted->shared_region->region_name, region_name);
  publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true});
  auto indication = peer.receive_as<e3ap_indication_message>();
  ASSERT_TRUE(indication);
  ASSERT_TRUE(indication->by_reference);
  EXPECT_EQ(std::get<e3ap_posix_shared_location>(indication->by_reference->location).region_name, region_name);
}

TEST(dapp_e3ap_sctp_server, shared_region_memory_returns_to_zero_across_modifications)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config               = test_server_config();
  config.maximum_payload_bytes = 65536;
  config.shared_region_rows    = 1;
  auto server                  = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  using us           = std::chrono::microseconds;
  auto first_request = peer.crc_request();
  auto first         = peer.subscribe(first_request);
  ASSERT_TRUE(first && first->subscription_id);
  // Tells whether the agent holds no shared memory.
  const auto budget_free = [&] {
    const auto metrics = server.server->metrics();
    EXPECT_EQ(metrics.shared_regions == 0, metrics.shared_region_bytes == 0);
    EXPECT_LE(metrics.shared_regions, 1U);
    return metrics.shared_regions == 0;
  };
  const auto modify = [&](const std::function<void(e3ap_subscription_modification&)>& change) {
    e3ap_subscription_modification modification;
    modification.dapp_identifier = peer.dapp_id;
    modification.subscription_id = *first->subscription_id;
    change(modification);
    auto response = peer.modify(modification);
    EXPECT_TRUE(response);
    if (response) {
      EXPECT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    }
    return response;
  };
  ASSERT_TRUE(budget_free());
  std::string region_name;
  for (unsigned round = 0; round != 4; ++round) {
    SCOPED_TRACE(round);
    // In band to by reference: the budget is taken.
    auto response = modify([](auto& m) { m.delivery_mode = e3ap_delivery_mode::by_reference; });
    ASSERT_TRUE(response && response->shared_region);
    region_name = response->shared_region->region_name;
    EXPECT_TRUE(region_exists(peer, region_name));
    EXPECT_FALSE(budget_free());
    // Changes that keep the region neither take the budget twice nor give it back.
    response = modify([&](auto& m) { m.periodicity = us(1000 + round); });
    ASSERT_TRUE(response && response->shared_region);
    EXPECT_EQ(response->shared_region->region_name, region_name);
    response = modify([&](auto& m) { m.minimum_by_reference_bytes = 64 + round; });
    ASSERT_TRUE(response && response->shared_region);
    EXPECT_EQ(response->shared_region->region_name, region_name);
    EXPECT_TRUE(region_exists(peer, region_name));
    EXPECT_FALSE(budget_free());
    // A refused change neither.
    e3ap_subscription_modification bad;
    bad.dapp_identifier   = peer.dapp_id;
    bad.subscription_id   = *first->subscription_id;
    bad.subscription_data = {0xff, 0xff, 0xff, 0xff};
    auto refused          = peer.modify(bad);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_TRUE(region_exists(peer, region_name));
    EXPECT_FALSE(budget_free());
    // By reference to in band: the region goes and the budget is whole again.
    response = modify([](auto& m) { m.delivery_mode = e3ap_delivery_mode::in_band; });
    ASSERT_TRUE(response);
    EXPECT_FALSE(response->shared_region);
    EXPECT_FALSE(region_exists(peer, region_name));
    EXPECT_TRUE(budget_free());
  }
  // A subscription modified to by reference gives the budget back when it is deleted, and when
  // its dApp vanishes.
  ASSERT_TRUE(modify([](auto& m) { m.delivery_mode = e3ap_delivery_mode::by_reference; }));
  EXPECT_FALSE(budget_free());
  ASSERT_TRUE(peer.remove(*first->subscription_id));
  EXPECT_TRUE(budget_free());
  first = peer.subscribe(first_request);
  ASSERT_TRUE(first && first->subscription_id);
  auto response = modify([](auto& m) { m.delivery_mode = e3ap_delivery_mode::by_reference; });
  ASSERT_TRUE(response && response->shared_region);
  region_name = response->shared_region->region_name;
  peer.disconnect();
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
  EXPECT_TRUE(budget_free());
  EXPECT_EQ(server.server->metrics().data_channel.live_connections, 0U);
  test_client next(server.server->port());
  ASSERT_TRUE(next.setup());
  auto request          = next.crc_request();
  request.delivery_mode = e3ap_delivery_mode::by_reference;
  auto granted          = next.subscribe(request);
  ASSERT_TRUE(granted);
  EXPECT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
  EXPECT_TRUE(f.store->subscriptions().subscriptions.size() == 1U);
}

TEST(dapp_e3ap_sctp_server, modification_delivers_objects_published_before_it_under_the_old_parameters)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config());
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  // RNTI filter: the old parameters let 0x4601 through, the new ones 0x4602.
  const auto filter_for = [](uint16_t rnti) {
    telemetry_subscription_config stream;
    stream.telemetry_id        = telemetry_id_pusch_crc;
    stream.minimum_interval_ms = 0;
    stream.rnti_filter         = {rnti};
    telemetry_subscription_data data;
    data.configs.push_back(stream);
    auto encoded = e3ap_codec::encode(data);
    EXPECT_TRUE(encoded);
    return *encoded.value;
  };
  auto request              = peer.crc_request();
  request.subscription_data = filter_for(0x4601);
  auto granted              = peer.subscribe(request);
  ASSERT_TRUE(granted && granted->subscription_id);
  // Published while the old parameters apply, and still in the store when the modification arrives
  // (the modification is sent in the same instant; whether the agent drained them a tick earlier
  // or drains them while it modifies, they pass the old filter).
  for (uint8_t slot = 0; slot != 4; ++slot) {
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, slot}, true});
  }
  e3ap_subscription_modification modification;
  modification.dapp_identifier   = peer.dapp_id;
  modification.subscription_id   = *granted->subscription_id;
  modification.subscription_data = filter_for(0x4602);
  const uint32_t request_id      = peer.post(modification);
  ASSERT_NE(request_id, 0U);
  // The response is read by its PDU identifier: the indications travel on another SCTP stream.
  std::vector<uint8_t> slots;
  bool                 answered = false;
  while (!answered || slots.size() != 4) {
    auto pdu = peer.receive();
    ASSERT_TRUE(pdu) << "missing " << (answered ? "an object published before the modification" : "the response");
    if (const auto* response = std::get_if<e3ap_subscription_response>(&pdu->message)) {
      EXPECT_EQ(pdu->id, request_id);
      EXPECT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
      answered = true;
    } else if (const auto* indication = std::get_if<e3ap_indication_message>(&pdu->message)) {
      auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
      ASSERT_TRUE(record) << record.detail;
      const auto& crc = std::get<pusch_crc_record>(record.value->object);
      EXPECT_EQ(crc.rnti, 0x4601);
      slots.push_back(crc.radio_slot.slot);
    }
  }
  EXPECT_EQ(slots, (std::vector<uint8_t>{0, 1, 2, 3})) << "each once, in order";
  // From here on the new parameters apply.
  publish_crc(*f.publisher, {0x4601, slot_point{1, 21, 0}, true});
  publish_crc(*f.publisher, {0x4602, slot_point{1, 21, 1}, true});
  auto indication = peer.receive_as<e3ap_indication_message>();
  ASSERT_TRUE(indication);
  auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
  ASSERT_TRUE(record) << record.detail;
  EXPECT_EQ(std::get<pusch_crc_record>(record.value->object).rnti, 0x4602);
  EXPECT_TRUE(wait_until([&] { return server.server->metrics().indications_filtered == 1; }));
  EXPECT_EQ(server.server->metrics().indications_sent, 5U);
  EXPECT_EQ(server.server->metrics().indications_dropped, 0U);
}

TEST(dapp_e3ap_sctp_server, indication_sequence_and_dropped_objects_go_on_across_a_modification)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config());
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  // Every record, and the oldest dropped when the store queue of the stream (sixteen objects) is full.
  telemetry_subscription_config stream;
  stream.telemetry_id        = telemetry_id_pusch_crc;
  stream.minimum_interval_ms = 0;
  stream.drop_policy         = telemetry_drop_policy::drop_oldest;
  telemetry_subscription_data data;
  data.configs.push_back(stream);
  auto request              = peer.crc_request();
  request.subscription_data = *e3ap_codec::encode(data).value;
  auto granted              = peer.subscribe(request);
  ASSERT_TRUE(granted && granted->subscription_id);

  struct stream_view {
    uint64_t indications      = 0;
    uint64_t dropped          = 0;
    uint64_t last_publication = 0;
  } view;
  // Reads the indications up to the record of the given frame, and checks that they are numbered without a gap.
  const auto read_until_frame = [&](uint16_t last_frame) {
    while (true) {
      auto indication = peer.receive_as<e3ap_indication_message>();
      ASSERT_TRUE(indication) << "the record of frame " << last_frame << " did not arrive";
      EXPECT_EQ(indication->sequence, std::optional<uint64_t>(++view.indications));
      auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
      ASSERT_TRUE(record) << record.detail;
      EXPECT_GE(record.value->dropped_objects, view.dropped) << "the loss count never goes back";
      EXPECT_GT(record.value->sequence, view.last_publication);
      view.dropped          = record.value->dropped_objects;
      view.last_publication = record.value->sequence;
      if (std::get<pusch_crc_record>(record.value->object).radio_slot.sfn == last_frame) {
        return;
      }
    }
  };
  // A burst that the agent cannot drain in time: the store drops most of it.
  const auto burst = [&f](uint16_t frame) {
    for (unsigned slot = 0; slot != 200; ++slot) {
      f.publisher->on_pusch_crc({0x4601, slot_point{1, frame, slot % 20}, true});
    }
  };
  burst(1);
  publish_crc(*f.publisher, {0x4601, slot_point{1, 2, 0}, true});
  read_until_frame(2);
  const uint64_t dropped_before = view.dropped;
  ASSERT_GT(dropped_before, 0U) << "the burst did not overflow the store queue";
  EXPECT_LT(view.indications, 201U);
  // The indications are numbered without a gap although the store lost objects: the service model states that loss
  // in the record, and the sequence of the record is the number that the producer gave the object.
  EXPECT_GT(view.last_publication, view.indications);

  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *granted->subscription_id;
  modification.periodicity     = std::chrono::microseconds(500);
  const uint32_t request_id    = peer.post(modification);
  ASSERT_NE(request_id, 0U);
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().subscriptions_modified == 1; }));

  // The store subscription behind the stream is a new one, and the store counts its drops from zero. The stream
  // does not: its next record states the losses so far, and its indication is the next of the stream.
  publish_crc(*f.publisher, {0x4601, slot_point{1, 3, 0}, true});
  read_until_frame(3);
  EXPECT_EQ(view.dropped, dropped_before);
  burst(4);
  publish_crc(*f.publisher, {0x4601, slot_point{1, 5, 0}, true});
  read_until_frame(5);
  EXPECT_GT(view.dropped, dropped_before);
  EXPECT_EQ(server.server->metrics().indications_dropped, 0U);
}

TEST(dapp_e3ap_sctp_server, no_object_is_lost_or_doubled_while_a_subscription_is_modified_under_a_running_publisher)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config                = full_rate_config();
  config.transport.timer_period = std::chrono::milliseconds(1);
  auto server                   = e3ap_sctp_server::create(&f.service, f.store, config);
  ASSERT_TRUE(server);
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  // Two parameter sets that both let every record of RNTI 0x4601 through. A full queue turns the
  // newest object away, which the publisher counts; no policy may discard an object silently.
  const auto parameters = [](unsigned index) {
    telemetry_subscription_config stream;
    stream.telemetry_id        = telemetry_id_pusch_crc;
    stream.minimum_interval_ms = 0;
    stream.drop_policy         = telemetry_drop_policy::drop_newest;
    stream.rnti_filter         = index % 2 == 0 ? std::vector<uint16_t>{0x4601} : std::vector<uint16_t>{0x4601, 0x4602};
    telemetry_subscription_data data;
    data.configs.push_back(stream);
    auto encoded = e3ap_codec::encode(data);
    EXPECT_TRUE(encoded);
    return encoded ? *encoded.value : std::vector<uint8_t>{};
  };
  auto request              = peer.crc_request();
  request.subscription_data = parameters(1);
  auto granted              = peer.subscribe(request);
  ASSERT_TRUE(granted && granted->subscription_id);

  // One record every millisecond, one per drain, against the stream's queue of sixteen: the agent's
  // thread may be kept off the CPU for several milliseconds on a loaded test host without the queue
  // filling, so the only loss the store itself can cause is a publication that meets a poll
  // (counted below).
  const auto        before = f.publisher->metrics();
  std::atomic<bool> stop{false};
  std::thread       producer([&] {
    uint32_t count = 0;
    while (!stop.load(std::memory_order_relaxed)) {
      f.publisher->on_pusch_crc({0x4601, slot_point{1, (count / 20) % 1024, count % 20}, true});
      ++count;
      std::this_thread::sleep_for(std::chrono::microseconds(1000));
    }
  });
  // The dApp changes the subscription back and forth as fast as the agent answers, while it reads
  // the indications. Responses and indications are told apart by their type.
  constexpr std::size_t objects_wanted = 800;
  std::vector<uint64_t> sequences;
  unsigned              answered = 0;
  bool                  failed   = false;
  const auto            send_one = [&](unsigned index) {
    e3ap_subscription_modification modification;
    modification.dapp_identifier   = peer.dapp_id;
    modification.subscription_id   = *granted->subscription_id;
    modification.subscription_data = parameters(index);
    return peer.post(modification) != 0;
  };
  ASSERT_TRUE(send_one(0));
  uint64_t stop_after = 0;
  while (!failed) {
    auto pdu = peer.receive();
    if (!pdu) {
      ADD_FAILURE() << "stream stalled after " << answered << " modifications and " << sequences.size() << " objects";
      failed = true;
      break;
    }
    if (const auto* response = std::get_if<e3ap_subscription_response>(&pdu->message)) {
      if (response->response_code != e3ap_response_code::positive) {
        ADD_FAILURE() << "modification " << answered << " refused: " << response->detail;
        failed = true;
        break;
      }
      ++answered;
      if (sequences.size() < objects_wanted) {
        failed = !send_one(answered);
      } else {
        // Stop the producer and read up to its last accepted publication.
        stop.store(true);
        producer.join();
        publish_crc(*f.publisher, {0x4601, slot_point{1, 1023, 19}, true});
        stop_after = 1;
      }
    } else if (const auto* indication = std::get_if<e3ap_indication_message>(&pdu->message)) {
      if (!indication->sequence) {
        ADD_FAILURE() << "indication without a sequence";
        failed = true;
        break;
      }
      sequences.push_back(*indication->sequence);
      if (stop_after != 0) {
        auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
        if (record && std::get<pusch_crc_record>(record.value->object).radio_slot.sfn == 1023 &&
            std::get<pusch_crc_record>(record.value->object).radio_slot.slot == 19) {
          break;
        }
      }
    }
  }
  if (producer.joinable()) {
    stop.store(true);
    producer.join();
  }
  ASSERT_FALSE(failed);
  const auto after = f.publisher->metrics();
  ASSERT_GE(sequences.size(), objects_wanted);
  // An instrumented build makes fewer modifications in the time of the test.
  ASSERT_GT(answered, ocudu::dapp::test::sanitized_build ? 5U : 100U) << "too few modifications to mean anything";
  // In order and each once: the publisher numbers its publications as it makes them.
  uint64_t doubled = 0;
  uint64_t missing = 0;
  for (std::size_t index = 1; index != sequences.size(); ++index) {
    if (sequences[index] <= sequences[index - 1]) {
      ++doubled;
    } else {
      missing += sequences[index] - sequences[index - 1] - 1;
    }
  }
  EXPECT_EQ(doubled, 0U) << "objects delivered twice or out of order";
  // A sequence number is also consumed by a publication the store turned away (it met a poll, or
  // the retries of the final record): those are the publisher's own count, and nothing else may
  // be missing.
  const uint64_t turned_away = (after.dropped - before.dropped) + (after.rate_limited - before.rate_limited) +
                               (after.no_subscription - before.no_subscription);
  EXPECT_LE(missing, turned_away) << "objects accepted by the store were lost across a modification; received "
                                  << sequences.size() << " in " << answered << " modifications";
  EXPECT_EQ(server.server->metrics().indications_dropped, 0U);
  EXPECT_EQ(server.server->metrics().subscriptions_modified, answered);
  EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 1U);
}

// ---------------------------------------------------------------------------
// Controls
// ---------------------------------------------------------------------------

/// Returns the inventory that a management control asks for, or nothing.
std::optional<inventory_result> query_inventory(test_client& client, uint16_t dapp_id, uint8_t transaction)
{
  const uint32_t id  = client.post(management_action(dapp_id, inventory_request(transaction), true));
  auto           pdu = client.receive();
  if (!pdu || pdu->id != id) {
    return std::nullopt;
  }
  auto* outcome = std::get_if<e3ap_control_response>(&pdu->message);
  if (outcome == nullptr || outcome->response_code != e3ap_response_code::positive) {
    return std::nullopt;
  }
  auto response = aper_codec::decode_response(outcome->control_outcome);
  if (!response || !std::holds_alternative<inventory_result>(response.value->payload)) {
    return std::nullopt;
  }
  return std::get<inventory_result>(response.value->payload);
}

/// Returns the row of the controls of a dApp over E3 to a function, or nothing.
const ran_function_counter_record*
controls_row(const inventory_result& inventory, uint16_t ran_function, uint16_t dapp_id)
{
  for (const auto& row : inventory.function_counters) {
    if (row.interface == 1 && row.ran_function_id == ran_function && row.peer == dapp_id && !row.subscription_id) {
      return &row;
    }
  }
  return nullptr;
}

TEST(dapp_e3ap_sctp_server, the_inventory_counts_the_controls_of_each_dapp_and_function)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client client(server.server->port(), every_peer().front());
  auto        dapp_id = client.setup();
  ASSERT_TRUE(dapp_id);

  const auto first = query_inventory(client, *dapp_id, 0x51);
  ASSERT_TRUE(first);
  const auto*    before   = controls_row(*first, e3ap_ran_function_management, *dapp_id);
  const uint64_t executed = before == nullptr ? 0 : before->controls_executed;
  const uint64_t refused  = before == nullptr ? 0 : before->controls_refused;

  // A control to an unknown control identifier of the same function is refused before it reaches the function.
  auto refused_action               = management_action(*dapp_id, inventory_request(0x52), true);
  refused_action.control_identifier = 0x7fff;
  const uint32_t refused_id         = client.post(refused_action);
  auto           refused_pdu        = client.receive();
  ASSERT_TRUE(refused_pdu);
  EXPECT_EQ(refused_pdu->id, refused_id);

  const auto second = query_inventory(client, *dapp_id, 0x53);
  ASSERT_TRUE(second);
  const auto* after = controls_row(*second, e3ap_ran_function_management, *dapp_id);
  ASSERT_NE(after, nullptr) << "the controls of the dApp are in the inventory";
  EXPECT_EQ(after->controls_executed, executed + 1) << "the first query took effect";
  EXPECT_EQ(after->controls_refused, refused + 1) << "the control to an unknown identifier was refused";
  EXPECT_FALSE(after->last_applied_slot) << "management controls apply at no slot";
}

TEST(dapp_e3ap_sctp_server, control_gets_one_response_when_it_asks_for_it_or_fails)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client client(server.server->port(), kind);
    auto        dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);

    // Succeeds and asked: one positive response with the outcome, and no early acknowledgement.
    uint32_t id  = client.post(management_action(*dapp_id, inventory_request(0x42), true));
    auto     pdu = client.receive();
    ASSERT_TRUE(pdu);
    EXPECT_EQ(pdu->id, id);
    auto* outcome = std::get_if<e3ap_control_response>(&pdu->message);
    ASSERT_NE(outcome, nullptr) << "answered by alternative " << pdu->message.index();
    EXPECT_EQ(outcome->request_id, id);
    EXPECT_EQ(outcome->dapp_identifier, *dapp_id);
    EXPECT_EQ(outcome->ran_function_identifier, e3ap_ran_function_management);
    EXPECT_EQ(outcome->control_identifier, e3ap_management_control_request);
    EXPECT_EQ(outcome->response_code, e3ap_response_code::positive) << outcome->detail;
    EXPECT_FALSE(outcome->cause);
    EXPECT_EQ(outcome->fragment_count, 1U);
    EXPECT_EQ(outcome->fragment_index, 0U);
    auto response = aper_codec::decode_response(outcome->control_outcome);
    ASSERT_TRUE(response) << response.detail;
    EXPECT_EQ(response.value->transaction_id.bytes[15], 0x42);
    EXPECT_EQ(response.value->code, management::result_code::ok);
    ASSERT_TRUE(std::holds_alternative<inventory_result>(response.value->payload));
    const auto& inventory = std::get<inventory_result>(response.value->payload);
    ASSERT_EQ(inventory.connections.size(), 1U);
    EXPECT_TRUE(inventory.connections[0].setup_complete);
    EXPECT_EQ(inventory.connections[0].dapp_name, "test-dapp");
    EXPECT_EQ(inventory.connections[0].control_requests, 1U);
    EXPECT_TRUE(client.quiet()) << "exactly one answer";
    EXPECT_EQ(server.server->metrics().control_responses_sent, 1U);

    // Succeeds and did not ask: nothing at all.
    ASSERT_NE(client.post(management_action(*dapp_id, inventory_request(0x43), false)), 0U);
    EXPECT_TRUE(client.quiet()) << "a successful control that did not ask is not answered";
    EXPECT_EQ(server.server->metrics().control_requests, 2U);
    EXPECT_EQ(server.server->metrics().control_responses_sent, 1U);
    EXPECT_EQ(server.server->metrics().control_failures, 0U);

    // Fails in the service model: one negative response, whether it asked or not.
    for (const bool ask : {true, false}) {
      SCOPED_TRACE(ask);
      const uint64_t failures_before  = server.server->metrics().control_failures;
      const uint64_t responses_before = server.server->metrics().control_responses_sent;
      id                              = client.post(management_action(*dapp_id, failing_request(0x44), ask));
      pdu                             = client.receive();
      ASSERT_TRUE(pdu);
      EXPECT_EQ(pdu->id, id);
      outcome = std::get_if<e3ap_control_response>(&pdu->message);
      ASSERT_NE(outcome, nullptr) << "answered by alternative " << pdu->message.index();
      EXPECT_EQ(outcome->request_id, id);
      EXPECT_EQ(outcome->response_code, e3ap_response_code::negative);
      EXPECT_TRUE(outcome->cause);
      EXPECT_FALSE(outcome->detail.empty());
      EXPECT_EQ(outcome->ran_function_identifier, e3ap_ran_function_management);
      EXPECT_EQ(outcome->control_identifier, e3ap_management_control_request);
      // The service model's own answer travels with the refusal.
      response = aper_codec::decode_response(outcome->control_outcome);
      ASSERT_TRUE(response) << response.detail;
      EXPECT_EQ(response.value->transaction_id.bytes[15], 0x44);
      EXPECT_NE(response.value->code, management::result_code::ok);
      EXPECT_TRUE(client.quiet());
      EXPECT_EQ(server.server->metrics().control_failures, failures_before + 1);
      EXPECT_EQ(server.server->metrics().control_responses_sent, responses_before + 1);
    }

    // Garbage in actionData: refused, whether it asked or not.
    for (const bool ask : {true, false}) {
      SCOPED_TRACE(ask);
      const uint64_t failures_before = server.server->metrics().control_failures;
      auto           action          = management_action(*dapp_id, inventory_request(1), ask);
      action.action_data             = {0xff, 0xee, 0xdd};
      id                             = client.post(action);
      pdu                            = client.receive();
      ASSERT_TRUE(pdu);
      outcome = std::get_if<e3ap_control_response>(&pdu->message);
      ASSERT_NE(outcome, nullptr);
      EXPECT_EQ(outcome->request_id, id);
      EXPECT_EQ(outcome->response_code, e3ap_response_code::negative);
      EXPECT_EQ(outcome->cause, e3ap_cause::invalid_request);
      EXPECT_TRUE(outcome->control_outcome.empty());
      EXPECT_TRUE(client.quiet());
      EXPECT_EQ(server.server->metrics().control_failures, failures_before + 1);
    }
    EXPECT_EQ(server.server->metrics().control_requests, 4U) << "decoded management requests";
    EXPECT_EQ(server.server->metrics().protocol_errors, 0U);
  }
}

TEST(dapp_e3ap_sctp_server, control_refusals_state_their_cause)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    config               = test_server_config();
    config.maximum_payload_bytes = 65536;
    auto server                  = e3ap_sctp_server::create(&f.service, f.store, config);
    ASSERT_TRUE(server) << server.detail;
    test_client client(server.server->port(), kind);
    ASSERT_TRUE(client.ok());
    const auto refused_with = [&](const e3ap_dapp_control_action& action, e3ap_cause cause, const char* what) {
      SCOPED_TRACE(what);
      const uint32_t id  = client.post(action);
      auto           pdu = client.receive();
      ASSERT_TRUE(pdu);
      EXPECT_EQ(pdu->id, id);
      const auto* response = std::get_if<e3ap_control_response>(&pdu->message);
      ASSERT_NE(response, nullptr) << "answered by alternative " << pdu->message.index();
      EXPECT_EQ(response->request_id, id);
      EXPECT_EQ(response->response_code, e3ap_response_code::negative);
      EXPECT_EQ(response->cause, cause);
      EXPECT_FALSE(response->detail.empty());
      EXPECT_EQ(response->ran_function_identifier, action.ran_function_identifier);
      EXPECT_EQ(response->control_identifier, action.control_identifier);
      EXPECT_TRUE(response->control_outcome.empty());
      EXPECT_TRUE(client.quiet()) << "one refusal";
    };
    // None of them asks for an answer: a refusal is sent regardless.
    auto valid = management_action(1, inventory_request(1), false);
    refused_with(valid, e3ap_cause::setup_required, "before setup");

    auto dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    valid.dapp_identifier = *dapp_id;

    auto action            = valid;
    action.dapp_identifier = static_cast<uint16_t>(*dapp_id + 1);
    refused_with(action, e3ap_cause::invalid_request, "another dApp's identifier");

    action                         = valid;
    action.ran_function_identifier = e3ap_ran_function_telemetry;
    refused_with(action, e3ap_cause::unsupported_ran_function, "a function without controls");
    action.ran_function_identifier = 999;
    refused_with(action, e3ap_cause::unsupported_ran_function, "an unknown function");

    action                    = valid;
    action.control_identifier = 2;
    refused_with(action, e3ap_cause::unsupported_identifier, "an unknown control");

    action             = valid;
    action.target_time = e3ap_time_target{e3ap_next_slot{}};
    refused_with(action, e3ap_cause::invalid_request, "a target slot");
    action                = valid;
    action.validity_slots = 10;
    refused_with(action, e3ap_cause::invalid_request, "a validity");

    action                = valid;
    action.payload_bytes  = 65537;
    action.fragment_count = 3;
    if (kind.capabilities && kind.capabilities->has(e3ap_capability::fragmentation)) {
      refused_with(action, e3ap_cause::payload_too_large, "a payload above the agent's bound");
    } else {
      refused_with(action, e3ap_cause::protocol_error, "fragments without the capability");
    }
    EXPECT_EQ(server.server->metrics().control_requests, 0U) << "no refused control reached the service model";
    // The association survives every refusal.
    const uint32_t id      = client.post(management_action(*dapp_id, inventory_request(9), true));
    auto           outcome = client.receive_as<e3ap_control_response>();
    ASSERT_TRUE(outcome);
    EXPECT_EQ(outcome->request_id, id);
    EXPECT_EQ(outcome->response_code, e3ap_response_code::positive) << outcome->detail;
  }
}

TEST(dapp_e3ap_sctp_server, control_without_a_management_service_is_refused_as_an_unsupported_function)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(nullptr, f.store, test_server_config());
  ASSERT_TRUE(server) << server.detail;
  test_client client(server.server->port());
  auto        dapp_id = client.setup();
  ASSERT_TRUE(dapp_id);
  // Only what is served is advertised.
  ASSERT_EQ(client.last_setup.ran_functions.size(), 1U);
  EXPECT_EQ(client.last_setup.ran_functions[0].ran_function_identifier, e3ap_ran_function_telemetry);
  auto refused = client.request<e3ap_control_response>(management_action(*dapp_id, inventory_request(1), false));
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::unsupported_ran_function);
  e3ap_subscription_request request;
  request.dapp_identifier         = *dapp_id;
  request.ran_function_identifier = e3ap_ran_function_management;
  request.control_identifiers     = {e3ap_management_control_request};
  auto subscription               = client.subscribe(request);
  ASSERT_TRUE(subscription);
  EXPECT_EQ(subscription->cause, e3ap_cause::unsupported_ran_function);
}

TEST(dapp_e3ap_sctp_server, fragmented_control_is_reassembled_and_answered_once)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client client(server.server->port(), protobuf ? shared_protobuf() : shared_aper());
    auto        dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    const auto whole = management_action(*dapp_id, inventory_request(0x51), false);
    ASSERT_GT(whole.action_data.size(), 4U);
    const std::size_t cut = whole.action_data.size() / 2;
    // Fragments of one control share the PDU identifier.
    const auto fragment = [&](uint32_t pdu_id, uint16_t index, bool request_ack) {
      e3ap_pdu pdu;
      pdu.id      = pdu_id;
      auto action = whole;
      action.action_data.assign(index == 0 ? whole.action_data.begin() : whole.action_data.begin() + cut,
                                index == 0 ? whole.action_data.begin() + cut : whole.action_data.end());
      action.fragment_index = index;
      action.fragment_count = 2;
      action.payload_bytes  = static_cast<uint32_t>(whole.action_data.size());
      action.request_ack    = request_ack;
      pdu.message           = action;
      return pdu;
    };
    // requestAck is read from fragment 0: asked there, the control is answered once, after the last fragment.
    ASSERT_TRUE(client.send(fragment(7001, 0, true)));
    EXPECT_TRUE(client.quiet()) << "nothing before the last fragment";
    ASSERT_TRUE(client.send(fragment(7001, 1, false)));
    auto pdu = client.receive();
    ASSERT_TRUE(pdu);
    EXPECT_EQ(pdu->id, 7001U);
    auto* outcome = std::get_if<e3ap_control_response>(&pdu->message);
    ASSERT_NE(outcome, nullptr);
    EXPECT_EQ(outcome->response_code, e3ap_response_code::positive) << outcome->detail;
    auto response = aper_codec::decode_response(outcome->control_outcome);
    ASSERT_TRUE(response) << response.detail;
    EXPECT_EQ(response.value->transaction_id.bytes[15], 0x51);
    EXPECT_TRUE(client.quiet());
    EXPECT_EQ(server.server->metrics().control_requests, 1U);

    // Not asked on fragment 0, asked on the last one: fragment 0 decides, so no answer.
    ASSERT_TRUE(client.send(fragment(7002, 0, false)));
    ASSERT_TRUE(client.send(fragment(7002, 1, true)));
    EXPECT_TRUE(client.quiet());
    EXPECT_EQ(server.server->metrics().control_requests, 2U);

    // Fragments that do not fit together are a protocol error, answered although nobody asked.
    const auto inconsistent = [&](e3ap_pdu first, e3ap_pdu second, const char* what) {
      SCOPED_TRACE(what);
      const uint64_t errors_before = server.server->metrics().protocol_errors;
      ASSERT_TRUE(client.send(first));
      ASSERT_TRUE(client.send(second));
      auto reply = client.receive();
      ASSERT_TRUE(reply);
      EXPECT_EQ(reply->id, second.id);
      const auto* refusal = std::get_if<e3ap_control_response>(&reply->message);
      ASSERT_NE(refusal, nullptr);
      EXPECT_EQ(refusal->response_code, e3ap_response_code::negative);
      EXPECT_EQ(refusal->cause, e3ap_cause::protocol_error);
      EXPECT_TRUE(client.quiet());
      EXPECT_EQ(server.server->metrics().protocol_errors, errors_before + 1);
    };
    inconsistent(fragment(7003, 0, false), fragment(7004, 1, false), "another PDU identifier");
    auto wrong_total = fragment(7005, 1, false);
    std::get<e3ap_dapp_control_action>(wrong_total.message).payload_bytes =
        static_cast<uint32_t>(whole.action_data.size() + 1);
    inconsistent(fragment(7005, 0, false), wrong_total, "another total");
    auto too_long = fragment(7006, 1, false);
    std::get<e3ap_dapp_control_action>(too_long.message).action_data.push_back(0);
    inconsistent(fragment(7006, 0, false), too_long, "more bytes than announced");
    EXPECT_EQ(server.server->metrics().control_requests, 2U);

    // A last fragment without a first one.
    ASSERT_TRUE(client.send(fragment(7007, 1, false)));
    auto orphan = client.receive_as<e3ap_control_response>();
    ASSERT_TRUE(orphan);
    EXPECT_EQ(orphan->request_id, 7007U);
    EXPECT_EQ(orphan->cause, e3ap_cause::protocol_error);
    EXPECT_TRUE(client.quiet());
  }
}

TEST(dapp_e3ap_sctp_server, fragmented_control_that_is_refused_is_answered_once_and_its_other_fragments_are_dropped)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    fixture f;
    auto    config                  = test_server_config();
    config.control_assembly_timeout = std::chrono::milliseconds(300);
    auto server                     = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client client(server.server->port(), protobuf ? shared_protobuf() : shared_aper());
    auto        dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    const auto whole = management_action(*dapp_id, inventory_request(0x61), true);
    ASSERT_GT(whole.action_data.size(), 8U);
    // One of four fragments of a control, under the PDU identifier of the control.
    const auto fragment = [&](uint32_t pdu_id, uint16_t index, uint16_t control_id = e3ap_management_control_request) {
      const std::size_t quarter = whole.action_data.size() / 4;
      e3ap_pdu          pdu;
      pdu.id                    = pdu_id;
      auto action               = whole;
      action.control_identifier = control_id;
      action.action_data.assign(whole.action_data.begin() + index * quarter,
                                index == 3 ? whole.action_data.end()
                                           : whole.action_data.begin() + (index + 1) * quarter);
      action.fragment_index = index;
      action.fragment_count = 4;
      action.payload_bytes  = static_cast<uint32_t>(whole.action_data.size());
      pdu.message           = action;
      return pdu;
    };
    // The answers to a control, read up to the answer to a marker request that is sent after it.
    const auto refusals_of = [&](uint32_t pdu_id) {
      std::vector<e3ap_cause> causes;
      const uint32_t          marker = client.post(e3ap_subscription_delete{*dapp_id, 65535});
      while (auto pdu = client.receive()) {
        if (pdu->id == marker) {
          break;
        }
        const auto* response = std::get_if<e3ap_control_response>(&pdu->message);
        EXPECT_NE(response, nullptr);
        if (response != nullptr) {
          EXPECT_EQ(pdu->id, pdu_id);
          EXPECT_EQ(response->response_code, e3ap_response_code::negative);
          causes.push_back(response->cause.value_or(e3ap_cause::unspecified));
        }
      }
      return causes;
    };
    uint64_t discarded = 0;

    // Refused at its first fragment: the function has no such control. One answer, whatever follows.
    for (uint16_t index = 0; index != 4; ++index) {
      ASSERT_TRUE(client.send(fragment(8001, index, 99)));
    }
    EXPECT_EQ(refusals_of(8001), (std::vector<e3ap_cause>{e3ap_cause::unsupported_identifier}));
    discarded += 3;
    EXPECT_EQ(server.server->metrics().control_fragments_discarded, discarded);

    // Refused in the middle: the third fragment arrives where the second was due.
    ASSERT_TRUE(client.send(fragment(8002, 0)));
    ASSERT_TRUE(client.send(fragment(8002, 2)));
    ASSERT_TRUE(client.send(fragment(8002, 3)));
    EXPECT_EQ(refusals_of(8002), (std::vector<e3ap_cause>{e3ap_cause::protocol_error}));
    discarded += 1;
    EXPECT_EQ(server.server->metrics().control_fragments_discarded, discarded);

    // The next control is not taken for the rest of a refused one: it is carried out and answered.
    ASSERT_TRUE(client.send(fragment(8003, 0, 99)));
    for (uint16_t index = 0; index != 4; ++index) {
      ASSERT_TRUE(client.send(fragment(8004, index)));
    }
    auto pdu = client.receive();
    ASSERT_TRUE(pdu);
    EXPECT_EQ(pdu->id, 8003U);
    pdu = client.receive();
    ASSERT_TRUE(pdu);
    EXPECT_EQ(pdu->id, 8004U);
    const auto* outcome = std::get_if<e3ap_control_response>(&pdu->message);
    ASSERT_NE(outcome, nullptr);
    EXPECT_EQ(outcome->response_code, e3ap_response_code::positive) << outcome->detail;
    EXPECT_TRUE(client.quiet());
    EXPECT_EQ(server.server->metrics().control_fragments_discarded, discarded);

    // A control that starts again under the identifier of a refused one is a control of its own.
    ASSERT_TRUE(client.send(fragment(8005, 0, 99)));
    for (uint16_t index = 0; index != 4; ++index) {
      ASSERT_TRUE(client.send(fragment(8005, index)));
    }
    pdu = client.receive();
    ASSERT_TRUE(pdu);
    EXPECT_EQ(std::get<e3ap_control_response>(pdu->message).response_code, e3ap_response_code::negative);
    pdu = client.receive();
    ASSERT_TRUE(pdu);
    EXPECT_EQ(pdu->id, 8005U);
    EXPECT_EQ(std::get<e3ap_control_response>(pdu->message).response_code, e3ap_response_code::positive);
    EXPECT_TRUE(client.quiet());

    // The agent remembers a refused control for a bounded time. A fragment that comes later is a fragment without
    // a first one, and is answered as such.
    ASSERT_TRUE(client.send(fragment(8006, 0, 99)));
    EXPECT_EQ(refusals_of(8006), (std::vector<e3ap_cause>{e3ap_cause::unsupported_identifier}));
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    ASSERT_TRUE(client.send(fragment(8006, 1, 99)));
    EXPECT_EQ(refusals_of(8006), (std::vector<e3ap_cause>{e3ap_cause::unsupported_identifier}));
    EXPECT_EQ(server.server->metrics().control_fragments_discarded, discarded);
  }

  // A peer that was not granted fragmentation and sends fragments is told so once.
  for (const auto& kind : {root_aper(), root_protobuf()}) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client client(server.server->port(), kind);
    auto        dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    auto action           = management_action(*dapp_id, inventory_request(0x62), true);
    action.fragment_count = 3;
    action.payload_bytes  = static_cast<uint32_t>(3 * action.action_data.size());
    for (uint16_t index = 0; index != 3; ++index) {
      e3ap_pdu pdu;
      pdu.id                = 8101;
      action.fragment_index = index;
      pdu.message           = action;
      ASSERT_TRUE(client.send(pdu));
    }
    auto refusal = client.receive_as<e3ap_control_response>();
    ASSERT_TRUE(refusal);
    EXPECT_EQ(refusal->request_id, 8101U);
    EXPECT_EQ(refusal->cause, e3ap_cause::protocol_error);
    EXPECT_TRUE(client.quiet());
    EXPECT_EQ(server.server->metrics().control_fragments_discarded, 2U);
  }
}

namespace {

/// Fills the connection registry so that an inventory answer is larger than one E3AP message.
void inflate_inventory(e3_connection_registry& connections)
{
  for (uint64_t index = 0; index != 24; ++index) {
    e3_connection_record record;
    record.association_id = 1000 + index;
    record.peer_address   = std::string(100, 'a');
    record.setup_complete = true;
    record.dapp_id        = static_cast<uint16_t>(1000 + index);
    record.dapp_name      = std::string(60, 'n');
    for (uint16_t subscription = 0; subscription != 32; ++subscription) {
      e3_subscription_record item;
      item.subscription_id = static_cast<uint16_t>(subscription + 1);
      item.ran_function_id = e3ap_ran_function_telemetry;
      item.telemetry_identifiers.assign(32, 60000);
      record.subscriptions.push_back(std::move(item));
    }
    ASSERT_TRUE(connections.upsert(std::move(record)));
  }
}

} // namespace

TEST(dapp_e3ap_sctp_server, control_outcome_above_one_message_is_fragmented_for_peers_that_take_fragments)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  inflate_inventory(*f.connections);
  auto config                           = test_server_config();
  config.transport.maximum_associations = 16;
  auto server                           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server) << server.detail;
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    // With the capability: every fragment under the request's PDU identifier, in order.
    test_client with(server.server->port(), shared_with({e3ap_capability::fragmentation}, protobuf));
    auto        dapp_id = with.setup();
    ASSERT_TRUE(dapp_id);
    const uint64_t       responses_before = server.server->metrics().control_responses_sent;
    const uint32_t       id               = with.post(management_action(*dapp_id, inventory_request(0x61), true));
    std::vector<uint8_t> outcome;
    uint32_t             count = 0;
    uint32_t             total = 0;
    for (uint32_t index = 0; index == 0 || index != count; ++index) {
      auto pdu = with.receive();
      ASSERT_TRUE(pdu);
      EXPECT_EQ(pdu->id, id);
      const auto* part = std::get_if<e3ap_control_response>(&pdu->message);
      ASSERT_NE(part, nullptr);
      EXPECT_EQ(part->request_id, id);
      EXPECT_EQ(part->response_code, e3ap_response_code::positive) << part->detail;
      EXPECT_EQ(part->fragment_index, index);
      EXPECT_LE(part->control_outcome.size(), e3ap_maximum_fragment_bytes);
      ASSERT_TRUE(part->payload_bytes);
      if (index == 0) {
        count = part->fragment_count;
        total = *part->payload_bytes;
      }
      EXPECT_EQ(part->fragment_count, count);
      EXPECT_EQ(*part->payload_bytes, total);
      outcome.insert(outcome.end(), part->control_outcome.begin(), part->control_outcome.end());
    }
    EXPECT_GT(count, 1U) << "the inventory was meant to exceed one message";
    EXPECT_EQ(outcome.size(), total);
    EXPECT_GT(outcome.size(), e3ap_maximum_fragment_bytes);
    auto response = aper_codec::decode_response(outcome);
    ASSERT_TRUE(response) << response.detail;
    EXPECT_EQ(response.value->transaction_id.bytes[15], 0x61);
    EXPECT_EQ(std::get<inventory_result>(response.value->payload).connections.size(), 25U);
    EXPECT_TRUE(with.quiet());
    EXPECT_EQ(server.server->metrics().control_responses_sent, responses_before + 1) << "one response, in fragments";

    // Without it the outcome cannot be sent: the control is answered with the reason, asked or not.
    for (const auto& kind :
         {shared_with({e3ap_capability::by_reference, e3ap_capability::subscription_modification}, protobuf),
          protobuf ? root_protobuf() : root_aper()}) {
      for (const bool ask : {true, false}) {
        SCOPED_TRACE(testing::Message() << kind.name << " ask " << ask);
        test_client without(server.server->port(), kind);
        auto        other_id = without.setup();
        ASSERT_TRUE(other_id);
        const uint64_t failures_before = server.server->metrics().control_failures;
        const uint32_t refused_id      = without.post(management_action(*other_id, inventory_request(0x62), ask));
        if (!ask) {
          // It succeeded and did not ask: there is no outcome to send, so nothing is.
          EXPECT_TRUE(without.quiet());
          EXPECT_EQ(server.server->metrics().control_failures, failures_before);
          continue;
        }
        auto pdu = without.receive();
        ASSERT_TRUE(pdu);
        EXPECT_EQ(pdu->id, refused_id);
        const auto* refusal = std::get_if<e3ap_control_response>(&pdu->message);
        ASSERT_NE(refusal, nullptr);
        EXPECT_EQ(refusal->response_code, e3ap_response_code::negative);
        EXPECT_EQ(refusal->cause, e3ap_cause::payload_too_large);
        EXPECT_EQ(refusal->fragment_count, 1U);
        EXPECT_TRUE(refusal->control_outcome.empty());
        EXPECT_TRUE(without.quiet());
        EXPECT_EQ(server.server->metrics().control_failures, failures_before + 1);
      }
    }
  }
}

TEST(dapp_e3ap_sctp_server, refuses_bounds_under_which_no_indication_could_ever_be_sent)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  // 4 MiB objects in 64-byte fragments are 65536 messages: the association's queue of 512 never
  // has the room the agent waits for before it takes an object from the store.
  auto config           = test_server_config();
  config.fragment_bytes = 64;
  auto refused          = e3ap_sctp_server::create(&f.service, f.store, config);
  EXPECT_FALSE(refused);
  EXPECT_NE(refused.detail.find("fragment_bytes"), std::string::npos) << refused.detail;
  // 504 fragments and the 8 messages kept for procedures: exactly the queue.
  config.maximum_payload_bytes = 504 * 64;
  EXPECT_TRUE(e3ap_sctp_server::create(&f.service, f.store, config));
  config.maximum_payload_bytes = 504 * 64 + 1;
  EXPECT_FALSE(e3ap_sctp_server::create(&f.service, f.store, config));
  config.transport.maximum_queued_messages = 513;
  EXPECT_TRUE(e3ap_sctp_server::create(&f.service, f.store, config));
  // The defaults leave room.
  EXPECT_TRUE(e3ap_sctp_server::create(&f.service, f.store, e3ap_sctp_server_config{}));
}

TEST(dapp_e3ap_sctp_server, configured_fragment_size_applies_only_to_peers_that_take_fragments)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config        = full_rate_config();
  config.fragment_bytes = 64;
  // The outbound queue must hold one object of the largest size in fragments of this size.
  config.maximum_payload_bytes = 16 * 1024;
  auto server                  = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server) << server.detail;
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    test_client client(server.server->port(), kind);
    auto        dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    const bool fragments = kind.shared_grammar();
    EXPECT_EQ(client.last_setup.maximum_fragment_bytes, fragments ? std::optional<uint32_t>(64) : std::nullopt);

    // A control outcome of a few hundred bytes: in 64-byte fragments for a peer that takes them,
    // whole for one that does not (it fits a message, so nothing is missing for it).
    const uint32_t       id = client.post(management_action(*dapp_id, inventory_request(0x71), true));
    std::vector<uint8_t> outcome;
    uint32_t             count = 0;
    for (uint32_t index = 0; index == 0 || index != count; ++index) {
      auto pdu = client.receive();
      ASSERT_TRUE(pdu);
      EXPECT_EQ(pdu->id, id);
      const auto* part = std::get_if<e3ap_control_response>(&pdu->message);
      ASSERT_NE(part, nullptr);
      ASSERT_EQ(part->response_code, e3ap_response_code::positive) << to_string(*part->cause) << ": " << part->detail;
      EXPECT_EQ(part->fragment_index, index);
      count = part->fragment_count;
      outcome.insert(outcome.end(), part->control_outcome.begin(), part->control_outcome.end());
    }
    ASSERT_GT(outcome.size(), 64U);
    if (fragments) {
      EXPECT_EQ(count, (outcome.size() + 63) / 64);
    } else {
      EXPECT_EQ(count, 1U);
    }
    EXPECT_TRUE(aper_codec::decode_response(outcome));
    EXPECT_TRUE(client.quiet());

    // The same for indications: a gNB metrics report of 300 bytes.
    auto request                  = client.crc_request();
    request.telemetry_identifiers = {telemetry_id_gnb_metrics_json};
    request.periodicity           = std::chrono::microseconds(0);
    auto granted                  = client.subscribe(request);
    ASSERT_TRUE(granted && granted->subscription_id);
    ASSERT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
    const std::string json        = "{\"k\":\"" + std::string(300, 'x') + "\"}";
    const uint64_t    sent_before = server.server->metrics().indications_sent;
    ASSERT_TRUE(wait_until([&] { return f.publisher->publish_metrics_json(json); }));
    auto object = client.receive_object();
    ASSERT_TRUE(object) << "the report did not arrive whole";
    EXPECT_EQ(object->fragments, fragments ? (object->payload.size() + 63) / 64 : 1U);
    EXPECT_EQ(object->last.payload_bytes, std::optional<uint32_t>(object->payload.size()));
    auto record = e3ap_codec::decode_telemetry(object->payload);
    ASSERT_TRUE(record) << record.detail;
    const auto& report = std::get<gnb_metrics_json_record>(record.value->object);
    EXPECT_EQ(std::string(report.json.begin(), report.json.end()), json);
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().indications_sent == sent_before + 1; }));
    ASSERT_TRUE(client.remove(*granted->subscription_id));
  }
  EXPECT_EQ(server.server->metrics().indications_not_representable, 0U);
  EXPECT_EQ(server.server->metrics().indications_dropped, 0U);
}

// ---------------------------------------------------------------------------
// Reports, xApp controls
// ---------------------------------------------------------------------------

TEST(dapp_e3ap_sctp_server, hands_dapp_reports_to_the_handler_without_answering_them)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    std::mutex                          mutex;
    std::vector<e3ap_dapp_report_event> seen;
    server.server->set_dapp_report_handler([&](const e3ap_dapp_report_event& event) {
      std::lock_guard<std::mutex> lock(mutex);
      seen.push_back(event);
    });
    test_client client(server.server->port(), kind);
    ASSERT_TRUE(client.ok());

    e3ap_dapp_report report;
    report.dapp_identifier = 1;
    // a Spectrum-style service model
    report.ran_function_identifier = 1;
    report.report_data             = {0xaa, 0xbb, 0xcc};
    // mandatory (libe3's root field)
    report.sequence_identifier = 31;

    // Before setup: refused with the cause, by the one message that can refuse a report.
    {
      auto early = client.request<e3ap_message_ack>(report);
      ASSERT_TRUE(early);
      EXPECT_EQ(early->request_id, client.last_request_id);
      EXPECT_EQ(early->response_code, e3ap_response_code::negative);
      EXPECT_EQ(early->cause, e3ap_cause::setup_required);
      EXPECT_FALSE(early->detail.empty());
    }

    auto dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    report.dapp_identifier = *dapp_id;
    e3ap_pdu pdu;
    pdu.id           = 900;
    pdu.timestamp_ns = 1756800000000000000LL;
    pdu.message      = report;
    ASSERT_TRUE(client.send(pdu));
    // Accepted: no answer of any kind.
    EXPECT_TRUE(client.quiet()) << "an accepted report is not acknowledged";
    ASSERT_TRUE(wait_until([&] {
      std::lock_guard<std::mutex> lock(mutex);
      return seen.size() == 1;
    }));
    {
      std::lock_guard<std::mutex> lock(mutex);
      EXPECT_EQ(seen[0].dapp_identifier, *dapp_id);
      EXPECT_EQ(seen[0].dapp_name, "test-dapp");
      EXPECT_EQ(seen[0].ran_function_identifier, 1U);
      EXPECT_EQ(seen[0].report_data, (std::vector<uint8_t>{0xaa, 0xbb, 0xcc}));
      EXPECT_EQ(seen[0].sequence_identifier, std::optional<uint32_t>(31));
      EXPECT_NE(seen[0].association_id, 0U);
      ASSERT_TRUE(seen[0].timestamp_ns);
      EXPECT_EQ(*seen[0].timestamp_ns, 1756800000000000000LL);
    }
    const auto recent = server.server->recent_reports();
    ASSERT_EQ(recent.size(), 1U);
    EXPECT_EQ(recent[0].report_data.size(), 3U);
    EXPECT_EQ(server.server->metrics().reports_received, 1U);

    // A report that names another dApp is refused and not consumed.
    report.dapp_identifier = static_cast<uint16_t>(*dapp_id + 1);
    auto refusal           = client.request<e3ap_message_ack>(report);
    ASSERT_TRUE(refusal);
    EXPECT_EQ(refusal->request_id, client.last_request_id);
    EXPECT_EQ(refusal->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refusal->cause, e3ap_cause::invalid_request);
    EXPECT_TRUE(client.quiet());
    EXPECT_EQ(server.server->metrics().reports_received, 1U);
    EXPECT_EQ(server.server->recent_reports().size(), 1U);

    // The ring keeps the sixteen most recent.
    report.dapp_identifier = *dapp_id;
    for (uint32_t index = 0; index != 20; ++index) {
      report.sequence_identifier = 100 + index;
      ASSERT_NE(client.post(report), 0U);
    }
    EXPECT_TRUE(client.quiet());
    EXPECT_EQ(server.server->metrics().reports_received, 21U);
    const auto ring = server.server->recent_reports();
    ASSERT_EQ(ring.size(), 16U);
    EXPECT_EQ(ring.front().sequence_identifier, std::optional<uint32_t>(104));
    EXPECT_EQ(ring.back().sequence_identifier, std::optional<uint32_t>(119));
    server.server->set_dapp_report_handler(nullptr);
  }
}

// The reports and the ends of the xApp controls have one consumer each: a second one is refused instead of silently
// taking them from the first one, and is taken once the first one cleared its own.
TEST(dapp_e3ap_sctp_server, a_second_report_or_control_end_handler_is_refused)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;
  const auto report_handler      = [](const e3ap_dapp_report_event&) {};
  const auto control_end_handler = [](const e3ap_xapp_control_response_event&) {};

  EXPECT_TRUE(server.server->set_dapp_report_handler(report_handler));
  EXPECT_FALSE(server.server->set_dapp_report_handler(report_handler));
  EXPECT_TRUE(server.server->set_dapp_report_handler(nullptr));
  EXPECT_TRUE(server.server->set_dapp_report_handler(report_handler));
  EXPECT_TRUE(server.server->set_dapp_report_handler(nullptr));

  EXPECT_TRUE(server.server->set_xapp_control_response_handler(control_end_handler));
  EXPECT_FALSE(server.server->set_xapp_control_response_handler(control_end_handler));
  EXPECT_TRUE(server.server->set_xapp_control_response_handler(nullptr));
  EXPECT_TRUE(server.server->set_xapp_control_response_handler(control_end_handler));
  EXPECT_TRUE(server.server->set_xapp_control_response_handler(nullptr));
}

TEST(dapp_e3ap_sctp_server, relays_xapp_control_actions_to_the_named_dapp)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client client(server.server->port(), kind);
    ASSERT_TRUE(client.ok());
    auto dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);

    ASSERT_TRUE(server.server->send_xapp_control_action(*dapp_id, 1, {0x01, 0x02}));
    auto action = client.receive_as<e3ap_xapp_control_action>();
    ASSERT_TRUE(action) << "the xApp control action must reach the dApp on the procedure stream";
    EXPECT_EQ(action->dapp_identifier, *dapp_id);
    EXPECT_EQ(action->ran_function_identifier, 1U);
    EXPECT_EQ(action->xapp_control_data, (std::vector<uint8_t>{0x01, 0x02}));
    EXPECT_FALSE(action->request_ack);
    // The wire requires a sequence: the agent assigns one when the caller has none.
    ASSERT_TRUE(action->sequence_identifier);
    EXPECT_NE(*action->sequence_identifier, 0U);
    const uint32_t assigned = *action->sequence_identifier;
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().xapp_controls_sent == 1; }));
    ASSERT_TRUE(server.server->send_xapp_control_action(*dapp_id, 1, {0x03}));
    action = client.receive_as<e3ap_xapp_control_action>();
    ASSERT_TRUE(action && action->sequence_identifier);
    EXPECT_NE(*action->sequence_identifier, assigned);
    // The caller's sequence is carried as given.
    ASSERT_TRUE(server.server->send_xapp_control_action(*dapp_id, 1, {0x04}, 0, 4242));
    action = client.receive_as<e3ap_xapp_control_action>();
    ASSERT_TRUE(action);
    EXPECT_EQ(action->sequence_identifier, std::optional<uint32_t>(4242));

    // An unknown dApp identifier is counted as dropped, not delivered.
    ASSERT_TRUE(server.server->send_xapp_control_action(static_cast<uint16_t>(*dapp_id + 7), 1, {0x03}));
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().xapp_controls_dropped == 1; }));
    EXPECT_FALSE(server.server->send_xapp_control_action(*dapp_id, 1, {}));
    EXPECT_FALSE(
        server.server->send_xapp_control_action(*dapp_id, 1, std::vector<uint8_t>(e3ap_maximum_fragment_bytes + 1)));
    EXPECT_TRUE(client.quiet());
  }
}

TEST(dapp_e3ap_sctp_server, xapp_control_that_asks_gets_the_dapps_control_response_to_the_handler)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    std::mutex                                    mutex;
    std::vector<e3ap_xapp_control_response_event> seen;
    server.server->set_xapp_control_response_handler([&](const e3ap_xapp_control_response_event& event) {
      std::lock_guard<std::mutex> lock(mutex);
      seen.push_back(event);
    });
    test_client client(server.server->port(), kind);
    auto        dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    const auto records = f.connections->snapshot();
    ASSERT_EQ(records.size(), 1U);
    const uint64_t association_id = records[0].association_id;

    ASSERT_TRUE(server.server->send_xapp_control_action(*dapp_id, 10, {0x0a, 0x0b}, association_id, 555, true));
    auto pdu = client.receive();
    ASSERT_TRUE(pdu);
    const auto* action = std::get_if<e3ap_xapp_control_action>(&pdu->message);
    ASSERT_NE(action, nullptr);
    EXPECT_TRUE(action->request_ack);
    EXPECT_EQ(action->sequence_identifier, std::optional<uint32_t>(555));
    EXPECT_EQ(action->xapp_control_data, (std::vector<uint8_t>{0x0a, 0x0b}));

    // The dApp answers under the PDU identifier of the control.
    e3ap_control_response answer;
    answer.request_id              = pdu->id;
    answer.dapp_identifier         = *dapp_id;
    answer.ran_function_identifier = 10;
    answer.control_identifier      = 3;
    answer.response_code           = e3ap_response_code::positive;
    answer.control_outcome         = {0xc0, 0xff, 0xee};
    e3ap_pdu reply;
    reply.id      = pdu->id;
    reply.message = answer;
    ASSERT_TRUE(client.send(reply));
    ASSERT_TRUE(wait_until([&] {
      std::lock_guard<std::mutex> lock(mutex);
      return seen.size() == 1;
    }));
    {
      std::lock_guard<std::mutex> lock(mutex);
      EXPECT_EQ(seen[0].dapp_identifier, *dapp_id);
      EXPECT_EQ(seen[0].association_id, association_id);
      EXPECT_NE(seen[0].received_ns, 0U);
      EXPECT_EQ(seen[0].response.request_id, pdu->id);
      EXPECT_EQ(seen[0].response.response_code, e3ap_response_code::positive);
      EXPECT_EQ(seen[0].response.ran_function_identifier, 10U);
      EXPECT_EQ(seen[0].response.control_identifier, 3U);
      EXPECT_EQ(seen[0].response.control_outcome, (std::vector<uint8_t>{0xc0, 0xff, 0xee}));
    }
    EXPECT_EQ(server.server->metrics().xapp_control_responses_received, 1U);

    // A refusal by the dApp travels the same way, with its cause.
    ASSERT_TRUE(server.server->send_xapp_control_action(*dapp_id, 10, {0x0c}, association_id, 556, true));
    pdu = client.receive();
    ASSERT_TRUE(pdu);
    ASSERT_TRUE(std::holds_alternative<e3ap_xapp_control_action>(pdu->message));
    answer.request_id    = pdu->id;
    answer.response_code = e3ap_response_code::negative;
    answer.cause         = e3ap_cause::invalid_request;
    answer.detail        = "no such knob";
    answer.control_outcome.clear();
    reply.id      = pdu->id;
    reply.message = answer;
    ASSERT_TRUE(client.send(reply));
    ASSERT_TRUE(wait_until([&] {
      std::lock_guard<std::mutex> lock(mutex);
      return seen.size() == 2;
    }));
    {
      std::lock_guard<std::mutex> lock(mutex);
      EXPECT_EQ(seen[1].response.response_code, e3ap_response_code::negative);
      EXPECT_EQ(seen[1].response.cause, e3ap_cause::invalid_request);
      EXPECT_EQ(seen[1].response.detail, "no such knob");
    }

    // A response under the PDU identifier of a control in flight that names another RAN function is not its answer.
    ASSERT_TRUE(server.server->send_xapp_control_action(*dapp_id, 10, {0x0d}, association_id, 557, true));
    pdu = client.receive();
    ASSERT_TRUE(pdu);
    ASSERT_TRUE(std::holds_alternative<e3ap_xapp_control_action>(pdu->message));
    answer.request_id              = pdu->id;
    answer.ran_function_identifier = 11;
    reply.id                       = pdu->id;
    reply.message                  = answer;
    ASSERT_TRUE(client.send(reply));
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().xapp_control_responses_unmatched == 1; }));
    {
      std::lock_guard<std::mutex> lock(mutex);
      EXPECT_EQ(seen.size(), 2U);
    }
    answer.ran_function_identifier = 10;
    reply.message                  = answer;
    ASSERT_TRUE(client.send(reply));
    ASSERT_TRUE(wait_until([&] {
      std::lock_guard<std::mutex> lock(mutex);
      return seen.size() == 3;
    }));
    {
      std::lock_guard<std::mutex> lock(mutex);
      EXPECT_EQ(seen[2].sequence_identifier, 557U);
      EXPECT_EQ(seen[2].response.ran_function_identifier, 10U);
    }

    // A response naming another dApp is not taken for this one's.
    answer.dapp_identifier = static_cast<uint16_t>(*dapp_id + 1);
    reply.message          = answer;
    ASSERT_TRUE(client.send(reply));
    EXPECT_TRUE(client.quiet()) << "a control response is never answered";
    EXPECT_EQ(server.server->metrics().xapp_control_responses_received, 4U);
    EXPECT_EQ(server.server->metrics().protocol_errors, 1U);
    {
      std::lock_guard<std::mutex> lock(mutex);
      EXPECT_EQ(seen.size(), 3U);
    }
    server.server->set_xapp_control_response_handler(nullptr);
  }
}

namespace {

/// Ends of xApp controls that a test collects from the server thread.
struct xapp_control_ends {
  explicit xapp_control_ends(e3ap_sctp_server& server)
  {
    server.set_xapp_control_response_handler([this](const e3ap_xapp_control_response_event& event) {
      std::lock_guard<std::mutex> lock(mutex);
      seen.push_back(event);
    });
  }

  bool wait_for(std::size_t count)
  {
    return wait_until([&] {
      std::lock_guard<std::mutex> lock(mutex);
      return seen.size() >= count;
    });
  }

  std::vector<e3ap_xapp_control_response_event> all()
  {
    std::lock_guard<std::mutex> lock(mutex);
    return seen;
  }

  std::mutex                                    mutex;
  std::vector<e3ap_xapp_control_response_event> seen;
};

e3ap_xapp_control_request
xapp_request(uint16_t dapp_id, uint64_t token, std::optional<uint32_t> sequence, bool request_ack = true)
{
  e3ap_xapp_control_request request;
  request.dapp_identifier         = dapp_id;
  request.ran_function_identifier = 10;
  request.data                    = {static_cast<uint8_t>(token)};
  request.sequence_identifier     = sequence;
  request.request_ack             = request_ack;
  request.token                   = token;
  return request;
}

/// The dApp's answer to the xApp control that travelled in \p control.
e3ap_pdu xapp_answer(const e3ap_pdu& control, uint16_t dapp_id, std::vector<uint8_t> outcome)
{
  e3ap_control_response answer;
  answer.request_id              = control.id;
  answer.dapp_identifier         = dapp_id;
  answer.ran_function_identifier = 10;
  answer.control_identifier      = 1;
  answer.response_code           = e3ap_response_code::positive;
  answer.control_outcome         = std::move(outcome);
  e3ap_pdu reply;
  reply.id      = control.id;
  reply.message = answer;
  return reply;
}

} // namespace

TEST(dapp_e3ap_sctp_server, xapp_control_answers_name_their_control_by_token_and_sequence_in_any_order)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    xapp_control_ends ends(*server.server);
    test_client       client(server.server->port(), kind);
    auto              dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);

    // Two controls in flight: one with the sequence of its xApp, one for which the agent assigns it.
    ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*dapp_id, 7001, 555)),
              e3ap_xapp_control_admission::queued);
    auto first = client.receive();
    ASSERT_TRUE(first);
    ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*dapp_id, 7002, std::nullopt)),
              e3ap_xapp_control_admission::queued);
    auto second = client.receive();
    ASSERT_TRUE(second);
    const auto* first_action  = std::get_if<e3ap_xapp_control_action>(&first->message);
    const auto* second_action = std::get_if<e3ap_xapp_control_action>(&second->message);
    ASSERT_NE(first_action, nullptr);
    ASSERT_NE(second_action, nullptr);
    EXPECT_TRUE(first_action->request_ack);
    EXPECT_EQ(first_action->sequence_identifier, std::optional<uint32_t>(555));
    ASSERT_TRUE(second_action->sequence_identifier.has_value());
    const uint32_t assigned = *second_action->sequence_identifier;
    EXPECT_NE(assigned, 0U);
    EXPECT_NE(first->id, second->id);

    // The dApp answers the second control first.
    ASSERT_TRUE(client.send(xapp_answer(*second, *dapp_id, {0x02})));
    ASSERT_TRUE(ends.wait_for(1));
    ASSERT_TRUE(client.send(xapp_answer(*first, *dapp_id, {0x01})));
    ASSERT_TRUE(ends.wait_for(2));
    auto seen = ends.all();
    EXPECT_EQ(seen[0].status, e3ap_xapp_control_status::answered);
    EXPECT_EQ(seen[0].token, 7002U);
    EXPECT_EQ(seen[0].sequence_identifier, assigned);
    EXPECT_EQ(seen[0].response.control_outcome, (std::vector<uint8_t>{0x02}));
    EXPECT_EQ(seen[1].status, e3ap_xapp_control_status::answered);
    EXPECT_EQ(seen[1].token, 7001U);
    EXPECT_EQ(seen[1].sequence_identifier, 555U);
    EXPECT_EQ(seen[1].response.control_outcome, (std::vector<uint8_t>{0x01}));
    EXPECT_EQ(seen[1].dapp_identifier, *dapp_id);

    // A second answer to an answered control, and an answer to a control that was never sent, end nothing.
    ASSERT_TRUE(client.send(xapp_answer(*first, *dapp_id, {0x03})));
    e3ap_pdu stray                                            = xapp_answer(*first, *dapp_id, {0x04});
    stray.id                                                  = 123456;
    std::get<e3ap_control_response>(stray.message).request_id = 123456;
    ASSERT_TRUE(client.send(stray));
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().xapp_control_responses_unmatched == 2; }));
    EXPECT_EQ(server.server->metrics().xapp_control_responses_received, 4U);
    EXPECT_EQ(ends.all().size(), 2U);

    // A control that does not ask is not awaited: an answer to it is unmatched too.
    ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*dapp_id, 7003, 556, false)),
              e3ap_xapp_control_admission::queued);
    auto quiet = client.receive();
    ASSERT_TRUE(quiet);
    ASSERT_NE(std::get_if<e3ap_xapp_control_action>(&quiet->message), nullptr);
    EXPECT_FALSE(std::get<e3ap_xapp_control_action>(quiet->message).request_ack);
    ASSERT_TRUE(client.send(xapp_answer(*quiet, *dapp_id, {0x05})));
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().xapp_control_responses_unmatched == 3; }));
    EXPECT_EQ(ends.all().size(), 2U);
    EXPECT_EQ(server.server->metrics().xapp_controls_unanswered, 0U);
    server.server->set_xapp_control_response_handler(nullptr);
  }
}

TEST(dapp_e3ap_sctp_server, submitted_xapp_control_is_refused_at_once_when_nobody_can_receive_it)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    xapp_control_ends ends(*server.server);
    test_client       client(server.server->port(), kind);
    auto              dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);
    const auto records = f.connections->snapshot();
    ASSERT_EQ(records.size(), 1U);

    const auto before = server.server->metrics();
    EXPECT_EQ(server.server->submit_xapp_control(xapp_request(static_cast<uint16_t>(*dapp_id + 9), 1, 1)),
              e3ap_xapp_control_admission::dapp_not_connected);
    auto stale                    = xapp_request(*dapp_id, 2, 2);
    stale.expected_association_id = records[0].association_id + 1000;
    EXPECT_EQ(server.server->submit_xapp_control(std::move(stale)), e3ap_xapp_control_admission::dapp_not_connected);
    auto empty = xapp_request(*dapp_id, 3, 3);
    empty.data.clear();
    EXPECT_EQ(server.server->submit_xapp_control(std::move(empty)), e3ap_xapp_control_admission::invalid);
    auto oversized = xapp_request(*dapp_id, 4, 4);
    oversized.data.assign(e3ap_maximum_fragment_bytes + 1, 0);
    EXPECT_EQ(server.server->submit_xapp_control(std::move(oversized)), e3ap_xapp_control_admission::invalid);

    // Nothing was queued: the dApp hears nothing and no event follows.
    EXPECT_TRUE(client.quiet());
    EXPECT_TRUE(ends.all().empty());
    EXPECT_EQ(server.server->metrics().xapp_controls_sent, before.xapp_controls_sent);
    EXPECT_EQ(server.server->metrics().xapp_controls_dropped, before.xapp_controls_dropped);

    // The association the caller learnt the dApp on is taken.
    auto current                    = xapp_request(*dapp_id, 5, 5);
    current.expected_association_id = records[0].association_id;
    EXPECT_EQ(server.server->submit_xapp_control(std::move(current)), e3ap_xapp_control_admission::queued);
    EXPECT_TRUE(client.receive_as<e3ap_xapp_control_action>());

    // A stopped agent takes nothing.
    client.disconnect();
    server.server->stop();
    EXPECT_EQ(server.server->submit_xapp_control(xapp_request(*dapp_id, 6, 6)),
              e3ap_xapp_control_admission::dapp_not_connected);
    server.server->set_xapp_control_response_handler(nullptr);
  }
}

TEST(dapp_e3ap_sctp_server, queued_xapp_control_that_finds_no_dapp_ends_as_not_delivered)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;
  xapp_control_ends ends(*server.server);
  // The agent flushes its queue while it has an association.
  test_client resident(server.server->port());
  ASSERT_TRUE(resident.setup());

  // The queueing call takes a control for an identifier that no dApp holds. The flush finds nobody.
  ASSERT_TRUE(server.server->send_xapp_control_action(77, 10, {0x01}, 0, 9001, true));
  ASSERT_TRUE(ends.wait_for(1));
  auto seen = ends.all();
  EXPECT_EQ(seen[0].status, e3ap_xapp_control_status::not_delivered);
  EXPECT_EQ(seen[0].dapp_identifier, 77U);
  EXPECT_EQ(seen[0].sequence_identifier, 9001U);
  EXPECT_EQ(seen[0].token, 0U);
  EXPECT_NE(seen[0].received_ns, 0U);
  EXPECT_EQ(server.server->metrics().xapp_controls_dropped, 1U);

  // One that asked for no answer is reported too: it is the only news of it.
  ASSERT_TRUE(server.server->send_xapp_control_action(78, 10, {0x01}));
  ASSERT_TRUE(ends.wait_for(2));
  EXPECT_EQ(ends.all()[1].status, e3ap_xapp_control_status::not_delivered);
  EXPECT_EQ(ends.all()[1].dapp_identifier, 78U);
  server.server->set_xapp_control_response_handler(nullptr);
}

TEST(dapp_e3ap_sctp_server, xapp_control_taken_for_a_dapp_that_is_gone_before_it_leaves_ends_as_not_delivered)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    xapp_control_ends ends(*server.server);
    test_client       client(server.server->port(), kind);
    auto              dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);

    // The report handler runs on the thread of the agent. It holds that thread while the dApp closes its
    // association, then submits a control: the agent still lists the dApp and takes it, and finds the dApp gone
    // when it comes to send. The dApp is the only one, so no later flush would report it.
    std::atomic<e3ap_xapp_control_admission> admission{e3ap_xapp_control_admission::invalid};
    std::atomic<bool>                        in_handler{false};
    std::atomic<bool>                        closed{false};
    server.server->set_dapp_report_handler([&](const e3ap_dapp_report_event& event) {
      in_handler = true;
      wait_until([&] { return closed.load(); });
      admission = server.server->submit_xapp_control(xapp_request(event.dapp_identifier, 4711, 88));
    });
    e3ap_dapp_report report;
    report.dapp_identifier         = *dapp_id;
    report.ran_function_identifier = 10;
    report.report_data             = {0x01};
    report.sequence_identifier     = 1;
    client.post(report);
    ASSERT_TRUE(wait_until([&] { return in_handler.load(); }));
    client.disconnect();
    closed = true;

    ASSERT_TRUE(ends.wait_for(1));
    EXPECT_EQ(admission.load(), e3ap_xapp_control_admission::queued);
    auto seen = ends.all();
    ASSERT_EQ(seen.size(), 1U);
    EXPECT_EQ(seen[0].status, e3ap_xapp_control_status::not_delivered);
    EXPECT_EQ(seen[0].dapp_identifier, *dapp_id);
    EXPECT_EQ(seen[0].token, 4711U);
    EXPECT_EQ(seen[0].sequence_identifier, 88U);
    EXPECT_EQ(server.server->metrics().xapp_controls_sent, 0U);
    EXPECT_EQ(server.server->metrics().xapp_controls_dropped, 1U);
    server.server->set_dapp_report_handler(nullptr);
    server.server->set_xapp_control_response_handler(nullptr);
  }
}

TEST(dapp_e3ap_sctp_server, dapp_that_disconnects_owing_answers_ends_its_xapp_controls)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    xapp_control_ends ends(*server.server);
    test_client       leaving(server.server->port(), kind);
    test_client       staying(server.server->port(), kind);
    auto              leaving_id = leaving.setup();
    auto              staying_id = staying.setup();
    ASSERT_TRUE(leaving_id);
    ASSERT_TRUE(staying_id);

    ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*leaving_id, 1, 11)),
              e3ap_xapp_control_admission::queued);
    ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*leaving_id, 2, 12)),
              e3ap_xapp_control_admission::queued);
    ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*leaving_id, 3, 13, false)),
              e3ap_xapp_control_admission::queued);
    ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*staying_id, 4, 14)),
              e3ap_xapp_control_admission::queued);
    for (int index = 0; index != 3; ++index) {
      ASSERT_TRUE(leaving.receive_as<e3ap_xapp_control_action>());
    }
    auto kept = staying.receive();
    ASSERT_TRUE(kept);

    // The two controls that asked end with the association. The one that did not, and the other dApp's, do not.
    leaving.disconnect();
    ASSERT_TRUE(ends.wait_for(2));
    auto seen = ends.all();
    ASSERT_EQ(seen.size(), 2U);
    for (std::size_t index = 0; index != 2; ++index) {
      EXPECT_EQ(seen[index].status, e3ap_xapp_control_status::dapp_disconnected);
      EXPECT_EQ(seen[index].dapp_identifier, *leaving_id);
      EXPECT_EQ(seen[index].token, index + 1);
      EXPECT_EQ(seen[index].sequence_identifier, 11 + index);
    }
    EXPECT_EQ(server.server->metrics().xapp_controls_unanswered, 2U);

    ASSERT_TRUE(staying.send(xapp_answer(*kept, *staying_id, {0x04})));
    ASSERT_TRUE(ends.wait_for(3));
    EXPECT_EQ(ends.all()[2].status, e3ap_xapp_control_status::answered);
    EXPECT_EQ(ends.all()[2].token, 4U);
    server.server->set_xapp_control_response_handler(nullptr);
  }
}

TEST(dapp_e3ap_sctp_server, answers_a_dapp_owes_are_bounded_and_the_oldest_is_given_up)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    xapp_control_ends ends(*server.server);
    test_client       client(server.server->port(), kind);
    auto              dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);

    std::vector<e3ap_pdu> controls;
    for (uint64_t token = 1; token <= e3ap_maximum_awaited_xapp_answers + 2; ++token) {
      ASSERT_EQ(server.server->submit_xapp_control(xapp_request(*dapp_id, token, static_cast<uint32_t>(100 + token))),
                e3ap_xapp_control_admission::queued);
      auto pdu = client.receive();
      ASSERT_TRUE(pdu);
      controls.push_back(*pdu);
    }
    // The dApp answered none: the two oldest are given up.
    ASSERT_TRUE(ends.wait_for(2));
    auto seen = ends.all();
    ASSERT_EQ(seen.size(), 2U);
    EXPECT_EQ(seen[0].status, e3ap_xapp_control_status::unanswered);
    EXPECT_EQ(seen[0].token, 1U);
    EXPECT_EQ(seen[0].sequence_identifier, 101U);
    EXPECT_EQ(seen[1].status, e3ap_xapp_control_status::unanswered);
    EXPECT_EQ(seen[1].token, 2U);
    EXPECT_EQ(server.server->metrics().xapp_controls_unanswered, 2U);

    // An answer to a control that was given up ends nothing a second time. The newest is still awaited.
    ASSERT_TRUE(client.send(xapp_answer(controls[0], *dapp_id, {0x01})));
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().xapp_control_responses_unmatched == 1; }));
    ASSERT_TRUE(client.send(xapp_answer(controls.back(), *dapp_id, {0x02})));
    ASSERT_TRUE(ends.wait_for(3));
    EXPECT_EQ(ends.all()[2].status, e3ap_xapp_control_status::answered);
    EXPECT_EQ(ends.all()[2].token, e3ap_maximum_awaited_xapp_answers + 2);
    server.server->set_xapp_control_response_handler(nullptr);
  }
}

// ---------------------------------------------------------------------------
// Release
// ---------------------------------------------------------------------------

TEST(dapp_e3ap_sctp_server, enforces_setup_before_procedures_and_takes_a_release_without_answering)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    setup_options options;
    options.instance = instance_of(0xe1);
    {
      test_client client(server.server->port(), kind);
      ASSERT_TRUE(client.ok());
      client.dapp_id = 1;
      auto refused   = client.subscribe(client.crc_request());
      ASSERT_TRUE(refused);
      EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
      EXPECT_EQ(refused->cause, e3ap_cause::setup_required);
      EXPECT_EQ(refused->dapp_identifier, 1U);

      auto dapp_id = client.setup(options);
      ASSERT_EQ(dapp_id, std::optional<uint16_t>(1));
      auto accepted = client.subscribe(client.crc_request());
      ASSERT_TRUE(accepted);
      ASSERT_EQ(accepted->response_code, e3ap_response_code::positive) << accepted->detail;
      EXPECT_TRUE(f.store->has_active(telemetry_stream_pusch_crc));

      ASSERT_NE(client.post(e3ap_release_message{*dapp_id}), 0U);
      // Not answered: the association closes with nothing sent before.
      auto seen = client.drain_until_closed();
      ASSERT_TRUE(seen) << "the association stayed open after a release";
      EXPECT_TRUE(seen->empty()) << "a release is not acknowledged";
    }
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
    EXPECT_FALSE(f.store->has_active(telemetry_stream_pusch_crc));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
    EXPECT_EQ(server.server->metrics().subscriptions_removed, 1U);
    EXPECT_EQ(server.server->metrics().releases_sent, 0U);
    EXPECT_TRUE(f.connections->snapshot().empty());
    // Nothing is parked for a dApp that released: its identifier is free, and the same instance
    // starts afresh, even within the grace.
    EXPECT_TRUE(server.server->send_xapp_control_action(1, 10, {1})) << "identifier 1 is parked";
    test_client back(server.server->port(), kind);
    EXPECT_EQ(back.setup(options), std::optional<uint16_t>(2));
    EXPECT_EQ(server.server->metrics().sessions_restored, 0U);
    auto fresh = back.subscribe(back.crc_request());
    ASSERT_TRUE(fresh);
    EXPECT_EQ(fresh->subscription_id, std::optional<uint16_t>(1));
  }
}

TEST(dapp_e3ap_sctp_server, tells_an_idle_dapp_that_the_session_ends_before_closing_it)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const auto& kind : every_peer()) {
    SCOPED_TRACE(kind.name);
    fixture f;
    auto    config                = test_server_config();
    config.transport.idle_timeout = std::chrono::milliseconds(150);
    auto server                   = e3ap_sctp_server::create(&f.service, f.store, config);
    ASSERT_TRUE(server);
    setup_options options;
    options.instance = instance_of(0xf1);
    test_client peer(server.server->port(), kind);
    ASSERT_EQ(peer.setup(options), std::optional<uint16_t>(1));
    const auto started = std::chrono::steady_clock::now();
    auto       seen    = peer.drain_until_closed();
    ASSERT_TRUE(seen) << "an idle association without subscriptions stayed open";
    EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(100));
    ASSERT_EQ(seen->size(), 1U);
    const auto* release = std::get_if<e3ap_release_message>(&seen->front().message);
    ASSERT_NE(release, nullptr) << "closed without a release";
    EXPECT_EQ(release->dapp_identifier, 1U);
    ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 0; }));
    EXPECT_EQ(server.server->metrics().releases_sent, 1U);
    EXPECT_EQ(server.server->metrics().transport.idle_closures, 1U);
    // The RAN released the dApp: it does not count on its identifier, and none is kept for it.
    test_client back(server.server->port(), kind);
    EXPECT_EQ(back.setup(options), std::optional<uint16_t>(2));
    EXPECT_EQ(server.server->metrics().sessions_restored, 0U);
  }
}

TEST(dapp_e3ap_sctp_server, stop_releases_every_set_up_dapp_and_closes_the_others)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config                        = full_rate_config();
  config.transport.maximum_associations = 16;
  auto server                           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server);
  std::vector<std::unique_ptr<test_client>> dapps;
  uint8_t                                   tag = 0;
  for (const auto& kind : every_peer()) {
    dapps.push_back(std::make_unique<test_client>(server.server->port(), kind));
    setup_options options;
    options.instance = instance_of(++tag);
    ASSERT_TRUE(dapps.back()->setup(options));
  }
  // One with a subscription (idle rules do not apply to shutdown), one that never set up.
  ASSERT_TRUE(dapps[0]->subscribe(dapps[0]->crc_request()));
  test_client silent(server.server->port());
  ASSERT_TRUE(silent.ok());
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.live_associations == 5; }));

  const auto started = std::chrono::steady_clock::now();
  server.server->stop();
  const auto took = std::chrono::steady_clock::now() - started;
  EXPECT_LT(took, std::chrono::milliseconds(450)) << "stop() waited out its bound although every peer was reachable";
  for (auto& dapp : dapps) {
    SCOPED_TRACE(dapp->kind.name);
    auto seen = dapp->drain_until_closed();
    ASSERT_TRUE(seen);
    ASSERT_EQ(seen->size(), 1U);
    const auto* release = std::get_if<e3ap_release_message>(&seen->front().message);
    ASSERT_NE(release, nullptr);
    EXPECT_EQ(release->dapp_identifier, dapp->dapp_id);
  }
  auto seen = silent.drain_until_closed();
  ASSERT_TRUE(seen);
  EXPECT_TRUE(seen->empty()) << "an association without a dApp identifier has nobody to release";
  const auto metrics = server.server->metrics();
  EXPECT_EQ(metrics.releases_sent, 4U);
  EXPECT_EQ(metrics.live_subscriptions, 0U);
  EXPECT_EQ(metrics.subscriptions_removed, 1U);
  EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
  EXPECT_TRUE(f.connections->snapshot().empty());
  // Stopping again, and destroying a stopped server, are harmless.
  server.server->stop();
  EXPECT_EQ(server.server->metrics().releases_sent, 4U);
}

TEST(dapp_e3ap_sctp_server, stop_returns_at_once_when_nobody_is_connected)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config());
  ASSERT_TRUE(server);
  const auto started = std::chrono::steady_clock::now();
  server.server->stop();
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(200));
  EXPECT_EQ(server.server->metrics().releases_sent, 0U);
}

// ---------------------------------------------------------------------------
// Indications
// ---------------------------------------------------------------------------

TEST(dapp_e3ap_sctp_server, streams_fragmented_telemetry_indications_to_subscribers)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client client(server.server->port(), protobuf ? shared_protobuf() : shared_aper());
    ASSERT_TRUE(client.ok());
    auto dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);

    telemetry_subscription_data   data;
    telemetry_subscription_config config;
    config.telemetry_id = telemetry_id_pusch_symbols;
    config.rnti_filter  = {0x4601};
    data.configs.push_back(config);
    auto data_bytes = e3ap_codec::encode(data);
    ASSERT_TRUE(data_bytes) << data_bytes.detail;

    auto subscription                  = client.crc_request();
    subscription.telemetry_identifiers = {telemetry_id_pusch_symbols, telemetry_id_pusch_crc};
    subscription.subscription_data     = *data_bytes.value;
    auto response                      = client.subscribe(subscription);
    ASSERT_TRUE(response);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    ASSERT_TRUE(response->subscription_id);
    EXPECT_TRUE(f.store->has_active(telemetry_stream_pusch_symbols));
    const auto connection_snapshot = f.connections->snapshot();
    ASSERT_EQ(connection_snapshot.size(), 1U);
    ASSERT_EQ(connection_snapshot[0].subscriptions.size(), 1U);
    EXPECT_EQ(connection_snapshot[0].dapp_name, "test-dapp");
    EXPECT_EQ(connection_snapshot[0].subscriptions[0].telemetry_identifiers,
              (std::vector<uint16_t>{telemetry_id_pusch_symbols, telemetry_id_pusch_crc}));

    // A large PUSCH symbol vector must arrive as several fragments; a filtered
    // RNTI and a CRC record are published alongside it.
    std::vector<std::complex<float>> symbols(273 * 12 * 13);
    for (std::size_t index = 0; index != symbols.size(); ++index) {
      symbols[index] = {static_cast<float>(index % 97), 1.0F};
    }
    pusch_symbols_diagnostic event;
    event.rnti              = 0x4601;
    event.slot              = slot_point{1, 20, 3};
    event.nof_prb           = 273;
    event.nof_data_symbols  = 13;
    event.nof_layers        = 1;
    event.mod_bits          = 8;
    event.sinr_dB           = 25.0F;
    event.equalized_symbols = symbols;
    // The publisher never waits for the agent: an object published while the agent holds the queue of the store is a
    // counted drop, and is published again here. Each object is published once the agent has taken the one before.
    const auto deliver = [&](const auto& publish, uint64_t objects) {
      for (unsigned attempt = 0; attempt != 20; ++attempt) {
        const uint64_t dropped = f.publisher->metrics().dropped;
        publish();
        if (f.publisher->metrics().dropped != dropped) {
          continue;
        }
        for (unsigned i = 0; i != 5000; ++i) {
          const auto metrics = server.server->metrics();
          if (metrics.indications_sent + metrics.indications_filtered >= objects) {
            return true;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
      }
      return false;
    };
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_symbols, 0x4601));
    ASSERT_TRUE(deliver([&]() { f.publisher->on_pusch_symbols(event); }, 1));
    // filtered out by the subscription config
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_symbols, 0x4602));
    ASSERT_TRUE(deliver(
        [&]() {
          event.rnti = 0x4602;
          f.publisher->on_pusch_symbols(event);
        },
        2));
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_crc, 0x4601));
    ASSERT_TRUE(deliver([&]() { publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true}); }, 3));

    struct assembly {
      std::vector<uint8_t>    bytes;
      uint32_t                next{};
      std::optional<uint64_t> sequence;
      std::optional<uint32_t> total;
    };
    std::map<uint16_t, assembly>             assemblies;
    std::map<uint16_t, telemetry_indication> decoded_by_id;
    std::map<uint16_t, uint32_t>             fragments_by_id;
    while (decoded_by_id.size() < 2) {
      auto indication = client.receive_as<e3ap_indication_message>();
      if (!indication) {
        const auto agent     = server.server->metrics();
        const auto published = f.publisher->metrics();
        FAIL() << "indication stream stalled: sent=" << agent.indications_sent
               << " dropped=" << agent.indications_dropped << " filtered=" << agent.indications_filtered
               << " published=" << published.published << " publisher_dropped=" << published.dropped
               << " rate_limited=" << published.rate_limited << " no_subscription=" << published.no_subscription
               << " oversized=" << published.oversized << " fragments=" << fragments_by_id.size();
      }
      EXPECT_EQ(indication->dapp_identifier, *dapp_id);
      EXPECT_EQ(indication->ran_function_identifier, e3ap_ran_function_telemetry);
      ASSERT_TRUE(indication->telemetry_identifier);
      ASSERT_TRUE(indication->subscription_id);
      ASSERT_TRUE(indication->sequence);
      EXPECT_EQ(*indication->subscription_id, *response->subscription_id);
      EXPECT_LE(indication->protocol_data.size(), e3ap_maximum_fragment_bytes);
      auto& item = assemblies[*indication->telemetry_identifier];
      ASSERT_EQ(indication->fragment_index, item.next);
      // Every fragment of one object names the same subscription, sequence and total.
      ASSERT_TRUE(indication->payload_bytes);
      if (item.next == 0) {
        item.sequence = indication->sequence;
        item.total    = indication->payload_bytes;
      }
      EXPECT_EQ(indication->sequence, item.sequence);
      EXPECT_EQ(indication->payload_bytes, item.total);
      item.bytes.insert(item.bytes.end(), indication->protocol_data.begin(), indication->protocol_data.end());
      ++item.next;
      if (item.next != indication->fragment_count) {
        continue;
      }
      EXPECT_EQ(item.bytes.size(), *indication->payload_bytes);
      auto decoded = e3ap_codec::decode_telemetry(item.bytes);
      ASSERT_TRUE(decoded) << decoded.detail;
      EXPECT_EQ(decoded.value->telemetry_id, *indication->telemetry_identifier);
      // The agent numbers the indications of each telemetry of the subscription from one. The sequence of the
      // record is the number that the producer gave the object, over all its streams.
      EXPECT_EQ(*indication->sequence, 1U);
      EXPECT_GE(decoded.value->sequence, 1U);
      decoded_by_id[decoded.value->telemetry_id]   = *decoded.value;
      fragments_by_id[decoded.value->telemetry_id] = indication->fragment_count;
      assemblies.erase(*indication->telemetry_identifier);
    }
    ASSERT_EQ(decoded_by_id.count(telemetry_id_pusch_symbols), 1U);
    ASSERT_EQ(decoded_by_id.count(telemetry_id_pusch_crc), 1U);
    EXPECT_GT(fragments_by_id[telemetry_id_pusch_symbols], 1U);
    EXPECT_EQ(fragments_by_id[telemetry_id_pusch_crc], 1U);
    const auto& record = std::get<pusch_symbols_record>(decoded_by_id[telemetry_id_pusch_symbols].object);
    EXPECT_EQ(record.rnti, 0x4601) << "the RNTI filter must drop 0x4602";
    EXPECT_EQ(record.nof_prb, 273U);
    EXPECT_EQ(record.equalized_symbols.size(), symbols.size() * sizeof(std::complex<float>));
    EXPECT_EQ(std::memcmp(record.equalized_symbols.data(), symbols.data(), record.equalized_symbols.size()), 0);
    EXPECT_TRUE(std::get<pusch_crc_record>(decoded_by_id[telemetry_id_pusch_crc].object).crc_ok);
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().indications_filtered == 1; }));
    EXPECT_EQ(server.server->metrics().indications_sent, 2U);
    EXPECT_EQ(server.server->metrics().indications_not_representable, 0U);

    // Deleting the subscription releases the store slots and stops the stream.
    auto removed = client.remove(*response->subscription_id);
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->response_code, e3ap_response_code::positive);
    EXPECT_FALSE(f.store->has_active(telemetry_stream_pusch_symbols));
    EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
  }
}

TEST(dapp_e3ap_sctp_server, drops_objects_above_one_message_for_peers_without_fragmentation)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // What decides is the fragmentation capability, not the grammar: a root-grammar peer and a
  // shared-grammar peer that did not ask for fragments are treated alike.
  for (const auto& kind : {root_aper(),
                           root_protobuf(),
                           shared_with({e3ap_capability::by_reference, e3ap_capability::subscription_modification}),
                           shared_with(e3ap_capabilities{}, true)}) {
    SCOPED_TRACE(testing::Message() << kind.name << (kind.protobuf ? " Protobuf" : " APER"));
    fixture f;
    auto    server = e3ap_sctp_server::create(&f.service, f.store, full_rate_config(), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port(), kind);
    ASSERT_TRUE(peer.ok());
    const auto dapp_id = peer.setup();
    ASSERT_TRUE(dapp_id);
    auto subscription                  = peer.crc_request();
    subscription.telemetry_identifiers = {telemetry_id_pusch_symbols, telemetry_id_pusch_crc};
    auto granted                       = peer.subscribe(subscription);
    ASSERT_TRUE(granted);
    EXPECT_EQ(granted->response_code, e3ap_response_code::positive);
    EXPECT_TRUE(f.store->has_active(telemetry_stream_pusch_symbols));

    // A 273-PRB symbol object encodes to hundreds of KiB: far beyond the 32 KiB of one
    // protocolData, so it is dropped and counted; the CRC record that follows it still arrives.
    std::vector<std::complex<float>> symbols(273 * 12 * 13);
    pusch_symbols_diagnostic         event;
    event.rnti              = 0x4601;
    event.slot              = slot_point{1, 20, 3};
    event.nof_prb           = 273;
    event.nof_data_symbols  = 13;
    event.nof_layers        = 1;
    event.mod_bits          = 8;
    event.equalized_symbols = symbols;
    // The publisher never waits for the agent: an object published while the agent holds the queue of the store is a
    // counted drop of the store, and is published again here. Each object is published once the agent has taken the
    // one before (sent, or dropped by the agent as too large for one message).
    const auto deliver = [&](const auto& publish, uint64_t objects) {
      for (unsigned attempt = 0; attempt != 20; ++attempt) {
        const uint64_t dropped = f.publisher->metrics().dropped;
        publish();
        if (f.publisher->metrics().dropped != dropped) {
          continue;
        }
        for (unsigned i = 0; i != 5000; ++i) {
          const auto metrics = server.server->metrics();
          if (metrics.indications_sent + metrics.indications_dropped >= objects) {
            return true;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
      }
      return false;
    };
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_symbols, 0x4601));
    ASSERT_TRUE(deliver([&]() { f.publisher->on_pusch_symbols(event); }, 1));
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_crc, 0x4601));
    ASSERT_TRUE(deliver([&]() { publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, false}); }, 2));
    auto indication = peer.receive_as<e3ap_indication_message>();
    ASSERT_TRUE(indication);
    EXPECT_EQ(indication->fragment_count, 1U);
    auto record = e3ap_codec::decode_telemetry(indication->protocol_data);
    ASSERT_TRUE(record) << record.detail;
    EXPECT_EQ(record.value->telemetry_id, telemetry_id_pusch_crc);
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().indications_not_representable == 1; }));
    EXPECT_EQ(server.server->metrics().indications_dropped, 1U) << "counted among the drops too";
    EXPECT_EQ(server.server->metrics().indications_sent, 1U);
    // And in the counters of the subscription, which the inventory states.
    std::optional<ocudu::ran_functions::counter_record> row;
    for (const auto& item : ocudu::ran_functions::function_counter_table::instance().snapshot()) {
      if (item.key.interface == ocudu::ran_functions::counted_interface::e3 &&
          item.key.ran_function_id == subscription.ran_function_identifier && item.key.peer == *dapp_id &&
          item.key.subscription == granted->subscription_id) {
        row = item;
      }
    }
    ASSERT_TRUE(row) << "the subscription has its row while it exists";
    EXPECT_EQ(row->indications_sent, 1U);
    EXPECT_EQ(row->indications_dropped, 1U);
  }
}

TEST(dapp_e3ap_sctp_server, delivers_large_tensors_by_reference_through_a_shared_region)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool protobuf : {false, true}) {
    SCOPED_TRACE(protobuf);
    fixture f;
    auto    config            = full_rate_config();
    config.shared_region_rows = 2;
    auto server               = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server) << server.detail;
    // By reference needs its own capability and no other: the record without its tensor fits one message.
    test_client client(server.server->port(), shared_with({e3ap_capability::by_reference}, protobuf));
    ASSERT_TRUE(client.ok());
    auto dapp_id = client.setup();
    ASSERT_TRUE(dapp_id);

    auto subscription                       = client.crc_request();
    subscription.telemetry_identifiers      = {telemetry_id_pusch_symbols, telemetry_id_pusch_crc};
    subscription.delivery_mode              = e3ap_delivery_mode::by_reference;
    subscription.minimum_by_reference_bytes = 1024;
    auto response                           = client.subscribe(subscription);
    ASSERT_TRUE(response);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    ASSERT_TRUE(response->shared_region) << "by-reference subscriptions advertise their region";
    const auto region = *response->shared_region;
    EXPECT_EQ(region.memory_domain, e3ap_memory_domain::shared_fd);
    EXPECT_EQ(region.nof_rows, 2U);
    EXPECT_EQ(region.header_bytes, 64U);
    EXPECT_GE(region.row_bytes, 64U + 4 * 1024 * 1024);
    EXPECT_EQ(region.region_bytes, 64U + region.row_bytes * 2);

    // The descriptor of the region arrived on the data channel before the response; the mapping is read-only.
    const auto* mapping = client.region(region.region_name);
    ASSERT_NE(mapping, nullptr) << "region " << region.region_name << " must have arrived: " << client.channel.error();
    EXPECT_EQ(mapping->layout().region_bytes, region.region_bytes);
    EXPECT_EQ(mapping->layout().row_bytes, region.row_bytes);
    EXPECT_NE(::access(("/dev/shm/" + region.region_name).c_str(), F_OK), 0);
    const void* base   = mapping->data();
    const auto* header = static_cast<const ocudu_e3_shared_region_header_v1*>(base);
    EXPECT_EQ(header->magic, OCUDU_E3_SHARED_REGION_MAGIC_V1);
    EXPECT_EQ(header->nof_rows, 2U);
    EXPECT_EQ(header->row_bytes, region.row_bytes);
    EXPECT_EQ(header->write_index, OCUDU_E3_SHARED_REGION_NO_ROW);

    EXPECT_TRUE(f.store->has_active(telemetry_stream_pusch_symbols));
    std::vector<std::complex<float>> symbols(273 * 12 * 13);
    for (std::size_t index = 0; index != symbols.size(); ++index) {
      symbols[index] = {static_cast<float>(index % 89), -2.0F};
    }
    pusch_symbols_diagnostic event;
    event.rnti              = 0x4601;
    event.slot              = slot_point{1, 20, 3};
    event.nof_prb           = 273;
    event.nof_data_symbols  = 13;
    event.nof_layers        = 1;
    event.mod_bits          = 8;
    event.equalized_symbols = symbols;
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_symbols, 0x4601));
    f.publisher->on_pusch_symbols(event);
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_crc, 0x4601));
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true});

    bool saw_symbols = false;
    bool saw_crc     = false;
    while (!(saw_symbols && saw_crc)) {
      auto indication = client.receive_as<e3ap_indication_message>();
      ASSERT_TRUE(indication) << "indication stream stalled";
      ASSERT_TRUE(indication->telemetry_identifier);
      if (*indication->telemetry_identifier == telemetry_id_pusch_crc) {
        // One byte: below the by-reference threshold, so it stays in band.
        EXPECT_FALSE(indication->by_reference);
        saw_crc = true;
        continue;
      }
      ASSERT_EQ(*indication->telemetry_identifier, telemetry_id_pusch_symbols);
      EXPECT_EQ(indication->fragment_count, 1U) << "the record without its tensor fits one fragment";
      ASSERT_TRUE(indication->by_reference) << "large tensors must be delivered by reference";
      const auto& descriptor = *indication->by_reference;
      EXPECT_EQ(descriptor.byte_length, symbols.size() * sizeof(std::complex<float>));
      ASSERT_TRUE(descriptor.element_type);
      EXPECT_EQ(*descriptor.element_type, e3ap_element_type::complex_fp32);
      ASSERT_TRUE(std::holds_alternative<e3ap_posix_shared_location>(descriptor.location));
      const auto& location = std::get<e3ap_posix_shared_location>(descriptor.location);
      EXPECT_EQ(location.region_name, region.region_name);
      EXPECT_EQ(location.row_index, 0U);
      EXPECT_EQ(location.byte_offset, 64U + 64U);
      // The record itself arrived with its bulk field empty.
      auto decoded = e3ap_codec::decode_telemetry(indication->protocol_data);
      ASSERT_TRUE(decoded) << decoded.detail;
      const auto& record = std::get<pusch_symbols_record>(decoded.value->object);
      EXPECT_EQ(record.rnti, 0x4601);
      EXPECT_TRUE(record.equalized_symbols.empty());
      // Read the row like a dApp: check the generation before and after the copy.
      const auto* bytes = static_cast<const uint8_t*>(base);
      const auto* row_header =
          reinterpret_cast<const ocudu_e3_shared_row_header_v1*>(bytes + 64 + region.row_bytes * location.row_index);
      EXPECT_EQ(__atomic_load_n(&row_header->generation, __ATOMIC_ACQUIRE), descriptor.generation);
      EXPECT_EQ(row_header->byte_length, descriptor.byte_length);
      EXPECT_EQ(row_header->telemetry_id, telemetry_id_pusch_symbols);
      EXPECT_EQ(row_header->sequence, decoded.value->sequence);
      std::vector<uint8_t> copy(bytes + location.byte_offset, bytes + location.byte_offset + descriptor.byte_length);
      EXPECT_EQ(__atomic_load_n(&row_header->generation, __ATOMIC_ACQUIRE), descriptor.generation);
      EXPECT_EQ(std::memcmp(copy.data(), symbols.data(), copy.size()), 0);
      EXPECT_EQ(header->write_index, 0U);
      EXPECT_EQ(header->generation, descriptor.generation);
      saw_symbols = true;
    }
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().indications_by_reference == 1; }));
    EXPECT_EQ(server.server->metrics().indications_not_representable, 0U);

    // Deleting the subscription withdraws the region from the dApp and frees it.
    auto removed = client.remove(*response->subscription_id);
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->response_code, e3ap_response_code::positive);
    EXPECT_FALSE(region_exists(client, region.region_name));
    EXPECT_EQ(server.server->metrics().shared_regions, 0U);
    EXPECT_EQ(server.server->metrics().data_channel.revocations_sent, 1U);
  }
}

TEST(dapp_e3ap_sctp_server, shared_region_budget_and_quota_reject_without_store_leaks)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // One region of one row of 64 KiB is 65664 octets.
  const auto refusal_of = [](uint64_t budget, uint64_t quota_bytes, uint32_t quota_regions) {
    fixture f;
    auto    config                              = test_server_config();
    config.maximum_payload_bytes                = 65536;
    config.shared_region_rows                   = 1;
    config.maximum_shared_region_bytes          = budget;
    config.maximum_shared_region_bytes_per_dapp = quota_bytes;
    config.maximum_shared_regions_per_dapp      = quota_regions;
    auto server                                 = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    EXPECT_TRUE(server);
    test_client peer(server.server->port());
    EXPECT_TRUE(peer.setup());
    auto request          = peer.crc_request();
    request.delivery_mode = e3ap_delivery_mode::by_reference;
    auto response         = peer.subscribe(request);
    EXPECT_TRUE(response);
    const bool refused = response && response->response_code == e3ap_response_code::negative;
    if (refused) {
      EXPECT_EQ(response->cause, e3ap_cause::resource_exhausted);
      // A refusal leaves nothing behind: no store subscription, no region, no descriptor at the dApp.
      EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
      EXPECT_EQ(server.server->metrics().live_subscriptions, 0U);
      EXPECT_EQ(server.server->metrics().shared_regions, 0U);
      EXPECT_EQ(server.server->metrics().data_channel.regions_sent, 0U);
      // In band the dApp is served all the same.
      request.delivery_mode = e3ap_delivery_mode::in_band;
      auto in_band          = peer.subscribe(request);
      EXPECT_TRUE(in_band && in_band->response_code == e3ap_response_code::positive);
    }
    return refused;
  };
  EXPECT_FALSE(refusal_of(65664, 65664, 1));
  EXPECT_TRUE(refusal_of(65663, 65664, 1)) << "aggregate budget";
  EXPECT_TRUE(refusal_of(65664, 65663, 1)) << "bytes per dApp";
}

TEST(dapp_e3ap_sctp_server, subscriptions_by_reference_share_one_region_and_one_store_subscription_per_stream)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    config                        = full_rate_config();
  config.maximum_payload_bytes          = 65536;
  config.shared_region_rows             = 4;
  config.transport.maximum_associations = 8;
  auto server                           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server);
  std::vector<std::unique_ptr<test_client>> peers;
  std::vector<e3ap_subscription_response>   granted;
  for (unsigned index = 0; index != 4; ++index) {
    peers.push_back(std::make_unique<test_client>(server.server->port()));
    ASSERT_TRUE(peers.back()->setup());
    auto request                       = peers.back()->crc_request();
    request.delivery_mode              = e3ap_delivery_mode::by_reference;
    request.minimum_by_reference_bytes = 0;
    auto response                      = peers.back()->subscribe(request);
    ASSERT_TRUE(response && response->shared_region);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    granted.push_back(*response);
  }
  // Four dApps, one region, one subscription in the store.
  for (const auto& response : granted) {
    EXPECT_EQ(response.shared_region->region_name, granted.front().shared_region->region_name);
  }
  EXPECT_EQ(server.server->metrics().shared_regions, 1U);
  EXPECT_EQ(server.server->metrics().shared_region_bytes, granted.front().shared_region->region_bytes);
  EXPECT_EQ(server.server->metrics().data_channel.regions_sent, 4U);
  EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 1U);
  // A second subscription of the same dApp uses the region it already holds: no second descriptor.
  auto second                       = peers.front()->crc_request();
  second.delivery_mode              = e3ap_delivery_mode::by_reference;
  second.minimum_by_reference_bytes = 0;
  second.periodicity                = std::chrono::microseconds(1000);
  auto second_granted               = peers.front()->subscribe(second);
  ASSERT_TRUE(second_granted && second_granted->shared_region);
  EXPECT_EQ(second_granted->shared_region->region_name, granted.front().shared_region->region_name);
  EXPECT_EQ(server.server->metrics().data_channel.regions_sent, 4U);
  // Other store parameters, another feed.
  EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 2U);
  ASSERT_TRUE(peers.front()->remove(*second_granted->subscription_id));
  EXPECT_EQ(f.store->subscriptions().subscriptions.size(), 1U);
  EXPECT_TRUE(region_exists(*peers.front(), granted.front().shared_region->region_name));

  // Every object is written once and every dApp is pointed at the same row.
  for (unsigned object = 0; object != 3; ++object) {
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3 + object}, true});
    std::optional<e3ap_tensor_descriptor> first;
    for (auto& peer : peers) {
      auto indication = peer->receive_as<e3ap_indication_message>();
      ASSERT_TRUE(indication);
      ASSERT_TRUE(indication->by_reference);
      ASSERT_TRUE(indication->by_reference->lease_expiry_ns);
      EXPECT_EQ(indication->by_reference->memory_domain, e3ap_memory_domain::shared_fd);
      const auto& location = std::get<e3ap_posix_shared_location>(indication->by_reference->location);
      EXPECT_EQ(location.region_name, granted.front().shared_region->region_name);
      if (!first) {
        first = indication->by_reference;
      } else {
        EXPECT_EQ(std::get<e3ap_posix_shared_location>(first->location).row_index, location.row_index);
        EXPECT_EQ(first->generation, indication->by_reference->generation);
      }
      const auto* mapping = peer->region(location.region_name);
      ASSERT_NE(mapping, nullptr);
      std::vector<uint8_t> copy(indication->by_reference->byte_length);
      EXPECT_TRUE(mapping->read(location.row_index,
                                location.byte_offset,
                                indication->by_reference->byte_length,
                                indication->by_reference->generation,
                                copy.data()));
    }
  }
  EXPECT_EQ(server.server->metrics().indications_by_reference, 12U);
  // The region lives as long as one dApp uses it, and each dApp that leaves is told so.
  for (unsigned index = 0; index != 3; ++index) {
    ASSERT_TRUE(peers[index]->remove(*granted[index].subscription_id));
    EXPECT_FALSE(region_exists(*peers[index], granted[index].shared_region->region_name));
    EXPECT_EQ(server.server->metrics().shared_regions, 1U);
  }
  peers[3]->disconnect();
  EXPECT_TRUE(wait_until([&] { return server.server->metrics().shared_regions == 0; }));
  EXPECT_TRUE(wait_until([&] { return f.store->subscriptions().subscriptions.empty(); }));
}

TEST(dapp_e3ap_sctp_server, by_reference_sessions_leave_no_descriptor_and_no_region_on_any_exit_path)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  const auto open_descriptors = [] {
    std::size_t count = 0;
    DIR*        dir   = ::opendir("/proc/self/fd");
    while (dir != nullptr && ::readdir(dir) != nullptr) {
      ++count;
    }
    if (dir != nullptr) {
      ::closedir(dir);
    }
    return count;
  };
  fixture f;
  auto    config                        = full_rate_config();
  config.maximum_payload_bytes          = 65536;
  config.transport.maximum_associations = 8;
  // Parked identifiers are of no interest here and would run out.
  config.restore_grace = std::chrono::seconds(0);
  auto server          = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server);
  const std::size_t before = open_descriptors();
  for (unsigned cycle = 0; cycle != 200; ++cycle) {
    SCOPED_TRACE(cycle);
    test_client peer(server.server->port());
    ASSERT_TRUE(peer.setup());
    auto request                       = peer.crc_request();
    request.delivery_mode              = e3ap_delivery_mode::by_reference;
    request.minimum_by_reference_bytes = 0;
    auto granted                       = peer.subscribe(request);
    ASSERT_TRUE(granted && granted->shared_region);
    ASSERT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
    ASSERT_TRUE(region_exists(peer, granted->shared_region->region_name));
    switch (cycle % 5) {
      case 0:
        // Delete, then release.
        ASSERT_TRUE(peer.remove(*granted->subscription_id));
        ASSERT_TRUE(peer.post(e3ap_release_message{peer.dapp_id}));
        break;
      case 1:
        // Release with the subscription live.
        ASSERT_TRUE(peer.post(e3ap_release_message{peer.dapp_id}));
        break;
      case 2: {
        // Modification to in band, then the association is lost.
        e3ap_subscription_modification modification;
        modification.dapp_identifier = peer.dapp_id;
        modification.subscription_id = *granted->subscription_id;
        modification.delivery_mode   = e3ap_delivery_mode::in_band;
        ASSERT_TRUE(peer.modify(modification));
        break;
      }
      case 3:
        // The data channel is lost first, then the association.
        peer.channel.disconnect();
        break;
      default:
        // The association is lost with everything live.
        break;
    }
    peer.disconnect();
    ASSERT_TRUE(wait_until([&] {
      const auto metrics = server.server->metrics();
      return metrics.transport.live_associations == 0 && metrics.shared_regions == 0 &&
             metrics.data_channel.live_connections == 0;
    }));
  }
  EXPECT_TRUE(f.store->subscriptions().subscriptions.empty());
  EXPECT_EQ(server.server->metrics().shared_region_bytes, 0U);
  EXPECT_EQ(open_descriptors(), before);
  // The agent stops with a session live: nothing remains either.
  {
    test_client peer(server.server->port());
    ASSERT_TRUE(peer.setup());
    auto request          = peer.crc_request();
    request.delivery_mode = e3ap_delivery_mode::by_reference;
    ASSERT_TRUE(peer.subscribe(request));
    server.server->stop();
    EXPECT_TRUE(wait_until([&] { return server.server->metrics().shared_regions == 0; }));
  }
  server.server.reset();
  // The listening socket and the poller of the data channel went with the agent.
  EXPECT_LT(open_descriptors(), before);
}

TEST(dapp_e3ap_sctp_server, reclaims_the_slot_of_a_peer_that_vanishes_with_output_pending)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // A subscriber that dies while indications are queued for it must not pin an
  // association slot: with a single slot, a second peer has to be accepted.
  fixture f;
  auto    config                        = test_server_config();
  config.transport.maximum_associations = 1;
  config.transport.close_grace          = std::chrono::milliseconds(200);
  auto server                           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server) << server.detail;
  {
    test_client victim(server.server->port());
    ASSERT_TRUE(victim.ok());
    auto dapp_id = victim.setup();
    ASSERT_TRUE(dapp_id);
    e3ap_pdu pdu;
    pdu.id = 9;
    e3ap_subscription_request subscription;
    subscription.dapp_identifier         = *dapp_id;
    subscription.ran_function_identifier = e3ap_ran_function_telemetry;
    subscription.telemetry_identifiers   = {telemetry_id_pusch_symbols};
    pdu.message                          = subscription;
    ASSERT_TRUE(victim.send(pdu));
    auto response = victim.receive_as<e3ap_subscription_response>();
    ASSERT_TRUE(response);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    ASSERT_TRUE(wait_until([&] { return f.store->has_active(telemetry_stream_pusch_symbols); }));

    // Queue far more than the peer will ever read, then let it vanish without a release.
    std::vector<std::complex<float>> symbols(273 * 12 * 13, {1.0F, 0.0F});
    pusch_symbols_diagnostic         event;
    event.rnti              = 0x4601;
    event.slot              = slot_point{1, 1, 1};
    event.nof_prb           = 273;
    event.nof_data_symbols  = 13;
    event.nof_layers        = 1;
    event.mod_bits          = 2;
    event.equalized_symbols = symbols;
    for (unsigned index = 0; index != 200; ++index) {
      f.publisher->on_pusch_symbols(event);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  } // victim closes its socket abruptly here
  ASSERT_TRUE(
      wait_until([&] { return server.server->metrics().transport.live_associations == 0; }, std::chrono::seconds(3)))
      << "dead subscriber kept its slot";
  EXPECT_FALSE(f.store->has_active(telemetry_stream_pusch_symbols)) << "orphaned subscription not removed";

  test_client survivor(server.server->port());
  ASSERT_TRUE(survivor.ok());
  e3ap_pdu setup_pdu;
  setup_pdu.id = 1;
  e3ap_setup_request setup_request;
  setup_request.dapp_name    = "survivor";
  setup_request.dapp_version = "0.0.1";
  setup_request.vendor       = "OCUDU";
  setup_pdu.message          = setup_request;
  ASSERT_TRUE(survivor.send(setup_pdu));
  auto       setup_response = survivor.receive();
  const auto m              = server.server->metrics();
  ASSERT_TRUE(setup_response) << "no setup response: association dropped, slot was not reclaimed; accepted="
                              << m.transport.accepted_associations << " rejected=" << m.transport.rejected_associations
                              << " closed=" << m.transport.closed_associations
                              << " live=" << m.transport.live_associations
                              << " failures=" << m.transport.transport_failures << " setups=" << m.setups_completed
                              << " setups_rejected=" << m.setups_rejected << " protocol_errors=" << m.protocol_errors
                              << " live_subs=" << m.live_subscriptions;
  const auto* positive = std::get_if<e3ap_setup_response>(&setup_response->message);
  ASSERT_NE(positive, nullptr);
  EXPECT_EQ(positive->response_code, e3ap_response_code::positive) << positive->detail;
  EXPECT_EQ(server.server->metrics().transport.rejected_associations, 0U);
}

TEST(dapp_e3ap_sctp_server, streams_multi_megabyte_indications_without_delayed_sack_stalls)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // With the kernel defaults (16 KiB send buffer, receive window fixed at
  // association setup, 200 ms delayed SACK) a ~1.7 MB object in 64 KiB
  // fragments takes seconds on loopback; with buffers preset on the listener
  // before listen() and on the client before connect() it completes in
  // milliseconds. This guards the socket options, not a precise latency.
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client client(server.server->port());
  ASSERT_TRUE(client.ok());
  auto dapp_id = client.setup();
  ASSERT_TRUE(dapp_id);

  // Full rate: the stream's default capture floor would thin back-to-back objects.
  telemetry_subscription_data   data;
  telemetry_subscription_config full_rate;
  full_rate.telemetry_id        = telemetry_id_pusch_symbols;
  full_rate.minimum_interval_ms = 0;
  data.configs.push_back(full_rate);
  auto data_bytes = e3ap_codec::encode(data);
  ASSERT_TRUE(data_bytes) << data_bytes.detail;
  e3ap_pdu pdu;
  pdu.id = 5;
  e3ap_subscription_request subscription;
  subscription.dapp_identifier         = *dapp_id;
  subscription.ran_function_identifier = e3ap_ran_function_telemetry;
  subscription.telemetry_identifiers   = {telemetry_id_pusch_symbols};
  subscription.subscription_data       = *data_bytes.value;
  pdu.message                          = subscription;
  ASSERT_TRUE(client.send(pdu));
  auto response = client.receive_as<e3ap_subscription_response>();
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_TRUE(wait_until([&] { return f.store->has_active(telemetry_stream_pusch_symbols); }));

  // Three objects of ~1.7 MB each (273 PRB x 12 x 13 symbols x 4 layers).
  std::vector<std::complex<float>> symbols(273 * 12 * 13 * 4, {1.0F, 1.0F});
  pusch_symbols_diagnostic         event;
  event.rnti              = 0x4601;
  event.slot              = slot_point{1, 20, 3};
  event.nof_prb           = 273;
  event.nof_data_symbols  = 13;
  event.nof_layers        = 4;
  event.mod_bits          = 8;
  event.equalized_symbols = symbols;
  const auto started      = std::chrono::steady_clock::now();
  unsigned   received     = 0;
  for (unsigned object = 0; object != 3; ++object) {
    ASSERT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_symbols, 0x4601));
    f.publisher->on_pusch_symbols(event);
    std::size_t bytes = 0;
    while (true) {
      auto indication = client.receive_as<e3ap_indication_message>();
      ASSERT_TRUE(indication) << "indication stream stalled after " << received << " objects";
      bytes += indication->protocol_data.size();
      if (static_cast<uint32_t>(indication->fragment_index) + 1 == indication->fragment_count) {
        break;
      }
    }
    EXPECT_GE(bytes, symbols.size() * sizeof(std::complex<float>));
    ++received;
  }
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
  EXPECT_LT(elapsed.count(), 1500) << "three ~1.7 MB objects over loopback took " << elapsed.count()
                                   << " ms; the listener probably no longer presets its socket buffers";
}

namespace {

/// Publishes \p objects PUSCH-symbol objects of \p symbols_per_object samples
/// and returns the per-object latency (publish call to complete receipt,
/// including the client's copy out of the shared region for by-reference
/// delivery), sorted ascending.
std::vector<double> measure_delivery(fixture&     f,
                                     test_client& client,
                                     uint16_t     dapp_id,
                                     bool         by_reference,
                                     unsigned     objects,
                                     std::size_t  symbols_per_object)
{
  telemetry_subscription_data   data;
  telemetry_subscription_config full_rate;
  full_rate.telemetry_id        = telemetry_id_pusch_symbols;
  full_rate.minimum_interval_ms = 0;
  data.configs.push_back(full_rate);
  auto data_bytes = e3ap_codec::encode(data);
  EXPECT_TRUE(data_bytes) << data_bytes.detail;
  e3ap_pdu pdu;
  pdu.id = 5;
  e3ap_subscription_request subscription;
  subscription.dapp_identifier         = dapp_id;
  subscription.ran_function_identifier = e3ap_ran_function_telemetry;
  subscription.telemetry_identifiers   = {telemetry_id_pusch_symbols};
  subscription.subscription_data       = *data_bytes.value;
  if (by_reference) {
    subscription.delivery_mode              = e3ap_delivery_mode::by_reference;
    subscription.minimum_by_reference_bytes = 4096;
  }
  pdu.message = subscription;
  EXPECT_TRUE(client.send(pdu));
  auto response = client.receive_as<e3ap_subscription_response>();
  if (!response || response->response_code != e3ap_response_code::positive || !response->subscription_id) {
    ADD_FAILURE() << "benchmark subscription was not admitted";
    return {};
  }
  EXPECT_TRUE(wait_until([&] { return f.store->has_active(telemetry_stream_pusch_symbols); }));

  const uint8_t* region_base = nullptr;
  auto           cleanup     = make_scope_exit([&] {
    e3ap_pdu remove;
    remove.id      = 6;
    remove.message = e3ap_subscription_delete{dapp_id, *response->subscription_id};
    EXPECT_TRUE(client.send(remove));
    EXPECT_TRUE(client.receive_as<e3ap_subscription_response>());
  });
  if (by_reference) {
    if (!response->shared_region) {
      ADD_FAILURE() << "missing shared region";
      return {};
    }
    const auto* mapping = client.region(response->shared_region->region_name);
    if (mapping == nullptr) {
      ADD_FAILURE() << "the shared region did not arrive on the data channel";
      return {};
    }
    region_base = mapping->data();
  }

  std::vector<std::complex<float>> symbols(symbols_per_object, {1.0F, -1.0F});
  pusch_symbols_diagnostic         event;
  event.rnti              = 0x4601;
  event.slot              = slot_point{1, 20, 3};
  event.nof_prb           = 273;
  event.nof_data_symbols  = 13;
  event.nof_layers        = 4;
  event.mod_bits          = 8;
  event.equalized_symbols = symbols;
  std::vector<double>  latencies;
  std::vector<uint8_t> copy;
  const uint64_t       drops_before = f.publisher->metrics().dropped;
  for (unsigned object = 0; object != objects; ++object) {
    EXPECT_TRUE(f.publisher->should_collect(phy_diagnostic_stream::pusch_symbols, 0x4601));
    const auto     started          = std::chrono::steady_clock::now();
    const uint64_t published_before = f.publisher->metrics().published;
    // Admission is deliberately lossy under contention. Retry only a dropped
    // publication; include that cost in latency and report the drop count.
    if (!wait_until([&] {
          f.publisher->on_pusch_symbols(event);
          return f.publisher->metrics().published > published_before;
        })) {
      ADD_FAILURE() << "publication admission stalled";
      return latencies;
    }
    std::size_t bytes = 0;
    while (true) {
      auto indication = client.receive_as<e3ap_indication_message>();
      if (!indication) {
        ADD_FAILURE() << "indication stream stalled";
        return latencies;
      }
      bytes += indication->protocol_data.size();
      if (indication->fragment_index + 1U == indication->fragment_count) {
        if (by_reference) {
          if (!indication->by_reference ||
              !std::holds_alternative<e3ap_posix_shared_location>(indication->by_reference->location)) {
            ADD_FAILURE() << "expected POSIX by-reference indication";
            return latencies;
          }
          const auto& location = std::get<e3ap_posix_shared_location>(indication->by_reference->location);
          copy.assign(region_base + location.byte_offset,
                      region_base + location.byte_offset + indication->by_reference->byte_length);
          const auto* row_header = reinterpret_cast<const ocudu_e3_shared_row_header_v1*>(
              region_base + 64 + response->shared_region->row_bytes * location.row_index);
          EXPECT_EQ(__atomic_load_n(&row_header->generation, __ATOMIC_ACQUIRE), indication->by_reference->generation);
          bytes += copy.size();
        }
        break;
      }
    }
    EXPECT_GE(bytes, symbols.size() * sizeof(std::complex<float>));
    latencies.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count());
  }
  std::printf("[ admission ] by_reference=%d dropped_attempts=%llu\n",
              by_reference,
              static_cast<unsigned long long>(f.publisher->metrics().dropped - drops_before));
  std::sort(latencies.begin(), latencies.end());
  return latencies;
}

} // namespace

TEST(dapp_e3ap_sctp_server, by_reference_delivery_is_faster_than_in_band_for_large_objects)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // 1.7 MB PUSCH-symbol objects (273 PRB x 12 x 13 symbols x 4 layers, cf32):
  // in band they travel as 27 APER fragments; by reference as one row copy plus
  // a descriptor. Prints the medians; asserts only the ordering.
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, test_server_config(), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client client(server.server->port());
  ASSERT_TRUE(client.ok());
  auto dapp_id = client.setup();
  ASSERT_TRUE(dapp_id);
  constexpr unsigned    objects = 40;
  constexpr std::size_t samples = 273 * 12 * 13 * 4;
  const auto            in_band = measure_delivery(f, client, *dapp_id, false, objects, samples);
  ASSERT_EQ(in_band.size(), objects);
  const auto by_ref = measure_delivery(f, client, *dapp_id, true, objects, samples);
  ASSERT_EQ(by_ref.size(), objects);
  const double mb = static_cast<double>(samples * sizeof(std::complex<float>)) / 1e6;
  std::printf("[ latency ] %.2f MB objects, %u each: in-band median %.0f us (p90 %.0f), by-reference median %.0f us "
              "(p90 %.0f)\n",
              mb,
              objects,
              in_band[objects / 2],
              in_band[objects * 9 / 10],
              by_ref[objects / 2],
              by_ref[objects * 9 / 10]);
  std::printf("[ throughput ] in-band %.0f MB/s, by-reference %.0f MB/s (single subscriber, median)\n",
              mb / (in_band[objects / 2] / 1e6),
              mb / (by_ref[objects / 2] / 1e6));
  EXPECT_LT(by_ref[objects / 2], in_band[objects / 2]);
}

TEST(dapp_e3ap_sctp_server, shared_regions_of_one_name_are_separate_and_reject_a_foreign_descriptor)
{
  e3_shared_region_config config;
  config.name              = "ocudu-e3-owner-test";
  config.row_payload_bytes = 128;
  config.nof_rows          = 1;
  auto first               = e3_shared_region::create(config);
  ASSERT_TRUE(first.first) << first.second;
  const std::array<uint8_t, 4> payload{1, 2, 3, 4};
  auto                         written = first.first->write(1, 1, 1, 0, payload);
  ASSERT_TRUE(written);
  EXPECT_EQ(first.first->bytes_of(*written).size(), payload.size());
  auto invalid        = *written;
  invalid.byte_offset = UINT64_MAX;
  EXPECT_TRUE(first.first->bytes_of(invalid).empty());
  invalid            = *written;
  invalid.generation = 1;
  EXPECT_TRUE(first.first->bytes_of(invalid).empty());
  // The name is a key on the data channel, not a name in a file system: a region of the same name is another
  // memory file, and neither disturbs the other.
  auto second = e3_shared_region::create(config);
  ASSERT_TRUE(second.first);
  EXPECT_TRUE(second.first->bytes_of(*written).empty());
  EXPECT_EQ(first.first->bytes_of(*written).size(), payload.size());
  config.name = "/../bad";
  EXPECT_FALSE(e3_shared_region::create(config).first);
}

// ---------------------------------------------------------------------------
// Roles, isolation and audit
// ---------------------------------------------------------------------------

namespace {

/// RAN function of the tests of roles: telemetry 1 and 2, controls 1 and 2; every control takes effect.
class role_test_function final : public e3_ran_function
{
public:
  static constexpr uint16_t id = 30;

  role_test_function()
  {
    function.ran_function_identifier = id;
    function.ran_function_name       = "ROLE-TEST";
    function.ran_function_version    = "1.0.0";
    function.telemetry_identifiers   = {1, 2};
    function.control_identifiers     = {1, 2};
    function.ran_function_data       = {0x01};
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_subscription_admission admit(const e3_subscription_context&, const e3ap_subscription_request&) override
  {
    return {std::make_unique<e3_subscription>(), e3ap_cause::unspecified, {}};
  }

  std::optional<e3_control_outcome> execute(const e3_control_request&) override
  {
    e3_control_outcome outcome;
    outcome.positive = true;
    return outcome;
  }

private:
  e3ap_ran_function_definition function;
};

e3ap_sctp_server_config role_test_config(std::optional<ran_functions::authority_policy> policy)
{
  auto config = test_server_config();
  config.ran_functions.push_back(std::make_shared<role_test_function>());
  config.authority = std::move(policy);
  return config;
}

e3ap_dapp_control_action role_test_control(uint16_t dapp_id, uint16_t control_id)
{
  e3ap_dapp_control_action action;
  action.dapp_identifier         = dapp_id;
  action.ran_function_identifier = role_test_function::id;
  action.control_identifier      = control_id;
  action.action_data             = {0x01, 0x02};
  action.request_ack             = true;
  return action;
}

e3ap_subscription_request role_test_subscription(uint16_t dapp_id, std::vector<uint16_t> telemetry)
{
  e3ap_subscription_request request;
  request.dapp_identifier         = dapp_id;
  request.ran_function_identifier = role_test_function::id;
  request.telemetry_identifiers   = std::move(telemetry);
  return request;
}

const e3ap_ran_function_definition* listed(const e3ap_setup_response& response, uint16_t function_id)
{
  for (const auto& function : response.ran_functions) {
    if (function.ran_function_identifier == function_id) {
      return &function;
    }
  }
  return nullptr;
}

/// A policy with one role, bound to the loopback address.
ran_functions::authority_policy limited_policy(std::optional<uint32_t> data_channel_uid = std::nullopt,
                                               bool                    by_reference     = true)
{
  ran_functions::authority_config config;
  ran_functions::role_config      role;
  role.name         = "limited";
  role.by_reference = by_reference;
  role.functions.push_back({role_test_function::id, {}, false, {1}, false, {1}});
  role.functions.push_back({e3ap_ran_function_telemetry, {}, true, {}, false, {}});
  config.roles = {role};
  ran_functions::role_binding binding;
  binding.role             = "limited";
  binding.address          = "127.0.0.1";
  binding.data_channel_uid = data_channel_uid;
  config.bindings          = {binding};
  return *ran_functions::authority_policy::create(config);
}

uint64_t utc_now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// The audit records of an association since a time, oldest first.
std::vector<ran_functions::audit_record> audit_of(uint64_t association, uint64_t since_ns)
{
  auto& log = ran_functions::audit_log::instance();
  log.flush();
  std::vector<ran_functions::audit_record> found;
  for (const auto& record : log.recent()) {
    if (record.interface == ran_functions::control_interface::e3 && record.association == association &&
        record.utc_ns >= since_ns) {
      found.push_back(record);
    }
  }
  return found;
}

} // namespace

TEST(dapp_e3ap_sctp_server_roles, without_a_policy_every_peer_holds_every_function)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, role_test_config(std::nullopt), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  ASSERT_NE(listed(peer.last_setup, e3ap_ran_function_management), nullptr);
  auto answer = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 2));
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->response_code, e3ap_response_code::positive);
}

TEST(dapp_e3ap_sctp_server_roles, the_default_policy_keeps_the_management_function_for_the_operator)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(
      &f.service, f.store, role_test_config(ran_functions::authority_policy::default_policy()), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  EXPECT_EQ(listed(peer.last_setup, e3ap_ran_function_management), nullptr);
  ASSERT_NE(listed(peer.last_setup, role_test_function::id), nullptr);
  EXPECT_EQ(listed(peer.last_setup, role_test_function::id)->control_identifiers, (std::vector<uint16_t>{1, 2}));

  auto management = peer.request<e3ap_control_response>(management_action(peer.dapp_id, inventory_request(1), true));
  ASSERT_TRUE(management);
  EXPECT_EQ(management->response_code, e3ap_response_code::negative);
  EXPECT_EQ(management->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));

  e3ap_subscription_request request;
  request.dapp_identifier         = peer.dapp_id;
  request.ran_function_identifier = e3ap_ran_function_management;
  request.control_identifiers     = {e3ap_management_control_request};
  auto subscription               = peer.subscribe(request);
  ASSERT_TRUE(subscription);
  EXPECT_EQ(subscription->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));

  auto control = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 2));
  ASSERT_TRUE(control);
  EXPECT_EQ(control->response_code, e3ap_response_code::positive);
  EXPECT_EQ(server.server->metrics().authorization_refusals, 2U);
}

TEST(dapp_e3ap_sctp_server_roles, a_fragment_that_names_another_function_or_control_is_not_part_of_the_control)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture f;
  auto    server = e3ap_sctp_server::create(&f.service, f.store, role_test_config(std::nullopt), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  // Fragment 0 names control 1 of the test function; the other one comes from the caller.
  const auto fragment = [&](uint32_t pdu_id, uint16_t index, uint16_t function_id, uint16_t control_id) {
    e3ap_dapp_control_action action = role_test_control(peer.dapp_id, control_id);
    action.ran_function_identifier  = function_id;
    action.action_data              = index == 0 ? std::vector<uint8_t>{0x01, 0x02} : std::vector<uint8_t>{0x03, 0x04};
    action.fragment_index           = index;
    action.fragment_count           = 2;
    action.payload_bytes            = 4;
    e3ap_pdu pdu;
    pdu.id      = pdu_id;
    pdu.message = action;
    return pdu;
  };
  const auto refused_as_inconsistent = [&](uint32_t pdu_id, e3ap_pdu last, const char* what) {
    SCOPED_TRACE(what);
    const uint64_t errors_before = server.server->metrics().protocol_errors;
    ASSERT_TRUE(peer.send(fragment(pdu_id, 0, role_test_function::id, 1)));
    ASSERT_TRUE(peer.send(last));
    auto answer = peer.receive_as<e3ap_control_response>();
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->request_id, pdu_id);
    EXPECT_EQ(answer->response_code, e3ap_response_code::negative);
    EXPECT_EQ(answer->cause, std::optional<e3ap_cause>(e3ap_cause::protocol_error));
    EXPECT_TRUE(peer.quiet()) << "the control is answered once";
    EXPECT_EQ(server.server->metrics().protocol_errors, errors_before + 1);
  };
  refused_as_inconsistent(8001, fragment(8001, 1, role_test_function::id, 2), "another control");
  refused_as_inconsistent(
      8002, fragment(8002, 1, e3ap_ran_function_management, e3ap_management_control_request), "another RAN function");

  // The fragments of one control are executed as one.
  ASSERT_TRUE(peer.send(fragment(8003, 0, role_test_function::id, 1)));
  ASSERT_TRUE(peer.send(fragment(8003, 1, role_test_function::id, 1)));
  auto answer = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->request_id, 8003U);
  EXPECT_EQ(answer->response_code, e3ap_response_code::positive) << answer->detail;
}

TEST(dapp_e3ap_sctp_server_roles, a_role_grants_telemetry_and_controls_per_function_and_the_audit_log_says_so)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  const uint64_t start = utc_now_ns();
  fixture        f;
  auto server = e3ap_sctp_server::create(&f.service, f.store, role_test_config(limited_policy()), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client peer(server.server->port());
  ASSERT_TRUE(peer.setup());
  const auto* function = listed(peer.last_setup, role_test_function::id);
  ASSERT_NE(function, nullptr);
  EXPECT_EQ(function->telemetry_identifiers, std::vector<uint16_t>{1});
  EXPECT_EQ(function->control_identifiers, std::vector<uint16_t>{1});
  EXPECT_EQ(listed(peer.last_setup, e3ap_ran_function_management), nullptr);

  auto granted = peer.subscribe(role_test_subscription(peer.dapp_id, {1}));
  ASSERT_TRUE(granted);
  EXPECT_EQ(granted->response_code, e3ap_response_code::positive);
  auto refused = peer.subscribe(role_test_subscription(peer.dapp_id, {1, 2}));
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));

  auto allowed = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 1));
  ASSERT_TRUE(allowed);
  EXPECT_EQ(allowed->response_code, e3ap_response_code::positive);
  auto denied = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 2));
  ASSERT_TRUE(denied);
  EXPECT_EQ(denied->response_code, e3ap_response_code::negative);
  EXPECT_EQ(denied->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));
  EXPECT_EQ(server.server->metrics().authorization_refusals, 2U);

  const auto records = wait_until([&] { return f.connections->snapshot().size() == 1; })
                           ? audit_of(f.connections->snapshot()[0].association_id, start)
                           : std::vector<ran_functions::audit_record>{};
  ASSERT_EQ(records.size(), 4U);
  EXPECT_EQ(records[0].event, ran_functions::audit_event::association_up);
  EXPECT_EQ(std::string(records[0].peer.data()), "addr=127.0.0.1 role=limited");
  EXPECT_EQ(records[1].event, ran_functions::audit_event::subscription_refused);
  EXPECT_EQ(records[1].ran_function, role_test_function::id);
  EXPECT_EQ(records[1].cause, static_cast<uint16_t>(e3ap_cause::authorization_rejected));
  EXPECT_EQ(records[2].event, ran_functions::audit_event::control);
  EXPECT_TRUE(records[2].positive);
  EXPECT_EQ(records[2].item, 1U);
  EXPECT_EQ(records[2].peer_id, peer.dapp_id);
  EXPECT_EQ(records[3].event, ran_functions::audit_event::control_refused);
  EXPECT_EQ(records[3].item, 2U);
  EXPECT_FALSE(records[3].positive);

  const uint64_t association = f.connections->snapshot()[0].association_id;
  peer.disconnect();
  ASSERT_TRUE(wait_until([&] {
    const auto after = audit_of(association, start);
    return !after.empty() && after.back().event == ran_functions::audit_event::association_down;
  }));
}

TEST(dapp_e3ap_sctp_server_roles, a_peer_without_a_role_is_refused_at_setup)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture                         f;
  ran_functions::authority_config config;
  config.roles = {ran_functions::role_config{"other", false, true}};
  ran_functions::role_binding binding;
  binding.role    = "other";
  binding.address = "192.0.2.9";
  config.bindings = {binding};
  auto server     = e3ap_sctp_server::create(
      &f.service, f.store, role_test_config(*ran_functions::authority_policy::create(config)), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client peer(server.server->port());
  EXPECT_FALSE(peer.setup());
  EXPECT_EQ(peer.last_setup.cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));
  EXPECT_TRUE(peer.drain_until_closed());
  EXPECT_EQ(server.server->metrics().authorization_refusals, 1U);
  EXPECT_EQ(server.server->metrics().setups_rejected, 1U);
}

TEST(dapp_e3ap_sctp_server_roles, the_data_channel_takes_only_the_user_that_the_role_names)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  fixture       f;
  setup_options manual;
  manual.collect_data_channel = false;
  {
    auto server =
        e3ap_sctp_server::create(&f.service, f.store, role_test_config(limited_policy(::getuid() + 1)), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port());
    ASSERT_TRUE(peer.setup(manual));
    ASSERT_TRUE(peer.last_setup.data_channel);
    EXPECT_NE(peer.collect_data_channel(), "");
    EXPECT_EQ(server.server->metrics().data_channel.credentials_refused, 1U);
  }
  {
    auto server =
        e3ap_sctp_server::create(&f.service, f.store, role_test_config(limited_policy(::getuid())), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port());
    ASSERT_TRUE(peer.setup(manual));
    ASSERT_TRUE(peer.last_setup.data_channel);
    EXPECT_EQ(peer.collect_data_channel(), "");
  }
  {
    // A role without delivery by reference: no data channel, and a subscription by reference is refused.
    auto server = e3ap_sctp_server::create(
        &f.service, f.store, role_test_config(limited_policy(std::nullopt, false)), f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port());
    ASSERT_TRUE(peer.setup(manual));
    EXPECT_FALSE(peer.last_setup.data_channel);
    ASSERT_TRUE(peer.last_setup.capabilities);
    EXPECT_FALSE(peer.last_setup.capabilities->has(e3ap_capability::by_reference));
  }
}

namespace {

/// Identity of the test peers that connect over SCTP without DTLS.
const std::string loopback_identity = "address:addr=127.0.0.1";

/// The counters of an E3 peer as the inventory lists them, if it lists the peer.
std::optional<ran_peer_counter_record> e3_peer_row(const e3_connection_registry& connections,
                                                   const std::string&            identity)
{
  for (const auto& row : connections.peer_counters()) {
    if (row.interface == 1 && row.identity == identity) {
      return row;
    }
  }
  return std::nullopt;
}

} // namespace

TEST(dapp_e3ap_sctp_server_roles, the_counters_of_a_dapp_move_with_its_refusals_and_controls)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  ran_functions::function_counter_table::instance().clear_peers();
  fixture       f;
  setup_options manual;
  manual.collect_data_channel = false;
  auto server =
      e3ap_sctp_server::create(&f.service, f.store, role_test_config(limited_policy(::getuid() + 1)), f.connections);
  ASSERT_TRUE(server) << server.detail;
  EXPECT_TRUE(f.connections->peer_counters().empty()) << "no peer connected yet";
  test_client peer(server.server->port());
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().transport.accepted_associations == 1; }));
  EXPECT_FALSE(e3_peer_row(*f.connections, loopback_identity)) << "a peer that said nothing is not listed";

  ASSERT_TRUE(peer.setup(manual));
  ASSERT_TRUE(peer.last_setup.data_channel);
  // The role names another user: the data channel refuses this process.
  EXPECT_NE(peer.collect_data_channel(), "");
  auto telemetry = peer.subscribe(role_test_subscription(peer.dapp_id, {1, 2}));
  ASSERT_TRUE(telemetry);
  EXPECT_EQ(telemetry->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));
  e3ap_subscription_request management;
  management.dapp_identifier         = peer.dapp_id;
  management.ran_function_identifier = e3ap_ran_function_management;
  management.control_identifiers     = {e3ap_management_control_request};
  auto function                      = peer.subscribe(management);
  ASSERT_TRUE(function);
  EXPECT_EQ(function->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));
  auto allowed = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 1));
  ASSERT_TRUE(allowed);
  EXPECT_EQ(allowed->response_code, e3ap_response_code::positive);
  auto denied = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 2));
  ASSERT_TRUE(denied);
  EXPECT_EQ(denied->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));

  using ran_functions::audit_refusal;
  ASSERT_TRUE(wait_until([&] {
    const auto row = e3_peer_row(*f.connections, loopback_identity);
    return row && row->refused_data_channel == 1;
  }));
  const auto row = e3_peer_row(*f.connections, loopback_identity);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->dapp_id, std::optional<uint16_t>(peer.dapp_id));
  EXPECT_NE(row->association_id, 0U);
  EXPECT_EQ(row->associations_up, 1U);
  EXPECT_EQ(row->associations_down, 0U);
  EXPECT_EQ(row->associations_refused, 0U);
  EXPECT_EQ(row->refused_no_role, 0U);
  EXPECT_EQ(row->refused_function, 1U);
  EXPECT_EQ(row->refused_telemetry, 1U);
  EXPECT_EQ(row->refused_control, 1U);
  EXPECT_EQ(row->refused_authentication, 0U);
  EXPECT_EQ(row->refused_data_channel, 1U);
  EXPECT_EQ(row->refused_other, 0U);
  EXPECT_EQ(row->controls_admitted, 1U);
  EXPECT_EQ(row->controls_refused, 1U);
  ASSERT_TRUE(row->last_refusal_utc_ns);
  EXPECT_NE(*row->last_refusal_utc_ns, 0U);

  peer.disconnect();
  ASSERT_TRUE(wait_until([&] {
    const auto after = e3_peer_row(*f.connections, loopback_identity);
    return after && after->associations_down == 1;
  }));
}

TEST(dapp_e3ap_sctp_server_roles, the_counters_of_a_dapp_without_a_role_count_the_refused_association)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  ran_functions::function_counter_table::instance().clear_peers();
  fixture                         f;
  ran_functions::authority_config config;
  config.roles = {ran_functions::role_config{"other", false, true}};
  ran_functions::role_binding binding;
  binding.role    = "other";
  binding.address = "192.0.2.9";
  config.bindings = {binding};
  auto server     = e3ap_sctp_server::create(
      &f.service, f.store, role_test_config(*ran_functions::authority_policy::create(config)), f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client peer(server.server->port());
  EXPECT_FALSE(peer.setup());
  EXPECT_TRUE(peer.drain_until_closed());
  const auto row = e3_peer_row(*f.connections, loopback_identity);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->associations_up, 0U);
  EXPECT_EQ(row->associations_refused, 1U);
  EXPECT_EQ(row->refused_no_role, 1U);
  EXPECT_EQ(row->controls_admitted + row->controls_refused, 0U);
  EXPECT_FALSE(row->dapp_id);
}

TEST(dapp_e3ap_sctp_server_roles, isolated_dapps_hold_regions_of_their_own)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool isolate : {false, true}) {
    SCOPED_TRACE(isolate ? "isolated" : "shared");
    fixture f;
    auto    config               = test_server_config();
    config.maximum_payload_bytes = 65536;
    config.isolate_regions       = isolate;
    auto server                  = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client a(server.server->port());
    test_client b(server.server->port());
    ASSERT_TRUE(a.setup());
    ASSERT_TRUE(b.setup());
    auto request_a          = a.crc_request();
    request_a.delivery_mode = e3ap_delivery_mode::by_reference;
    auto request_b          = b.crc_request();
    request_b.delivery_mode = e3ap_delivery_mode::by_reference;
    auto granted_a          = a.subscribe(request_a);
    auto granted_b          = b.subscribe(request_b);
    ASSERT_TRUE(granted_a && granted_a->shared_region);
    ASSERT_TRUE(granted_b && granted_b->shared_region);
    const std::string region_a = granted_a->shared_region->region_name;
    const std::string region_b = granted_b->shared_region->region_name;
    EXPECT_EQ(region_a == region_b, !isolate);
    if (isolate) {
      // A holds no descriptor of the region of B, so it cannot map, thus read, a row of B.
      EXPECT_NE(a.region(region_a), nullptr);
      EXPECT_EQ(a.region(region_b), nullptr);
      EXPECT_NE(b.region(region_b), nullptr);
      EXPECT_EQ(b.region(region_a), nullptr);
      EXPECT_EQ(server.server->metrics().shared_regions, 2U);
    } else {
      EXPECT_EQ(server.server->metrics().shared_regions, 1U);
    }
    // Each dApp still receives the object.
    publish_crc(*f.publisher, {0x4601, slot_point{1, 20, 3}, true});
    auto object_a = a.receive_as<e3ap_indication_message>();
    auto object_b = b.receive_as<e3ap_indication_message>();
    ASSERT_TRUE(object_a);
    ASSERT_TRUE(object_b);
  }
}

#ifdef OCUDU_TEST_HAVE_DTLS

TEST(dapp_e3ap_sctp_server_roles, over_dtls_the_role_follows_the_certificate)
{
  if (!test_helpers::sctp_auth_enabled()) {
    GTEST_SKIP() << "DTLS over SCTP needs net.sctp.auth_enable=1";
  }
  // The counters of the peers are of the process: earlier tests counted their peers at the same address.
  ran_functions::function_counter_table::instance().clear_peers();
  test_helpers::test_pki pki;
  ASSERT_TRUE(pki.valid());
  const auto gnb = pki.issue("ocudu-gnb");

  ran_functions::authority_config authority;
  ran_functions::role_config      scheduler;
  scheduler.name = "scheduler";
  scheduler.functions.push_back({role_test_function::id, {}, true, {}, false, {2}});
  ran_functions::role_config operator_role;
  operator_role.name          = "operator";
  operator_role.operator_role = true;
  operator_role.all_functions = true;
  authority.roles             = {scheduler, operator_role};
  ran_functions::role_binding by_name;
  by_name.role        = "scheduler";
  by_name.common_name = "dapp-scheduler";
  ran_functions::role_binding by_operator;
  by_operator.role        = "operator";
  by_operator.common_name = "noc";
  authority.bindings      = {by_name, by_operator};

  fixture f;
  auto    config        = role_test_config(*ran_functions::authority_policy::create(authority));
  config.transport.dtls = sctp_dtls_server_config{gnb.certificate, gnb.private_key, pki.ca_certificate()};
  auto server           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server) << server.detail;

  {
    test_client peer(server.server->port(), shared_aper(), {pki.issue("dapp-scheduler"), pki.ca_certificate()});
    ASSERT_TRUE(peer.ok());
    ASSERT_TRUE(peer.setup());
    EXPECT_EQ(listed(peer.last_setup, e3ap_ran_function_management), nullptr);
    auto allowed = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 2));
    ASSERT_TRUE(allowed);
    EXPECT_EQ(allowed->response_code, e3ap_response_code::positive);
    auto denied = peer.request<e3ap_control_response>(role_test_control(peer.dapp_id, 1));
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));
  }
  {
    test_client peer(server.server->port(), shared_aper(), {pki.issue("noc"), pki.ca_certificate()});
    ASSERT_TRUE(peer.ok());
    ASSERT_TRUE(peer.setup());
    EXPECT_NE(listed(peer.last_setup, e3ap_ran_function_management), nullptr);
    auto management = peer.request<e3ap_control_response>(management_action(peer.dapp_id, inventory_request(1), true));
    ASSERT_TRUE(management);
    EXPECT_EQ(management->response_code, e3ap_response_code::positive);
  }
  {
    // A certificate of the CA whose name no binding knows: authenticated, and without a role.
    test_client peer(server.server->port(), shared_aper(), {pki.issue("stranger"), pki.ca_certificate()});
    ASSERT_TRUE(peer.ok());
    EXPECT_FALSE(peer.setup());
    EXPECT_EQ(peer.last_setup.cause, std::optional<e3ap_cause>(e3ap_cause::authorization_rejected));
  }
  {
    // A certificate of another CA does not get to E3 setup.
    test_client peer(
        server.server->port(),
        shared_aper(),
        {pki.issue("dapp-scheduler", std::chrono::hours(-1), std::chrono::hours(24), true), pki.ca_certificate()});
    EXPECT_FALSE(peer.ok() && peer.setup());
  }
  EXPECT_TRUE(wait_until([&] { return server.server->metrics().transport.authentication_failures == 1; }));
  EXPECT_EQ(server.server->metrics().authorization_refusals, 2U);

  // The operator reads the counters of every peer in the inventory.
  test_client noc(server.server->port(), shared_aper(), {pki.issue("noc"), pki.ca_certificate()});
  ASSERT_TRUE(noc.ok());
  ASSERT_TRUE(noc.setup());
  const auto inventory = query_inventory(noc, noc.dapp_id, 0x61);
  ASSERT_TRUE(inventory);
  const auto find = [&](const std::string& identity) -> const ran_peer_counter_record* {
    for (const auto& row : inventory->peer_counters) {
      if (row.interface == 1 && row.identity == identity) {
        return &row;
      }
    }
    return nullptr;
  };
  const auto* scheduler_row = find("certificate:cn=dapp-scheduler");
  ASSERT_NE(scheduler_row, nullptr);
  EXPECT_EQ(scheduler_row->controls_admitted, 1U);
  EXPECT_EQ(scheduler_row->controls_refused, 1U);
  EXPECT_EQ(scheduler_row->refused_control, 1U);
  const auto* stranger_row = find("certificate:cn=stranger");
  ASSERT_NE(stranger_row, nullptr);
  EXPECT_EQ(stranger_row->associations_refused, 1U);
  EXPECT_EQ(stranger_row->refused_no_role, 1U);
  const auto* failed_row = find("address:addr=127.0.0.1");
  ASSERT_NE(failed_row, nullptr) << "the peer that failed the handshake is counted under its address";
  EXPECT_EQ(failed_row->refused_authentication, 1U);
  EXPECT_EQ(failed_row->associations_up, 0U);
}

TEST(dapp_e3ap_sctp_server_roles, over_dtls_large_objects_travel_in_fragments_within_the_bound)
{
  if (!test_helpers::sctp_auth_enabled()) {
    GTEST_SKIP() << "DTLS over SCTP needs net.sctp.auth_enable=1";
  }
  test_helpers::test_pki pki;
  ASSERT_TRUE(pki.valid());
  const auto gnb = pki.issue("ocudu-gnb");
  fixture    f;
  auto       config     = full_rate_config();
  config.transport.dtls = sctp_dtls_server_config{gnb.certificate, gnb.private_key, pki.ca_certificate()};
  auto server           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
  ASSERT_TRUE(server) << server.detail;
  test_client peer(server.server->port(), shared_aper(), {pki.issue("dapp-a"), pki.ca_certificate()});
  ASSERT_TRUE(peer.ok());
  ASSERT_TRUE(peer.setup());
  e3ap_subscription_request request;
  request.dapp_identifier         = peer.dapp_id;
  request.ran_function_identifier = e3ap_ran_function_telemetry;
  request.telemetry_identifiers   = {telemetry_id_pusch_symbols};
  auto granted                    = peer.subscribe(request);
  EXPECT_EQ(peer.last_setup.maximum_fragment_bytes, std::optional<uint32_t>(e3ap_dtls_fragment_bytes));
  ASSERT_TRUE(granted && granted->response_code == e3ap_response_code::positive);
  // A 52-PRB symbol object: several DTLS fragments.
  std::vector<std::complex<float>> symbols(52 * 12 * 13);
  pusch_symbols_diagnostic         event;
  event.rnti              = 0x4601;
  event.slot              = slot_point{1, 20, 3};
  event.nof_prb           = 52;
  event.nof_data_symbols  = 13;
  event.nof_layers        = 1;
  event.mod_bits          = 8;
  event.equalized_symbols = symbols;
  ASSERT_TRUE(wait_until([&] { return f.publisher->should_collect(phy_diagnostic_stream::pusch_symbols, 0x4601); }));
  f.publisher->on_pusch_symbols(event);
  auto object = peer.receive_object();
  ASSERT_TRUE(object);
  EXPECT_GT(object->fragments, 1U);
  EXPECT_GT(object->payload.size(), static_cast<size_t>(e3ap_dtls_fragment_bytes));
  EXPECT_EQ(server.server->metrics().transport.oversize_messages_refused, 0U);
}

// The token of the data channel goes, encrypted, to a dApp authenticated by its certificate, and the channel still
// takes only the user that the role of that certificate names.
TEST(dapp_e3ap_sctp_server_roles, over_dtls_the_data_channel_takes_the_token_and_the_user_of_the_certificate_role)
{
  if (!test_helpers::sctp_auth_enabled()) {
    GTEST_SKIP() << "DTLS over SCTP needs net.sctp.auth_enable=1";
  }
  test_helpers::test_pki pki;
  ASSERT_TRUE(pki.valid());
  const auto gnb = pki.issue("ocudu-gnb");

  const auto policy_for = [](std::optional<uint32_t> uid) {
    ran_functions::authority_config config;
    ran_functions::role_config      role;
    role.name         = "limited";
    role.by_reference = true;
    role.functions.push_back({role_test_function::id, {}, false, {1}, false, {1}});
    role.functions.push_back({e3ap_ran_function_telemetry, {}, true, {}, false, {}});
    config.roles = {role};
    ran_functions::role_binding binding;
    binding.role             = "limited";
    binding.common_name      = "dapp-a";
    binding.data_channel_uid = uid;
    config.bindings          = {binding};
    return *ran_functions::authority_policy::create(config);
  };
  setup_options manual;
  manual.collect_data_channel = false;
  fixture f;
  {
    auto config           = role_test_config(policy_for(::getuid()));
    config.transport.dtls = sctp_dtls_server_config{gnb.certificate, gnb.private_key, pki.ca_certificate()};
    auto server           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port(), shared_aper(), {pki.issue("dapp-a"), pki.ca_certificate()});
    ASSERT_TRUE(peer.ok());
    ASSERT_TRUE(peer.setup(manual));
    ASSERT_TRUE(peer.last_setup.data_channel);
    ASSERT_TRUE(peer.last_setup.capabilities);
    EXPECT_TRUE(peer.last_setup.capabilities->has(e3ap_capability::by_reference));
    EXPECT_EQ(peer.collect_data_channel(), "");
    EXPECT_EQ(server.server->metrics().data_channel.credentials_refused, 0U);
  }
  {
    auto config           = role_test_config(policy_for(::getuid() + 1));
    config.transport.dtls = sctp_dtls_server_config{gnb.certificate, gnb.private_key, pki.ca_certificate()};
    auto server           = e3ap_sctp_server::create(&f.service, f.store, config, f.connections);
    ASSERT_TRUE(server) << server.detail;
    test_client peer(server.server->port(), shared_aper(), {pki.issue("dapp-a"), pki.ca_certificate()});
    ASSERT_TRUE(peer.ok());
    ASSERT_TRUE(peer.setup(manual));
    ASSERT_TRUE(peer.last_setup.data_channel);
    EXPECT_NE(peer.collect_data_channel(), "");
    EXPECT_EQ(server.server->metrics().data_channel.credentials_refused, 1U);
  }
}

#endif
