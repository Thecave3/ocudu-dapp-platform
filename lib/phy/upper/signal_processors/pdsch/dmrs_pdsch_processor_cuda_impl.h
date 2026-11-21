// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/phy/upper/signal_processors/pdsch/dmrs_pdsch_processor.h"
#include <memory>

namespace ocudu {

/// \brief PDSCH DM-RS processor that generates and maps the signal on the CUDA device.
///
/// When the grid's device mapping is the host grid itself (a managed grid) and the precoding is wideband, one
/// kernel generates the sequences, applies the CDM weights, precodes and writes the device grid, and the grid is
/// told the written region as the device PDSCH mapper does. Any other grid or transmission goes to the host
/// processor.
class dmrs_pdsch_processor_cuda_impl : public dmrs_pdsch_processor
{
public:
  dmrs_pdsch_processor_cuda_impl(std::unique_ptr<dmrs_pdsch_processor> host_processor_, int nvcuda_device_id);
  ~dmrs_pdsch_processor_cuda_impl() override;

  // See interface for documentation.
  void map(resource_grid_writer& grid, const config_t& config) override;

  // See interface for documentation.
  bool maps_on_device(const resource_grid_writer& grid, const config_t& config) const override;

private:
  /// Maps on the device; false when the transmission or the grid does not allow it.
  bool map_on_device(resource_grid_writer& grid, const config_t& config);

  std::unique_ptr<dmrs_pdsch_processor> host_processor;
  void*                                 stream = nullptr;
};

} // namespace ocudu
