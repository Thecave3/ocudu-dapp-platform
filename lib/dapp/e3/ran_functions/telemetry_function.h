// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/dapp/e3/portable_data_store.h"
#include <memory>
#include <vector>

namespace ocudu {
class slot_control_plane;
} // namespace ocudu

namespace ocudu::dapp::e3 {

/// Parameters of the PHY data RAN function.
struct telemetry_function_config {
  /// Identifier under which the function is served.
  uint16_t ran_function_id{e3ap_ran_function_telemetry};
  /// Advertised telemetry streams.
  std::vector<telemetry_stream_record> streams;
  /// Cells advertised for the streams that name none.
  std::vector<uint16_t> cell_ids;
  /// Largest object that the function delivers.
  uint32_t maximum_payload_bytes{};
  /// Advertised number of subscriptions per dApp.
  uint32_t maximum_subscriptions{};
  /// Store queue depth in chunks of the streams with large objects.
  uint32_t queue_depth_chunks{};
  /// Store lease requested for each stream.
  uint64_t lease_us{};
  /// Slot control plane, to state the time of the slot of a record. May be null.
  std::shared_ptr<slot_control_plane> slot_control;
};

/// Creates RAN function 10: subscriptions to the streams of the portable data store.
std::unique_ptr<e3_ran_function> create_telemetry_function(std::shared_ptr<portable_data_store> store,
                                                           telemetry_function_config            config);

} // namespace ocudu::dapp::e3
