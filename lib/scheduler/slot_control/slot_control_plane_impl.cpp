// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "slot_control_plane_impl.h"
#include <new>

using namespace ocudu;

slot_control_plane_impl::~slot_control_plane_impl()
{
  for (auto& cell : cells) {
    delete cell.load(std::memory_order_relaxed);
  }
}

slot_cell_control_impl* slot_control_plane_impl::cell_impl(du_cell_index_t cell_index) noexcept
{
  if (cell_index >= MAX_NOF_DU_CELLS) {
    return nullptr;
  }
  auto&                   entry   = cells[cell_index];
  slot_cell_control_impl* control = entry.load(std::memory_order_acquire);
  if (control != nullptr) {
    return control;
  }
  std::lock_guard<std::mutex> lock(mutex);
  control = entry.load(std::memory_order_relaxed);
  if (control == nullptr) {
    control = new (std::nothrow) slot_cell_control_impl(cell_index);
    entry.store(control, std::memory_order_release);
  }
  return control;
}

std::shared_ptr<slot_control_plane> ocudu::create_slot_control_plane()
{
  return std::make_shared<slot_control_plane_impl>();
}
