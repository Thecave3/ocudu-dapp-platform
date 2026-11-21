// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ru_ofh_rx_symbol_handler_impl.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/shared_resource_grid.h"
#include "ocudu/ru/channel_emulator_hook.h"

using namespace ocudu;

void ru_ofh_rx_symbol_handler_impl::on_new_uplink_symbol(const ofh::uplane_rx_symbol_context& context,
                                                         shared_resource_grid                 grid,
                                                         bool                                 is_valid)
{
  ru_uplink_rx_symbol_context ru_context;
  ru_context.sector    = context.sector;
  ru_context.slot      = context.slot;
  ru_context.symbol_id = context.symbol;

  // The channel-emulator dApp, when one is bound, processes the received symbols (same hook as the split-8 SDR RU;
  // O-FH U-plane IQ is already in the frequency domain). The O-RU delivers symbols one by one. On the host backend each
  // symbol is processed as it arrives; on the CUDA backend the module processes complete slots, so the slot's
  // notifications are held until its last symbol, the slot is processed, then they are delivered in order.
  channel_emulator_hook&       hook = channel_emulator_hook::get();
  std::unique_lock<std::mutex> lock(mutex);
  if (!held.empty() && context.slot != held_slot) {
    // The previous slot never delivered its last symbol (late or lost packets): deliver it unprocessed.
    release_held(false);
  }
  if (held.empty() && !hook.holds_uplink_slots()) {
    lock.unlock();
    if (is_valid) {
      hook.apply_uplink(grid, context.slot, context.symbol, false);
    }
    notifier.on_new_uplink_symbol(ru_context, grid, is_valid);
    return;
  }
  const unsigned nof_symbols = grid.get().get_reader().get_nof_symbols();
  held_slot                  = context.slot;
  held.push_back({ru_context, std::move(grid), is_valid});
  if (context.symbol + 1 >= nof_symbols) {
    release_held(true);
  }
}

void ru_ofh_rx_symbol_handler_impl::release_held(bool process)
{
  if (held.empty()) {
    return;
  }
  if (process) {
    channel_emulator_hook::get().apply_uplink_slot(held.back().grid, held_slot);
  }
  for (held_symbol& symbol : held) {
    notifier.on_new_uplink_symbol(symbol.context, symbol.grid, symbol.is_valid);
  }
  held.clear();
}

void ru_ofh_rx_symbol_handler_impl::on_new_prach_window_data(const prach_buffer_context& context,
                                                             shared_prach_buffer         buffer)
{
  // The channel-emulator dApp, when one is bound, processes the PRACH
  // occasions.
  channel_emulator_hook::get().apply_prach(*buffer, context);
  notifier.on_new_prach_window_data(context, std::move(buffer));
}
