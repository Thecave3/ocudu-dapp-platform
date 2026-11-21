// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

/// \file
/// \brief Reference dApp side of the E3 data channel and reader of the shared regions it delivers.
///
/// Header only. It needs the two layout headers, the C++ standard library and POSIX, and nothing else of OCUDU, so a
/// dApp in C++ can take the three files as they are. The protocol is specified in docs/dapp/e3_data_channel.md.

#pragma once

#include "ocudu/dapp/e3/data_channel_protocol.h"
#include "ocudu/dapp/e3/shared_region_layout.h"
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <ctime>
#include <map>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace ocudu::dapp::e3 {

/// What became of the attempt to copy the tensor that a descriptor names.
enum class e3_region_read_result : uint8_t {
  /// The tensor was copied whole.
  copied,
  /// The row held another object, or was being written, when the reader came to it: the reader was too late.
  overwritten,
  /// The writer took the row while the reader copied it. The copy is discarded.
  torn,
  /// The descriptor does not fit the region, or the region is not mapped.
  invalid
};

/// \brief Counts of the reads of one region mapping.
///
/// An object that a reader could not copy is lost to that reader, and to nobody else: the RAN wrote and announced it,
/// and counts no loss (its \c dropped and \c droppedObjects fields state what it could not make or send). The reader
/// is the only place where such a loss can be counted. \c overwritten and \c torn are objects lost that way; each
/// also shows as a gap in the sequence of the indications that the dApp delivers to its application.
struct e3_region_read_counters {
  uint64_t copied{0};
  uint64_t overwritten{0};
  uint64_t torn{0};
  uint64_t invalid{0};
  /// Largest age of a row at the time it was copied, in nanoseconds of the realtime clock: the time between the
  /// commit of the row by the RAN and the copy. A reader whose value approaches the time after which the RAN takes a
  /// row again (rows of the region x interval between two objects) is about to lose objects.
  uint64_t oldest_copied_ns{0};

  /// Objects that the RAN delivered by reference and this reader did not get.
  uint64_t lost() const noexcept { return overwritten + torn; }
};

/// Read-only mapping of one shared region received on the data channel.
class e3_region_mapping
{
public:
  e3_region_mapping() = default;
  ~e3_region_mapping() { reset(); }
  e3_region_mapping(const e3_region_mapping&)            = delete;
  e3_region_mapping& operator=(const e3_region_mapping&) = delete;
  e3_region_mapping(e3_region_mapping&& other) noexcept { *this = std::move(other); }
  e3_region_mapping& operator=(e3_region_mapping&& other) noexcept
  {
    if (this != &other) {
      reset();
      base       = other.base;
      geometry   = other.geometry;
      counts     = other.counts;
      other.base = nullptr;
    }
    return *this;
  }

  /// \brief Maps the region behind a descriptor, read only, and checks it against the geometry of the region message.
  ///
  /// The descriptor may be closed afterwards.
  /// \return An empty text, or why the region was refused.
  std::string map(int descriptor, const ocudu_e3_data_channel_region& announced)
  {
    reset();
    counts = {};
    struct stat info {};
    if (announced.layout_version != OCUDU_E3_SHARED_REGION_VERSION_V1 ||
        announced.header_bytes != OCUDU_E3_SHARED_REGION_HEADER_BYTES_V1 ||
        announced.row_header_bytes != OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1 || announced.nof_rows == 0 ||
        announced.row_bytes < OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1 + 64 || announced.row_bytes % 64 != 0 ||
        announced.region_bytes != announced.header_bytes + announced.row_bytes * announced.nof_rows ||
        announced.region_bytes > maximum_region_bytes) {
      return "invalid region geometry";
    }
    if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) ||
        static_cast<uint64_t>(info.st_size) != announced.region_bytes) {
      return "descriptor is not a file of the announced size";
    }
    void* mapped = ::mmap(nullptr, announced.region_bytes, PROT_READ, MAP_SHARED, descriptor, 0);
    if (mapped == MAP_FAILED) {
      return std::string("mmap failed: ") + std::strerror(errno);
    }
    base     = static_cast<const uint8_t*>(mapped);
    geometry = announced;
    ocudu_e3_shared_region_header_v1 header;
    std::memcpy(&header, base, sizeof(header));
    if (header.magic != OCUDU_E3_SHARED_REGION_MAGIC_V1 || header.version != announced.layout_version ||
        header.header_bytes != announced.header_bytes || header.row_header_bytes != announced.row_header_bytes ||
        header.nof_rows != announced.nof_rows || header.row_bytes != announced.row_bytes) {
      reset();
      return "region header does not match the region message";
    }
    return {};
  }

  bool                                mapped() const noexcept { return base != nullptr; }
  const ocudu_e3_data_channel_region& layout() const noexcept { return geometry; }
  /// Start of the mapping.
  const uint8_t* data() const noexcept { return base; }

  /// \brief Copies the tensor that a descriptor names.
  ///
  /// \param row_index, byte_offset, byte_length, generation Fields of the E3-TensorDescriptor.
  /// \return False when the descriptor does not fit the region or the row was rewritten; \p out is then unspecified.
  /// The object is lost to this reader, and \c counters() says how.
  bool read(uint32_t row_index, uint64_t byte_offset, uint64_t byte_length, uint64_t generation, uint8_t* out) const
  {
    return read_checked(row_index, byte_offset, byte_length, generation, out) == e3_region_read_result::copied;
  }

  /// \brief Copies the tensor that a descriptor names and says what became of the attempt.
  ///
  /// The attempt is counted in \c counters(). It takes no lock and never waits for the writer.
  e3_region_read_result read_checked(uint32_t row_index,
                                     uint64_t byte_offset,
                                     uint64_t byte_length,
                                     uint64_t generation,
                                     uint8_t* out) const
  {
    if (base == nullptr || row_index >= geometry.nof_rows || generation == 0 || generation % 2 != 0) {
      ++counts.invalid;
      return e3_region_read_result::invalid;
    }
    const uint64_t row = geometry.header_bytes + geometry.row_bytes * row_index;
    if (byte_offset != row + geometry.row_header_bytes ||
        byte_length > geometry.row_bytes - geometry.row_header_bytes) {
      ++counts.invalid;
      return e3_region_read_result::invalid;
    }
    const auto* row_generation = reinterpret_cast<const uint64_t*>(base + row);
    if (__atomic_load_n(row_generation, __ATOMIC_ACQUIRE) != generation) {
      // The writer has been here since the descriptor was made: a later object, or the end of the region.
      ++counts.overwritten;
      return e3_region_read_result::overwritten;
    }
    ocudu_e3_shared_row_header_v1 row_header;
    std::memcpy(&row_header, base + row, sizeof(row_header));
    std::memcpy(out, base + byte_offset, byte_length);
    // The copy counts only if the writer did not touch the row meanwhile.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(row_generation, __ATOMIC_ACQUIRE) != generation) {
      ++counts.torn;
      return e3_region_read_result::torn;
    }
    ++counts.copied;
    timespec now{};
    if (::clock_gettime(CLOCK_REALTIME, &now) == 0) {
      const uint64_t now_ns = static_cast<uint64_t>(now.tv_sec) * 1000000000ULL + static_cast<uint64_t>(now.tv_nsec);
      if (row_header.realtime_ns != 0 && now_ns > row_header.realtime_ns &&
          now_ns - row_header.realtime_ns > counts.oldest_copied_ns) {
        counts.oldest_copied_ns = now_ns - row_header.realtime_ns;
      }
    }
    return e3_region_read_result::copied;
  }

  /// Returns the counts of the reads of this mapping since it was mapped.
  const e3_region_read_counters& counters() const noexcept { return counts; }

private:
  static constexpr uint64_t maximum_region_bytes = 256ULL * 1024 * 1024;

  void reset() noexcept
  {
    if (base != nullptr) {
      ::munmap(const_cast<uint8_t*>(base), geometry.region_bytes);
      base = nullptr;
    }
  }

  const uint8_t*               base{nullptr};
  ocudu_e3_data_channel_region geometry{};
  /// Counts of the reads. A read does not change the mapping, so the counts are the mutable part of a const reader.
  mutable e3_region_read_counters counts;
};

/// \brief dApp side of the E3 data channel.
///
/// One instance serves one E3 session. \c connect() presents the token of the setup response; \c poll() takes the
/// regions and the revocations that arrived. After a loss of the connection \c connect() with \c resume_token()
/// obtains the regions again. Not thread safe.
class e3_data_channel_client
{
public:
  e3_data_channel_client() = default;
  ~e3_data_channel_client() { close(); }
  e3_data_channel_client(const e3_data_channel_client&)            = delete;
  e3_data_channel_client& operator=(const e3_data_channel_client&) = delete;

  /// \brief Connects and authenticates. The regions that are mapped stay mapped.
  /// \param path Address of the setup response. A leading '@' names the abstract namespace.
  /// \param token Token of the setup response, or the resume token of the last connection.
  /// \return An empty text, or why the connection failed.
  std::string connect(const std::string&                                            path,
                      const std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES>& token,
                      uint16_t                                                      dapp_identifier,
                      int                                                           timeout_ms = 2000)
  {
    disconnect();
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() < 2 || path.size() >= sizeof(address.sun_path)) {
      return "invalid data channel path";
    }
    socklen_t length = 0;
    if (path.front() == '@') {
      std::memcpy(address.sun_path + 1, path.data() + 1, path.size() - 1);
      length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path.size());
    } else {
      std::memcpy(address.sun_path, path.data(), path.size());
      length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path.size() + 1);
    }
    socket = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (socket < 0) {
      return std::string("socket failed: ") + std::strerror(errno);
    }
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), length) != 0) {
      const std::string detail = std::string("connect failed: ") + std::strerror(errno);
      disconnect();
      return detail;
    }
    std::array<uint8_t, sizeof(ocudu_e3_data_channel_header) + sizeof(ocudu_e3_data_channel_hello)> packet{};
    ocudu_e3_data_channel_header header{OCUDU_E3_DATA_CHANNEL_MAGIC,
                                        OCUDU_E3_DATA_CHANNEL_VERSION,
                                        OCUDU_E3_DATA_CHANNEL_HELLO,
                                        sizeof(ocudu_e3_data_channel_hello)};
    ocudu_e3_data_channel_hello  hello{};
    std::memcpy(hello.token, token.data(), token.size());
    hello.dapp_identifier = dapp_identifier;
    std::memcpy(packet.data(), &header, sizeof(header));
    std::memcpy(packet.data() + sizeof(header), &hello, sizeof(hello));
    // A channel that is overloaded says so and closes at once: the hello may then fail to leave, and the answer is
    // read all the same.
    const bool sent = ::send(socket, packet.data(), packet.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(packet.size());
    const std::string send_error = sent ? std::string() : std::string("send failed: ") + std::strerror(errno);
    received          message;
    const bool        answered = receive(message, sent ? timeout_ms : 100);
    if (answered && message.descriptor >= 0) {
      ::close(message.descriptor);
    }
    if (answered && message.header.type == OCUDU_E3_DATA_CHANNEL_BYE &&
        message.body[0] == OCUDU_E3_DATA_CHANNEL_BYE_OVERLOADED) {
      // Nothing was spent: the same token is good for another attempt.
      disconnect();
      return "data channel overloaded";
    }
    if (!sent) {
      disconnect();
      return send_error;
    }
    if (!answered || message.header.type != OCUDU_E3_DATA_CHANNEL_HELLO_ACK ||
        message.header.body_bytes != sizeof(ocudu_e3_data_channel_hello_ack)) {
      disconnect();
      return "no answer to the hello";
    }
    ocudu_e3_data_channel_hello_ack ack{};
    std::memcpy(&ack, message.body.data(), sizeof(ack));
    if (ack.status != OCUDU_E3_DATA_CHANNEL_STATUS_ACCEPTED) {
      disconnect();
      return "token refused";
    }
    std::memcpy(resume.data(), ack.resume_token, resume.size());
    return {};
  }

  bool connected() const noexcept { return socket >= 0; }
  int  descriptor() const noexcept { return socket; }
  /// Token that admits the next connection of this session.
  const std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES>& resume_token() const noexcept { return resume; }

  /// \brief Takes the messages that arrived: maps announced regions, unmaps revoked ones.
  /// \param timeout_ms Time to wait for the first message. Zero does not wait.
  /// \return False when the connection ended. The mappings stay until \c close().
  bool poll(int timeout_ms = 0)
  {
    while (socket >= 0) {
      received message;
      if (!receive(message, timeout_ms)) {
        return socket >= 0;
      }
      timeout_ms = 0;
      if (message.header.type == OCUDU_E3_DATA_CHANNEL_REGION &&
          message.header.body_bytes >= sizeof(ocudu_e3_data_channel_region)) {
        ocudu_e3_data_channel_region region{};
        std::memcpy(&region, message.body.data(), sizeof(region));
        if (region.name_bytes == 0 || region.name_bytes > OCUDU_E3_DATA_CHANNEL_MAXIMUM_NAME_BYTES ||
            message.header.body_bytes != sizeof(region) + region.name_bytes || message.descriptor < 0) {
          disconnect();
          return false;
        }
        const std::string name(reinterpret_cast<const char*>(message.body.data()) + sizeof(region), region.name_bytes);
        e3_region_mapping mapping;
        last_error = mapping.map(message.descriptor, region);
        ::close(message.descriptor);
        if (last_error.empty()) {
          retire_counters(name);
          regions[name] = std::move(mapping);
        }
      } else if (message.header.type == OCUDU_E3_DATA_CHANNEL_REVOKE &&
                 message.header.body_bytes >= sizeof(ocudu_e3_data_channel_revoke)) {
        ocudu_e3_data_channel_revoke revoke{};
        std::memcpy(&revoke, message.body.data(), sizeof(revoke));
        if (message.header.body_bytes == sizeof(revoke) + revoke.name_bytes) {
          const std::string name(
              reinterpret_cast<const char*>(message.body.data()) + sizeof(revoke), revoke.name_bytes);
          retire_counters(name);
          regions.erase(name);
        }
      } else {
        // A bye, or a message that the protocol does not have.
        if (message.descriptor >= 0) {
          ::close(message.descriptor);
        }
        disconnect();
        return false;
      }
    }
    return false;
  }

  /// Returns the mapping of a region by the name that E3-SharedRegion and E3-TensorLocation carry, or nullptr.
  const e3_region_mapping* region(const std::string& name) const
  {
    const auto found = regions.find(name);
    return found == regions.end() ? nullptr : &found->second;
  }
  std::size_t        nof_regions() const noexcept { return regions.size(); }
  const std::string& error() const noexcept { return last_error; }

  /// \brief Returns the counts of the reads of every region of this session, the revoked ones included.
  ///
  /// \c lost() is the number of objects that the RAN delivered by reference and that this dApp did not copy in time.
  /// The RAN cannot count them; a dApp reports or exports this value.
  e3_region_read_counters read_counters() const noexcept
  {
    e3_region_read_counters total = retired;
    for (const auto& item : regions) {
      add(total, item.second.counters());
    }
    return total;
  }

  /// Closes the connection and keeps the mappings.
  void disconnect() noexcept
  {
    if (socket >= 0) {
      ::close(socket);
      socket = -1;
    }
  }

  /// Closes the connection and unmaps every region.
  void close() noexcept
  {
    disconnect();
    for (const auto& item : regions) {
      add(retired, item.second.counters());
    }
    regions.clear();
  }

private:
  static void add(e3_region_read_counters& total, const e3_region_read_counters& part) noexcept
  {
    total.copied += part.copied;
    total.overwritten += part.overwritten;
    total.torn += part.torn;
    total.invalid += part.invalid;
    total.oldest_copied_ns = part.oldest_copied_ns > total.oldest_copied_ns ? part.oldest_copied_ns
                                                                             : total.oldest_copied_ns;
  }

  /// Keeps the counts of a mapping that is about to go.
  void retire_counters(const std::string& name) noexcept
  {
    const auto found = regions.find(name);
    if (found != regions.end()) {
      add(retired, found->second.counters());
    }
  }

  struct received {
    ocudu_e3_data_channel_header                                    header{};
    std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_MAXIMUM_PACKET_BYTES> body{};
    int                                                             descriptor{-1};
  };

  /// Reads one packet. Returns false on a timeout, and closes the connection on its end or on a malformed packet.
  bool receive(received& message, int timeout_ms)
  {
    pollfd waited{socket, POLLIN, 0};
    int    ready = 0;
    do {
      ready = ::poll(&waited, 1, timeout_ms);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0) {
      return false;
    }
    std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_MAXIMUM_PACKET_BYTES> packet{};
    alignas(cmsghdr) std::array<char, CMSG_SPACE(4 * sizeof(int))>  control{};
    iovec                                                           vector{packet.data(), packet.size()};
    msghdr                                                          header{};
    header.msg_iov        = &vector;
    header.msg_iovlen     = 1;
    header.msg_control    = control.data();
    header.msg_controllen = control.size();
    ssize_t size          = 0;
    do {
      size = ::recvmsg(socket, &header, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    } while (size < 0 && errno == EINTR);
    if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return false;
    }
    // Every descriptor that arrived is owned from here on; all but the first are closed.
    for (cmsghdr* item = CMSG_FIRSTHDR(&header); item != nullptr; item = CMSG_NXTHDR(&header, item)) {
      if (item->cmsg_level != SOL_SOCKET || item->cmsg_type != SCM_RIGHTS) {
        continue;
      }
      const std::size_t count = (item->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      for (std::size_t index = 0; index != count; ++index) {
        int descriptor = -1;
        std::memcpy(&descriptor, CMSG_DATA(item) + index * sizeof(int), sizeof(descriptor));
        if (message.descriptor < 0) {
          message.descriptor = descriptor;
        } else {
          ::close(descriptor);
        }
      }
    }
    const bool truncated = (header.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0;
    if (size >= static_cast<ssize_t>(sizeof(message.header))) {
      std::memcpy(&message.header, packet.data(), sizeof(message.header));
    }
    if (size < static_cast<ssize_t>(sizeof(message.header)) || truncated ||
        message.header.magic != OCUDU_E3_DATA_CHANNEL_MAGIC ||
        message.header.version != OCUDU_E3_DATA_CHANNEL_VERSION ||
        message.header.body_bytes != static_cast<std::size_t>(size) - sizeof(message.header)) {
      if (message.descriptor >= 0) {
        ::close(message.descriptor);
        message.descriptor = -1;
      }
      disconnect();
      return false;
    }
    std::memcpy(message.body.data(), packet.data() + sizeof(message.header), message.header.body_bytes);
    return true;
  }

  int                                                    socket{-1};
  std::array<uint8_t, OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES> resume{};
  std::map<std::string, e3_region_mapping>               regions;
  /// Counts of the mappings that were unmapped.
  e3_region_read_counters retired;
  std::string                                            last_error;
};

} // namespace ocudu::dapp::e3
