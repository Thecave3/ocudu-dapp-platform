// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace ocudu {

/// \brief Observation state of a benchmark, chosen with the environment variable \c OCUDU_BENCH_OBSERVE.
///
/// It reproduces what an E3 agent adds to the process, without the agent:
/// - \c off (default): nothing. The scheduler keeps a private slot control plane and no seam is armed.
/// - \c idle: an agent without a subscription. The slot control plane is shared and a seam drain worker runs. No seam
///   is armed and no snapshot is written.
/// - \c all: a dApp subscribed to everything. Every seam is armed with a tap that counts its records, and the slot
///   snapshot of cell 0 has a reader, so the scheduler writes it at every slot.
class bench_observation
{
public:
  bench_observation()
  {
    const char* value = std::getenv("OCUDU_BENCH_OBSERVE");
    if (value == nullptr || std::strcmp(value, "off") == 0) {
      return;
    }
    all    = std::strcmp(value, "all") == 0;
    plane  = create_slot_control_plane();
    worker = std::make_unique<seams::seam_drain_worker>();
    worker->start(std::chrono::milliseconds(1));
    if (all) {
      std::vector<seams::seam_id> ids;
      for (size_t id = 0; id != seams::nof_seams; ++id) {
        ids.push_back(static_cast<seams::seam_id>(id));
      }
      worker->add_tap(tap, ids);
      plane->cell(to_du_cell_index(0))->subscribe_snapshot();
    }
  }

  ~bench_observation()
  {
    if (worker == nullptr) {
      return;
    }
    if (all) {
      plane->cell(to_du_cell_index(0))->unsubscribe_snapshot();
      worker->run_once();
      worker->remove_tap(tap);
    }
    worker->stop();
    std::fprintf(stderr,
                 "observation=%s seam_records=%llu\n",
                 all ? "all" : "idle",
                 static_cast<unsigned long long>(tap.nof_records.load()));
  }

  /// Slot control plane to hand to the scheduler or the DU high. Null when the observation is off.
  std::shared_ptr<slot_control_plane> plane;

private:
  struct counting_tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header&, span<const uint8_t>) noexcept override
    {
      nof_records.fetch_add(1, std::memory_order_relaxed);
    }
    std::atomic<uint64_t> nof_records{0};
  };

  bool                                      all = false;
  counting_tap                              tap;
  std::unique_ptr<seams::seam_drain_worker> worker;
};

} // namespace ocudu
