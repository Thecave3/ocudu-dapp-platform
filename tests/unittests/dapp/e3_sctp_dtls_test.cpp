// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// Tests of the SCTP carrier of E3: admission of the peers, bounds of the associations, and DTLS over SCTP with
/// mutual authentication, identity of the peer and the bound of a message.

#include "fixtures/sctp_support.h"
#include "ocudu/dapp/e3/sctp_association_server.h"
#include "ocudu/gateways/sctp_dtls_session.h"
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <gtest/gtest.h>
#include <mutex>
#include <netinet/sctp.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#ifdef OCUDU_TEST_HAVE_DTLS
#include "dtls_test_client.h"
#endif

using namespace ocudu;
using namespace ocudu::dapp::e3;

namespace {

/// Carrier that records what the transport tells it and sends what a test asks.
class recording_carrier final : public sctp_carrier
{
public:
  void on_opened(sctp_association& association) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    opened.push_back(association.identity());
    // Sends the messages of the sizes that the test asked for before the server flushes any.
    for (size_t size : open_sizes) {
      open_send_results.push_back(association.send(std::vector<uint8_t>(size, 0x33), 0));
    }
  }
  void on_refused(const ran_functions::peer_identity& peer,
                  const std::string&                  reason,
                  ran_functions::audit_refusal        kind) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    refusals.push_back(peer.describe() + ": " + reason);
    refusal_kinds.push_back(kind);
  }
  void on_closed(sctp_association& association) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    static_cast<void>(association);
    ++nof_closed;
  }
  void on_message(sctp_association& association, span<const uint8_t> message) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    messages.emplace_back(message.begin(), message.end());
    if (message.size() == 1 && message[0] == 'R') {
      // Answers with messages of the sizes that the test asked for.
      for (size_t size : reply_sizes) {
        send_results.push_back(association.send(std::vector<uint8_t>(size, 0x5a), 0));
      }
      maximum_message = association.maximum_message_bytes();
    }
  }

  std::mutex                                mutex;
  std::vector<ran_functions::peer_identity> opened;
  std::vector<std::string>                  refusals;
  std::vector<std::vector<uint8_t>>         messages;
  std::vector<size_t>                       reply_sizes;
  std::vector<bool>                         send_results;
  size_t                                    maximum_message = 0;
  std::vector<ran_functions::audit_refusal> refusal_kinds;
  std::vector<size_t>                       open_sizes;
  std::vector<bool>                         open_send_results;
  unsigned                                  nof_closed = 0;
};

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

/// Opens a plain SCTP association to the server from the given local address. Returns -1 if it cannot connect.
int connect_plain(uint16_t port, const char* local_address = "127.0.0.1")
{
  const int   descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
  sockaddr_in local{};
  local.sin_family = AF_INET;
  ::inet_pton(AF_INET, local_address, &local.sin_addr);
  if (descriptor < 0 || ::bind(descriptor, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
    if (descriptor >= 0) {
      ::close(descriptor);
    }
    return -1;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port   = htons(port);
  ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  if (::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ::close(descriptor);
    return -1;
  }
  return descriptor;
}

/// Sends one SCTP user message with the given payload protocol identifier.
bool send_with_ppid(int descriptor, const std::vector<uint8_t>& message, uint32_t ppid)
{
  iovec  data{const_cast<uint8_t*>(message.data()), message.size()};
  char   control[CMSG_SPACE(sizeof(sctp_sndrcvinfo))] = {};
  msghdr header{};
  header.msg_iov        = &data;
  header.msg_iovlen     = 1;
  header.msg_control    = control;
  header.msg_controllen = sizeof(control);
  cmsghdr* cmsg         = CMSG_FIRSTHDR(&header);
  cmsg->cmsg_level      = IPPROTO_SCTP;
  cmsg->cmsg_type       = SCTP_SNDRCV;
  cmsg->cmsg_len        = CMSG_LEN(sizeof(sctp_sndrcvinfo));
  sctp_sndrcvinfo info{};
  info.sinfo_ppid = htonl(ppid);
  std::memcpy(CMSG_DATA(cmsg), &info, sizeof(info));
  return ::sendmsg(descriptor, &header, MSG_NOSIGNAL) == static_cast<ssize_t>(message.size());
}

} // namespace

TEST(e3_sctp_association_server, invalid_bounds_and_an_unparsable_address_are_refused)
{
  recording_carrier carrier;
  const auto        refused = [&carrier](sctp_server_config config) {
    auto server = sctp_association_server::create(carrier, std::move(config));
    EXPECT_FALSE(server);
    return server.detail;
  };
  sctp_server_config config;
  config.maximum_associations = 0;
  EXPECT_EQ(refused(config), "invalid SCTP server bounds");
  config.maximum_associations = 1025;
  EXPECT_EQ(refused(config), "invalid SCTP server bounds");
  config                       = {};
  config.maximum_message_bytes = 0;
  EXPECT_EQ(refused(config), "invalid SCTP server bounds");
  config                         = {};
  config.maximum_queued_messages = 0;
  EXPECT_EQ(refused(config), "invalid SCTP server bounds");
  config             = {};
  config.nof_streams = 0;
  EXPECT_EQ(refused(config), "invalid SCTP server bounds");
  config              = {};
  config.timer_period = std::chrono::milliseconds(0);
  EXPECT_EQ(refused(config), "invalid SCTP server bounds");
  config              = {};
  config.bind_address = "not-an-address";
  EXPECT_FALSE(refused(config).empty());
}

TEST(e3_sctp_association_server, a_peer_outside_the_admitted_addresses_is_refused_as_an_authentication_failure)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  recording_carrier  carrier;
  sctp_server_config config;
  config.allowed_peers = {"127.0.0.2"};
  auto server          = sctp_association_server::create(carrier, config);
  ASSERT_TRUE(server) << server.detail;

  const int refused_peer = connect_plain(server.server->port(), "127.0.0.1");
  ASSERT_GE(refused_peer, 0);
  // The carrier hears of the refusal after the server counts it.
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return carrier.refusals.size() == 1;
  }));
  EXPECT_EQ(server.server->metrics().rejected_associations, 1U);
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    ASSERT_EQ(carrier.refusals.size(), 1U);
    EXPECT_NE(carrier.refusals[0].find("address not admitted"), std::string::npos) << carrier.refusals[0];
    EXPECT_EQ(carrier.refusal_kinds[0], ran_functions::audit_refusal::authentication);
    EXPECT_TRUE(carrier.opened.empty());
  }

  // The admitted address opens.
  const int admitted_peer = connect_plain(server.server->port(), "127.0.0.2");
  ASSERT_GE(admitted_peer, 0);
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return carrier.opened.size() == 1;
  }));
  EXPECT_EQ(server.server->metrics().accepted_associations, 1U);
  ::close(refused_peer);
  ::close(admitted_peer);
}

TEST(e3_sctp_association_server, an_association_beyond_the_maximum_is_refused_for_want_of_room)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  recording_carrier  carrier;
  sctp_server_config config;
  config.maximum_associations = 1;
  auto server                 = sctp_association_server::create(carrier, config);
  ASSERT_TRUE(server) << server.detail;

  const int first = connect_plain(server.server->port());
  ASSERT_GE(first, 0);
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().live_associations == 1; }));
  const int second = connect_plain(server.server->port());
  ASSERT_GE(second, 0);
  // The carrier hears of the refusal after the server counts it.
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return carrier.refusals.size() == 1;
  }));
  EXPECT_EQ(server.server->metrics().rejected_associations, 1U);
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    ASSERT_EQ(carrier.refusals.size(), 1U);
    EXPECT_NE(carrier.refusals[0].find("no free association"), std::string::npos) << carrier.refusals[0];
    EXPECT_EQ(carrier.refusal_kinds[0], ran_functions::audit_refusal::other);
  }
  EXPECT_EQ(server.server->metrics().live_associations, 1U);
  ::close(first);
  ::close(second);
}

TEST(e3_sctp_association_server, sends_beyond_the_bounds_of_the_association_are_dropped_and_counted)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  recording_carrier carrier;
  carrier.open_sizes = {0, 65, 8, 8, 8};
  sctp_server_config config;
  config.maximum_message_bytes   = 64;
  config.maximum_queued_messages = 2;
  auto server                    = sctp_association_server::create(carrier, config);
  ASSERT_TRUE(server) << server.detail;

  const int peer = connect_plain(server.server->port());
  ASSERT_GE(peer, 0);
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return carrier.open_send_results.size() == carrier.open_sizes.size();
  }));
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    // Empty, beyond the message bound, and beyond the queue of two.
    EXPECT_EQ(carrier.open_send_results, (std::vector<bool>{false, false, true, true, false}));
  }
  EXPECT_EQ(server.server->metrics().send_queue_drops, 3U);
  // The two queued messages reach the peer.
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().messages_sent == 2; }));
  ::close(peer);
}

TEST(e3_sctp_association_server, a_message_of_another_payload_protocol_closes_the_association)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  recording_carrier  carrier;
  sctp_server_config config;
  config.payload_protocol_id = 70;
  auto server                = sctp_association_server::create(carrier, config);
  ASSERT_TRUE(server) << server.detail;

  // An unstamped message and a message of the carrier protocol are delivered.
  const int peer = connect_plain(server.server->port());
  ASSERT_GE(peer, 0);
  ASSERT_TRUE(send_with_ppid(peer, {0x01}, 0));
  ASSERT_TRUE(send_with_ppid(peer, {0x02}, 70));
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().messages_received == 2; }));

  // A message of another protocol is not, and the association closes.
  ASSERT_TRUE(send_with_ppid(peer, {0x03}, 71));
  ASSERT_TRUE(wait_until([&] { return server.server->metrics().closed_associations == 1; }));
  EXPECT_EQ(server.server->metrics().messages_received, 2U);
  EXPECT_GE(server.server->metrics().transport_failures, 1U);
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    EXPECT_EQ(carrier.messages, (std::vector<std::vector<uint8_t>>{{0x01}, {0x02}}));
    EXPECT_EQ(carrier.nof_closed, 1U);
  }
  ::close(peer);
}

TEST(e3_sctp_dtls, a_plain_association_has_the_address_as_identity)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  recording_carrier  carrier;
  sctp_server_config config;
  auto               server = sctp_association_server::create(carrier, config);
  ASSERT_TRUE(server) << server.detail;
  const int   descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port   = htons(server.server->port());
  ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  ASSERT_EQ(::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return !carrier.opened.empty();
  }));
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    EXPECT_EQ(carrier.opened[0].kind, ran_functions::identity_kind::address);
    EXPECT_EQ(carrier.opened[0].address, "127.0.0.1");
    EXPECT_FALSE(carrier.opened[0].authenticated());
  }
  ::close(descriptor);
}

TEST(e3_sctp_dtls, dtls_needs_a_build_with_openssl_sctp_and_readable_credentials)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  recording_carrier  carrier;
  sctp_server_config config;
  config.dtls = sctp_dtls_server_config{"/nonexistent.crt", "/nonexistent.key", "/nonexistent-ca.crt"};
  auto server = sctp_association_server::create(carrier, config);
  ASSERT_FALSE(server);
  if (sctp_dtls_supported()) {
    EXPECT_NE(server.detail.find("cannot be read"), std::string::npos) << server.detail;
  } else {
    EXPECT_NE(server.detail.find("OpenSSL"), std::string::npos) << server.detail;
  }
}

#ifdef OCUDU_TEST_HAVE_DTLS

namespace {

using namespace ocudu::test_helpers;

class e3_sctp_dtls_server : public ::testing::Test
{
protected:
  void SetUp() override
  {
    if (!sctp_auth_enabled()) {
      GTEST_SKIP() << "DTLS over SCTP needs net.sctp.auth_enable=1";
    }
    // OpenSSL writes to an SCTP socket without MSG_NOSIGNAL; the gNB ignores SIGPIPE, and so does the test.
    std::signal(SIGPIPE, SIG_IGN);
    ASSERT_TRUE(pki.valid());
    server_credentials = pki.issue("ocudu-gnb");
  }

  void start(std::chrono::milliseconds handshake_timeout = std::chrono::milliseconds(2000))
  {
    sctp_server_config config;
    config.timer_period = std::chrono::milliseconds(2);
    config.dtls         = sctp_dtls_server_config{
        server_credentials.certificate, server_credentials.private_key, pki.ca_certificate(), handshake_timeout};
    auto created = sctp_association_server::create(carrier, config);
    ASSERT_TRUE(created) << created.detail;
    server = std::move(created.server);
  }

  dtls_client_options client(const test_credentials& credentials) { return {credentials, pki.ca_certificate()}; }

  size_t nof_refusals()
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return carrier.refusals.size();
  }

  test_pki                                 pki;
  test_credentials                         server_credentials;
  recording_carrier                        carrier;
  std::unique_ptr<sctp_association_server> server;
};

} // namespace

TEST_F(e3_sctp_dtls_server, a_peer_with_a_certificate_of_the_ca_is_authenticated)
{
  start();
  dtls_test_client peer(server->port(), client(pki.issue("dapp-a")));
  ASSERT_TRUE(peer.ok()) << peer.failure();
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return !carrier.opened.empty();
  }));
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    const auto&                 identity = carrier.opened[0];
    EXPECT_EQ(identity.kind, ran_functions::identity_kind::certificate);
    EXPECT_TRUE(identity.authenticated());
    EXPECT_EQ(identity.common_name, "dapp-a");
    EXPECT_EQ(identity.address, "127.0.0.1");
    EXPECT_NE(identity.subject.find("CN=dapp-a"), std::string::npos) << identity.subject;
    ASSERT_EQ(identity.alt_names.size(), 1U);
    EXPECT_EQ(identity.alt_names[0], "dns:dapp-a");
  }
  ASSERT_TRUE(peer.send({1, 2, 3}));
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return !carrier.messages.empty();
  }));
  EXPECT_EQ(server->metrics().authentication_failures, 0U);
}

TEST_F(e3_sctp_dtls_server, a_certificate_of_another_ca_is_refused)
{
  start();
  dtls_test_client peer(server->port(),
                        client(pki.issue("dapp-b", std::chrono::hours(-1), std::chrono::hours(24), true)));
  EXPECT_FALSE(peer.ok() && peer.send({1}) && peer.receive());
  ASSERT_TRUE(wait_until([&] { return server->metrics().authentication_failures == 1; }));
  EXPECT_TRUE(wait_until([&] { return nof_refusals() == 1; }));
  std::lock_guard<std::mutex> lock(carrier.mutex);
  EXPECT_TRUE(carrier.opened.empty());
  EXPECT_NE(carrier.refusals[0].find("DTLS handshake failed"), std::string::npos) << carrier.refusals[0];
}

TEST_F(e3_sctp_dtls_server, a_peer_without_a_certificate_is_refused)
{
  start();
  dtls_test_client peer(server->port(), client({}));
  EXPECT_FALSE(peer.ok() && peer.send({1}) && peer.receive());
  ASSERT_TRUE(wait_until([&] { return server->metrics().authentication_failures == 1; }));
  std::lock_guard<std::mutex> lock(carrier.mutex);
  EXPECT_TRUE(carrier.opened.empty());
}

TEST_F(e3_sctp_dtls_server, an_expired_certificate_is_refused)
{
  start();
  dtls_test_client peer(server->port(),
                        client(pki.issue("dapp-old", std::chrono::hours(-48), std::chrono::hours(-24))));
  EXPECT_FALSE(peer.ok() && peer.send({1}) && peer.receive());
  ASSERT_TRUE(wait_until([&] { return server->metrics().authentication_failures == 1; }));
  ASSERT_TRUE(wait_until([&] { return nof_refusals() == 1; }));
  std::lock_guard<std::mutex> lock(carrier.mutex);
  EXPECT_TRUE(carrier.opened.empty());
  EXPECT_NE(carrier.refusals[0].find("expired"), std::string::npos) << carrier.refusals[0];
}

TEST_F(e3_sctp_dtls_server, a_peer_that_does_not_start_the_handshake_is_closed)
{
  start(std::chrono::milliseconds(200));
  const int   descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port   = htons(server->port());
  ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  // SCTP-AUTH as a DTLS peer has it, and no handshake.
  BIO* probe = BIO_new_dgram_sctp(descriptor, BIO_NOCLOSE);
  ASSERT_NE(probe, nullptr);
  BIO_free(probe);
  ASSERT_EQ(::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
  ASSERT_TRUE(wait_until([&] { return server->metrics().authentication_failures == 1; }));
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    EXPECT_TRUE(carrier.opened.empty());
    ASSERT_EQ(carrier.refusals.size(), 1U);
    EXPECT_NE(carrier.refusals[0].find("timed out"), std::string::npos) << carrier.refusals[0];
  }
  ::close(descriptor);
}

TEST_F(e3_sctp_dtls_server, a_message_beyond_the_dtls_bound_is_refused_whole_and_the_association_goes_on)
{
  start();
  carrier.reply_sizes = {sctp_dtls_maximum_message_bytes + 1, sctp_dtls_maximum_message_bytes, 100};
  dtls_test_client peer(server->port(), client(pki.issue("dapp-a")));
  ASSERT_TRUE(peer.ok()) << peer.failure();
  ASSERT_TRUE(peer.send({'R'}));
  auto first = peer.receive();
  ASSERT_TRUE(first);
  EXPECT_EQ(first->size(), sctp_dtls_maximum_message_bytes);
  auto second = peer.receive();
  ASSERT_TRUE(second);
  EXPECT_EQ(second->size(), 100U);
  {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    EXPECT_EQ(carrier.send_results, (std::vector<bool>{false, true, true}));
    EXPECT_EQ(carrier.maximum_message, sctp_dtls_maximum_message_bytes);
  }
  EXPECT_EQ(server->metrics().oversize_messages_refused, 1U);

  // Inbound: a record beyond the bound is dropped whole, and the next one is read.
  ASSERT_TRUE(peer.send(std::vector<uint8_t>(sctp_dtls_maximum_message_bytes + 1, 1)));
  ASSERT_TRUE(peer.send(std::vector<uint8_t>(7, 2)));
  ASSERT_TRUE(wait_until([&] {
    std::lock_guard<std::mutex> lock(carrier.mutex);
    return carrier.messages.size() == 2;
  }));
  std::lock_guard<std::mutex> lock(carrier.mutex);
  EXPECT_EQ(carrier.messages[1].size(), 7U);
  EXPECT_EQ(server->metrics().oversize_messages_refused, 2U);
  EXPECT_EQ(server->metrics().live_associations, 1U);
}

// Without SCTP-AUTH (net.sctp.auth_enable=0, the default of Linux) a DTLS endpoint does not start, and the cause names
// the setting; there is no fallback to plain SCTP.
TEST(e3_sctp_dtls, without_sctp_auth_a_dtls_endpoint_does_not_start_and_names_the_setting)
{
  if (sctp_auth_enabled()) {
    GTEST_SKIP() << "needs net.sctp.auth_enable=0";
  }
  test_pki pki;
  ASSERT_TRUE(pki.valid());
  const auto         credentials = pki.issue("ocudu-gnb");
  recording_carrier  carrier;
  sctp_server_config config;
  config.dtls = sctp_dtls_server_config{credentials.certificate, credentials.private_key, pki.ca_certificate()};
  auto server = sctp_association_server::create(carrier, config);
  ASSERT_FALSE(server);
  EXPECT_NE(server.detail.find("net.sctp.auth_enable"), std::string::npos) << server.detail;
}

#endif
