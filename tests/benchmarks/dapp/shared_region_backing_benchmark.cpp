// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Stand-alone comparison of the backings a by-reference E3 region can use.
///
/// Publishes objects through the seqlock row layout of shared_region_layout.h into a region backed by a named POSIX
/// shared-memory object, a sealed memory file, or a sealed memory file on 2 MiB huge pages, and measures the
/// writer-to-reader path, the first-touch cost and, when built with SRB_WITH_CUDA, pinning and device copies.
/// The row field \c realtime_ns carries a monotonic time stamp here, so that latencies are immune to clock steps.

#include "ocudu/dapp/e3/shared_region_layout.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <getopt.h>
#include <sched.h>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#ifdef SRB_WITH_CUDA
#include <cuda_runtime.h>
#endif

#ifndef MFD_HUGETLB
#define MFD_HUGETLB 0x0004U
#endif
#ifndef MFD_HUGE_2MB
#define MFD_HUGE_2MB (21U << 26)
#endif
#ifndef F_SEAL_FUTURE_WRITE
#define F_SEAL_FUTURE_WRITE 0x0010
#endif

namespace {

enum class backing_kind { shm, memfd, memfd_huge };

struct options {
  std::string  mode       = "pingpong";
  backing_kind backing    = backing_kind::shm;
  std::string  backing_id = "shm";
  std::string  reader     = "thread";
  std::string  prepare    = "none";
  uint64_t     payload    = 1500000;
  unsigned     nof_rows   = 4;
  uint64_t     objects    = 1000;
  double       rate_hz    = 0;
};

/// State shared between the writer and the reader outside the region under test.
struct control_block {
  std::atomic<uint32_t> reader_ready;
  std::atomic<uint32_t> reader_done;
  std::atomic<uint64_t> acknowledged;
  uint64_t              good;
  uint64_t              torn;
  uint64_t              missed;
  uint64_t              p50_ns;
  uint64_t              p99_ns;
  uint64_t              p999_ns;
  uint64_t              max_ns;
  double                mean_ns;
  uint64_t              minor_faults;
  uint64_t              checksum;
};

/// Region under test with the mapping of its creator.
struct region {
  int         fd        = -1;
  uint8_t*    base      = nullptr;
  uint64_t    bytes     = 0;
  uint64_t    row_bytes = 0;
  std::string name;
  bool        future_write_sealed = false;
};

uint64_t now_ns()
{
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

uint64_t minor_faults()
{
  rusage usage;
  getrusage(RUSAGE_THREAD, &usage);
  return static_cast<uint64_t>(usage.ru_minflt);
}

uint64_t align_up(uint64_t value, uint64_t alignment)
{
  return (value + alignment - 1) / alignment * alignment;
}

[[noreturn]] void die(const char* what)
{
  std::fprintf(stderr, "shared_region_backing_benchmark: %s: %s\n", what, std::strerror(errno));
  std::exit(1);
}

/// Pins the calling thread to the n-th CPU of the affinity mask the process started with.
void pin_to_allowed_cpu(const cpu_set_t& allowed, unsigned n)
{
  unsigned seen = 0;
  for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
    if (!CPU_ISSET(cpu, &allowed)) {
      continue;
    }
    if (seen++ == n) {
      cpu_set_t one;
      CPU_ZERO(&one);
      CPU_SET(cpu, &one);
      sched_setaffinity(0, sizeof(one), &one);
      return;
    }
  }
}

uint64_t region_bytes(const options& opt, uint64_t& row_bytes)
{
  row_bytes      = align_up(OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1 + opt.payload, 64);
  uint64_t bytes = OCUDU_E3_SHARED_REGION_HEADER_BYTES_V1 + row_bytes * opt.nof_rows;
  if (opt.backing == backing_kind::memfd_huge) {
    bytes = align_up(bytes, 2ULL * 1024 * 1024);
  }
  return bytes;
}

/// Creates the backing object and sizes it. The memory files are sealed against resizing.
void create_backing(const options& opt, region& out)
{
  out.bytes = region_bytes(opt, out.row_bytes);
  if (opt.backing == backing_kind::shm) {
    out.name = "/ocudu-e3-bench-" + std::to_string(getpid());
    out.fd   = shm_open(out.name.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    if (out.fd < 0) {
      die("shm_open");
    }
  } else {
    unsigned flags = MFD_CLOEXEC | MFD_ALLOW_SEALING;
    if (opt.backing == backing_kind::memfd_huge) {
      flags |= MFD_HUGETLB | MFD_HUGE_2MB;
    }
    out.fd = memfd_create("ocudu-e3-bench", flags);
    if (out.fd < 0) {
      die("memfd_create");
    }
  }
  if (ftruncate(out.fd, static_cast<off_t>(out.bytes)) != 0) {
    die("ftruncate");
  }
}

/// Seals a memory file after its creator mapped it writable. A named object has no seals and stays as it is.
void seal_backing(const options& opt, region& reg)
{
  if (opt.backing == backing_kind::shm) {
    return;
  }
  if (fcntl(reg.fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) != 0) {
    die("F_ADD_SEALS shrink|grow");
  }
  reg.future_write_sealed = fcntl(reg.fd, F_ADD_SEALS, F_SEAL_FUTURE_WRITE) == 0;
  if (fcntl(reg.fd, F_ADD_SEALS, F_SEAL_SEAL) != 0) {
    die("F_ADD_SEALS seal");
  }
}

void destroy_backing(region& reg)
{
  if (reg.base != nullptr) {
    munmap(reg.base, reg.bytes);
  }
  if (reg.fd >= 0) {
    close(reg.fd);
  }
  if (!reg.name.empty()) {
    shm_unlink(reg.name.c_str());
  }
}

void write_region_header(const options& opt, region& reg)
{
  auto* header             = reinterpret_cast<ocudu_e3_shared_region_header_v1*>(reg.base);
  header->magic            = OCUDU_E3_SHARED_REGION_MAGIC_V1;
  header->version          = OCUDU_E3_SHARED_REGION_VERSION_V1;
  header->header_bytes     = OCUDU_E3_SHARED_REGION_HEADER_BYTES_V1;
  header->row_header_bytes = OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1;
  header->nof_rows         = opt.nof_rows;
  header->row_bytes        = reg.row_bytes;
  header->write_index      = OCUDU_E3_SHARED_REGION_NO_ROW;
  header->generation       = 0;
}

/// Publishes one object with the seqlock discipline of the layout.
void publish(region& reg, unsigned nof_rows, uint64_t sequence, const uint8_t* source, uint64_t length, uint64_t stamp)
{
  auto*          header = reinterpret_cast<ocudu_e3_shared_region_header_v1*>(reg.base);
  const uint64_t index  = sequence % nof_rows;
  uint8_t*       row    = reg.base + OCUDU_E3_SHARED_REGION_HEADER_BYTES_V1 + index * reg.row_bytes;
  auto*          rh     = reinterpret_cast<ocudu_e3_shared_row_header_v1*>(row);
  const uint64_t odd    = rh->generation + 1;
  __atomic_store_n(&rh->generation, odd, __ATOMIC_RELEASE);
  rh->sequence    = sequence;
  rh->byte_length = length;
  rh->realtime_ns = stamp;
  std::memcpy(row + OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1, source, length);
  __atomic_store_n(&rh->generation, odd + 1, __ATOMIC_RELEASE);
  __atomic_store_n(&header->write_index, index, __ATOMIC_RELEASE);
  __atomic_store_n(&header->generation, sequence + 1, __ATOMIC_RELEASE);
}

/// Copies every publication out of a read-only mapping and records the time from the writer's stamp to a validated
/// copy.
void run_reader(const uint8_t* base, uint64_t row_bytes, const options& opt, control_block& control)
{
  const auto*           header = reinterpret_cast<const ocudu_e3_shared_region_header_v1*>(base);
  std::vector<uint8_t>  copy(opt.payload + 64, 1);
  std::vector<uint64_t> latency(opt.objects, 0);
  uint64_t              seen = 0, good = 0, torn = 0, missed = 0, checksum = 0;
  const uint64_t        faults_before = minor_faults();
  control.reader_ready.store(1, std::memory_order_release);
  while (seen < opt.objects) {
    const uint64_t published = __atomic_load_n(&header->generation, __ATOMIC_ACQUIRE);
    if (published == seen) {
      continue;
    }
    missed += published - seen - 1;
    const uint64_t index  = __atomic_load_n(&header->write_index, __ATOMIC_ACQUIRE);
    const uint8_t* row    = base + OCUDU_E3_SHARED_REGION_HEADER_BYTES_V1 + index * row_bytes;
    const auto*    rh     = reinterpret_cast<const ocudu_e3_shared_row_header_v1*>(row);
    const uint64_t before = __atomic_load_n(&rh->generation, __ATOMIC_ACQUIRE);
    const uint64_t length = rh->byte_length;
    const uint64_t stamp  = rh->realtime_ns;
    if ((before & 1U) == 0 && length <= opt.payload) {
      std::memcpy(copy.data(), row + OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1, length);
    }
    const uint64_t after = __atomic_load_n(&rh->generation, __ATOMIC_ACQUIRE);
    if ((before & 1U) != 0 || before != after) {
      ++torn;
    } else {
      latency[good++] = now_ns() - stamp;
      checksum += copy[0] + copy[length - 1];
    }
    seen = published;
    control.acknowledged.store(seen, std::memory_order_release);
  }
  control.minor_faults = minor_faults() - faults_before;
  latency.resize(good);
  std::sort(latency.begin(), latency.end());
  double sum = 0;
  for (uint64_t value : latency) {
    sum += static_cast<double>(value);
  }
  auto quantile = [&latency](double q) {
    return latency.empty() ? 0 : latency[std::min(latency.size() - 1, static_cast<size_t>(q * latency.size()))];
  };
  control.good     = good;
  control.torn     = torn;
  control.missed   = missed;
  control.p50_ns   = quantile(0.50);
  control.p99_ns   = quantile(0.99);
  control.p999_ns  = quantile(0.999);
  control.max_ns   = latency.empty() ? 0 : latency.back();
  control.mean_ns  = latency.empty() ? 0 : sum / static_cast<double>(latency.size());
  control.checksum = checksum;
  control.reader_done.store(1, std::memory_order_release);
}

void send_fd(int socket_fd, int fd)
{
  char   payload = 'f';
  iovec  iov     = {&payload, 1};
  char   buffer[CMSG_SPACE(sizeof(int))];
  msghdr msg         = {};
  msg.msg_iov        = &iov;
  msg.msg_iovlen     = 1;
  msg.msg_control    = buffer;
  msg.msg_controllen = sizeof(buffer);
  cmsghdr* cmsg      = CMSG_FIRSTHDR(&msg);
  cmsg->cmsg_level   = SOL_SOCKET;
  cmsg->cmsg_type    = SCM_RIGHTS;
  cmsg->cmsg_len     = CMSG_LEN(sizeof(int));
  std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
  if (sendmsg(socket_fd, &msg, 0) != 1) {
    die("sendmsg");
  }
}

int receive_fd(int socket_fd)
{
  char   payload;
  iovec  iov = {&payload, 1};
  char   buffer[CMSG_SPACE(sizeof(int))];
  msghdr msg         = {};
  msg.msg_iov        = &iov;
  msg.msg_iovlen     = 1;
  msg.msg_control    = buffer;
  msg.msg_controllen = sizeof(buffer);
  if (recvmsg(socket_fd, &msg, 0) != 1) {
    die("recvmsg");
  }
  int fd = -1;
  std::memcpy(&fd, CMSG_DATA(CMSG_FIRSTHDR(&msg)), sizeof(int));
  return fd;
}

const uint8_t* map_read_only(int fd, uint64_t bytes)
{
  void* address = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
  if (address == MAP_FAILED) {
    die("read-only mmap");
  }
  return static_cast<const uint8_t*>(address);
}

/// Runs the writer against a reader thread or a reader process and prints one result line.
int run_stream(const options& opt)
{
  cpu_set_t allowed;
  sched_getaffinity(0, sizeof(allowed), &allowed);
  auto* control = static_cast<control_block*>(
      mmap(nullptr, sizeof(control_block), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  if (control == MAP_FAILED) {
    die("control mmap");
  }
  new (control) control_block{};

  int   sockets[2] = {-1, -1};
  pid_t child      = -1;
  if (opt.reader == "process") {
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sockets) != 0) {
      die("socketpair");
    }
    child = fork();
    if (child < 0) {
      die("fork");
    }
    if (child == 0) {
      close(sockets[0]);
      pin_to_allowed_cpu(allowed, 1);
      uint64_t geometry[2];
      char     name[64] = {};
      int      fd       = -1;
      if (opt.backing == backing_kind::shm) {
        if (read(sockets[1], name, sizeof(name) - 1) <= 0) {
          die("read name");
        }
        fd = shm_open(name, O_RDONLY | O_CLOEXEC, 0);
        if (fd < 0) {
          die("reader shm_open");
        }
      } else {
        fd = receive_fd(sockets[1]);
      }
      if (read(sockets[1], geometry, sizeof(geometry)) != sizeof(geometry)) {
        die("read geometry");
      }
      run_reader(map_read_only(fd, geometry[0]), geometry[1], opt, *control);
      _exit(0);
    }
    close(sockets[1]);
  }

  pin_to_allowed_cpu(allowed, 0);
  region reg;
  create_backing(opt, reg);
  reg.base = static_cast<uint8_t*>(mmap(nullptr, reg.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, reg.fd, 0));
  if (reg.base == MAP_FAILED) {
    die("writer mmap");
  }
  seal_backing(opt, reg);
  write_region_header(opt, reg);
  std::vector<uint8_t> source(opt.payload, 0x5a);
  // Touch every row before the measurement: first-touch cost is the subject of another mode.
  for (unsigned row = 0; row != opt.nof_rows; ++row) {
    std::memcpy(reg.base + OCUDU_E3_SHARED_REGION_HEADER_BYTES_V1 + row * reg.row_bytes +
                    OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1,
                source.data(),
                opt.payload);
  }

  std::thread reader_thread;
  if (opt.reader == "process") {
    if (opt.backing == backing_kind::shm) {
      if (write(sockets[0], reg.name.c_str(), reg.name.size()) < 0) {
        die("write name");
      }
    } else {
      send_fd(sockets[0], reg.fd);
    }
    const uint64_t geometry[2] = {reg.bytes, reg.row_bytes};
    if (write(sockets[0], geometry, sizeof(geometry)) != sizeof(geometry)) {
      die("write geometry");
    }
  } else {
    const uint8_t* view = map_read_only(reg.fd, reg.bytes);
    reader_thread       = std::thread([&allowed, view, &reg, &opt, control]() {
      pin_to_allowed_cpu(allowed, 1);
      run_reader(view, reg.row_bytes, opt, *control);
    });
  }
  while (control->reader_ready.load(std::memory_order_acquire) == 0) {
  }

  const bool     paced    = opt.rate_hz > 0;
  const uint64_t interval = paced ? static_cast<uint64_t>(1e9 / opt.rate_hz) : 0;
  const uint64_t start    = now_ns();
  uint64_t       deadline = start;
  for (uint64_t sequence = 0; sequence != opt.objects; ++sequence) {
    if (paced) {
      deadline += interval;
      while (now_ns() < deadline) {
      }
    } else {
      // Lossless hand-over: the next object leaves once the reader holds a validated copy of the previous one.
      while (control->acknowledged.load(std::memory_order_acquire) != sequence) {
      }
    }
    source[0] = static_cast<uint8_t>(sequence);
    publish(reg, opt.nof_rows, sequence, source.data(), opt.payload, now_ns());
  }
  while (control->reader_done.load(std::memory_order_acquire) == 0) {
  }
  const uint64_t stop = now_ns();
  if (reader_thread.joinable()) {
    reader_thread.join();
  }
  if (child > 0) {
    waitpid(child, nullptr, 0);
  }
  const double seconds = static_cast<double>(stop - start) * 1e-9;
  std::printf("RESULT mode=%s backing=%s reader=%s payload=%" PRIu64 " rate_hz=%.0f objects=%" PRIu64
              " seconds=%.6f objects_per_s=%.1f mb_per_s=%.1f good=%" PRIu64 " torn=%" PRIu64 " missed=%" PRIu64
              " lat_p50_ns=%" PRIu64 " lat_p99_ns=%" PRIu64 " lat_p999_ns=%" PRIu64 " lat_max_ns=%" PRIu64
              " lat_mean_ns=%.0f reader_minflt=%" PRIu64 " future_write_seal=%d\n",
              paced ? "paced" : "pingpong",
              opt.backing_id.c_str(),
              opt.reader.c_str(),
              opt.payload,
              opt.rate_hz,
              opt.objects,
              seconds,
              static_cast<double>(opt.objects) / seconds,
              static_cast<double>(opt.objects) * static_cast<double>(opt.payload) / seconds / 1e6,
              control->good,
              control->torn,
              control->missed,
              control->p50_ns,
              control->p99_ns,
              control->p999_ns,
              control->max_ns,
              control->mean_ns,
              control->minor_faults,
              reg.future_write_sealed ? 1 : 0);
  destroy_backing(reg);
  return 0;
}

/// Times creation, the first and the second pass of a writer and of a reader over every row of a fresh region.
int run_first_touch(const options& opt)
{
  cpu_set_t allowed;
  sched_getaffinity(0, sizeof(allowed), &allowed);
  pin_to_allowed_cpu(allowed, 0);
  std::vector<uint8_t> source(opt.payload, 0x5a);
  std::vector<uint8_t> copy(opt.payload, 1);
  const bool           populate = opt.prepare == "populate";

  region         reg;
  const uint64_t t0 = now_ns();
  create_backing(opt, reg);
  const uint64_t t1 = now_ns();
  if (opt.prepare == "fallocate" && posix_fallocate(reg.fd, 0, static_cast<off_t>(reg.bytes)) != 0) {
    die("posix_fallocate");
  }
  const uint64_t t2 = now_ns();
  const uint64_t f0 = minor_faults();
  reg.base          = static_cast<uint8_t*>(
      mmap(nullptr, reg.bytes, PROT_READ | PROT_WRITE, MAP_SHARED | (populate ? MAP_POPULATE : 0), reg.fd, 0));
  if (reg.base == MAP_FAILED) {
    die("writer mmap");
  }
  seal_backing(opt, reg);
  const uint64_t t3 = now_ns();
  const uint64_t f1 = minor_faults();
  write_region_header(opt, reg);
  for (unsigned row = 0; row != opt.nof_rows; ++row) {
    publish(reg, opt.nof_rows, row, source.data(), opt.payload, 0);
  }
  const uint64_t t4 = now_ns();
  const uint64_t f2 = minor_faults();
  for (unsigned row = 0; row != opt.nof_rows; ++row) {
    publish(reg, opt.nof_rows, opt.nof_rows + row, source.data(), opt.payload, 0);
  }
  const uint64_t t5 = now_ns();

  const uint64_t f3   = minor_faults();
  void*          view = mmap(nullptr, reg.bytes, PROT_READ, MAP_SHARED | (populate ? MAP_POPULATE : 0), reg.fd, 0);
  if (view == MAP_FAILED) {
    die("read-only mmap");
  }
  const uint64_t t6       = now_ns();
  const uint64_t f4       = minor_faults();
  uint64_t       checksum = 0;
  uint64_t       read_ns[2];
  uint64_t       f5 = f4;
  for (unsigned pass = 0; pass != 2; ++pass) {
    const uint64_t begin = now_ns();
    for (unsigned row = 0; row != opt.nof_rows; ++row) {
      std::memcpy(copy.data(),
                  static_cast<const uint8_t*>(view) + OCUDU_E3_SHARED_REGION_HEADER_BYTES_V1 + row * reg.row_bytes +
                      OCUDU_E3_SHARED_ROW_HEADER_BYTES_V1,
                  opt.payload);
      checksum += copy[opt.payload - 1];
    }
    read_ns[pass] = now_ns() - begin;
    if (pass == 0) {
      f5 = minor_faults();
    }
  }
  const uint64_t first_read = read_ns[0];
  const uint64_t warm_read  = read_ns[1];
  munmap(view, reg.bytes);
  const uint64_t t9 = now_ns();
  destroy_backing(reg);
  const uint64_t t10 = now_ns();
  std::printf("RESULT mode=firsttouch backing=%s prepare=%s payload=%" PRIu64 " region_bytes=%" PRIu64
              " create_ns=%" PRIu64 " fallocate_ns=%" PRIu64 " writer_mmap_ns=%" PRIu64 " writer_mmap_minflt=%" PRIu64
              " first_write_ns=%" PRIu64 " first_write_minflt=%" PRIu64 " second_write_ns=%" PRIu64
              " reader_mmap_ns=%" PRIu64 " reader_mmap_minflt=%" PRIu64 " first_read_ns=%" PRIu64
              " first_read_minflt=%" PRIu64 " warm_read_ns=%" PRIu64 " destroy_ns=%" PRIu64 " checksum=%" PRIu64 "\n",
              opt.backing_id.c_str(),
              opt.prepare.c_str(),
              opt.payload,
              reg.bytes,
              t1 - t0,
              t2 - t1,
              t3 - t2,
              f1 - f0,
              t4 - t3,
              f2 - f1,
              t5 - t4,
              t6 - t5,
              f4 - f3,
              first_read,
              f5 - f4,
              warm_read,
              t10 - t9,
              checksum);
  return 0;
}

/// Reports which seals and mappings a memory file accepts.
int run_seals(const options& opt)
{
  if (opt.backing == backing_kind::shm) {
    region reg;
    create_backing(opt, reg);
    const int result = fcntl(reg.fd, F_ADD_SEALS, F_SEAL_SHRINK);
    std::printf("RESULT mode=seals backing=shm add_seals=%s\n", result == 0 ? "ok" : std::strerror(errno));
    destroy_backing(reg);
    return 0;
  }
  region reg;
  create_backing(opt, reg);
  reg.base = static_cast<uint8_t*>(mmap(nullptr, reg.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, reg.fd, 0));
  if (reg.base == MAP_FAILED) {
    die("writer mmap");
  }
  auto              outcome       = [](bool ok) { return ok ? std::string("ok") : std::string(std::strerror(errno)); };
  const std::string write_seal    = outcome(fcntl(reg.fd, F_ADD_SEALS, F_SEAL_WRITE) == 0);
  const std::string resize_seal   = outcome(fcntl(reg.fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) == 0);
  const std::string future_seal   = outcome(fcntl(reg.fd, F_ADD_SEALS, F_SEAL_FUTURE_WRITE) == 0);
  const std::string seal_seal     = outcome(fcntl(reg.fd, F_ADD_SEALS, F_SEAL_SEAL) == 0);
  const std::string shrink        = outcome(ftruncate(reg.fd, 0) == 0);
  const std::string grow          = outcome(ftruncate(reg.fd, static_cast<off_t>(reg.bytes * 2)) == 0);
  void*             writable      = mmap(nullptr, reg.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, reg.fd, 0);
  const std::string new_writable  = outcome(writable != MAP_FAILED);
  void*             view          = mmap(nullptr, reg.bytes, PROT_READ, MAP_SHARED, reg.fd, 0);
  const std::string new_read_only = outcome(view != MAP_FAILED);
  std::string       upgrade       = "skipped";
  std::string       visible       = "skipped";
  if (view != MAP_FAILED) {
    upgrade      = outcome(mprotect(view, reg.bytes, PROT_READ | PROT_WRITE) == 0);
    reg.base[64] = 0x77;
    visible      = static_cast<const uint8_t*>(view)[64] == 0x77 ? "yes" : "no";
  }
  const uint8_t     byte       = 1;
  const std::string file_write = outcome(pwrite(reg.fd, &byte, 1, 0) == 1);
  char              link[64];
  std::snprintf(link, sizeof(link), "/proc/self/fd/%d", reg.fd);
  const int         reopened    = open(link, O_RDWR | O_CLOEXEC);
  std::string       reopen_map  = "skipped";
  const std::string reopen_rdwr = outcome(reopened >= 0);
  if (reopened >= 0) {
    void* again = mmap(nullptr, reg.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, reopened, 0);
    reopen_map  = outcome(again != MAP_FAILED);
    close(reopened);
  }
  std::printf("RESULT mode=seals backing=%s seal_write_with_writable_mapping=\"%s\" seal_shrink_grow=\"%s\" "
              "seal_future_write=\"%s\" seal_seal=\"%s\" ftruncate_shrink=\"%s\" ftruncate_grow=\"%s\" "
              "new_writable_mapping=\"%s\" new_read_only_mapping=\"%s\" mprotect_read_only_to_writable=\"%s\" "
              "creator_write_visible_to_reader=%s pwrite=\"%s\" reopen_rdwr=\"%s\" reopen_writable_mapping=\"%s\"\n",
              opt.backing_id.c_str(),
              write_seal.c_str(),
              resize_seal.c_str(),
              future_seal.c_str(),
              seal_seal.c_str(),
              shrink.c_str(),
              grow.c_str(),
              new_writable.c_str(),
              new_read_only.c_str(),
              upgrade.c_str(),
              visible.c_str(),
              file_write.c_str(),
              reopen_rdwr.c_str(),
              reopen_map.c_str());
  destroy_backing(reg);
  return 0;
}

/// Prints how the kernel describes a mapping of the backing: file system type and the lines of /proc/self/smaps.
int run_describe(const options& opt)
{
  region reg;
  create_backing(opt, reg);
  reg.base = static_cast<uint8_t*>(mmap(nullptr, reg.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, reg.fd, 0));
  if (reg.base == MAP_FAILED) {
    die("writer mmap");
  }
  std::memset(reg.base, 1, reg.bytes);
  struct stat status;
  fstat(reg.fd, &status);
  char link[64];
  char target[256] = {};
  std::snprintf(link, sizeof(link), "/proc/self/fd/%d", reg.fd);
  if (readlink(link, target, sizeof(target) - 1) < 0) {
    target[0] = '?';
  }
  std::printf("RESULT mode=describe backing=%s st_dev=%u:%u st_blksize=%ld st_blocks=%lld fd_target=\"%s\"\n",
              opt.backing_id.c_str(),
              static_cast<unsigned>(status.st_dev >> 8),
              static_cast<unsigned>(status.st_dev & 0xff),
              static_cast<long>(status.st_blksize),
              static_cast<long long>(status.st_blocks),
              target);
  char start[32];
  std::snprintf(start, sizeof(start), "%lx-", static_cast<unsigned long>(reinterpret_cast<uintptr_t>(reg.base)));
  FILE* smaps = std::fopen("/proc/self/smaps", "r");
  char  line[512];
  bool  inside = false;
  while (smaps != nullptr && std::fgets(line, sizeof(line), smaps) != nullptr) {
    if (std::strncmp(line, start, std::strlen(start)) == 0) {
      inside = true;
    } else if (inside && std::strchr(line, '-') != nullptr && std::strstr(line, " kB") == nullptr &&
               std::strncmp(line, "VmFlags", 7) != 0 && std::strncmp(line, "THPeligible", 11) != 0 &&
               std::strncmp(line, "ProtectionKey", 13) != 0) {
      break;
    }
    if (inside) {
      std::printf("SMAPS %s %s", opt.backing_id.c_str(), line);
    }
  }
  if (smaps != nullptr) {
    std::fclose(smaps);
  }
  destroy_backing(reg);
  return 0;
}

#ifdef SRB_WITH_CUDA
double cuda_copy_ns(void* device, const void* host, uint64_t bytes, unsigned repeats)
{
  std::vector<uint64_t> samples;
  for (unsigned i = 0; i != repeats; ++i) {
    const uint64_t t0 = now_ns();
    if (cudaMemcpy(device, host, bytes, cudaMemcpyHostToDevice) != cudaSuccess) {
      return -1;
    }
    cudaDeviceSynchronize();
    samples.push_back(now_ns() - t0);
  }
  std::sort(samples.begin(), samples.end());
  return static_cast<double>(samples[samples.size() / 2]);
}

/// Times pinning of a mapping for the device and host-to-device copies from it before and after pinning.
int run_gpu(const options& opt)
{
  cpu_set_t allowed;
  sched_getaffinity(0, sizeof(allowed), &allowed);
  pin_to_allowed_cpu(allowed, 0);
  if (cudaSetDevice(0) != cudaSuccess) {
    std::fprintf(stderr, "no CUDA device\n");
    return 1;
  }
  void*    device = nullptr;
  region   reg;
  uint8_t* host  = nullptr;
  uint64_t bytes = 0;
  if (opt.backing_id == "anon") {
    uint64_t row_bytes;
    bytes = region_bytes(opt, row_bytes);
    host  = static_cast<uint8_t*>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  } else {
    create_backing(opt, reg);
    reg.base = static_cast<uint8_t*>(mmap(nullptr, reg.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, reg.fd, 0));
    seal_backing(opt, reg);
    host  = reg.base;
    bytes = reg.bytes;
  }
  if (host == MAP_FAILED || host == nullptr) {
    die("gpu mmap");
  }
  std::memset(host, 0x5a, bytes);
  if (cudaMalloc(&device, bytes) != cudaSuccess) {
    std::fprintf(stderr, "cudaMalloc failed\n");
    return 1;
  }
  // The first copy pays for context and staging-buffer creation.
  cudaMemcpy(device, host, std::min<uint64_t>(bytes, 4096), cudaMemcpyHostToDevice);
  cudaDeviceSynchronize();
  const double      pageable      = cuda_copy_ns(device, host, opt.payload, 31);
  const uint64_t    t0            = now_ns();
  const cudaError_t status        = cudaHostRegister(host, bytes, cudaHostRegisterDefault);
  const uint64_t    t1            = now_ns();
  double            pinned        = -1;
  uint64_t          unregister_ns = 0;
  if (status == cudaSuccess) {
    pinned            = cuda_copy_ns(device, host, opt.payload, 31);
    const uint64_t t2 = now_ns();
    cudaHostUnregister(host);
    unregister_ns = now_ns() - t2;
  }
  // A read-only mapping is what a consumer of a sealed region holds.
  std::string read_only_register = "skipped";
  double      read_only_copy     = -1;
  if (opt.backing_id != "anon") {
    void* view = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, reg.fd, 0);
    if (view != MAP_FAILED) {
      read_only_copy     = cuda_copy_ns(device, view, opt.payload, 31);
      cudaError_t ro     = cudaHostRegister(view, bytes, cudaHostRegisterReadOnly);
      read_only_register = std::string("readonly_flag:") + cudaGetErrorName(ro);
      if (ro != cudaSuccess) {
        cudaGetLastError();
        ro = cudaHostRegister(view, bytes, cudaHostRegisterDefault);
        read_only_register += std::string(",default_flag:") + cudaGetErrorName(ro);
      }
      if (ro == cudaSuccess) {
        cudaHostUnregister(view);
      }
      cudaGetLastError();
      munmap(view, bytes);
    }
  }
  // Read the device buffer back to prove that the timed copies moved the bytes.
  std::vector<uint8_t> check(opt.payload, 0);
  host[opt.payload - 1] = 0xa5;
  cudaMemcpy(device, host, opt.payload, cudaMemcpyHostToDevice);
  cudaMemcpy(check.data(), device, opt.payload, cudaMemcpyDeviceToHost);
  const bool verified = std::memcmp(check.data(), host, opt.payload) == 0;
  std::printf("RESULT mode=gpu backing=%s payload=%" PRIu64 " region_bytes=%" PRIu64
              " copy_pageable_ns=%.0f host_register=%s host_register_ns=%" PRIu64
              " copy_registered_ns=%.0f host_unregister_ns=%" PRIu64
              " copy_read_only_mapping_ns=%.0f read_only_register=%s verified=%d\n",
              opt.backing_id.c_str(),
              opt.payload,
              bytes,
              pageable,
              status == cudaSuccess ? "ok" : cudaGetErrorName(status),
              t1 - t0,
              pinned,
              unregister_ns,
              read_only_copy,
              read_only_register.c_str(),
              verified ? 1 : 0);
  cudaFree(device);
  if (opt.backing_id != "anon") {
    destroy_backing(reg);
  }
  return 0;
}
#endif

int run_clock()
{
  uint64_t smallest = UINT64_MAX;
  uint64_t previous = now_ns();
  for (unsigned i = 0; i != 1000000; ++i) {
    const uint64_t current = now_ns();
    if (current != previous) {
      smallest = std::min(smallest, current - previous);
      previous = current;
    }
  }
  timespec resolution;
  clock_getres(CLOCK_MONOTONIC, &resolution);
  std::printf("RESULT mode=clock clock_getres_ns=%ld smallest_step_ns=%" PRIu64 " page_bytes=%ld\n",
              resolution.tv_nsec,
              smallest,
              sysconf(_SC_PAGESIZE));
  return 0;
}

void usage(const char* program)
{
  std::fprintf(stderr,
               "Usage: %s [-m pingpong|paced|firsttouch|seals|describe|gpu|clock] [-b shm|memfd|memfd-huge2m|anon]\n"
               "          [-r thread|process] [-s payload bytes] [-n objects] [-f rate Hz, paced mode]\n"
               "          [-p none|fallocate|populate, firsttouch mode] [-R rows]\n"
               "The writer runs on the first CPU of the affinity mask and the reader on the second.\n",
               program);
}

} // namespace

int main(int argc, char** argv)
{
  options opt;
  int     c;
  while ((c = getopt(argc, argv, "m:b:r:s:n:f:p:R:h")) != -1) {
    switch (c) {
      case 'm':
        opt.mode = optarg;
        break;
      case 'b':
        opt.backing_id = optarg;
        if (opt.backing_id == "shm" || opt.backing_id == "anon") {
          opt.backing = backing_kind::shm;
        } else if (opt.backing_id == "memfd") {
          opt.backing = backing_kind::memfd;
        } else if (opt.backing_id == "memfd-huge2m") {
          opt.backing = backing_kind::memfd_huge;
        } else {
          usage(argv[0]);
          return 2;
        }
        break;
      case 'r':
        opt.reader = optarg;
        break;
      case 's':
        opt.payload = std::strtoull(optarg, nullptr, 0);
        break;
      case 'n':
        opt.objects = std::strtoull(optarg, nullptr, 0);
        break;
      case 'f':
        opt.rate_hz = std::strtod(optarg, nullptr);
        break;
      case 'p':
        opt.prepare = optarg;
        break;
      case 'R':
        opt.nof_rows = static_cast<unsigned>(std::strtoul(optarg, nullptr, 0));
        break;
      default:
        usage(argv[0]);
        return c == 'h' ? 0 : 2;
    }
  }
  if (opt.payload == 0 || opt.nof_rows == 0 || opt.objects == 0) {
    usage(argv[0]);
    return 2;
  }
  if (opt.mode == "pingpong") {
    opt.rate_hz = 0;
    return run_stream(opt);
  }
  if (opt.mode == "paced") {
    if (opt.rate_hz <= 0) {
      usage(argv[0]);
      return 2;
    }
    return run_stream(opt);
  }
  if (opt.mode == "firsttouch") {
    return run_first_touch(opt);
  }
  if (opt.mode == "seals") {
    return run_seals(opt);
  }
  if (opt.mode == "describe") {
    return run_describe(opt);
  }
  if (opt.mode == "clock") {
    return run_clock();
  }
#ifdef SRB_WITH_CUDA
  if (opt.mode == "gpu") {
    return run_gpu(opt);
  }
#endif
  usage(argv[0]);
  return 2;
}
