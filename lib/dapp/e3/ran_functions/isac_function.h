// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/portable_data_store.h"
#include <memory>

namespace ocudu::dapp::e3 {

/// Parameters of the E3SM-ISAC function that the agent adds to those of the application.
struct isac_function_config {
  /// Identifier under which the function is served.
  uint16_t         ran_function_id{e3ap_ran_function_isac};
  e3ap_isac_config isac;
  /// Largest tensor that the function delivers.
  uint32_t maximum_payload_bytes{};
  /// Advertised number of subscriptions per dApp.
  uint32_t maximum_subscriptions{};
  /// Store queue depth in chunks of the sources.
  uint32_t queue_depth_chunks{};
  /// Store lease requested for each source.
  uint64_t lease_us{};
  /// Slot control plane: the slot of a product, and the mailbox of the tasks. May be null.
  std::shared_ptr<slot_control_plane> slot_control;
};

/// \brief Creates RAN function 12, E3SM-ISAC.
///
/// The products come from the sensing publications of the portable data store. The function decodes, derives and
/// encodes on the worker of the agent.
std::shared_ptr<e3_ran_function> create_isac_function(std::shared_ptr<portable_data_store> store,
                                                      isac_function_config                 config);

} // namespace ocudu::dapp::e3
