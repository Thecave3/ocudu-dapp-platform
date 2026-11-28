// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/phy/upper/signal_processors/srs/srs_raw_copy.h"
#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_point_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_configuration.h"
#include "ocudu/ran/resource_block.h"
#include "ocudu/ran/srs/srs_information.h"
#include <chrono>
#include <cstring>

using namespace ocudu;

/// Largest number of PRBs that the section header of a U-plane message counts, as per O-RAN.WG4.CUS, Section 8.3.3.12.
static constexpr unsigned max_section_prbs = 255;

srs_raw_copy_geometry ocudu::get_srs_raw_copy_geometry(const srs_resource_configuration& resource,
                                                       unsigned                          grid_nof_prbs)
{
  srs_raw_copy_geometry geometry;
  const srs_information info     = get_srs_information(resource, 0);
  const unsigned        nof_subc = info.sequence_length * info.comb_size;
  // The first subcarrier of a port is the first subcarrier of a PRB plus the comb offset, which is below 12.
  geometry.initial_subcarrier = info.mapping_initial_subcarrier;
  geometry.start_prb          = info.mapping_initial_subcarrier / NOF_SUBCARRIERS_PER_RB;
  geometry.nof_prbs           = (nof_subc + NOF_SUBCARRIERS_PER_RB - 1) / NOF_SUBCARRIERS_PER_RB;
  if (geometry.start_prb + geometry.nof_prbs > grid_nof_prbs or grid_nof_prbs > seams::srs_raw_max_prbs) {
    geometry.nof_prbs = 0;
    return geometry;
  }
  if (geometry.nof_prbs > max_section_prbs) {
    geometry.whole_carrier = true;
    geometry.start_prb     = 0;
    geometry.nof_prbs      = grid_nof_prbs;
  }
  return geometry;
}

bool ocudu::emit_srs_raw_copy(const resource_grid_reader&        grid,
                              const srs_estimator_configuration& config,
                              rnti_t                             rnti) noexcept
{
  seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
  if (area == nullptr) {
    return false;
  }
  const auto     start         = std::chrono::steady_clock::now();
  const unsigned grid_nof_prbs = grid.get_nof_subc() / NOF_SUBCARRIERS_PER_RB;
  const unsigned nof_symbols   = static_cast<unsigned>(config.resource.nof_symbols);
  const unsigned start_symbol  = config.resource.start_symbol.value();
  const unsigned nof_rx_ports  = config.ports.size();
  if (nof_rx_ports == 0 or nof_rx_ports > seams::srs_raw_max_rx_ports or nof_symbols == 0 or
      nof_symbols > seams::srs_raw_max_symbols or start_symbol + nof_symbols > grid.get_nof_symbols()) {
    return false;
  }
  const srs_raw_copy_geometry geometry = get_srs_raw_copy_geometry(config.resource, grid_nof_prbs);
  // A grid whose host reads would come from an earlier snapshot is not copied: a copy of another slot is worse than
  // none.
  if (geometry.nof_prbs == 0 or not grid.host_read_is_current()) {
    return false;
  }
  const unsigned nof_re = geometry.nof_prbs * NOF_SUBCARRIERS_PER_RB;
  const size_t   bytes  = static_cast<size_t>(nof_rx_ports) * nof_symbols * nof_re * sizeof(cbf16_t);
  const auto     held   = area->acquire(bytes);
  if (not held.has_value()) {
    return false;
  }

  // One contiguous read per receive port and symbol: the PRBs of the SRS, every subcarrier.
  auto*                 out   = reinterpret_cast<cbf16_t*>(held->bytes.data());
  const unsigned        k_ini = geometry.start_prb * NOF_SUBCARRIERS_PER_RB;
  seams::srs_raw_record record{};
  for (unsigned i_port = 0; i_port != nof_rx_ports; ++i_port) {
    const unsigned port = config.ports[i_port];
    if (port >= grid.get_nof_ports()) {
      area->cancel(*held);
      return false;
    }
    record.rx_ports[i_port] = static_cast<uint8_t>(port);
    for (unsigned i_symbol = 0; i_symbol != nof_symbols; ++i_symbol) {
      grid.get(span<cbf16_t>(out, nof_re), port, start_symbol + i_symbol, k_ini);
      out += nof_re;
    }
  }
  area->publish(*held);

  record.bulk_slot           = held->slot;
  record.bulk_generation     = held->generation;
  record.bulk_bytes          = static_cast<uint32_t>(bytes);
  record.start_prb           = static_cast<uint16_t>(geometry.start_prb);
  record.nof_prbs            = static_cast<uint16_t>(geometry.nof_prbs);
  record.grid_prbs           = static_cast<uint16_t>(grid_nof_prbs);
  record.sequence_id         = config.resource.sequence_id.value();
  record.start_symbol        = static_cast<uint8_t>(start_symbol);
  record.nof_symbols         = static_cast<uint8_t>(nof_symbols);
  record.nof_rx_ports        = static_cast<uint8_t>(nof_rx_ports);
  record.nof_tx_ports        = static_cast<uint8_t>(config.resource.nof_antenna_ports);
  record.comb_size           = static_cast<uint8_t>(config.resource.comb_size);
  record.comb_offset         = config.resource.comb_offset.value();
  record.cyclic_shift        = config.resource.cyclic_shift.value();
  record.configuration_index = config.resource.configuration_index.value();
  record.bandwidth_index     = config.resource.bandwidth_index.value();
  record.freq_position       = config.resource.freq_position.value();
  record.freq_shift          = config.resource.freq_shift.value();
  record.initial_subcarrier  = static_cast<uint16_t>(geometry.initial_subcarrier);
  record.flags               = (geometry.whole_carrier ? seams::srs_raw_record::flag_whole_carrier : 0) |
                 (grid.supports_device_grid_reading() ? seams::srs_raw_record::flag_cuda_visible_grid : 0);
  record.copy_ns = static_cast<uint32_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());

  if (not seams::try_emit(record, seams::make_seam_point(config.cell_id, config.slot, rnti))) {
    area->cancel(*held);
    return false;
  }
  return true;
}
