// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/data_channel.h"
#include "ocudu/dapp/e3/data_channel_client.h"
#include "ocudu/dapp/e3/shared_region.h"
#include <atomic>
#include <dirent.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <mutex>
#include <sys/resource.h>
#include <thread>

using namespace ocudu::dapp::e3;

namespace {

using token_bytes = std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES>;

std::size_t open_descriptors()
{
  std::size_t count = 0;
  DIR*        dir   = ::opendir("/proc/self/fd");
  if (dir == nullptr) {
    return 0;
  }
  while (::readdir(dir) != nullptr) {
    ++count;
  }
  ::closedir(dir);
  return count;
}

std::shared_ptr<e3_shared_region> make_region(const std::string& name, uint64_t payload = 4096, uint16_t rows = 4)
{
  e3_shared_region_config config;
  config.name              = name;
  config.row_payload_bytes = payload;
  config.nof_rows          = rows;
  auto created             = e3_shared_region::create(config);
  EXPECT_NE(created.first, nullptr) << created.second;
  return std::move(created.first);
}

/// A channel served by a thread, as the worker of the agent serves it. Every call takes the mutex of the harness.
class served_channel
{
public:
  explicit served_channel(e3_data_channel_config config = {})
  {
    auto created = e3_data_channel::create(std::move(config));
    EXPECT_NE(created.first, nullptr) << created.second;
    channel = std::move(created.first);
    worker  = std::thread([this]() {
      while (running.load()) {
        {
          std::lock_guard<std::mutex> lock(mutex);
          channel->service();
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
    });
  }
  ~served_channel()
  {
    running.store(false);
    worker.join();
  }

  token_bytes token(uint64_t association, uint16_t dapp)
  {
    std::lock_guard<std::mutex> lock(mutex);
    auto                        issued = channel->issue_token(association, dapp);
    EXPECT_TRUE(issued.has_value());
    return issued->bytes;
  }
  bool grant(uint64_t association, std::shared_ptr<const e3_shared_region> region)
  {
    std::lock_guard<std::mutex> lock(mutex);
    return channel->grant(association, std::move(region));
  }
  void revoke(uint64_t association, const std::string& name)
  {
    std::lock_guard<std::mutex> lock(mutex);
    channel->revoke(association, name);
  }
  void close_peer(uint64_t association)
  {
    std::lock_guard<std::mutex> lock(mutex);
    channel->close_peer(association);
  }
  bool connected(uint64_t association)
  {
    std::lock_guard<std::mutex> lock(mutex);
    return channel->connected(association);
  }
  bool wait_connected(uint64_t association, bool wanted = true)
  {
    for (unsigned attempt = 0; attempt != 2000; ++attempt) {
      if (connected(association) == wanted) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
  e3_data_channel_metrics metrics() { return channel->metrics(); }
  const std::string&      path() { return channel->path(); }

  std::unique_ptr<e3_data_channel> channel;

private:
  std::mutex        mutex;
  std::atomic<bool> running{true};
  std::thread       worker;
};

/// Connects a raw socket to the channel, for the peers that do not follow the protocol.
int raw_connect(const std::string& path)
{
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  socklen_t length   = 0;
  if (path.front() == '@') {
    std::memcpy(address.sun_path + 1, path.data() + 1, path.size() - 1);
    length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path.size());
  } else {
    std::memcpy(address.sun_path, path.data(), path.size());
    length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path.size() + 1);
  }
  const int socket = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), length) != 0) {
    ::close(socket);
    return -1;
  }
  return socket;
}

/// Returns true once the peer of the socket has closed it.
bool closed_by_peer(int socket, int timeout_ms = 3000)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    pollfd waited{socket, POLLIN, 0};
    if (::poll(&waited, 1, 50) > 0) {
      std::array<uint8_t, 256> buffer{};
      const ssize_t            size = ::recv(socket, buffer.data(), buffer.size(), MSG_DONTWAIT);
      if (size == 0 || (size < 0 && errno != EAGAIN && errno != EINTR)) {
        return true;
      }
    }
  }
  return false;
}

std::vector<uint8_t> hello_packet(const token_bytes& token, uint16_t dapp)
{
  std::vector<uint8_t>         packet(sizeof(ocudu_e3_data_channel_header) + sizeof(ocudu_e3_data_channel_hello));
  ocudu_e3_data_channel_header header{
      OCUDU_E3_DATA_CHANNEL_MAGIC, OCUDU_E3_DATA_CHANNEL_VERSION, OCUDU_E3_DATA_CHANNEL_HELLO, 20};
  ocudu_e3_data_channel_hello hello{};
  std::memcpy(hello.token, token.data(), token.size());
  hello.dapp_identifier = dapp;
  std::memcpy(packet.data(), &header, sizeof(header));
  std::memcpy(packet.data() + sizeof(header), &hello, sizeof(hello));
  return packet;
}

} // namespace

TEST(dapp_e3_shared_region, the_region_is_a_sealed_memory_file_without_a_name)
{
  auto region = make_region("sealed-1");
  ASSERT_NE(region, nullptr);
  const auto descriptor = region->descriptor();
  EXPECT_EQ(descriptor.memory_domain, e3ap_memory_domain::shared_fd);
  EXPECT_EQ(descriptor.region_name, "sealed-1");
  EXPECT_EQ(descriptor.region_bytes, 64U + 4 * (64U + 4096U));
  // Nothing is entered in the shared-memory file system.
  EXPECT_NE(::access("/dev/shm/sealed-1", F_OK), 0);
  struct stat info{};
  ASSERT_EQ(::fstat(region->consumer_descriptor(), &info), 0);
  EXPECT_EQ(static_cast<uint64_t>(info.st_size), descriptor.region_bytes);
  EXPECT_EQ(info.st_nlink, 0U);
  const int seals = ::fcntl(region->consumer_descriptor(), F_GET_SEALS);
  EXPECT_EQ(seals & (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL | 0x0010),
            F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL | 0x0010);
  EXPECT_FALSE(e3_shared_region::create({"bad/name", 64, 1, {}}).first);
  EXPECT_FALSE(e3_shared_region::create({"", 64, 1, {}}).first);
}

TEST(dapp_e3_shared_region, a_consumer_can_neither_write_nor_map_writable_nor_resize)
{
  auto region = make_region("readonly-1");
  ASSERT_NE(region, nullptr);
  const int      fd    = region->consumer_descriptor();
  const uint64_t bytes = region->size();
  const uint8_t  byte  = 0xab;
  // The descriptor is open for reading only.
  EXPECT_EQ(::fcntl(fd, F_GETFL) & O_ACCMODE, O_RDONLY);
  EXPECT_LT(::pwrite(fd, &byte, 1, 0), 0);
  EXPECT_EQ(::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), MAP_FAILED);
  EXPECT_NE(::ftruncate(fd, 0), 0);
  EXPECT_NE(::ftruncate(fd, static_cast<off_t>(bytes * 2)), 0);
  // A read-only mapping works and cannot be made writable afterwards.
  void* mapped = ::mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
  ASSERT_NE(mapped, MAP_FAILED);
  EXPECT_NE(::mprotect(mapped, bytes, PROT_READ | PROT_WRITE), 0);
  // Opening the file again for writing gives a descriptor that the seals keep from writing and from a writable map.
  const std::string self   = "/proc/self/fd/" + std::to_string(fd);
  const int         reopen = ::open(self.c_str(), O_RDWR | O_CLOEXEC);
  if (reopen >= 0) {
    EXPECT_LT(::pwrite(reopen, &byte, 1, 0), 0);
    EXPECT_EQ(::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, reopen, 0), MAP_FAILED);
    EXPECT_NE(::ftruncate(reopen, 0), 0);
    EXPECT_NE(::fcntl(reopen, F_ADD_SEALS, 0), 0);
    ::close(reopen);
  }
  // The writer still writes, and the read-only mapping sees it.
  const std::array<uint8_t, 5> tensor{1, 2, 3, 4, 5};
  const auto                   written = region->write(7, 1, 3, 0, tensor);
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(std::memcmp(static_cast<const uint8_t*>(mapped) + written->byte_offset, tensor.data(), tensor.size()), 0);
  ::munmap(mapped, bytes);
}

TEST(dapp_e3_shared_region, a_reader_counts_every_read_by_what_became_of_it)
{
  auto region = make_region("counted-1", 4096, 4);
  ASSERT_NE(region, nullptr);
  ocudu_e3_data_channel_region geometry{};
  const auto                   descriptor = region->descriptor();
  geometry.region_bytes                   = descriptor.region_bytes;
  geometry.row_bytes                      = descriptor.row_bytes;
  geometry.header_bytes                   = descriptor.header_bytes;
  geometry.row_header_bytes               = 64;
  geometry.nof_rows                       = descriptor.nof_rows;
  geometry.layout_version                 = descriptor.layout_version;
  e3_region_mapping mapping;
  ASSERT_EQ(mapping.map(region->consumer_descriptor(), geometry), "");
  EXPECT_EQ(mapping.counters().copied + mapping.counters().lost() + mapping.counters().invalid, 0U);

  // Six objects into four rows: the first two rows hold the fifth and the sixth when the reader comes.
  std::vector<e3_shared_region_write> written;
  for (uint8_t i = 0; i != 6; ++i) {
    const std::array<uint8_t, 8> tensor{i, i, i, i, i, i, i, i};
    auto                         result = region->write(i, 1, 1, 0, tensor);
    ASSERT_TRUE(result.has_value());
    written.push_back(*result);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  std::array<uint8_t, 8> copy{};
  for (unsigned i = 0; i != 6; ++i) {
    const auto result = mapping.read_checked(
        written[i].row_index, written[i].byte_offset, written[i].byte_length, written[i].generation, copy.data());
    EXPECT_EQ(result, i < 2 ? e3_region_read_result::overwritten : e3_region_read_result::copied) << "object " << i;
    if (i >= 2) {
      EXPECT_EQ(copy[0], i);
    }
  }
  // A row that the writer is filling reads as taken, and a descriptor that names no row of the region as invalid.
  ASSERT_TRUE(region->begin(7, 1, 1, 0, 8));
  EXPECT_FALSE(mapping.read(
      written[2].row_index, written[2].byte_offset, written[2].byte_length, written[2].generation, copy.data()));
  region->abort();
  EXPECT_EQ(mapping.read_checked(9, written[3].byte_offset, 8, written[3].generation, copy.data()),
            e3_region_read_result::invalid);
  const e3_region_read_counters& counters = mapping.counters();
  EXPECT_EQ(counters.copied, 4U);
  EXPECT_EQ(counters.overwritten, 3U);
  EXPECT_EQ(counters.torn, 0U);
  EXPECT_EQ(counters.invalid, 1U);
  EXPECT_EQ(counters.lost(), 3U);
  // The oldest row copied was committed two milliseconds before the copy, and not seconds.
  EXPECT_GE(counters.oldest_copied_ns, 2'000'000U);
  EXPECT_LT(counters.oldest_copied_ns, 5'000'000'000U);
}

TEST(dapp_e3_shared_region, a_retired_region_fails_every_reader_and_takes_no_write)
{
  auto region = make_region("retired-1");
  ASSERT_NE(region, nullptr);
  ocudu_e3_data_channel_region geometry{};
  const auto                   descriptor = region->descriptor();
  geometry.region_bytes                   = descriptor.region_bytes;
  geometry.row_bytes                      = descriptor.row_bytes;
  geometry.header_bytes                   = descriptor.header_bytes;
  geometry.row_header_bytes               = 64;
  geometry.nof_rows                       = descriptor.nof_rows;
  geometry.layout_version                 = descriptor.layout_version;
  e3_region_mapping mapping;
  ASSERT_EQ(mapping.map(region->consumer_descriptor(), geometry), "");
  const std::array<uint8_t, 8> tensor{9, 8, 7, 6, 5, 4, 3, 2};
  const auto                   written = region->write(1, 1, 1, 0, tensor);
  ASSERT_TRUE(written.has_value());
  std::array<uint8_t, 8> copy{};
  EXPECT_TRUE(
      mapping.read(written->row_index, written->byte_offset, written->byte_length, written->generation, copy.data()));
  EXPECT_EQ(copy, tensor);
  region->retire();
  EXPECT_FALSE(
      mapping.read(written->row_index, written->byte_offset, written->byte_length, written->generation, copy.data()));
  EXPECT_FALSE(region->write(2, 1, 1, 0, tensor).has_value());
  ocudu_e3_shared_region_header_v1 header;
  std::memcpy(&header, mapping.data(), sizeof(header));
  EXPECT_EQ(header.write_index, OCUDU_E3_SHARED_REGION_NO_ROW);
  EXPECT_EQ(header.generation % 2, 1U);
  // The mapping of a reader outlives the region of the writer and still fails every read.
  region.reset();
  EXPECT_FALSE(
      mapping.read(written->row_index, written->byte_offset, written->byte_length, written->generation, copy.data()));
}

TEST(dapp_e3_shared_region, a_row_keeps_its_bytes_for_the_retention)
{
  e3_shared_region_config config;
  config.name              = "retention-1";
  config.row_payload_bytes = 64;
  config.nof_rows          = 2;
  config.row_retention     = std::chrono::milliseconds(50);
  auto region              = e3_shared_region::create(config).first;
  ASSERT_NE(region, nullptr);
  const std::array<uint8_t, 4> tensor{1, 2, 3, 4};
  timespec                     now{};
  ::clock_gettime(CLOCK_REALTIME, &now);
  const uint64_t before = static_cast<uint64_t>(now.tv_sec) * 1'000'000'000ULL + static_cast<uint64_t>(now.tv_nsec);
  EXPECT_TRUE(region->next_row_free());
  const auto first = region->write(1, 1, 1, 0, tensor);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(first->lease_expiry_ns.has_value());
  EXPECT_GE(*first->lease_expiry_ns, before + 50'000'000ULL);
  EXPECT_TRUE(region->next_row_free());
  ASSERT_TRUE(region->write(2, 1, 1, 0, tensor).has_value());
  // Both rows are within their retention.
  EXPECT_FALSE(region->next_row_free());
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  EXPECT_TRUE(region->next_row_free());
}

TEST(dapp_e3_data_channel, a_dapp_presents_its_token_and_maps_its_regions_read_only)
{
  served_channel server;
  EXPECT_EQ(server.path().front(), '@');
  const auto token  = server.token(11, 5);
  auto       region = make_region("grant-1");
  // Nothing is granted to a dApp that has not connected.
  EXPECT_FALSE(server.grant(11, region));
  e3_data_channel_client client;
  ASSERT_EQ(client.connect(server.path(), token, 5), "");
  ASSERT_TRUE(server.wait_connected(11));
  ASSERT_TRUE(server.grant(11, region));
  ASSERT_TRUE(client.poll(2000));
  const auto* mapping = client.region("grant-1");
  ASSERT_NE(mapping, nullptr) << client.error();
  EXPECT_EQ(mapping->layout().nof_rows, 4U);
  const std::array<uint8_t, 6> tensor{6, 5, 4, 3, 2, 1};
  const auto                   written = region->write(3, 1, 2, 0, tensor);
  ASSERT_TRUE(written.has_value());
  std::array<uint8_t, 6> copy{};
  ASSERT_TRUE(
      mapping->read(written->row_index, written->byte_offset, written->byte_length, written->generation, copy.data()));
  EXPECT_EQ(copy, tensor);
  // A descriptor of a row that was rewritten since is a torn read.
  for (unsigned index = 0; index != 4; ++index) {
    ASSERT_TRUE(region->write(4 + index, 1, 2, 0, tensor).has_value());
  }
  EXPECT_FALSE(
      mapping->read(written->row_index, written->byte_offset, written->byte_length, written->generation, copy.data()));
  // The mapping of the dApp cannot be made writable.
  EXPECT_NE(::mprotect(const_cast<uint8_t*>(mapping->data()), mapping->layout().region_bytes, PROT_READ | PROT_WRITE),
            0);
  const auto peers = server.channel->peers();
  ASSERT_EQ(peers.size(), 1U);
  EXPECT_EQ(peers.front().dapp_id, 5);
  EXPECT_EQ(peers.front().pid, ::getpid());
  EXPECT_EQ(peers.front().uid, ::getuid());
  EXPECT_EQ(peers.front().regions, 1U);
  // A revocation unmaps the region at the dApp.
  server.revoke(11, "grant-1");
  ASSERT_TRUE(client.poll(2000));
  EXPECT_EQ(client.region("grant-1"), nullptr);
  const auto metrics = server.metrics();
  EXPECT_EQ(metrics.regions_sent, 1U);
  EXPECT_EQ(metrics.revocations_sent, 1U);
  EXPECT_EQ(metrics.connections_authenticated, 1U);
}

TEST(dapp_e3_data_channel, a_token_admits_one_connection_of_its_dapp_and_expires)
{
  e3_data_channel_config config;
  config.token_lifetime = std::chrono::milliseconds(150);
  served_channel         server(config);
  const auto             token = server.token(21, 7);
  e3_data_channel_client wrong_dapp;
  EXPECT_EQ(wrong_dapp.connect(server.path(), token, 8), "token refused");
  e3_data_channel_client stranger;
  token_bytes            guess = token;
  guess[15] ^= 0x01;
  EXPECT_EQ(stranger.connect(server.path(), guess, 7), "token refused");
  EXPECT_EQ(stranger.connect(server.path(), token_bytes{}, 7), "token refused");
  e3_data_channel_client first;
  ASSERT_EQ(first.connect(server.path(), token, 7), "");
  // The token is spent.
  e3_data_channel_client second;
  EXPECT_EQ(second.connect(server.path(), token, 7), "token refused");
  EXPECT_TRUE(server.connected(21));
  // A token that was not used in time admits nobody.
  const auto late = server.token(22, 9);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  e3_data_channel_client third;
  EXPECT_EQ(third.connect(server.path(), late, 9), "token refused");
  EXPECT_EQ(server.metrics().tokens_refused, 5U);
  // A session that ended admits nobody.
  const auto ended = server.token(23, 10);
  server.close_peer(23);
  e3_data_channel_client fourth;
  EXPECT_NE(fourth.connect(server.path(), ended, 10), "");
}

TEST(dapp_e3_data_channel, a_reconnect_with_the_resume_token_gets_the_regions_again)
{
  served_channel         server;
  const auto             token = server.token(31, 3);
  auto                   one   = make_region("resume-1");
  auto                   two   = make_region("resume-2");
  e3_data_channel_client client;
  ASSERT_EQ(client.connect(server.path(), token, 3), "");
  ASSERT_TRUE(server.wait_connected(31));
  ASSERT_TRUE(server.grant(31, one));
  ASSERT_TRUE(server.grant(31, two));
  ASSERT_TRUE(client.poll(2000));
  for (unsigned attempt = 0; attempt != 100 && client.nof_regions() != 2; ++attempt) {
    client.poll(20);
  }
  ASSERT_EQ(client.nof_regions(), 2U);
  const auto resume = client.resume_token();
  EXPECT_NE(resume, token);
  client.close();
  ASSERT_TRUE(server.wait_connected(31, false));
  e3_data_channel_client again;
  ASSERT_EQ(again.connect(server.path(), resume, 3), "");
  for (unsigned attempt = 0; attempt != 100 && again.nof_regions() != 2; ++attempt) {
    again.poll(20);
  }
  EXPECT_NE(again.region("resume-1"), nullptr);
  EXPECT_NE(again.region("resume-2"), nullptr);
  // The resume token is spent as well.
  e3_data_channel_client replay;
  EXPECT_EQ(replay.connect(server.path(), resume, 3), "token refused");
  // The end of the session closes the connection.
  server.close_peer(31);
  for (unsigned attempt = 0; attempt != 100 && again.connected(); ++attempt) {
    again.poll(20);
  }
  EXPECT_FALSE(again.connected());
}

TEST(dapp_e3_data_channel, malformed_input_closes_the_connection_and_nothing_else)
{
  served_channel                    server;
  const auto                        token = server.token(41, 4);
  const auto                        valid = hello_packet(token, 4);
  std::vector<std::vector<uint8_t>> inputs;
  inputs.push_back({0x01});
  inputs.push_back(std::vector<uint8_t>(127, 0xff));
  inputs.push_back(std::vector<uint8_t>(4096, 0x00));
  auto bad_magic = valid;
  bad_magic[0] ^= 0xff;
  inputs.push_back(bad_magic);
  auto bad_version = valid;
  bad_version[4]   = 2;
  inputs.push_back(bad_version);
  auto bad_length = valid;
  bad_length.push_back(0);
  inputs.push_back(bad_length);
  auto bad_type = valid;
  bad_type[5]   = OCUDU_E3_DATA_CHANNEL_REGION;
  inputs.push_back(bad_type);
  auto reserved = valid;
  reserved[26]  = 1;
  inputs.push_back(reserved);
  for (const auto& input : inputs) {
    const int socket = raw_connect(server.path());
    ASSERT_GE(socket, 0);
    ASSERT_EQ(::send(socket, input.data(), input.size(), MSG_NOSIGNAL), static_cast<ssize_t>(input.size()));
    EXPECT_TRUE(closed_by_peer(socket)) << "input of " << input.size() << " octets";
    ::close(socket);
  }
  EXPECT_FALSE(server.connected(41));
  EXPECT_EQ(server.metrics().malformed_messages, 7U);
  EXPECT_EQ(server.metrics().tokens_refused, 1U);
  // The token of the dApp is still good, and a second hello on its connection ends that connection.
  const int socket = raw_connect(server.path());
  ASSERT_GE(socket, 0);
  ASSERT_EQ(::send(socket, valid.data(), valid.size(), MSG_NOSIGNAL), static_cast<ssize_t>(valid.size()));
  ASSERT_TRUE(server.wait_connected(41));
  ASSERT_EQ(::send(socket, valid.data(), valid.size(), MSG_NOSIGNAL), static_cast<ssize_t>(valid.size()));
  EXPECT_TRUE(server.wait_connected(41, false));
  ::close(socket);
}

TEST(dapp_e3_data_channel, descriptors_that_a_peer_sends_never_enter_the_agent)
{
  served_channel    server;
  const auto        token  = server.token(51, 6);
  const std::size_t before = open_descriptors();
  const int         socket = raw_connect(server.path());
  ASSERT_GE(socket, 0);
  auto   packet = hello_packet(token, 6);
  iovec  vector{packet.data(), packet.size()};
  msghdr header{};
  header.msg_iov    = &vector;
  header.msg_iovlen = 1;
  alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> control{};
  header.msg_control    = control.data();
  header.msg_controllen = control.size();
  cmsghdr* item         = CMSG_FIRSTHDR(&header);
  item->cmsg_level      = SOL_SOCKET;
  item->cmsg_type       = SCM_RIGHTS;
  item->cmsg_len        = CMSG_LEN(sizeof(int));
  const int passed      = STDIN_FILENO;
  std::memcpy(CMSG_DATA(item), &passed, sizeof(passed));
  ASSERT_GT(::sendmsg(socket, &header, MSG_NOSIGNAL), 0);
  ASSERT_TRUE(server.wait_connected(51));
  // The socket of the test and the accepted socket of the channel, and nothing more.
  EXPECT_EQ(open_descriptors(), before + 2);
  ::close(socket);
}

TEST(dapp_e3_data_channel, a_peer_that_does_not_read_or_does_not_speak_is_dropped)
{
  e3_data_channel_config config;
  config.hello_timeout = std::chrono::milliseconds(100);
  config.send_timeout  = std::chrono::milliseconds(100);
  served_channel server(config);
  const auto     token = server.token(61, 2);
  // Silent: connects and sends nothing.
  const int silent = raw_connect(server.path());
  ASSERT_GE(silent, 0);
  EXPECT_TRUE(closed_by_peer(silent));
  ::close(silent);
  EXPECT_EQ(server.metrics().timeouts, 1U);
  // Slow: authenticates and never reads. The grants pile up in its socket until the channel gives up on it.
  const int slow = raw_connect(server.path());
  ASSERT_GE(slow, 0);
  int small = 1;
  ::setsockopt(slow, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
  const auto hello = hello_packet(token, 2);
  ASSERT_EQ(::send(slow, hello.data(), hello.size(), MSG_NOSIGNAL), static_cast<ssize_t>(hello.size()));
  ASSERT_TRUE(server.wait_connected(61));
  std::vector<std::shared_ptr<e3_shared_region>> regions;
  const auto                                     started = std::chrono::steady_clock::now();
  for (unsigned index = 0; index != 2000 && server.connected(61); ++index) {
    regions.push_back(make_region("slow-" + std::to_string(index), 64, 1));
    // Never blocks: the worker of the agent makes this call.
    static_cast<void>(server.grant(61, regions.back()));
  }
  EXPECT_TRUE(server.wait_connected(61, false));
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(10));
  EXPECT_GE(server.metrics().timeouts, 2U);
  ::close(slow);
  // Dead: the process is gone. Its connection goes with it.
  const auto next = server.token(62, 3);
  const int  dead = raw_connect(server.path());
  ASSERT_GE(dead, 0);
  const auto second = hello_packet(next, 3);
  ASSERT_EQ(::send(dead, second.data(), second.size(), MSG_NOSIGNAL), static_cast<ssize_t>(second.size()));
  ASSERT_TRUE(server.wait_connected(62));
  ::close(dead);
  EXPECT_TRUE(server.wait_connected(62, false));
}

TEST(dapp_e3_data_channel, connections_beyond_the_bound_are_told_to_try_again_and_keep_their_token)
{
  e3_data_channel_config config;
  config.maximum_pending_connections = 2;
  config.hello_timeout               = std::chrono::milliseconds(300);
  served_channel server(config);
  const auto     token = server.token(65, 4);
  // Two connections that say nothing fill the bound.
  const int first  = raw_connect(server.path());
  const int second = raw_connect(server.path());
  ASSERT_GE(first, 0);
  ASSERT_GE(second, 0);
  for (unsigned attempt = 0; attempt != 2000 && server.metrics().live_connections != 2; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  e3_data_channel_client client;
  EXPECT_EQ(client.connect(server.path(), token, 4), "data channel overloaded");
  EXPECT_GE(server.metrics().connections_refused, 1U);
  // The silent ones time out; the token was not spent.
  EXPECT_TRUE(closed_by_peer(first));
  EXPECT_TRUE(closed_by_peer(second));
  EXPECT_EQ(client.connect(server.path(), token, 4), "");
  ::close(first);
  ::close(second);
}

TEST(dapp_e3_data_channel, a_peer_of_another_user_is_refused_when_the_user_is_enforced)
{
  e3_data_channel_config config;
  config.allowed_uid = ::getuid() + 1;
  served_channel         server(config);
  const auto             token = server.token(71, 1);
  e3_data_channel_client client;
  EXPECT_NE(client.connect(server.path(), token, 1), "");
  EXPECT_FALSE(server.connected(71));
  EXPECT_EQ(server.metrics().credentials_refused, 1U);
  EXPECT_EQ(server.metrics().connections_authenticated, 0U);
}

TEST(dapp_e3_data_channel, a_socket_in_the_file_system_is_replaced_when_stale_and_removed_at_the_end)
{
  const std::string path = "/tmp/ocudu-e3-data-test-" + std::to_string(::getpid()) + ".sock";
  ::unlink(path.c_str());
  {
    // What a killed agent leaves behind: a socket file that nobody listens on.
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.data(), path.size());
    const int stale = ::socket(AF_UNIX, SOCK_SEQPACKET, 0);
    ASSERT_EQ(::bind(stale, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);
    ::close(stale);
  }
  e3_data_channel_config config;
  config.path = path;
  config.mode = 0600;
  {
    served_channel server(config);
    struct stat    info{};
    ASSERT_EQ(::lstat(path.c_str(), &info), 0);
    EXPECT_TRUE(S_ISSOCK(info.st_mode));
    EXPECT_EQ(info.st_mode & 0777, 0600U);
    // A second agent does not take the address of a live one.
    EXPECT_EQ(e3_data_channel::create(config).first, nullptr);
    const auto             token = server.token(81, 1);
    e3_data_channel_client client;
    EXPECT_EQ(client.connect(path, token, 1), "");
  }
  EXPECT_NE(::access(path.c_str(), F_OK), 0);
  // A path that is not a socket is left alone.
  const int file = ::open(path.c_str(), O_CREAT | O_WRONLY, 0600);
  ASSERT_GE(file, 0);
  ::close(file);
  EXPECT_EQ(e3_data_channel::create(config).first, nullptr);
  EXPECT_EQ(::access(path.c_str(), F_OK), 0);
  ::unlink(path.c_str());
}

TEST(dapp_e3_data_channel, no_descriptor_is_left_after_churn)
{
  const std::size_t before = open_descriptors();
  {
    served_channel server;
    for (unsigned cycle = 0; cycle != 2000; ++cycle) {
      const uint64_t         association = 1000 + cycle;
      const auto             token       = server.token(association, static_cast<uint16_t>(1 + cycle % 100));
      auto                   region      = make_region("churn-" + std::to_string(cycle), 256, 2);
      e3_data_channel_client client;
      ASSERT_EQ(client.connect(server.path(), token, static_cast<uint16_t>(1 + cycle % 100)), "");
      ASSERT_TRUE(server.wait_connected(association));
      ASSERT_TRUE(server.grant(association, region));
      ASSERT_TRUE(client.poll(2000));
      ASSERT_NE(client.region(region->name()), nullptr);
      // The exit paths in turn: revocation, end of the session, a dApp that vanishes, a dApp that keeps its mapping.
      switch (cycle % 4) {
        case 0:
          server.revoke(association, region->name());
          server.close_peer(association);
          break;
        case 1:
          server.close_peer(association);
          break;
        case 2:
          client.close();
          ASSERT_TRUE(server.wait_connected(association, false));
          server.close_peer(association);
          break;
        default:
          client.disconnect();
          server.close_peer(association);
          break;
      }
    }
    EXPECT_EQ(server.metrics().regions_sent, 2000U);
    EXPECT_EQ(server.metrics().live_connections, 0U);
  }
  EXPECT_EQ(open_descriptors(), before);
}

TEST(dapp_e3_data_channel, descriptor_exhaustion_delays_a_connection_and_does_not_stall_the_agent)
{
  served_channel server;
  const auto     token = server.token(91, 1);
  rlimit         limit{};
  ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &limit), 0);
  // Fill the descriptor table of the process.
  std::vector<int> fillers;
  rlimit           low = limit;
  low.rlim_cur         = open_descriptors() + 8;
  ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &low), 0);
  while (true) {
    const int filler = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (filler < 0) {
      break;
    }
    fillers.push_back(filler);
  }
  // One descriptor for the socket of the dApp itself; the channel then has none to accept it with.
  ::close(fillers.back());
  fillers.pop_back();
  const int socket = raw_connect(server.path());
  ASSERT_GE(socket, 0);
  const auto hello = hello_packet(token, 1);
  ASSERT_EQ(::send(socket, hello.data(), hello.size(), MSG_NOSIGNAL), static_cast<ssize_t>(hello.size()));
  for (unsigned attempt = 0; attempt != 2000 && server.metrics().descriptors_exhausted == 0; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_GE(server.metrics().descriptors_exhausted, 1U);
  EXPECT_FALSE(server.connected(91));
  // The region that cannot be created is refused, not half made.
  e3_shared_region_config config;
  config.name              = "exhausted";
  config.row_payload_bytes = 64;
  auto refused             = e3_shared_region::create(config);
  EXPECT_EQ(refused.first, nullptr);
  for (const int filler : fillers) {
    ::close(filler);
  }
  ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &limit), 0);
  // With descriptors again the waiting connection is served.
  EXPECT_TRUE(server.wait_connected(91));
  ::close(socket);
}

TEST(dapp_e3_data_channel, send_buffer_bound_enforces_backpressure_even_with_custom_size)
{
  e3_data_channel_config defaults;
  EXPECT_EQ(defaults.send_buffer_bytes, 65536U);

  // Explicit small send buffer must reliably force backpressure and send_timeout even on hosts with large
  // net.core.wmem_default (e.g. 32 MiB on 100GbE/GH200 servers).
  e3_data_channel_config bounded;
  bounded.hello_timeout     = std::chrono::milliseconds(100);
  bounded.send_timeout      = std::chrono::milliseconds(100);
  bounded.send_buffer_bytes = 16384;
  served_channel server(bounded);
  const auto     token = server.token(95, 5);
  const int      slow  = raw_connect(server.path());
  ASSERT_GE(slow, 0);
  const auto hello = hello_packet(token, 5);
  ASSERT_EQ(::send(slow, hello.data(), hello.size(), MSG_NOSIGNAL), static_cast<ssize_t>(hello.size()));
  ASSERT_TRUE(server.wait_connected(95));
  std::vector<std::shared_ptr<e3_shared_region>> regions;
  const auto                                     started = std::chrono::steady_clock::now();
  for (unsigned index = 0; index != 2000 && server.connected(95); ++index) {
    regions.push_back(make_region("bounded-" + std::to_string(index), 64, 1));
    static_cast<void>(server.grant(95, regions.back()));
  }
  EXPECT_TRUE(server.wait_connected(95, false));
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(5));
  EXPECT_GE(server.metrics().timeouts, 1U);
  ::close(slow);

  // send_buffer_bytes = 0 preserves the OS default without impairing normal region handoff.
  e3_data_channel_config os_default;
  os_default.send_buffer_bytes = 0;
  served_channel         unbounded(os_default);
  const auto             ok_token = unbounded.token(96, 6);
  e3_data_channel_client client;
  ASSERT_EQ(client.connect(unbounded.path(), ok_token, 6), "");
  ASSERT_TRUE(unbounded.wait_connected(96));
  auto region = make_region("os-default", 64, 1);
  ASSERT_TRUE(unbounded.grant(96, region));
  ASSERT_TRUE(client.poll(2000));
  const auto* mapping = client.region("os-default");
  ASSERT_NE(mapping, nullptr) << client.error();
  EXPECT_EQ(mapping->layout().nof_rows, 1U);
}
