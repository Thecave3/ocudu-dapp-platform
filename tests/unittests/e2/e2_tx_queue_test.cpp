// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/e2/gateways/e2_tx_queue.h"
#include "ocudu/asn1/e2ap/common.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/e2/gateways/e2_connection_client.h"
#include "ocudu/e2/gateways/e2_network_client_factory.h"
#include "ocudu/pcap/dlt_pcap.h"
#include "ocudu/ran_functions/function_counters.h"
#include "ocudu/support/executors/inline_task_executor.h"
#include "ocudu/support/io/io_broker_factory.h"
#include <arpa/inet.h>
#include <atomic>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace ocudu;
using namespace std::chrono;

namespace {

constexpr uint32_t requestor_id    = 1001;
constexpr uint16_t ran_function_id = 3;

/// Association that takes PDUs only while the test says it is writable.
class fake_association final : public sctp_association_sdu_notifier
{
public:
  bool on_new_sdu(byte_buffer pdu) override
  {
    if (failed) {
      return false;
    }
    sent.push_back(std::move(pdu));
    return true;
  }

  sctp_send_result try_send(const byte_buffer& pdu) override
  {
    if (failed) {
      return sctp_send_result::failed;
    }
    if (not writable) {
      return sctp_send_result::would_block;
    }
    sent.push_back(pdu.copy());
    return sctp_send_result::sent;
  }

  bool                     writable = true;
  bool                     failed   = false;
  std::vector<byte_buffer> sent;
};

/// Counters of one subscription, as the management inventory reads them.
struct subscription_counts {
  uint64_t sent    = 0;
  uint64_t dropped = 0;
};

ran_functions::counter_key key_of(uint32_t instance_id)
{
  return ran_functions::counter_key{ran_functions::counted_interface::e2, ran_function_id, requestor_id, instance_id};
}

subscription_counts read_counts(uint32_t instance_id)
{
  for (const auto& row : ran_functions::function_counter_table::instance().snapshot()) {
    if (row.key == key_of(instance_id)) {
      return {row.indications_sent, row.indications_dropped};
    }
  }
  return {};
}

/// RIC Indication of a report whose message is the sequence number \c seq.
e2_message make_indication(uint32_t                                                    instance_id,
                           uint16_t                                                    action_id,
                           uint32_t                                                    seq,
                           steady_clock::time_point                                    produced,
                           microseconds                                                period,
                           const std::shared_ptr<ran_functions::subscription_counter>& counter,
                           size_t                                                      msg_size = 4)
{
  e2_message msg;
  msg.pdu.set_init_msg();
  msg.pdu.init_msg().load_info_obj(ASN1_E2AP_ID_RIC_IND);
  auto& ind                            = msg.pdu.init_msg().value.ric_ind();
  ind->ric_request_id.ric_requestor_id = requestor_id;
  ind->ric_request_id.ric_instance_id  = instance_id;
  ind->ran_function_id                 = ran_function_id;
  ind->ric_action_id                   = action_id;
  ind->ric_ind_type.value              = asn1::e2ap::ric_ind_type_e::report;
  std::vector<uint8_t> octets(std::max<size_t>(msg_size, 4), 0);
  octets[0]        = seq >> 24U;
  octets[1]        = seq >> 16U;
  octets[2]        = seq >> 8U;
  octets[3]        = seq;
  ind->ric_ind_hdr = byte_buffer::create({1, 2, 3}).value();
  ind->ric_ind_msg = byte_buffer::create(octets).value();
  msg.delivery     = e2_indication_delivery{produced, period, counter};
  return msg;
}

/// RIC Control Acknowledge, an answer that is never dropped.
e2_message make_control_ack(uint32_t instance_id)
{
  e2_message msg;
  msg.pdu.set_successful_outcome();
  msg.pdu.successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
  auto& ack                            = msg.pdu.successful_outcome().value.ric_ctrl_ack();
  ack->ric_request_id.ric_requestor_id = requestor_id;
  ack->ric_request_id.ric_instance_id  = instance_id;
  ack->ran_function_id                 = ran_function_id;
  return msg;
}

e2_message make_subscription_delete_response(uint32_t instance_id)
{
  e2_message msg;
  msg.pdu.set_successful_outcome();
  msg.pdu.successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_DELETE);
  auto& resp                            = msg.pdu.successful_outcome().value.ric_sub_delete_resp();
  resp->ric_request_id.ric_requestor_id = requestor_id;
  resp->ric_request_id.ric_instance_id  = instance_id;
  resp->ran_function_id                 = ran_function_id;
  return msg;
}

byte_buffer pack(const e2_message& msg)
{
  byte_buffer   pdu;
  asn1::bit_ref bref(pdu);
  EXPECT_EQ(asn1::pack(bref, msg.pdu), asn1::OCUDUASN_SUCCESS);
  return pdu;
}

/// What a PDU that the association took is: an indication with its action and sequence number, or another PDU.
struct sent_pdu {
  bool     indication = false;
  uint16_t action_id  = 0;
  uint32_t seq        = 0;
};

sent_pdu decode(const byte_buffer& pdu)
{
  asn1::e2ap::e2ap_pdu_c decoded;
  asn1::cbit_ref         bref(pdu);
  EXPECT_EQ(asn1::unpack(decoded, bref), asn1::OCUDUASN_SUCCESS);
  sent_pdu out;
  if (decoded.type().value != asn1::e2ap::e2ap_pdu_c::types_opts::init_msg or
      decoded.init_msg().value.type().value != asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
    return out;
  }
  const auto& ind = decoded.init_msg().value.ric_ind();
  out.indication  = true;
  out.action_id   = ind->ric_action_id;
  std::vector<uint8_t> octets(ind->ric_ind_msg.begin(), ind->ric_ind_msg.end());
  out.seq = (uint32_t(octets[0]) << 24U) | (uint32_t(octets[1]) << 16U) | (uint32_t(octets[2]) << 8U) | octets[3];
  return out;
}

class e2_tx_queue_test : public ::testing::Test
{
protected:
  e2_tx_queue_test()
  {
    ocudulog::fetch_basic_logger("E2-TEST").set_level(ocudulog::basic_levels::debug);
    ocudulog::init();
    cfg.max_pending_indications_per_action = 8;
    cfg.stale_report_periods               = 4;
    cfg.stale_report_min_age               = milliseconds{20};
    cfg.stale_report_max_age               = milliseconds{1000};
  }
  ~e2_tx_queue_test() override { ocudulog::flush(); }

  void make_queue()
  {
    auto assoc_ptr = std::make_unique<fake_association>();
    assoc          = assoc_ptr.get();
    queue =
        std::make_unique<e2_tx_queue>(std::move(assoc_ptr), cfg, pcap, ocudulog::fetch_basic_logger("E2-TEST"), false);
  }

  std::shared_ptr<ran_functions::subscription_counter> open(uint32_t instance_id)
  {
    return ran_functions::function_counter_table::instance().open_subscription(key_of(instance_id));
  }

  void push(const e2_message& msg) { queue->push(msg, pack(msg)); }

  e2_tx_backpressure_config    cfg;
  null_dlt_pcap                pcap;
  fake_association*            assoc = nullptr;
  std::unique_ptr<e2_tx_queue> queue;
};

} // namespace

TEST_F(e2_tx_queue_test, a_peer_that_reads_gets_every_pdu_at_once)
{
  make_queue();
  auto counter = open(1);
  for (unsigned i = 0; i != 20; ++i) {
    push(make_indication(1, 1, i, steady_clock::now(), milliseconds{100}, counter));
  }
  push(make_control_ack(1));

  ASSERT_EQ(assoc->sent.size(), 21U);
  EXPECT_EQ(queue->get_state().pending_indications, 0U);
  EXPECT_EQ(read_counts(1).sent, 20U);
  EXPECT_EQ(read_counts(1).dropped, 0U);
}

TEST_F(e2_tx_queue_test, a_peer_that_stops_reading_bounds_the_indications_of_each_action_and_drops_the_oldest)
{
  make_queue();
  auto counter    = open(2);
  assoc->writable = false;
  for (unsigned i = 0; i != 20; ++i) {
    push(make_indication(2, 1, i, steady_clock::now(), milliseconds{100}, counter));
    push(make_indication(2, 2, 100 + i, steady_clock::now(), milliseconds{100}, counter));
  }

  // At most 8 per action wait; the 12 oldest of each action were dropped and counted.
  EXPECT_TRUE(assoc->sent.empty());
  EXPECT_EQ(queue->get_state().pending_indications, 16U);
  EXPECT_EQ(queue->get_state().dropped_full, 24U);
  EXPECT_EQ(read_counts(2).dropped, 24U);
  EXPECT_EQ(read_counts(2).sent, 0U);

  // The peer reads again: the newest 8 of each action go, in their order.
  assoc->writable = true;
  queue->drain();
  ASSERT_EQ(assoc->sent.size(), 16U);
  std::vector<uint32_t> action1;
  std::vector<uint32_t> action2;
  for (const auto& pdu : assoc->sent) {
    sent_pdu s = decode(pdu);
    ASSERT_TRUE(s.indication);
    (s.action_id == 1 ? action1 : action2).push_back(s.seq);
  }
  EXPECT_EQ(action1, (std::vector<uint32_t>{12, 13, 14, 15, 16, 17, 18, 19}));
  EXPECT_EQ(action2, (std::vector<uint32_t>{112, 113, 114, 115, 116, 117, 118, 119}));
  EXPECT_EQ(read_counts(2).sent, 16U);
  EXPECT_EQ(read_counts(2).dropped, 24U);
  EXPECT_EQ(queue->get_state().pending_indications, 0U);

  // And what follows goes at once again.
  push(make_indication(2, 1, 50, steady_clock::now(), milliseconds{100}, counter));
  EXPECT_EQ(assoc->sent.size(), 17U);
}

TEST_F(e2_tx_queue_test, a_stale_report_is_dropped_and_counted_instead_of_sent)
{
  make_queue();
  auto counter = open(3);

  // A report that waited longer than its bound on the E2 executor is not sent even to a peer that reads.
  push(make_indication(3, 1, 0, steady_clock::now() - milliseconds{500}, milliseconds{10}, counter));
  EXPECT_TRUE(assoc->sent.empty());
  EXPECT_EQ(read_counts(3).dropped, 1U);
  EXPECT_EQ(queue->get_state().dropped_stale, 1U);

  // Reports that wait for a peer that does not read become stale there, after 4 periods of 50 ms. The bound leaves
  // the pushes time to finish in a Debug build with sanitizers before the first report goes stale.
  assoc->writable = false;
  for (unsigned i = 0; i != 5; ++i) {
    push(make_indication(3, 1, 1 + i, steady_clock::now(), milliseconds{50}, counter));
  }
  push(make_control_ack(3));
  EXPECT_EQ(queue->get_state().pending_indications, 5U);
  std::this_thread::sleep_for(milliseconds{250});
  assoc->writable = true;
  queue->drain();

  // Only the control answer is sent.
  ASSERT_EQ(assoc->sent.size(), 1U);
  EXPECT_FALSE(decode(assoc->sent[0]).indication);
  EXPECT_EQ(read_counts(3).dropped, 6U);
  EXPECT_EQ(read_counts(3).sent, 0U);
  EXPECT_EQ(queue->get_state().dropped_stale, 6U);
}

TEST_F(e2_tx_queue_test, the_staleness_bound_follows_the_period_within_its_floor_and_cap)
{
  EXPECT_EQ(e2_tx_queue::stale_after(cfg, milliseconds{10}), milliseconds{40});
  EXPECT_EQ(e2_tx_queue::stale_after(cfg, microseconds{500}), milliseconds{20});
  EXPECT_EQ(e2_tx_queue::stale_after(cfg, seconds{1}), milliseconds{1000});
  // A period that is not known yet takes the cap.
  EXPECT_EQ(e2_tx_queue::stale_after(cfg, microseconds{0}), milliseconds{1000});
}

TEST_F(e2_tx_queue_test, zero_report_periods_never_drops_a_stale_report)
{
  cfg.stale_report_periods = 0;
  make_queue();
  auto counter = open(4);
  push(make_indication(4, 1, 0, steady_clock::now() - seconds{10}, milliseconds{10}, counter));
  EXPECT_EQ(assoc->sent.size(), 1U);
  EXPECT_EQ(read_counts(4).dropped, 0U);
}

TEST_F(e2_tx_queue_test, control_answers_are_never_dropped_and_overtake_the_waiting_indications)
{
  make_queue();
  auto counter    = open(5);
  assoc->writable = false;
  for (unsigned i = 0; i != 30; ++i) {
    push(make_indication(5, 1, i, steady_clock::now(), milliseconds{100}, counter));
  }
  for (unsigned i = 0; i != 50; ++i) {
    push(make_control_ack(5));
  }
  EXPECT_EQ(queue->get_state().pending_procedures, 50U);
  EXPECT_EQ(queue->get_state().pending_indications, 8U);

  assoc->writable = true;
  queue->drain();
  ASSERT_EQ(assoc->sent.size(), 58U);
  for (unsigned i = 0; i != 50; ++i) {
    EXPECT_FALSE(decode(assoc->sent[i]).indication) << i;
  }
  for (unsigned i = 50; i != 58; ++i) {
    EXPECT_TRUE(decode(assoc->sent[i]).indication) << i;
  }
  EXPECT_EQ(read_counts(5).sent, 8U);
  EXPECT_EQ(read_counts(5).dropped, 22U);
}

TEST_F(e2_tx_queue_test, a_subscription_delete_response_drops_the_waiting_indications_of_its_subscription)
{
  make_queue();
  auto deleted    = open(6);
  auto kept       = open(7);
  assoc->writable = false;
  for (unsigned i = 0; i != 3; ++i) {
    push(make_indication(6, 1, i, steady_clock::now(), milliseconds{100}, deleted));
    push(make_indication(7, 1, i, steady_clock::now(), milliseconds{100}, kept));
  }
  push(make_subscription_delete_response(6));
  EXPECT_EQ(queue->get_state().pending_indications, 3U);
  EXPECT_EQ(read_counts(6).dropped, 3U);

  assoc->writable = true;
  queue->drain();
  ASSERT_EQ(assoc->sent.size(), 4U);
  EXPECT_FALSE(decode(assoc->sent[0]).indication);
  EXPECT_EQ(read_counts(7).sent, 3U);
}

TEST_F(e2_tx_queue_test, an_association_that_fails_counts_the_indications_as_dropped)
{
  make_queue();
  auto counter    = open(8);
  assoc->writable = false;
  push(make_indication(8, 1, 0, steady_clock::now(), milliseconds{100}, counter));
  assoc->failed = true;
  queue->drain();
  push(make_indication(8, 1, 1, steady_clock::now(), milliseconds{100}, counter));
  EXPECT_EQ(read_counts(8).dropped, 2U);
  EXPECT_EQ(queue->get_state().dropped_failed, 2U);
  EXPECT_EQ(queue->get_state().pending_indications, 0U);
}

TEST_F(e2_tx_queue_test, without_non_blocking_send_the_pdus_go_at_once_and_stale_reports_are_dropped)
{
  cfg.non_blocking_send = false;
  make_queue();
  auto counter = open(9);
  push(make_indication(9, 1, 0, steady_clock::now(), milliseconds{100}, counter));
  push(make_indication(9, 1, 1, steady_clock::now() - seconds{2}, milliseconds{10}, counter));
  push(make_control_ack(9));
  EXPECT_EQ(assoc->sent.size(), 2U);
  EXPECT_EQ(read_counts(9).sent, 1U);
  EXPECT_EQ(read_counts(9).dropped, 1U);
}

namespace {

/// SCTP server that accepts one association and reads it only when the test says so.
class stalled_sctp_server
{
public:
  stalled_sctp_server()
  {
    listen_fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_SCTP);
    EXPECT_GE(listen_fd, 0);
    // The default receive buffer: with a much smaller one, Linux announces no window update after a read on loopback
    // (path MTU 65536) and the sender waits for a zero window probe.
    sockaddr_in addr     = {};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = 0;
    EXPECT_EQ(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
    EXPECT_EQ(::listen(listen_fd, 1), 0);
    socklen_t len = sizeof(addr);
    ::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &len);
    port = ntohs(addr.sin_port);
  }
  ~stalled_sctp_server()
  {
    if (conn_fd >= 0) {
      ::close(conn_fd);
    }
    ::close(listen_fd);
  }

  bool accept()
  {
    ::pollfd pfd = {listen_fd, POLLIN, 0};
    if (::poll(&pfd, 1, 5000) <= 0) {
      return false;
    }
    conn_fd = ::accept(listen_fd, nullptr, nullptr);
    return conn_fd >= 0;
  }

  /// Reads the messages that arrive within \c timeout.
  std::vector<byte_buffer> read_for(milliseconds timeout)
  {
    std::vector<byte_buffer>   out;
    std::array<uint8_t, 65536> buffer;
    auto                       end = steady_clock::now() + timeout;
    while (steady_clock::now() < end) {
      ::pollfd pfd = {conn_fd, POLLIN, 0};
      if (::poll(&pfd, 1, 20) <= 0) {
        continue;
      }
      sctp_sndrcvinfo sri   = {};
      int             flags = 0;
      int             n     = ::sctp_recvmsg(conn_fd, buffer.data(), buffer.size(), nullptr, nullptr, &sri, &flags);
      if (n <= 0) {
        break;
      }
      if ((flags & MSG_NOTIFICATION) != 0) {
        continue;
      }
      out.push_back(byte_buffer::create(span<const uint8_t>(buffer.data(), n)).value());
    }
    return out;
  }

  int      listen_fd = -1;
  int      conn_fd   = -1;
  uint16_t port      = 0;
};

class null_rx_notifier final : public e2_message_notifier
{
public:
  void on_new_message(const e2_message& msg) override {}
};

} // namespace

TEST(e2_tx_queue_sctp_test, the_e2_executor_does_not_stall_on_a_ric_that_does_not_read)
{
  const int sctp_probe = ::socket(AF_INET, SOCK_STREAM, IPPROTO_SCTP);
  if (sctp_probe < 0) {
    GTEST_SKIP() << "SCTP sockets are unavailable in this kernel (load the sctp module)";
  }
  ::close(sctp_probe);

  ocudulog::init();
  auto                 broker = create_io_broker(io_broker_type::epoll);
  inline_task_executor rx_executor;
  null_dlt_pcap        pcap;
  stalled_sctp_server  server;

  sctp_network_connector_config sctp;
  sctp.if_name           = "E2";
  sctp.dest_name         = "Near-RT-RIC";
  sctp.connect_addresses = {"127.0.0.1"};
  sctp.connect_port      = server.port;
  sctp.ppid              = E2_DU_PPID;

  e2_sctp_gateway_config gw_cfg{sctp, *broker, rx_executor, pcap, ocudulog::fetch_basic_logger("E2-TEST")};
  gw_cfg.backpressure.max_pending_indications_per_action = 8;
  gw_cfg.backpressure.stale_report_periods               = 4;
  gw_cfg.backpressure.stale_report_min_age               = milliseconds{20};
  gw_cfg.backpressure.stale_report_max_age               = milliseconds{1000};
  auto client                                            = create_e2_gateway_client(gw_cfg);

  auto tx = client->handle_e2_connection_request(std::make_unique<null_rx_notifier>());
  ASSERT_NE(tx, nullptr);
  ASSERT_TRUE(server.accept());

  auto counter = ran_functions::function_counter_table::instance().open_subscription(key_of(20));

  // The RIC does not read. Far more than the kernel buffers hold is sent, one report every 10 ms of report time.
  constexpr unsigned nof_reports = 400;
  nanoseconds        longest_push{0};
  for (unsigned i = 0; i != nof_reports; ++i) {
    e2_message msg   = make_indication(20, 1, i, steady_clock::now(), milliseconds{10}, counter, 8000);
    auto       start = steady_clock::now();
    tx->on_new_message(msg);
    longest_push = std::max<nanoseconds>(longest_push, steady_clock::now() - start);
  }
  // An answer to the RIC while it does not read.
  auto ack_start = steady_clock::now();
  tx->on_new_message(make_control_ack(20));
  longest_push = std::max<nanoseconds>(longest_push, steady_clock::now() - ack_start);

  // The sender never blocked: a blocked send would last until the RIC reads.
  EXPECT_LT(longest_push, milliseconds{50});

  // While the RIC does not read, the waiting reports become stale and are dropped.
  std::this_thread::sleep_for(milliseconds{200});
  subscription_counts during = read_counts(20);
  EXPECT_GT(during.dropped, 0U);
  EXPECT_LT(during.sent, nof_reports);

  // The RIC reads again: what the kernel held and the answer arrive, then new reports, made one every 100 ms while
  // it reads. A new report made while the kernel still holds old ones may wait and go stale; it is then counted.
  std::vector<byte_buffer> received;
  std::thread              reader([&server, &received]() { received = server.read_for(milliseconds{2500}); });
  std::this_thread::sleep_for(milliseconds{1000});
  for (unsigned i = 0; i != 5; ++i) {
    tx->on_new_message(make_indication(20, 1, 1000 + i, steady_clock::now(), milliseconds{100}, counter, 8000));
    std::this_thread::sleep_for(milliseconds{100});
  }
  reader.join();

  unsigned nof_answers     = 0;
  unsigned nof_indications = 0;
  unsigned nof_fresh       = 0;
  for (const auto& pdu : received) {
    sent_pdu s = decode(pdu);
    if (not s.indication) {
      ++nof_answers;
      continue;
    }
    ++nof_indications;
    nof_fresh += s.seq >= 1000 ? 1 : 0;
  }
  EXPECT_EQ(nof_answers, 1U);
  EXPECT_GE(nof_fresh, 1U);

  // Every report was either sent, and received, or dropped and counted.
  subscription_counts end = read_counts(20);
  EXPECT_EQ(end.sent, nof_indications);
  EXPECT_EQ(end.sent + end.dropped, nof_reports + 5);

  // The association ends: what the RIC did not read yet is read, and the RIC closes its side.
  tx.reset();
  server.read_for(milliseconds{200});
  ::close(server.conn_fd);
  server.conn_fd = -1;
  client.reset();
  ocudulog::flush();
}
