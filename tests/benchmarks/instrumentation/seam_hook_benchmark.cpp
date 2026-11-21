// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Micro-benchmark of the cost of a seam hook at a call site, unarmed and armed.

#include "ocudu/instrumentation/seams/seam_registry.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <getopt.h>

using namespace ocudu;
using namespace seams;

namespace {

uint64_t nof_repetitions = 20000000;

/// Stand-in for the work of the function that hosts the hook.
__attribute__((noinline)) uint64_t host_work(uint64_t x)
{
  x ^= x << 13U;
  x ^= x >> 7U;
  x ^= x << 17U;
  return x;
}

__attribute__((noinline)) uint64_t loop_without_hook(uint64_t n)
{
  uint64_t x = 88172645463325252ULL;
  for (uint64_t i = 0; i != n; ++i) {
    x = host_work(x);
  }
  return x;
}

__attribute__((noinline)) uint64_t loop_with_hook(uint64_t n, const seam_stats_record& record, const seam_point& where)
{
  uint64_t x = 88172645463325252ULL;
  for (uint64_t i = 0; i != n; ++i) {
    x = host_work(x);
    OCUDU_SEAM(seam_stats, emit(record, where));
  }
  return x;
}

struct discard_visitor final : seam_record_visitor {
  void     on_record(const seam_record_header&, span<const uint8_t>) noexcept override { ++count; }
  uint64_t count = 0;
};

/// Keeps the result of the measured loops alive.
volatile uint64_t result_sink;

/// Returns the best time per iteration in nanoseconds over a few runs, which rejects the noise of a shared machine.
template <typename Func>
double best_ns_per_iteration(uint64_t n, Func&& func)
{
  double best = 1e30;
  for (unsigned run = 0; run != 7; ++run) {
    const auto     start = std::chrono::steady_clock::now();
    const uint64_t out   = func(n);
    const auto     stop  = std::chrono::steady_clock::now();
    result_sink          = out;
    best = std::min(best, std::chrono::duration<double, std::nano>(stop - start).count() / static_cast<double>(n));
  }
  return best;
}

/// Measures armed emission. The ring is drained between batches, outside the measured interval.
template <typename Emit>
double armed_ns_per_record(seam_id id, uint64_t n, Emit&& emit_one)
{
  seam_registry&  registry = seam_registry::instance();
  const uint64_t  batch    = seam_registry::descriptors()[static_cast<size_t>(id)].ring_capacity / 2;
  discard_visitor visitor;
  double          best = 1e30;
  for (unsigned run = 0; run != 7; ++run) {
    std::chrono::nanoseconds elapsed{0};
    uint64_t                 done = 0;
    while (done < n) {
      const auto start = std::chrono::steady_clock::now();
      for (uint64_t i = 0; i != batch; ++i) {
        emit_one();
      }
      elapsed += std::chrono::steady_clock::now() - start;
      done += batch;
      registry.drain(id, visitor);
    }
    best = std::min(best, static_cast<double>(elapsed.count()) / static_cast<double>(done));
  }
  return best;
}

} // namespace

int main(int argc, char** argv)
{
  int opt = 0;
  while ((opt = getopt(argc, argv, "R:h")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtoull(optarg, nullptr, 10);
        break;
      default:
        std::printf("Usage: %s [-R repetitions]\n", argv[0]);
        return 0;
    }
  }

  seam_registry&    registry = seam_registry::instance();
  seam_stats_record record{};
  seam_point        where;
  where.cell = 0;
  where.rnti = 0x4601;

  const double base    = best_ns_per_iteration(nof_repetitions, [](uint64_t n) { return loop_without_hook(n); });
  const double unarmed = best_ns_per_iteration(
      nof_repetitions, [&record, &where](uint64_t n) { return loop_with_hook(n, record, where); });

  if (not registry.arm(seam_id::seam_stats)) {
    return 1;
  }
  const uint64_t armed_repetitions = std::max<uint64_t>(nof_repetitions / 20, 1024);

  seam_filter miss;
  miss.cell = 7;
  registry.set_filter(seam_id::seam_stats, miss);
  const double filtered = best_ns_per_iteration(
      armed_repetitions, [&record, &where](uint64_t n) { return loop_with_hook(n, record, where); });
  registry.set_filter(seam_id::seam_stats, {});

  const double copy = armed_ns_per_record(
      seam_id::seam_stats, armed_repetitions, [&record, &where]() { OCUDU_SEAM(seam_stats, emit(record, where)); });
  registry.disarm(seam_id::seam_stats);

  std::printf("Seam hook cost, best of 7 runs, nanoseconds per call site visit\n");
  std::printf("  host loop without hook            : %8.3f\n", base);
  std::printf("  host loop with unarmed hook       : %8.3f  (hook: %+.3f)\n", unarmed, unarmed - base);
  std::printf("  armed, record rejected by filter  : %8.3f  (hook: %+.3f)\n", filtered, filtered - base);
  std::printf("  armed, copy of a %3zu-byte record   : %8.3f\n", sizeof(record), copy);
  return 0;
}
