// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Class-A channel emulator hook at the radio-unit seam.
///
/// When a channel-emulator dApp (OCUDU_DAPP_INTERFACE_CHANNEL_EMULATOR_V1) is bound, every uplink slot grid the RU
/// receives, every downlink slot grid it hands to the radio and every demodulated PRACH window is passed to the
/// module in place. On a CUDA backend the hook hands the module the grid's device view on a hook-owned stream per
/// lane, fenced against the grid's producers and consumers; on the host backend it hands the host view and invokes the
/// module synchronously. Without a bound module every call costs one atomic load.

#pragma once

#include "ocudu/dapp/use_cases/v1/channel_emulator.h"
#include "ocudu/phy/support/prach_buffer_context.h"
#include "ocudu/phy/support/shared_resource_grid.h"
#include "ocudu/ran/slot_point.h"
#include <atomic>
#include <memory>

namespace ocudu {

class prach_buffer;

/// Lanes of the channel emulator hook: one per direction, each entered by one call at a time.
enum class channel_emulator_lane : uint32_t { uplink = 0, downlink = 1, prach = 2 };
inline constexpr uint32_t nof_channel_emulator_lanes = 3;

/// Bound channel-emulator dApp, as the hook drives it.
class channel_emulator_target
{
public:
  virtual ~channel_emulator_target() = default;

  /// Whether a module is bound and active.
  virtual bool active() const noexcept = 0;
  /// Backend of the bound module (ocudu_dapp_backend_v1).
  virtual uint32_t backend_id() const noexcept = 0;
  /// Worker of a lane.
  virtual uint32_t worker_id(uint32_t lane) const noexcept = 0;
  /// Invokes the module on \p lane; true when it processed the elements (on a CUDA backend: enqueued the work).
  virtual bool invoke(uint32_t                                    lane,
                      const ocudu_dapp_channel_emulator_input_v1& input,
                      ocudu_dapp_channel_emulator_output_v1&      output) noexcept = 0;
};

/// Process-wide channel-emulator hook. Thread-safe: the uplink, downlink and PRACH paths may call concurrently, and the
/// O-FH RU hands over downlink grids from several threads; the hook serializes the invocations of each lane.
class channel_emulator_hook
{
public:
  /// Returns the singleton.
  static channel_emulator_hook& get();

  /// \brief Binds the hook to the channel-emulator target (cold path, before the cell starts).
  ///
  /// \p carrier_frequency_hz is the RF centre the metadata reports, 0 when unknown. The hook creates its CUDA streams
  /// here when the platform has CUDA.
  void attach(std::shared_ptr<channel_emulator_target> target, double carrier_frequency_hz);

  /// Returns true when a module is bound and active.
  bool is_enabled() const;

  /// \brief Hands the uplink grid symbols received so far to the module.
  ///
  /// \c last_symbol is the inclusive index of the last symbol received; the hook tracks the per-slot progress.
  /// \c slot_batched says that the whole slot is in the grid at its first notification (the split-8 CUDA lower PHY's
  /// whole-slot batch); the O-FH RU notifies symbol by symbol. On a CUDA backend the hook processes an owned snapshot
  /// of the whole slot, which requires the batch; without it the uplink is left untouched on that backend.
  void apply_uplink(const shared_resource_grid& grid, slot_point slot, unsigned last_symbol, bool slot_batched);

  /// Whether the split-8 CUDA lower PHY demodulates the whole uplink slot as one batch before its first notification.
  static bool lower_phy_slot_batched();

  /// \brief Hands a complete uplink slot to the module (O-FH RU on the CUDA backend).
  ///
  /// The caller guarantees that every symbol of the slot is in \p grid: the O-FH RU holds the slot's symbol
  /// notifications until its last symbol while holds_uplink_slots() is true. The module processes the live grid as one
  /// more device-grid producer after the O-FH decompression, and the host copy is mirrored.
  void apply_uplink_slot(const shared_resource_grid& grid, slot_point slot);

  /// Whether an RU that notifies the uplink symbol by symbol (O-FH) holds each slot until its last symbol: a module is
  /// bound and active on the CUDA backend.
  bool holds_uplink_slots() const;

  /// Hands a complete downlink slot grid to the module (split 8: before the lower PHY modulates it).
  void apply_downlink(const shared_resource_grid& grid, slot_point slot);

  /// \brief Hands a downlink slot grid to the module as one more device-grid producer (O-FH RU on the CUDA backend).
  ///
  /// The device mapping prefetches the grid to the device where the reader path would refuse a host-written grid; the
  /// host copy is mirrored for the O-FH compression. An empty grid is left alone. On the host backend it is
  /// apply_downlink().
  void apply_downlink_slot(const shared_resource_grid& grid, slot_point slot);

  /// Hands every occasion of a demodulated PRACH window to the module, all receive ports at once.
  void apply_prach(prach_buffer& buffer, const prach_buffer_context& context);

private:
  channel_emulator_hook();
  ~channel_emulator_hook();

  void apply_device(const shared_resource_grid& grid,
                    slot_point                  slot,
                    unsigned                    first_symbol,
                    unsigned                    end_symbol,
                    channel_emulator_lane       lane);
  void apply_host(const shared_resource_grid& grid,
                  slot_point                  slot,
                  unsigned                    first_symbol,
                  unsigned                    end_symbol,
                  channel_emulator_lane       lane);
  void apply_producer(const shared_resource_grid& grid, slot_point slot, channel_emulator_lane lane);

  struct impl;
  std::unique_ptr<impl> pimpl;
  std::atomic<bool>     attached{false};
};

} // namespace ocudu
