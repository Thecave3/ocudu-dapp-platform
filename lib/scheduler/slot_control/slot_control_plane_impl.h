// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "slot_cell_control_impl.h"
#include <array>
#include <mutex>

namespace ocudu {

/// Slot control plane. The only implementation of \c slot_control_plane, see \c create_slot_control_plane().
class slot_control_plane_impl final : public slot_control_plane
{
public:
  ~slot_control_plane_impl() override;

  // See interface for documentation.
  slot_cell_control* cell(du_cell_index_t cell_index) noexcept override { return cell_impl(cell_index); }

  /// Returns the state of a cell and creates it on first use. Not for the scheduler thread.
  slot_cell_control_impl* cell_impl(du_cell_index_t cell_index) noexcept;

  /// Returns the implementation behind a plane handed through a configuration.
  static slot_control_plane_impl& from(slot_control_plane& plane) noexcept
  {
    // The factory is the only source of planes, thus the type is known.
    return static_cast<slot_control_plane_impl&>(plane);
  }

private:
  /// Serializes the creation of the cells.
  std::mutex                                                         mutex;
  std::array<std::atomic<slot_cell_control_impl*>, MAX_NOF_DU_CELLS> cells{};
};

} // namespace ocudu
