// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace ocudu {

/// \brief PDCP and RLC seams of a benchmark, chosen with the environment variable \c OCUDU_BENCH_SEAMS.
///
/// - \c off (default): nothing is armed.
/// - \c summary: the summary seams \c pdcp.dl, \c pdcp.ul, \c rlc.dl and \c rlc.ul are armed with a tap that counts
///   their records, as when the KPM or the LLC core or a dApp subscribes to them.
/// - \c events: the event seams \c pdcp.event and \c rlc.event are armed.
/// - \c all: both.
///
/// A drain worker empties the rings every millisecond on its own thread.
class bench_l2_seams
{
public:
  bench_l2_seams()
  {
    const char* value = std::getenv("OCUDU_BENCH_SEAMS");
    if (value == nullptr || std::strcmp(value, "off") == 0) {
      return;
    }
    std::vector<seams::seam_id> ids;
    if (std::strcmp(value, "summary") == 0 || std::strcmp(value, "all") == 0) {
      ids.insert(ids.end(),
                 {seams::seam_id::pdcp_dl, seams::seam_id::pdcp_ul, seams::seam_id::rlc_dl, seams::seam_id::rlc_ul});
    }
    if (std::strcmp(value, "events") == 0 || std::strcmp(value, "all") == 0) {
      ids.insert(ids.end(), {seams::seam_id::pdcp_event, seams::seam_id::rlc_event});
    }
    if (ids.empty()) {
      std::fprintf(stderr, "Unknown OCUDU_BENCH_SEAMS=%s\n", value);
      std::exit(1);
    }
    name   = value;
    worker = std::make_unique<seams::seam_drain_worker>();
    worker->add_tap(tap, ids);
    worker->start(std::chrono::milliseconds(1));
  }

  ~bench_l2_seams()
  {
    if (worker == nullptr) {
      return;
    }
    worker->stop();
    worker->run_once();
    uint64_t dropped = 0;
    for (size_t id = 0; id != seams::nof_seams; ++id) {
      dropped += seams::seam_registry::instance().stats(static_cast<seams::seam_id>(id)).dropped;
    }
    worker->remove_tap(tap);
    std::fprintf(stderr,
                 "seams=%s records=%llu dropped=%llu\n",
                 name,
                 static_cast<unsigned long long>(tap.nof_records.load()),
                 static_cast<unsigned long long>(dropped));
  }

private:
  struct counting_tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header&, span<const uint8_t>) noexcept override
    {
      nof_records.fetch_add(1, std::memory_order_relaxed);
    }
    std::atomic<uint64_t> nof_records{0};
  };

  const char*                               name = "off";
  counting_tap                              tap;
  std::unique_ptr<seams::seam_drain_worker> worker;
};

} // namespace ocudu
