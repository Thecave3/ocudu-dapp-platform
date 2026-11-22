// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

// Mutual authentication of DTLS over SCTP between the SCTP gateway client (the transport of E2, `e2.dtls`) and the
// SCTP gateway server: the client checks the name of the server (`e2.dtls.ric_name`) and both check the authority.

#ifdef OCUDU_TEST_HAVE_DTLS

#include "test_pki.h"
#include "ocudu/gateways/sctp_network_client_factory.h"
#include "ocudu/gateways/sctp_network_server_factory.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/support/executors/inline_task_executor.h"
#include "ocudu/support/executors/task_worker.h"
#include "ocudu/support/io/io_broker_factory.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <gtest/gtest.h>
#include <mutex>
#include <thread>
#include <vector>

using namespace ocudu;

namespace {

/// SDUs that one end received, for the test thread to wait on.
struct received_sdus {
  std::mutex               mutex;
  std::condition_variable  cvar;
  std::vector<byte_buffer> sdus;

  void push(byte_buffer sdu)
  {
    std::lock_guard<std::mutex> lock(mutex);
    sdus.push_back(std::move(sdu));
    cvar.notify_all();
  }

  bool wait_for(std::size_t count, std::chrono::milliseconds timeout)
  {
    std::unique_lock<std::mutex> lock(mutex);
    return cvar.wait_for(lock, timeout, [&] { return sdus.size() >= count; });
  }
};

class queue_notifier final : public sctp_association_sdu_notifier
{
public:
  explicit queue_notifier(received_sdus& queue_, std::atomic<bool>* dropped_ = nullptr) :
    queue(queue_), dropped(dropped_)
  {
  }
  /// The gateway drops the receiver of a connection when the connection ends.
  ~queue_notifier() override
  {
    if (dropped != nullptr) {
      dropped->store(true);
    }
  }
  bool on_new_sdu(byte_buffer sdu) override
  {
    queue.push(std::move(sdu));
    return true;
  }

private:
  received_sdus&     queue;
  std::atomic<bool>* dropped;
};

/// The server side keeps the sender of its association so that the test can answer.
struct server_side final : public sctp_network_association_factory {
  received_sdus                                  received;
  std::mutex                                     mutex;
  std::unique_ptr<sctp_association_sdu_notifier> sender;

  std::unique_ptr<sctp_association_sdu_notifier> create(std::unique_ptr<sctp_association_sdu_notifier> send_notifier,
                                                        sctp_association_info) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    sender = std::move(send_notifier);
    return std::make_unique<queue_notifier>(received);
  }
};

dtls_context_config dtls_of(dtls_mode                             mode,
                            const test_helpers::test_credentials& credentials,
                            const std::string&                    ca,
                            std::string                           peer_name = {})
{
  dtls_context_config config;
  config.mode             = mode;
  config.session_id       = mode == dtls_mode::server ? "ric" : "node";
  config.cert_filename    = credentials.certificate;
  config.key_filename     = credentials.private_key;
  config.ca_cert_filename = ca;
  config.peer_name        = std::move(peer_name);
  return config;
}

/// Connects a DTLS client of the gateway to a port where nothing listens.
void connect_over_dtls(const test_helpers::test_credentials& credentials, const std::string& ca)
{
  ocudulog::init();
  inline_task_executor       executor;
  std::unique_ptr<io_broker> broker = create_io_broker(io_broker_type::epoll);
  sctp_network_client_config cfg{{}, *broker, executor};
  cfg.sctp.if_name           = "E2";
  cfg.sctp.ppid              = E2_DU_PPID;
  cfg.sctp.dest_name         = "RIC";
  cfg.sctp.connect_addresses = {"127.0.0.1"};
  cfg.sctp.connect_port      = 9;
  cfg.sctp.dtls_cfg          = dtls_of(dtls_mode::client, credentials, ca, "near-rt-ric");
  auto          client       = create_sctp_network_client(cfg);
  received_sdus queue;
  client->connect(std::make_unique<queue_notifier>(queue));
}

class sctp_dtls_peer_auth_test : public ::testing::Test
{
protected:
  sctp_dtls_peer_auth_test()
  {
    ::signal(SIGPIPE, SIG_IGN);
    ocudulog::init();
    ocudulog::fetch_basic_logger("SCTP-GW").set_level(ocudulog::basic_levels::warning);
  }

  void SetUp() override
  {
    if (!test_helpers::sctp_auth_enabled()) {
      GTEST_SKIP() << "DTLS over SCTP needs net.sctp.auth_enable=1";
    }
    ASSERT_TRUE(pki.valid());
  }

  void TearDown() override
  {
    // The server stops first, then the client goes, then the senders of the server associations, then the server.
    if (server) {
      server->stop();
    }
    client.reset();
    {
      std::lock_guard<std::mutex> lock(server_handler.mutex);
      server_handler.sender.reset();
    }
    server.reset();
    ocudulog::flush();
  }

  /// A server of the authority of the test that presents the given certificate (the RIC).
  void start_server(const test_helpers::test_credentials& credentials)
  {
    sctp_network_server_config cfg{{}, *server_broker, rx_executor, app_executor, server_handler};
    cfg.sctp.if_name        = "RIC";
    cfg.sctp.ppid           = E2_DU_PPID;
    cfg.sctp.bind_addresses = {"127.0.0.1"};
    cfg.sctp.bind_port      = 0;
    cfg.sctp.dtls_cfg       = dtls_of(dtls_mode::server, credentials, pki.ca_certificate());
    server                  = create_sctp_network_server(cfg);
    ASSERT_NE(server, nullptr);
    ASSERT_TRUE(server->listen());
  }

  /// Connects a client (the node) with the given certificate that expects the server to carry \p ric_name.
  std::unique_ptr<sctp_association_sdu_notifier> connect(const test_helpers::test_credentials& credentials,
                                                         const std::string&                    ric_name)
  {
    sctp_network_client_config cfg{{}, *client_broker, rx_executor};
    cfg.sctp.if_name           = "E2";
    cfg.sctp.ppid              = E2_DU_PPID;
    cfg.sctp.dest_name         = "RIC";
    cfg.sctp.connect_addresses = {"127.0.0.1"};
    cfg.sctp.connect_port      = server->get_listen_port().value();
    cfg.sctp.dtls_cfg          = dtls_of(dtls_mode::client, credentials, pki.ca_certificate(), ric_name);
    client                     = create_sctp_network_client(cfg);
    if (client == nullptr) {
      return nullptr;
    }
    return client->connect(std::make_unique<queue_notifier>(client_received, &client_dropped));
  }

  static byte_buffer pdu(uint8_t value) { return byte_buffer::create(std::vector<uint8_t>(16, value)).value(); }

  test_helpers::test_pki pki;
  inline_task_executor   rx_executor;
  // The application executor of the server is a thread of its own, as in the node: the server handles the events of
  // an association there, never inside a read of the io_broker thread.
  task_worker                          app_worker{"ric_app", 128};
  task_worker_executor                 app_executor{app_worker};
  std::unique_ptr<io_broker>           server_broker = create_io_broker(io_broker_type::epoll);
  std::unique_ptr<io_broker>           client_broker = create_io_broker(io_broker_type::epoll);
  server_side                          server_handler;
  received_sdus                        client_received;
  std::atomic<bool>                    client_dropped{false};
  std::unique_ptr<sctp_network_server> server;
  std::unique_ptr<sctp_network_client> client;
};

constexpr std::chrono::milliseconds wait_time{3000};
constexpr std::chrono::milliseconds quiet_time{500};

} // namespace

TEST_F(sctp_dtls_peer_auth_test, a_ric_that_carries_the_configured_name_is_reached_both_ways)
{
  start_server(pki.issue("near-rt-ric"));
  auto sender = connect(pki.issue("ocudu-gnb"), "near-rt-ric");
  ASSERT_NE(sender, nullptr);
  ASSERT_TRUE(sender->on_new_sdu(pdu(1)));
  ASSERT_TRUE(server_handler.received.wait_for(1, wait_time));
  EXPECT_EQ(server_handler.received.sdus[0], pdu(1));
  {
    std::lock_guard<std::mutex> lock(server_handler.mutex);
    ASSERT_NE(server_handler.sender, nullptr);
    ASSERT_TRUE(server_handler.sender->on_new_sdu(pdu(2)));
  }
  ASSERT_TRUE(client_received.wait_for(1, wait_time));
  EXPECT_EQ(client_received.sdus[0], pdu(2));
}

// A RIC that goes away ends the connection of the node, which then reconnects, whichever way the end of the
// association reaches the DTLS session.
TEST_F(sctp_dtls_peer_auth_test, a_ric_that_goes_away_ends_the_connection)
{
  start_server(pki.issue("near-rt-ric"));
  auto sender = connect(pki.issue("ocudu-gnb"), "near-rt-ric");
  ASSERT_NE(sender, nullptr);
  ASSERT_TRUE(sender->on_new_sdu(pdu(1)));
  ASSERT_TRUE(server_handler.received.wait_for(1, wait_time));
  server->stop();
  {
    std::lock_guard<std::mutex> lock(server_handler.mutex);
    server_handler.sender.reset();
  }
  const auto deadline = std::chrono::steady_clock::now() + wait_time;
  while (!client_dropped.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(client_dropped.load()) << "the node did not see the end of the association";
}

TEST_F(sctp_dtls_peer_auth_test, a_ric_without_the_configured_name_gets_nothing)
{
  start_server(pki.issue("another-ric"));
  auto sender = connect(pki.issue("ocudu-gnb"), "near-rt-ric");
  EXPECT_EQ(sender, nullptr) << "the handshake failed: the connection is not up";
  if (sender != nullptr) {
    sender->on_new_sdu(pdu(1));
  }
  EXPECT_FALSE(server_handler.received.wait_for(1, quiet_time));
}

TEST_F(sctp_dtls_peer_auth_test, a_ric_of_another_authority_gets_nothing)
{
  start_server(pki.issue("near-rt-ric", std::chrono::hours(-1), std::chrono::hours(24), true));
  auto sender = connect(pki.issue("ocudu-gnb"), "near-rt-ric");
  EXPECT_EQ(sender, nullptr) << "the handshake failed: the connection is not up";
  if (sender != nullptr) {
    sender->on_new_sdu(pdu(1));
  }
  EXPECT_FALSE(server_handler.received.wait_for(1, quiet_time));
}

TEST_F(sctp_dtls_peer_auth_test, a_node_of_another_authority_is_refused_by_the_ric)
{
  start_server(pki.issue("near-rt-ric"));
  auto sender = connect(pki.issue("ocudu-gnb", std::chrono::hours(-1), std::chrono::hours(24), true), "near-rt-ric");
  EXPECT_EQ(sender, nullptr) << "the handshake failed: the connection is not up";
  if (sender != nullptr) {
    sender->on_new_sdu(pdu(1));
  }
  EXPECT_FALSE(server_handler.received.wait_for(1, quiet_time));
}

TEST_F(sctp_dtls_peer_auth_test, an_expired_node_certificate_is_refused_by_the_ric)
{
  start_server(pki.issue("near-rt-ric"));
  auto sender = connect(pki.issue("ocudu-gnb", std::chrono::hours(-48), std::chrono::hours(-24)), "near-rt-ric");
  EXPECT_EQ(sender, nullptr) << "the handshake failed: the connection is not up";
  if (sender != nullptr) {
    sender->on_new_sdu(pdu(1));
  }
  EXPECT_FALSE(server_handler.received.wait_for(1, quiet_time));
}

// Without SCTP-AUTH (net.sctp.auth_enable=0, the default of Linux) the node stops at its first DTLS association and
// names the setting; it never falls back to plain SCTP.
TEST(sctp_dtls_without_sctp_auth, a_dtls_client_stops_the_process_and_names_the_setting)
{
  if (test_helpers::sctp_auth_enabled()) {
    GTEST_SKIP() << "needs net.sctp.auth_enable=0";
  }
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  test_helpers::test_pki pki;
  ASSERT_TRUE(pki.valid());
  const auto credentials = pki.issue("ocudu-gnb");
  EXPECT_DEATH(connect_over_dtls(credentials, pki.ca_certificate()), "net.sctp.auth_enable=1");
}

#endif
