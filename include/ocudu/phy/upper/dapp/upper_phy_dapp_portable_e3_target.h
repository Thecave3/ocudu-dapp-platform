// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "upper_phy_dapp_data_router.h"
#include "ocudu/dapp/e3/portable_data_store.h"
#include "ocudu/dapp/ipc/class_c_publication_encoder.h"
#include "ocudu/dapp/sensing_slots.h"
#include <memory>
#include <string>

namespace ocudu {

struct upper_phy_dapp_portable_e3_target_config {
  uint32_t                                       interface_id{};
  uint64_t                                       route_epoch{};
  dapp::ipc::class_c_encoder_config              encoder;
  std::shared_ptr<dapp::e3::portable_data_store> store;
  /// When enabled, only these slots are published (dapp.sensing_slots, portable_spectrum_only): the others are not
  /// read, encoded or offered to the subscriptions' sampling.
  dapp::sensing_slot_schedule publish_slots;
};

struct upper_phy_dapp_portable_e3_target_create_result {
  ocudu_dapp_status_v1                               status{OCUDU_DAPP_INTERNAL_ERROR_V1};
  std::string                                        detail;
  std::shared_ptr<upper_phy_dapp_publication_target> target;
  explicit operator bool() const noexcept { return status == OCUDU_DAPP_OK_V1 && target != nullptr; }
};

/// Creates a host-snapshot Class-C target for the bounded portable E3 payload profile.
upper_phy_dapp_portable_e3_target_create_result
create_upper_phy_dapp_portable_e3_target(upper_phy_dapp_portable_e3_target_config config) noexcept;

} // namespace ocudu
