// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include <memory>
#include <vector>

namespace ocudu {
class slot_control_plane;
namespace seams {
class seam_drain_worker;
} // namespace seams
} // namespace ocudu

namespace ocudu::dapp::e3 {

/// Parameters of the RAN events function.
struct ran_events_function_config {
  /// Identifier under which the function is served.
  uint16_t ran_function_id{e3ap_ran_function_ran_events};
  /// Worker that drains the seams. Without it the function advertises no seam stream.
  std::shared_ptr<seams::seam_drain_worker> seams;
  /// Slot control plane. Without it the function advertises no slot snapshot stream.
  std::shared_ptr<slot_control_plane> slot_control;
  /// Whether the function offers stream \c msg.copy, whose records carry UE identities and NAS messages.
  bool message_copy{false};
  /// Advertised cells.
  std::vector<uint16_t> cell_ids;
  /// [Implementation-defined] Records that a subscription holds per stream between two indications.
  uint32_t queue_records{2048};
  /// [Implementation-defined] Message copies that a subscription holds between two indications: up to 8 KiB each.
  uint32_t queue_message_copies{256};
  /// [Implementation-defined] Largest number of records of one indication.
  uint16_t maximum_records_per_indication{64};
  /// [Implementation-defined] Slot snapshots that a subscription holds between two turns of the agent.
  uint32_t queue_snapshots{32};
};

/// \brief Creates RAN function 17, E3SM-OCUDU-RAN-EVENTS: the seams as event streams and the slot snapshot as a
/// slot-aligned stream.
///
/// A seam is armed while a subscription names its stream. The records are copied on the thread of the seam drain
/// worker and encoded on the worker of the agent.
std::shared_ptr<e3_ran_function> create_ran_events_function(ran_events_function_config config);

} // namespace ocudu::dapp::e3
