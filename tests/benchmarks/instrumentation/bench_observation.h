// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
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
/// - \c llc: an xApp or a dApp subscribed to the Lower Layers Control reports of cell 0, through the core that the E2
///   and E3 agents share: DL RLC buffer status, DL HARQ statistics and slot time stamp on a grid of
///   \c OCUDU_BENCH_LLC_EVERY_SLOTS slots (default 20, which is 10 ms at 30 kHz), and the copies of CSI. The scheduler
///   writes its lower layers snapshot at every slot of the grid and the seams \c rlc.dl_buffer_state and
///   \c uci.csi_raw are armed. No other seam is armed and the slot snapshot has no reader.
/// - \c kpm: an xApp or a dApp subscribed to the slot-granularity E2SM-KPM measurements of the DU. The slot snapshot
///   of cell 0 has a reader of its summary. No seam is armed.
/// - \c harq: seam \c sched.harq alone is armed.
/// - \c snapshot_summary, \c snapshot_grants, \c snapshot_full: the slot snapshot of cell 0 alone has a reader of that
///   level. They break the cost of the other observations down.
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
    worker = std::make_shared<seams::seam_drain_worker>();
    worker->start(std::chrono::milliseconds(1));
    if (std::strcmp(value, "llc") == 0) {
      subscribe_llc();
    }
    kpm = std::strcmp(value, "kpm") == 0;
    if (std::strcmp(value, "harq") == 0) {
      const seams::seam_id ids[] = {seams::seam_id::sched_harq};
      worker->add_tap(tap, ids);
      tapped = true;
    }
    if (kpm) {
      reader = slot_snapshot_detail::summary;
    } else if (std::strcmp(value, "snapshot_summary") == 0) {
      reader = slot_snapshot_detail::summary;
    } else if (std::strcmp(value, "snapshot_grants") == 0) {
      reader = slot_snapshot_detail::grants;
    } else if (std::strcmp(value, "snapshot_full") == 0) {
      reader = slot_snapshot_detail::full;
    }
    if (reader.has_value()) {
      plane->cell(to_du_cell_index(0))->subscribe_snapshot(*reader);
    }
    if (all) {
      std::vector<seams::seam_id> ids;
      for (size_t id = 0; id != seams::nof_seams; ++id) {
        ids.push_back(static_cast<seams::seam_id>(id));
      }
      worker->add_tap(tap, ids);
      tapped = true;
      plane->cell(to_du_cell_index(0))->subscribe_snapshot();
    }
  }

  ~bench_observation()
  {
    if (worker == nullptr) {
      return;
    }
    if (llc_core != nullptr) {
      const llc::service_stats stats = llc_core->stats();
      llc_subscriptions.clear();
      llc_core.reset();
      std::fprintf(stderr,
                   "observation=llc collections=%llu indications=%llu missed_snapshots=%llu\n",
                   static_cast<unsigned long long>(stats.nof_collections),
                   static_cast<unsigned long long>(llc_sink.nof_reports.load()),
                   static_cast<unsigned long long>(stats.nof_missed_snapshots));
    }
    if (all) {
      plane->cell(to_du_cell_index(0))->unsubscribe_snapshot();
    }
    if (reader.has_value()) {
      plane->cell(to_du_cell_index(0))->unsubscribe_snapshot(*reader);
    }
    if (tapped) {
      worker->run_once();
      worker->remove_tap(tap);
    }
    worker->stop();
    std::fprintf(stderr,
                 "observation=%s seam_records=%llu snapshots=%llu\n",
                 std::getenv("OCUDU_BENCH_OBSERVE"),
                 static_cast<unsigned long long>(tap.nof_records.load()),
                 static_cast<unsigned long long>(plane->cell(to_du_cell_index(0))->nof_snapshots()));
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

  /// UE identifiers of the reports: 1000 plus the DU UE index.
  struct ue_ids final : llc::ue_id_resolver {
    std::optional<uint64_t> gnb_cu_ue_f1ap_id(du_ue_index_t ue_index) override
    {
      return static_cast<uint64_t>(1000U + static_cast<unsigned>(ue_index));
    }
  };

  struct counting_sink final : llc::report_sink {
    void on_report(const llc::report&) noexcept override { nof_reports.fetch_add(1, std::memory_order_relaxed); }
    std::atomic<uint64_t> nof_reports{0};
  };

  /// Creates the Lower Layers Control core over the plane and the seams, and subscribes to its reports.
  void subscribe_llc()
  {
    const char*    grid  = std::getenv("OCUDU_BENCH_LLC_EVERY_SLOTS");
    const uint32_t every = grid != nullptr ? static_cast<uint32_t>(std::strtoul(grid, nullptr, 10)) : 20U;
    llc::service_config config;
    config.slot_control = plane;
    config.seams        = worker;
    config.cells.push_back({});
    llc_core = llc::create_llc_service(std::move(config));
    llc_core->set_ue_id_resolver(&llc_ue_ids);
    // E2SM-LLC-EventTrigger format 2 with a period of 10 ms, E2SM-LLC-ActionDefinition format 2 for the DL RLC buffer
    // status, the DL HARQ statistics and the slot time stamp; E2SM-LLC-EventTrigger format 1 for the CSI of any UE and
    // E2SM-LLC-ActionDefinition format 1 for its copy. The octets are those of tests/unittests/e2/e2sm_llc_golden.inc.
    static const uint8_t periodic_trigger[] = {0x20, 0x00, 0x09};
    static const uint8_t measurements[]     = {0x00, 0x01, 0x02, 0x40, 0x00, 0x02, 0x02, 0x30};
    static const uint8_t csi_trigger[]      = {0x00, 0x00, 0x00, 0x00, 0x40};
    static const uint8_t csi_copy[]         = {0x00, 0x01, 0x01, 0x08};
    llc::subscription_request periodic;
    periodic.event_trigger     = periodic_trigger;
    periodic.action_definition = measurements;
    periodic.alignment         = llc::slot_alignment{every, 0};
    llc::subscription_request copies;
    copies.event_trigger     = csi_trigger;
    copies.action_definition = csi_copy;
    for (const auto* request : {&periodic, &copies}) {
      llc::admission admitted = llc_core->subscribe(*request, llc_sink);
      if (admitted.admitted == nullptr) {
        std::fprintf(stderr, "observation=llc: subscription refused: %s\n", admitted.detail.c_str());
        std::exit(1);
      }
      llc_subscriptions.push_back(std::move(admitted.admitted));
    }
  }

  bool                                             all = false;
  bool                                             kpm = false;
  /// Whether a tap counts the records of armed seams.
  bool tapped = false;
  /// Level of the reader of the slot snapshot of cell 0 that the observation adds, besides that of \c all.
  std::optional<slot_snapshot_detail>              reader;
  counting_tap                                     tap;
  std::shared_ptr<seams::seam_drain_worker>        worker;
  ue_ids                                           llc_ue_ids;
  counting_sink                                    llc_sink;
  std::shared_ptr<llc::llc_service>                llc_core;
  std::vector<std::unique_ptr<llc::subscription>> llc_subscriptions;
};

} // namespace ocudu
