// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief End-to-end benchmark of the E3 agent over loopback SCTP.
///
/// The process hosts the agent (\c e3ap_sctp_server with a telemetry publisher and a management service) and its
/// dApps: one thread per subscriber, each with its own association. Three modes:
/// - \c indication: the main thread publishes telemetry objects at a fixed rate or as fast as the agent carries them.
///   Reports the latency from the publication call to the complete receipt by each subscriber, the throughput, and
///   the CPU time and heap allocations of the agent thread per object.
/// - \c control: one dApp sends management controls one after another. Reports the round trip.
/// - \c idle: reports the wake-ups and the CPU time of the agent thread without association, with an association
///   that holds no subscription, and with a subscription to a silent stream.

#include "allocation_counter.h"
#include "e3_bench_codec.h"
#include "ocudu/dapp/e3/aper_codec.h"
#include "ocudu/dapp/e3/data_channel_client.h"
#include "ocudu/dapp/e3/e3_connection_registry.h"
#include "ocudu/dapp/e3/e3ap_codec.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/embedded_agent.h"
#include "ocudu/dapp/e3/management_service.h"
#include "ocudu/dapp/e3/shared_region_layout.h"
#include "ocudu/dapp/e3/telemetry_publisher.h"
#include "ocudu/dapp/runtime/instance_manager.h"
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <getopt.h>
#include <map>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <pthread.h>
#include <set>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>
#ifdef OCUDU_TEST_HAVE_DTLS
#include "dtls_test_client.h"
#endif

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;
using namespace ocudu::dapp::management;

namespace {

struct bench_params {
  std::string mode{"indication"};
  bool        protobuf{false};
  bool        large{false};
  bool        by_reference{false};
  /// Publications per second. Zero publishes as fast as the agent delivers.
  double   rate_hz{100};
  unsigned nof_objects{1000};
  unsigned nof_subscribers{1};
  /// Objects in flight between the publisher and the slowest subscriber when the rate is zero.
  unsigned window{0};
  /// Period of the agent timer. Zero keeps the default of the agent.
  unsigned timer_ms{0};
  unsigned idle_seconds{5};
  /// Layers of the large object, which scale its size: 367 kB per layer.
  unsigned nof_layers{4};
  /// DTLS over SCTP with mutual authentication between the agent and every dApp.
  bool dtls{false};
  /// Roles: none (no policy), default (the default policy) or operator (one operator role for every dApp).
  std::string authority{"none"};
  /// Per-dApp shared regions.
  bool isolate_regions{false};
  /// Cores of the agent thread, of the publisher and of the subscribers, in this order. Empty leaves the threads
  /// where the scheduler puts them.
  std::vector<int> cores;
};

int64_t now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void pin_this_thread(int core)
{
  if (core < 0) {
    return;
  }
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(core, &set);
  if (::pthread_setaffinity_np(::pthread_self(), sizeof(set), &set) != 0) {
    std::fprintf(stderr, "cannot pin a thread to core %d\n", core);
  }
}

[[noreturn]] void fail(const std::string& detail)
{
  std::fprintf(stderr, "e3_agent_benchmark: %s\n", detail.c_str());
  std::exit(1);
}

/// Kernel accounting of one thread: time on a CPU and number of times it was put on one.
struct thread_usage {
  uint64_t run_ns{};
  uint64_t timeslices{};
};

std::set<pid_t> list_threads()
{
  std::set<pid_t> threads;
  DIR*            dir = ::opendir("/proc/self/task");
  if (dir == nullptr) {
    return threads;
  }
  while (const dirent* entry = ::readdir(dir)) {
    if (entry->d_name[0] != '.') {
      threads.insert(static_cast<pid_t>(std::strtol(entry->d_name, nullptr, 10)));
    }
  }
  ::closedir(dir);
  return threads;
}

thread_usage usage_of(const std::set<pid_t>& threads)
{
  thread_usage total;
  for (pid_t tid : threads) {
    const std::string path = "/proc/self/task/" + std::to_string(tid) + "/schedstat";
    if (std::FILE* file = std::fopen(path.c_str(), "r")) {
      unsigned long long run = 0, wait = 0, slices = 0;
      if (std::fscanf(file, "%llu %llu %llu", &run, &wait, &slices) == 3) {
        total.run_ns += run;
        total.timeslices += slices;
      }
      std::fclose(file);
    }
  }
  return total;
}

#ifdef OCUDU_TEST_HAVE_DTLS
/// Authority of the DTLS certificates of the benchmark: the one of the fixture.
test_helpers::test_pki* bench_pki = nullptr;
/// Certificate of the dApps of the benchmark, issued once so that a new association does not pay for it.
test_helpers::test_credentials bench_credentials;
#endif

/// The agent and what it serves, as the unit tests of the agent build them.
struct agent_fixture {
  explicit agent_fixture(const bench_params& params)
  {
    ocudu_dapp_host_info_v1 host{};
    host.struct_size = sizeof(host);
    host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
    ocudu_dapp_host_api_v1 api{};
    api.struct_size = sizeof(api);
    api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
    manager         = std::make_unique<instance_manager>(DAPP_TEST_CATALOG, host, api, 32);
    agent           = std::make_unique<embedded_agent>(*manager, 8, 32);

    portable_data_store_config store_config;
    store_config.maximum_subscriptions = 16;
    // Room for the queues of 16 subscribers to the 1.5 MB objects.
    store_config.maximum_retained_bytes = (params.large ? 256 : 64) * 1024 * 1024;
    store_config.maximum_object_bytes   = 4 * 1024 * 1024;
    store_config.maximum_metadata_bytes = 64 * 1024;
    store_config.minimum_chunk_bytes    = 4 * 1024;
    store_config.maximum_chunk_bytes    = 64 * 1024;
    store_config.minimum_lease_us       = 100'000;
    store_config.maximum_lease_us       = 10'000'000;
    auto created_store                  = portable_data_store::create(store_config);
    if (!created_store.first) {
      fail("store: " + created_store.second);
    }
    store       = created_store.first;
    connections = std::make_shared<e3_connection_registry>();
    service     = std::make_unique<management_service>(*agent, store, connections);

    telemetry_publisher_config publisher_config;
    publisher_config.store                          = store;
    publisher_config.pusch_symbols_minimum_interval = std::chrono::microseconds(0);
    publisher_config.pusch_crc_minimum_interval     = std::chrono::microseconds(0);
    auto created_publisher                          = telemetry_publisher::create(publisher_config);
    if (!created_publisher.first) {
      fail("publisher: " + created_publisher.second);
    }
    publisher = created_publisher.first;

    e3ap_sctp_server_config config;
    config.transport.port = 0;
    if (params.timer_ms != 0) {
      config.transport.timer_period = std::chrono::milliseconds(params.timer_ms);
    }
    config.cell_ids = {0};
    // The budget of the shared regions is an admission bound. With the largest budget and rows of 2 MiB, which hold
    // the 1.5 MB objects of this benchmark, 16 subscribers fit.
    config.maximum_shared_region_bytes = 256ULL * 1024 * 1024;
    if (const char* rows = std::getenv("E3_BENCH_REGION_ROWS")) {
      config.shared_region_rows = static_cast<uint16_t>(std::strtoul(rows, nullptr, 10));
    }
    if (const char* retention = std::getenv("E3_BENCH_ROW_RETENTION_US")) {
      config.shared_region_row_retention = std::chrono::microseconds(std::strtoul(retention, nullptr, 10));
    }
    if (params.large) {
      config.maximum_payload_bytes = 2U * 1024U * 1024U;
    }
    if (params.authority == "default") {
      config.authority = ran_functions::authority_policy::default_policy();
    } else if (params.authority == "operator") {
      ran_functions::authority_config authority;
      ran_functions::role_config      role;
      role.name              = "operator";
      role.operator_role     = true;
      role.all_functions     = true;
      authority.roles        = {role};
      authority.default_role = "operator";
      config.authority       = *ran_functions::authority_policy::create(authority);
    }
    config.isolate_regions = params.isolate_regions;
#ifdef OCUDU_TEST_HAVE_DTLS
    if (params.dtls) {
      pki                   = std::make_unique<test_helpers::test_pki>();
      const auto gnb        = pki->issue("ocudu-gnb");
      config.transport.dtls = sctp_dtls_server_config{gnb.certificate, gnb.private_key, pki->ca_certificate()};
      bench_pki             = pki.get();
      bench_credentials     = pki->issue("dapp-bench");
    }
#endif

    // The agent thread starts on the first core of the list and stays there.
    const std::set<pid_t> before = list_threads();
    pin_this_thread(params.cores.empty() ? -1 : params.cores[0]);
    auto created = e3ap_sctp_server::create(service.get(), store, config, connections);
    if (!created) {
      fail("agent: " + created.detail);
    }
    server = std::move(created.server);
    for (pid_t tid : list_threads()) {
      if (before.count(tid) == 0) {
        agent_threads.insert(tid);
      }
    }
    pin_this_thread(params.cores.size() > 1 ? params.cores[1] : -1);
  }

  std::unique_ptr<instance_manager>       manager;
  std::unique_ptr<embedded_agent>         agent;
  std::shared_ptr<portable_data_store>    store;
  std::shared_ptr<e3_connection_registry> connections;
  std::unique_ptr<management_service>     service;
  std::shared_ptr<telemetry_publisher>    publisher;
  std::unique_ptr<e3ap_sctp_server>       server;
  std::set<pid_t>                         agent_threads;
#ifdef OCUDU_TEST_HAVE_DTLS
  std::unique_ptr<test_helpers::test_pki> pki;
#endif
};

/// Blocking E3AP client over a one-to-one SCTP association, with the socket options that the wire guide asks of a
/// client.
class bench_client
{
public:
#ifdef OCUDU_TEST_HAVE_DTLS
  /// A client over DTLS, with a certificate of the authority of the fixture.
  bench_client(uint16_t port, bool protobuf_, test_helpers::test_pki& pki) : protobuf(protobuf_)
  {
    dtls = std::make_unique<test_helpers::dtls_test_client>(
        port, test_helpers::dtls_client_options{bench_credentials, pki.ca_certificate()});
    if (!dtls->ok()) {
      fail("DTLS: " + dtls->failure());
    }
  }
  std::unique_ptr<test_helpers::dtls_test_client> dtls;
#endif
  bench_client(uint16_t port, bool protobuf_) : protobuf(protobuf_)
  {
    descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port   = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    sctp_sack_info sack{};
    sack.sack_delay = 0;
    sack.sack_freq  = 1;
    ::setsockopt(descriptor, IPPROTO_SCTP, SCTP_DELAYED_SACK, &sack, sizeof(sack));
    const int buffer_bytes = 8 * 1024 * 1024;
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVBUF, &buffer_bytes, sizeof(buffer_bytes));
    ::setsockopt(descriptor, SOL_SOCKET, SO_SNDBUF, &buffer_bytes, sizeof(buffer_bytes));
    const int enabled = 1;
    ::setsockopt(descriptor, IPPROTO_SCTP, SCTP_NODELAY, &enabled, sizeof(enabled));
    if (descriptor < 0 || ::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      fail("cannot connect to the agent");
    }
    timeval timeout{10, 0};
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    chunk.resize(128 * 1024);
  }
  ~bench_client()
  {
    if (descriptor >= 0) {
      ::close(descriptor);
    }
  }
  bench_client(const bench_client&)            = delete;
  bench_client& operator=(const bench_client&) = delete;

  uint32_t post(e3ap_message message)
  {
    e3ap_pdu pdu;
    pdu.id       = next_pdu_id++;
    pdu.message  = std::move(message);
    auto encoded = bench::encode(pdu, protobuf);
    if (!encoded) {
      fail("client cannot encode: " + encoded.detail);
    }
#ifdef OCUDU_TEST_HAVE_DTLS
    if (dtls) {
      if (!dtls->send(*encoded.value)) {
        fail("client cannot send over DTLS");
      }
      return pdu.id;
    }
#endif
    if (::send(descriptor, encoded.value->data(), encoded.value->size(), MSG_NOSIGNAL) !=
        static_cast<ssize_t>(encoded.value->size())) {
      fail("client cannot send");
    }
    return pdu.id;
  }

  /// Returns the next PDU, or nothing when the association closed or stayed silent.
  std::optional<e3ap_pdu> receive()
  {
    received_message.clear();
#ifdef OCUDU_TEST_HAVE_DTLS
    if (dtls) {
      auto message = dtls->receive();
      if (!message) {
        return std::nullopt;
      }
      received_message = std::move(*message);
    }
#endif
    while (received_message.empty()) {
      iovec  vector{chunk.data(), chunk.size()};
      msghdr header{};
      header.msg_iov         = &vector;
      header.msg_iovlen      = 1;
      const ssize_t received = ::recvmsg(descriptor, &header, 0);
      if (received <= 0) {
        return std::nullopt;
      }
      if ((header.msg_flags & MSG_NOTIFICATION) != 0) {
        continue;
      }
      received_message.insert(received_message.end(), chunk.begin(), chunk.begin() + received);
      if ((header.msg_flags & MSG_EOR) != 0) {
        break;
      }
    }
    last_wire_bytes = received_message.size();
    auto decoded    = bench::decode(received_message, protobuf);
    if (!decoded) {
      fail("client cannot decode: " + decoded.detail);
    }
    return std::move(*decoded.value);
  }

  template <typename T>
  T receive_as()
  {
    while (auto pdu = receive()) {
      if (auto* body = std::get_if<T>(&pdu->message)) {
        return std::move(*body);
      }
    }
    fail("the agent did not answer");
  }

  void setup()
  {
    e3ap_setup_request request;
    request.dapp_name    = "e3-agent-benchmark";
    request.dapp_version = "1.0.0";
    request.vendor       = "OCUDU";
    bench::request_all_capabilities(request);
    post(request);
    const auto response = receive_as<e3ap_setup_response>();
    if (response.response_code != e3ap_response_code::positive || !response.dapp_identifier) {
      fail("setup refused: " + response.detail);
    }
    dapp_id              = *response.dapp_identifier;
    setup_response_bytes = last_wire_bytes;
    if (response.data_channel) {
      // As a dApp does: collect the data channel before the first subscription by reference.
      const int64_t started = now_ns();
      auto          failure = channel.connect(response.data_channel->path, response.data_channel->token.bytes, dapp_id);
      for (unsigned attempt = 0; attempt != 8 && failure == "data channel overloaded"; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        failure = channel.connect(response.data_channel->path, response.data_channel->token.bytes, dapp_id);
      }
      if (!failure.empty()) {
        fail("data channel: " + failure);
      }
      channel_connect_ns = now_ns() - started;
    }
  }

  e3ap_subscription_response subscribe(uint16_t telemetry_id, bool by_reference)
  {
    telemetry_subscription_data   data;
    telemetry_subscription_config full_rate;
    full_rate.telemetry_id        = telemetry_id;
    full_rate.minimum_interval_ms = 0;
    data.configs.push_back(full_rate);
    auto data_bytes = e3ap_codec::encode(data);
    if (!data_bytes) {
      fail("subscription data: " + data_bytes.detail);
    }
    e3ap_subscription_request request;
    request.dapp_identifier         = dapp_id;
    request.ran_function_identifier = e3ap_ran_function_telemetry;
    request.telemetry_identifiers   = {telemetry_id};
    request.subscription_data       = *data_bytes.value;
    if (by_reference) {
      request.delivery_mode              = e3ap_delivery_mode::by_reference;
      request.minimum_by_reference_bytes = 4096;
    }
    const int64_t started = now_ns();
    post(request);
    auto response = receive_as<e3ap_subscription_response>();
    if (response.response_code != e3ap_response_code::positive) {
      fail("subscription refused: " + response.detail);
    }
    subscribe_ns                = now_ns() - started;
    subscription_response_bytes = last_wire_bytes;
    return response;
  }

  /// Data channel of the session.
  e3_data_channel_client channel;
  /// Time to connect the data channel and have the token accepted.
  int64_t channel_connect_ns{};
  /// Time from the subscription request to its response. By reference it includes the region of the agent.
  int64_t subscribe_ns{};

  bool        protobuf;
  uint16_t    dapp_id{};
  std::size_t last_wire_bytes{};
  std::size_t setup_response_bytes{};
  std::size_t subscription_response_bytes{};

private:
  int                  descriptor{-1};
  uint32_t             next_pdu_id{1};
  std::vector<uint8_t> chunk;
  std::vector<uint8_t> received_message;
};

/// A client of the agent, over DTLS when the benchmark asks for it.
std::unique_ptr<bench_client> make_client(uint16_t port, const bench_params& params)
{
#ifdef OCUDU_TEST_HAVE_DTLS
  if (params.dtls) {
    return std::make_unique<bench_client>(port, params.protobuf, *bench_pki);
  }
#endif
  if (params.dtls) {
    fail("this build has no DTLS over SCTP");
  }
  return std::make_unique<bench_client>(port, params.protobuf);
}

double percentile(const std::vector<double>& sorted, double fraction)
{
  if (sorted.empty()) {
    return 0;
  }
  return sorted[std::min(sorted.size() - 1, static_cast<std::size_t>(fraction * static_cast<double>(sorted.size())))];
}

void print_distribution(const char* name, std::vector<double> samples_us)
{
  std::sort(samples_us.begin(), samples_us.end());
  double sum = 0;
  for (double value : samples_us) {
    sum += value;
  }
  std::printf("%s n=%zu min=%.1f p50=%.1f p90=%.1f p99=%.1f p99.9=%.1f max=%.1f mean=%.1f us\n",
              name,
              samples_us.size(),
              samples_us.empty() ? 0.0 : samples_us.front(),
              percentile(samples_us, 0.50),
              percentile(samples_us, 0.90),
              percentile(samples_us, 0.99),
              percentile(samples_us, 0.999),
              samples_us.empty() ? 0.0 : samples_us.back(),
              samples_us.empty() ? 0.0 : sum / static_cast<double>(samples_us.size()));
}

/// State that the publisher and the subscribers share.
struct indication_run {
  /// Time of each publication attempt, indexed by its distance from the synchronisation object. The publisher numbers
  /// its attempts, and an indication carries the number of the attempt that the store took.
  std::vector<std::atomic<int64_t>> published_ns;
  /// Number of complete objects that each subscriber received.
  std::vector<std::atomic<uint64_t>> received;
  std::atomic<unsigned>              ready{0};
  std::atomic<bool>                  stop{false};
  /// Number of subscribers whose association ended before the run did.
  std::atomic<unsigned> ended_early{0};
};

struct subscriber_result {
  std::vector<double> latency_us;
  uint64_t            objects{};
  uint64_t            bytes{};
  uint64_t            torn{};
  uint64_t            unmapped{};
  uint64_t            indications{};
  std::size_t         small_indication_bytes{};
  std::size_t         largest_indication_bytes{};
  std::size_t         setup_response_bytes{};
  std::size_t         subscription_response_bytes{};
  uint64_t            cpu_ns{};
  int64_t             channel_connect_ns{};
  int64_t             subscribe_ns{};
  int64_t             region_map_ns{};
};

uint64_t thread_cpu_ns()
{
  timespec value{};
  ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value);
  return static_cast<uint64_t>(value.tv_sec) * 1'000'000'000ULL + static_cast<uint64_t>(value.tv_nsec);
}

void run_subscriber(const bench_params& params,
                    uint16_t            port,
                    unsigned            index,
                    indication_run&     run,
                    subscriber_result&  result)
{
  if (params.cores.size() > 2) {
    pin_this_thread(params.cores[2 + index % (params.cores.size() - 2)]);
  }
  auto          client_owner = make_client(port, params);
  bench_client& client       = *client_owner;
  client.setup();
  const auto response =
      client.subscribe(params.large ? telemetry_id_pusch_symbols : telemetry_id_pusch_crc, params.by_reference);
  result.setup_response_bytes        = client.setup_response_bytes;
  result.subscription_response_bytes = client.subscription_response_bytes;

  const uint8_t* region_base  = nullptr;
  std::size_t    region_bytes = 0;
  uint64_t       row_bytes    = 0;
  if (params.by_reference) {
    if (!response.shared_region) {
      fail("the subscription response names no shared region");
    }
    // The descriptor of the region was sent before the response: receive it and map it.
    const int64_t started = now_ns();
    client.channel.poll(1000);
    const auto* mapping = client.channel.region(response.shared_region->region_name);
    if (mapping == nullptr) {
      fail("the shared region did not arrive on the data channel: " + client.channel.error());
    }
    result.region_map_ns = now_ns() - started;
    region_bytes         = response.shared_region->region_bytes;
    row_bytes            = response.shared_region->row_bytes;
    region_base          = mapping->data();
  }
  result.channel_connect_ns = client.channel_connect_ns;
  result.subscribe_ns       = client.subscribe_ns;

  std::vector<uint8_t>    copy;
  std::optional<uint64_t> first_sequence;
  uint64_t                object_bytes = 0;
  run.ready.fetch_add(1, std::memory_order_release);
  const uint64_t cpu_start = thread_cpu_ns();
  while (!run.stop.load(std::memory_order_acquire)) {
    auto pdu = client.receive();
    if (run.stop.load(std::memory_order_acquire)) {
      break;
    }
    if (!pdu) {
      std::fprintf(stderr, "subscriber %u: the association closed or stayed silent for 10 s\n", index);
      run.ended_early.fetch_add(1, std::memory_order_release);
      break;
    }
    auto* indication = std::get_if<e3ap_indication_message>(&pdu->message);
    if (indication == nullptr) {
      continue;
    }
    ++result.indications;
    result.largest_indication_bytes = std::max(result.largest_indication_bytes, client.last_wire_bytes);
    object_bytes += indication->protocol_data.size();
    if (indication->fragment_index + 1U != indication->fragment_count) {
      continue;
    }
    if (indication->fragment_count == 1) {
      result.small_indication_bytes = client.last_wire_bytes;
    }
    if (indication->by_reference) {
      const auto* location = std::get_if<e3ap_posix_shared_location>(&indication->by_reference->location);
      if (location == nullptr || region_base == nullptr ||
          location->byte_offset + indication->by_reference->byte_length > region_bytes) {
        fail("unusable by-reference descriptor");
      }
      // The checked copy of a reader: the row generation is read again after the copy.
      copy.assign(region_base + location->byte_offset,
                  region_base + location->byte_offset + indication->by_reference->byte_length);
      const auto* row = reinterpret_cast<const ocudu_e3_shared_row_header_v1*>(
          region_base + response.shared_region->header_bytes + row_bytes * location->row_index);
      if (__atomic_load_n(&row->generation, __ATOMIC_ACQUIRE) != indication->by_reference->generation) {
        ++result.torn;
      }
      object_bytes += copy.size();
    }
    const int64_t arrived = now_ns();
    if (!indication->sequence) {
      fail("the indication carries no sequence");
    }
    if (!first_sequence) {
      first_sequence = *indication->sequence;
    }
    // The first object that a subscriber sees is the synchronisation object, published alone.
    const uint64_t distance = *indication->sequence - *first_sequence;
    if (distance != 0) {
      if (distance < run.published_ns.size() && run.published_ns[distance].load(std::memory_order_acquire) != 0) {
        result.latency_us.push_back(
            static_cast<double>(arrived - run.published_ns[distance].load(std::memory_order_acquire)) / 1000.0);
      } else {
        ++result.unmapped;
      }
      ++result.objects;
      result.bytes += object_bytes;
    }
    object_bytes = 0;
    run.received[index].fetch_add(1, std::memory_order_release);
  }
  result.cpu_ns = thread_cpu_ns() - cpu_start;
}

int run_indication(const bench_params& params)
{
  agent_fixture  fixture(params);
  indication_run run;
  run.published_ns = std::vector<std::atomic<int64_t>>(8ULL * params.nof_objects + 1024);
  run.received     = std::vector<std::atomic<uint64_t>>(params.nof_subscribers);
  std::vector<subscriber_result> results(params.nof_subscribers);
  std::vector<std::thread>       subscribers;
  for (unsigned index = 0; index != params.nof_subscribers; ++index) {
    subscribers.emplace_back(
        run_subscriber, std::cref(params), fixture.server->port(), index, std::ref(run), std::ref(results[index]));
  }
  while (run.ready.load(std::memory_order_acquire) != params.nof_subscribers) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const uint32_t stream = params.large ? telemetry_stream_pusch_symbols : telemetry_stream_pusch_crc;
  while (!fixture.store->has_active(stream)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  // Equalized symbols of 273 PRB and 14 symbols: about 1.5 MB with 4 layers.
  std::vector<std::complex<float>> symbols(273 * 12 * 14 * params.nof_layers, {1.0F, -1.0F});
  pusch_symbols_diagnostic         symbols_event;
  symbols_event.rnti              = 0x4601;
  symbols_event.slot              = slot_point{1, 20, 3};
  symbols_event.nof_prb           = 273;
  symbols_event.nof_data_symbols  = 14;
  symbols_event.nof_layers        = static_cast<uint8_t>(params.nof_layers);
  symbols_event.mod_bits          = 8;
  symbols_event.equalized_symbols = symbols;
  pusch_crc_diagnostic crc_event;
  crc_event.rnti   = 0x4601;
  crc_event.slot   = slot_point{1, 20, 3};
  crc_event.crc_ok = true;

  uint64_t attempts = 0;
  // Publishes one object and returns true when the store took it. The store never blocks its producer: a publication
  // that meets the agent holding the queue is dropped.
  const auto publish = [&]() {
    const uint64_t before = fixture.publisher->metrics().published;
    ++attempts;
    if (attempts < run.published_ns.size()) {
      run.published_ns[attempts].store(now_ns(), std::memory_order_release);
    }
    if (params.large) {
      fixture.publisher->on_pusch_symbols(symbols_event);
    } else {
      fixture.publisher->on_pusch_crc(crc_event);
    }
    return fixture.publisher->metrics().published != before;
  };
  const auto slowest = [&]() {
    if (run.ended_early.load(std::memory_order_acquire) != 0) {
      fail("a subscriber lost its association during the run");
    }
    uint64_t least = UINT64_MAX;
    for (const auto& count : run.received) {
      least = std::min(least, count.load(std::memory_order_acquire));
    }
    return least;
  };

  // Synchronisation object: every subscriber takes its sequence as the origin.
  while (!publish()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const int64_t sync_deadline = now_ns() + 5'000'000'000LL;
  while (slowest() != 1) {
    if (now_ns() > sync_deadline) {
      // The store bounds the bytes that one publication copies over all subscribers and serves a subset beyond it.
      fail("an object did not reach every subscriber: reduce the subscribers or the layers of the object");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  attempts = 0;

  // The objects in flight stay within the queue that the agent asks of the store for the stream, so that none is
  // dropped: 16 records of the CRC stream, two of the 1.5 MB objects.
  const unsigned     window             = params.window != 0 ? params.window : (params.large ? 2U : 16U);
  const thread_usage agent_before       = usage_of(fixture.agent_threads);
  const uint64_t     allocations_before = bench::allocation_counter::process_count();
  const uint64_t     my_allocs_before   = bench::allocation_counter::thread_count();
  const uint64_t     publisher_cpu      = thread_cpu_ns();
  const int64_t      started            = now_ns();
  const int64_t      period_ns          = params.rate_hz > 0 ? static_cast<int64_t>(1e9 / params.rate_hz) : 0;
  uint64_t           refused            = 0;
  uint64_t           lost               = 0;
  for (unsigned object = 1; object <= params.nof_objects; ++object) {
    if (period_ns != 0) {
      // The last stretch is spun so that the publication time does not carry the wake-up latency of a sleep.
      const int64_t due = started + static_cast<int64_t>(object) * period_ns;
      while (now_ns() < due) {
        if (due - now_ns() > 200'000) {
          std::this_thread::sleep_for(std::chrono::nanoseconds(due - now_ns() - 100'000));
        }
      }
    } else {
      // An object that the store dropped never arrives: after 200 ms without progress the objects in flight count
      // as lost.
      int64_t  progress_ns = now_ns();
      uint64_t seen        = slowest();
      while (object - 1 - lost - (slowest() - 1) >= window) {
        std::this_thread::yield();
        if (slowest() != seen) {
          seen        = slowest();
          progress_ns = now_ns();
        } else if (now_ns() - progress_ns > 200'000'000) {
          lost        = object - 1 - (slowest() - 1);
          progress_ns = now_ns();
        }
      }
    }
    while (!publish()) {
      ++refused;
      std::this_thread::yield();
    }
  }
  // Wait for the subscribers, bounded so that lost objects end the run instead of hanging it.
  int64_t  finished = now_ns();
  uint64_t seen     = slowest();
  while (slowest() != params.nof_objects + 1ULL && now_ns() - finished < 500'000'000) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
    if (slowest() != seen) {
      seen     = slowest();
      finished = now_ns();
    }
  }
  const thread_usage agent_after       = usage_of(fixture.agent_threads);
  const uint64_t     publisher_cpu_end = thread_cpu_ns();
  const uint64_t     my_allocs         = bench::allocation_counter::thread_count() - my_allocs_before;
  const uint64_t     all_allocs        = bench::allocation_counter::process_count() - allocations_before;
  const auto         metrics           = fixture.server->metrics();

  run.stop.store(true, std::memory_order_release);
  // One more object unblocks the subscribers that wait for a message.
  while (!publish()) {
    std::this_thread::yield();
  }
  for (auto& thread : subscribers) {
    thread.join();
  }

  std::vector<double> latency;
  uint64_t            objects = 0, bytes = 0, torn = 0, unmapped = 0, indications = 0, subscriber_cpu = 0;
  for (const auto& result : results) {
    latency.insert(latency.end(), result.latency_us.begin(), result.latency_us.end());
    objects += result.objects;
    bytes += result.bytes;
    torn += result.torn;
    unmapped += result.unmapped;
    indications += result.indications;
    subscriber_cpu += result.cpu_ns;
  }
  const double seconds   = static_cast<double>(finished - started) / 1e9;
  const double delivered = static_cast<double>(objects) / params.nof_subscribers;
  std::printf("config mode=indication grammar=%s encoding=%s payload=%s delivery=%s rate_hz=%.0f objects=%u "
              "subscribers=%u window=%u timer_ms=%u layers=%u\n",
              bench::grammar_name,
              params.protobuf ? "protobuf" : "aper",
              params.large ? "large" : "small",
              params.by_reference ? "by_reference" : "in_band",
              params.rate_hz,
              params.nof_objects,
              params.nof_subscribers,
              window,
              params.timer_ms,
              params.nof_layers);
  print_distribution("latency_publish_to_receipt", latency);
  std::printf("throughput objects_per_s=%.1f MB_per_s=%.2f (per subscriber; %.0f of %u objects delivered to each, "
              "%.3f s)\n",
              delivered / seconds,
              static_cast<double>(bytes) / params.nof_subscribers / seconds / 1e6,
              delivered,
              params.nof_objects,
              seconds);
  const double per_object = objects != 0 ? static_cast<double>(params.nof_objects) : 1.0;
  std::printf("agent_thread cpu_us_per_object=%.2f cpu_share=%.3f wakeups_per_s=%.0f wakeups_per_object=%.2f "
              "threads=%zu\n",
              static_cast<double>(agent_after.run_ns - agent_before.run_ns) / 1000.0 / per_object,
              static_cast<double>(agent_after.run_ns - agent_before.run_ns) / 1e9 / seconds,
              static_cast<double>(agent_after.timeslices - agent_before.timeslices) / seconds,
              static_cast<double>(agent_after.timeslices - agent_before.timeslices) / per_object,
              fixture.agent_threads.size());
  // Allocations of the agent and of the subscribers together: the publisher thread is subtracted. The subscribers
  // decode with the same codec, so the figure moves with the codec on both sides.
  std::printf("allocations per_object_agent_and_subscribers=%.1f publisher_per_object=%.2f\n",
              static_cast<double>(all_allocs - my_allocs) / per_object,
              static_cast<double>(my_allocs) / per_object);
  std::printf("publisher cpu_us_per_object=%.2f refused_publications=%llu attempts=%llu\n",
              static_cast<double>(publisher_cpu_end - publisher_cpu) / 1000.0 / per_object,
              static_cast<unsigned long long>(refused),
              static_cast<unsigned long long>(attempts));
  std::printf("subscribers cpu_us_per_object=%.2f indications=%llu torn=%llu unmapped=%llu\n",
              static_cast<double>(subscriber_cpu) / 1000.0 / std::max<double>(1.0, static_cast<double>(objects)),
              static_cast<unsigned long long>(indications),
              static_cast<unsigned long long>(torn),
              static_cast<unsigned long long>(unmapped));
  std::printf("wire setup_response_bytes=%zu subscription_response_bytes=%zu whole_indication_bytes=%zu "
              "largest_indication_bytes=%zu\n",
              results[0].setup_response_bytes,
              results[0].subscription_response_bytes,
              results[0].small_indication_bytes,
              results[0].largest_indication_bytes);
  // The one-off costs of delivery by reference, per subscriber: the data channel (connect, token, acknowledgement),
  // the subscription (which makes the region for the first subscriber and passes its descriptor), and receiving and
  // mapping the descriptor.
  std::vector<double> connect_us;
  std::vector<double> subscribe_us;
  std::vector<double> map_us;
  for (const auto& result : results) {
    connect_us.push_back(static_cast<double>(result.channel_connect_ns) / 1000.0);
    subscribe_us.push_back(static_cast<double>(result.subscribe_ns) / 1000.0);
    map_us.push_back(static_cast<double>(result.region_map_ns) / 1000.0);
  }
  std::sort(connect_us.begin(), connect_us.end());
  std::sort(subscribe_us.begin(), subscribe_us.end());
  std::sort(map_us.begin(), map_us.end());
  std::printf("setup data_channel_connect_us_median=%.1f subscribe_us_median=%.1f subscribe_us_max=%.1f "
              "region_receive_and_map_us_median=%.1f shared_regions=%u shared_region_bytes=%llu regions_sent=%llu\n",
              percentile(connect_us, 0.5),
              percentile(subscribe_us, 0.5),
              subscribe_us.back(),
              percentile(map_us, 0.5),
              metrics.shared_regions,
              static_cast<unsigned long long>(metrics.shared_region_bytes),
              static_cast<unsigned long long>(metrics.data_channel.regions_sent));
  std::printf("agent indications_sent=%llu dropped=%llu by_reference=%llu queue_drops=%llu\n",
              static_cast<unsigned long long>(metrics.indications_sent),
              static_cast<unsigned long long>(metrics.indications_dropped),
              static_cast<unsigned long long>(metrics.indications_by_reference),
              static_cast<unsigned long long>(metrics.transport.send_queue_drops));
  return delivered == params.nof_objects ? 0 : 2;
}

int run_control(const bench_params& params)
{
  agent_fixture fixture(params);
  if (params.cores.size() > 2) {
    pin_this_thread(params.cores[2]);
  }

  // Cost of a new association: connect (with the handshake over DTLS), then the E3 setup.
  constexpr unsigned  nof_association_samples = 20;
  std::vector<double> connect_us, setup_us;
  for (unsigned sample = 0; sample != nof_association_samples; ++sample) {
    const int64_t started   = now_ns();
    auto          probe     = make_client(fixture.server->port(), params);
    const int64_t connected = now_ns();
    probe->setup();
    const int64_t set_up = now_ns();
    connect_us.push_back(static_cast<double>(connected - started) / 1000.0);
    setup_us.push_back(static_cast<double>(set_up - connected) / 1000.0);
    probe.reset();
    // The agent frees the association when it sees it close.
    while (fixture.server->metrics().transport.live_associations != 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  print_distribution("association_connect", connect_us);
  print_distribution("association_e3_setup", setup_us);
  auto          client_owner = make_client(fixture.server->port(), params);
  bench_client& client       = *client_owner;
  client.setup();

  inventory_query query;
  query.header.transaction_id.bytes[15] = 0x42;
  auto request_bytes                    = aper_codec::encode(management_request{query});
  if (!request_bytes) {
    fail("management request: " + request_bytes.detail);
  }
  e3ap_dapp_control_action action;
  action.dapp_identifier         = client.dapp_id;
  action.ran_function_identifier = e3ap_ran_function_management;
  action.control_identifier      = e3ap_management_control_request;
  action.action_data             = *request_bytes.value;
  bench::ask_for_response(action);

  std::vector<double> to_first, to_response;
  std::size_t         response_bytes = 0, first_bytes = 0;
  unsigned            messages   = 0;
  const auto          round_trip = [&](bool record) {
    const int64_t sent = now_ns();
    client.post(action);
    bool first = true;
    while (true) {
      auto pdu = client.receive();
      if (!pdu) {
        fail("the agent did not answer the control");
      }
      const int64_t arrived = now_ns();
      if (record) {
        ++messages;
      }
      if (first) {
        first       = false;
        first_bytes = client.last_wire_bytes;
        if (record) {
          to_first.push_back(static_cast<double>(arrived - sent) / 1000.0);
        }
      }
      if (const auto* response = std::get_if<e3ap_control_response>(&pdu->message)) {
        if (response->response_code != e3ap_response_code::positive) {
          fail("control refused: " + response->detail);
        }
        response_bytes = client.last_wire_bytes;
        if (record) {
          to_response.push_back(static_cast<double>(arrived - sent) / 1000.0);
        }
        return;
      }
    }
  };
  for (unsigned warmup = 0; warmup != 50; ++warmup) {
    round_trip(false);
  }
  const thread_usage agent_before = usage_of(fixture.agent_threads);
  const uint64_t     allocations  = bench::allocation_counter::process_count();
  const uint64_t     my_allocs    = bench::allocation_counter::thread_count();
  const int64_t      started      = now_ns();
  for (unsigned control = 0; control != params.nof_objects; ++control) {
    round_trip(true);
  }
  const double       seconds      = static_cast<double>(now_ns() - started) / 1e9;
  const thread_usage agent_after  = usage_of(fixture.agent_threads);
  const uint64_t     agent_allocs = (bench::allocation_counter::process_count() - allocations) -
                                (bench::allocation_counter::thread_count() - my_allocs);

  std::printf("config mode=control grammar=%s encoding=%s controls=%u timer_ms=%u\n",
              bench::grammar_name,
              params.protobuf ? "protobuf" : "aper",
              params.nof_objects,
              params.timer_ms);
  print_distribution("control_send_to_first_answer", to_first);
  print_distribution("control_send_to_response", to_response);
  std::printf("control messages_received_per_control=%.2f first_answer_bytes=%zu response_bytes=%zu "
              "request_bytes=%zu controls_per_s=%.0f\n",
              static_cast<double>(messages) / params.nof_objects,
              first_bytes,
              response_bytes,
              request_bytes.value->size(),
              params.nof_objects / seconds);
  std::printf("agent_thread cpu_us_per_control=%.2f wakeups_per_control=%.2f allocations_per_control=%.1f\n",
              static_cast<double>(agent_after.run_ns - agent_before.run_ns) / 1000.0 / params.nof_objects,
              static_cast<double>(agent_after.timeslices - agent_before.timeslices) / params.nof_objects,
              static_cast<double>(agent_allocs) / params.nof_objects);
  return 0;
}

void report_idle(const char* state, agent_fixture& fixture, unsigned seconds)
{
  const thread_usage before  = usage_of(fixture.agent_threads);
  const uint64_t     allocs  = bench::allocation_counter::process_count();
  const uint64_t     mine    = bench::allocation_counter::thread_count();
  const int64_t      started = now_ns();
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  const double       elapsed = static_cast<double>(now_ns() - started) / 1e9;
  const thread_usage after   = usage_of(fixture.agent_threads);
  std::printf("idle state=%s wakeups_per_s=%.1f cpu_us_per_s=%.1f cpu_share_pct=%.4f allocations_per_s=%.1f\n",
              state,
              static_cast<double>(after.timeslices - before.timeslices) / elapsed,
              static_cast<double>(after.run_ns - before.run_ns) / 1000.0 / elapsed,
              static_cast<double>(after.run_ns - before.run_ns) / 1e7 / elapsed,
              static_cast<double>((bench::allocation_counter::process_count() - allocs) -
                                  (bench::allocation_counter::thread_count() - mine)) /
                  elapsed);
}

int run_idle(const bench_params& params)
{
  agent_fixture fixture(params);
  std::printf("config mode=idle grammar=%s timer_ms=%u seconds=%u\n",
              bench::grammar_name,
              params.timer_ms,
              params.idle_seconds);
  report_idle("no_association", fixture, params.idle_seconds);
  auto          client_owner = make_client(fixture.server->port(), params);
  bench_client& client       = *client_owner;
  client.setup();
  report_idle("association_without_subscription", fixture, params.idle_seconds);
  client.subscribe(telemetry_id_pusch_crc, false);
  report_idle("subscription_to_a_silent_stream", fixture, params.idle_seconds);
  return 0;
}

void usage(const char* program)
{
  std::printf("Usage: %s [-m indication|control|idle] [-e aper|protobuf] [-p small|large] [-d in_band|by_reference]\n"
              "          [-r rate in Hz, 0 for as fast as delivered] [-n objects or controls] [-s subscribers]\n"
              "          [-w objects in flight at rate 0] [-t agent timer in ms, 0 for the default]\n"
              "          [-i seconds per idle state] [-c agent core,publisher core,subscriber cores...]\n"
              "          [-l layers of the large object, 1 to 4, 367 kB each] [-D (DTLS)]\n"
              "          [-a none|default|operator (roles)] [-I (per-dApp shared regions)]\n",
              program);
}

} // namespace

int main(int argc, char** argv)
{
  bench_params params;
  int          opt = 0;
  while ((opt = getopt(argc, argv, "m:e:p:d:r:n:s:w:t:i:c:l:a:DIh")) != -1) {
    switch (opt) {
      case 'm':
        params.mode = optarg;
        break;
      case 'e':
        params.protobuf = std::strcmp(optarg, "protobuf") == 0;
        break;
      case 'p':
        params.large = std::strcmp(optarg, "large") == 0;
        break;
      case 'd':
        params.by_reference = std::strcmp(optarg, "by_reference") == 0;
        break;
      case 'r':
        params.rate_hz = std::strtod(optarg, nullptr);
        break;
      case 'n':
        params.nof_objects = static_cast<unsigned>(std::strtoul(optarg, nullptr, 10));
        break;
      case 's':
        params.nof_subscribers = static_cast<unsigned>(std::strtoul(optarg, nullptr, 10));
        break;
      case 'w':
        params.window = static_cast<unsigned>(std::strtoul(optarg, nullptr, 10));
        break;
      case 't':
        params.timer_ms = static_cast<unsigned>(std::strtoul(optarg, nullptr, 10));
        break;
      case 'i':
        params.idle_seconds = static_cast<unsigned>(std::strtoul(optarg, nullptr, 10));
        break;
      case 'l':
        params.nof_layers = static_cast<unsigned>(std::strtoul(optarg, nullptr, 10));
        break;
      case 'D':
        params.dtls = true;
        break;
      case 'a':
        params.authority = optarg;
        break;
      case 'I':
        params.isolate_regions = true;
        break;
      case 'c':
        for (char* token = std::strtok(optarg, ","); token != nullptr; token = std::strtok(nullptr, ",")) {
          params.cores.push_back(static_cast<int>(std::strtol(token, nullptr, 10)));
        }
        break;
      default:
        usage(argv[0]);
        return 0;
    }
  }
  if (params.nof_subscribers == 0 || params.nof_subscribers > 16 || params.nof_objects == 0 || params.nof_layers == 0 ||
      params.nof_layers > 4) {
    usage(argv[0]);
    return 1;
  }
  if (params.mode == "indication") {
    return run_indication(params);
  }
  if (params.mode == "control") {
    return run_control(params);
  }
  if (params.mode == "idle") {
    return run_idle(params);
  }
  usage(argv[0]);
  return 1;
}
