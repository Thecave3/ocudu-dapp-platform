// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Core of the KPM Monitor RAN function: E2SM-KPM served once, to the E2 agent and to the E3 agent.
///
/// The core validates a subscription from the octets of an E2SM-KPM event trigger definition and action definition,
/// collects the measurements from the measurement provider of the node and encodes the E2SM-KPM indication header
/// and message. Subscriptions with the same action definition and the same report period form one stream: one
/// collection and one encoding per report, the same octets to every subscriber of every interface.

#pragma once

#include "ocudu/e2/e2_cu.h"
#include "ocudu/e2/e2_du.h"
#include "ocudu/e2/e2sm/e2sm_kpm.h"
#include "ocudu/ran/du_types.h"
#include "ocudu/ran/plmn_identity.h"
#include "ocudu/ran/tdd/tdd_ul_dl_config.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include "ocudu/support/timers.h"
#include <chrono>
#include <memory>
#include <optional>
#include <vector>

namespace ocudu::seams {
class seam_drain_worker;
} // namespace ocudu::seams

namespace ocudu {

class slot_control_plane;

namespace odu {
class f1ap_ue_id_translator;
} // namespace odu

/// [Implementation-defined] Default identifier of the E3 RAN function E3SM-KPM, from the registry of
/// docs/dapp/e3_alignment.md. A dApp finds the function by its name.
constexpr uint16_t e3sm_kpm_ran_function_id = 14;
/// Name under which the E3 agent advertises the function.
constexpr const char* e3sm_kpm_ran_function_name = "E3SM-KPM";

/// Cell of a DU whose slot snapshots the core of the DU measures.
struct kpm_cell_config {
  du_cell_index_t cell_index = to_du_cell_index(0);
  /// TDD pattern of the cell. An FDD cell has none.
  std::optional<tdd_ul_dl_config_common> tdd_ul_dl_cfg;
  /// PLMN identity that the cell serves, if known. When every cell of the DU serves the same one, the DRB
  /// measurements are served with the label plmnID.
  std::optional<plmn_identity> plmn;
};

/// Parameters of the core.
struct kpm_function_core_config {
  /// Timers and executor on which the core collects and encodes. The reports reach the sinks from that executor.
  timer_factory timers;
  /// Slot control plane of the scheduler of the node, to state the slot of a report. Without it a report has no
  /// slot.
  std::shared_ptr<slot_control_plane> slot_control;
  /// Cells of the DU. With them and the slot control plane the core of a DU serves the PRB usage per slot.
  std::vector<kpm_cell_config> cells;
  /// [Implementation-defined] Interval at which the core of a DU looks for the slot snapshots of its cells while a
  /// stream measures them.
  std::chrono::microseconds snapshot_poll_period{500};
  /// Whether the DU reports its RLC metrics to the core. The DRB measurements computed from them (throughput, RLC
  /// SDU delay, volume and drop rate) are offered only when it does: without them the core could only report zero.
  bool rlc_metrics = true;
  /// \brief Seam drain worker of a DU that runs in the process of its CU-UP, or nullptr.
  ///
  /// With it the core of the DU serves the PDCP measurements of the node and of its UEs (PDCP SDU delay, volume and
  /// drop rate, UL packet loss) from the PDCP seams of the CU-UP.
  std::shared_ptr<seams::seam_drain_worker> pdcp_seams;
};

/// \brief State and cumulative counters of the slot sources of the core of a DU.
///
/// The counters advance only while a stream holds their source. They never reset.
struct kpm_slot_source_stats {
  /// Whether the core is a reader of the slot snapshots of its cells.
  bool reads_snapshots = false;
  /// Slot snapshots taken, and snapshots that the cells no longer kept when the core looked.
  uint64_t nof_snapshots        = 0;
  uint64_t nof_missed_snapshots = 0;
  /// Snapshots whose grant lists were truncated.
  uint64_t nof_truncated_snapshots = 0;
  /// Slots with downlink symbols, their RBs and the RBs of their PDSCHs with UE data.
  uint64_t nof_dl_slots     = 0;
  uint64_t dl_rbs_available = 0;
  uint64_t dl_rbs_used      = 0;
  /// Slots with uplink symbols, their RBs and the RBs of their PUSCHs.
  uint64_t nof_ul_slots     = 0;
  uint64_t ul_rbs_available = 0;
  uint64_t ul_rbs_used      = 0;
  /// Transport blocks of the PDSCHs and PUSCHs with UE data, and those of them that carry new data.
  uint64_t nof_dl_initial_tbs = 0;
  uint64_t nof_dl_tbs         = 0;
  uint64_t nof_ul_initial_tbs = 0;
  uint64_t nof_ul_tbs         = 0;
};

/// Counters of the core.
struct kpm_function_core_stats {
  /// Streams of identical subscriptions that exist.
  uint32_t nof_streams = 0;
  /// Subscriptions that exist.
  uint32_t nof_subscriptions = 0;
  /// Collections of measurements: one per stream and report period.
  uint64_t nof_collections = 0;
  /// Collections that yielded no measurement, and thus no report.
  uint64_t nof_empty_collections = 0;
  /// Indications handed to the sinks.
  uint64_t nof_indications = 0;
};

/// Core of the KPM Monitor RAN function.
class kpm_function_core : public ran_functions::ran_function_core
{
public:
  virtual kpm_function_core_stats stats() const noexcept = 0;

  /// \brief Returns the measurement provider of the core.
  ///
  /// It is for tests and for the code that feeds the provider. The provider is used from the executor of the core.
  virtual e2sm_kpm_meas_provider& meas_provider() noexcept = 0;
};

/// Core of the KPM Monitor RAN function of a DU, with the entry of the metrics of the DU.
class du_kpm_function_core : public kpm_function_core
{
public:
  /// Returns the receiver of the scheduler and RLC metrics that the measurements are computed from.
  virtual e2_du_metrics_notifier& metrics_notifier() noexcept = 0;

  /// \brief Sets the source of the UE identifiers of the reports. Null detaches it.
  ///
  /// The DU creates the core before its F1AP entity exists. Until the translator is set the core knows no UE.
  virtual void set_ue_id_translator(odu::f1ap_ue_id_translator* translator) noexcept = 0;

  /// Returns the state and the counters of the slot snapshots that the measurements read.
  virtual kpm_slot_source_stats slot_source_stats() const noexcept { return {}; }
};

/// Core of the KPM Monitor RAN function of a CU-CP or of a CU-UP, with the entry of its metrics.
class cu_kpm_function_core : public kpm_function_core
{
public:
  virtual e2_cu_metrics_notifier& metrics_notifier() noexcept = 0;
};

/// Creates the core of the KPM Monitor RAN function over a measurement provider that the caller owns and that
/// outlives the core.
std::shared_ptr<kpm_function_core> create_kpm_function_core(e2sm_kpm_meas_provider&  provider,
                                                            kpm_function_core_config config);

/// Creates the core of the KPM Monitor RAN function of a DU, with its measurement provider.
std::shared_ptr<du_kpm_function_core> create_du_kpm_function_core(kpm_function_core_config config);

/// Creates the core of the KPM Monitor RAN function of a CU-CP.
std::shared_ptr<cu_kpm_function_core> create_cu_cp_kpm_function_core(kpm_function_core_config config);

/// Creates the core of the KPM Monitor RAN function of a CU-UP.
std::shared_ptr<cu_kpm_function_core> create_cu_up_kpm_function_core(kpm_function_core_config config);

/// Returns a receiver of DU metrics that hands them to the core and keeps the core alive.
std::unique_ptr<e2_du_metrics_notifier> make_kpm_metrics_forwarder(std::shared_ptr<du_kpm_function_core> core);

/// Returns a receiver of CU metrics that hands them to the core and keeps the core alive.
std::unique_ptr<e2_cu_metrics_notifier> make_kpm_metrics_forwarder(std::shared_ptr<cu_kpm_function_core> core);

} // namespace ocudu
