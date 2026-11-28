// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "dmrs_pdsch_processor_cuda_impl.h"
#include "ocudu/adt/static_vector.h"
#include "ocudu/phy/support/resource_grid_writer.h"
#include "ocudu/ran/cyclic_prefix.h"
#include "ocudu/ran/precoding/precoding_constants.h"
#include "ocudu/ran/resource_block.h"
#include "ocudu/support/math/math_utils.h"
#include <cuda_runtime.h>
#include <pdsch_dmrs.h>

using namespace ocudu;

namespace {

/// True when every PRG of the configuration carries the same beams and precoding matrix.
bool is_wideband(const precoding_beamforming_configuration& precoding)
{
  const precoding_beamforming_composite& first = precoding.get_prg(0);
  for (unsigned i_prg = 1, nof_prg = precoding.get_nof_prg(); i_prg != nof_prg; ++i_prg) {
    const precoding_beamforming_composite& other = precoding.get_prg(i_prg);
    if ((other.beams.size() != first.beams.size()) ||
        !std::equal(other.beams.begin(), other.beams.end(), first.beams.begin())) {
      return false;
    }
    for (unsigned i_layer = 0; i_layer != precoding.get_nof_layers(); ++i_layer) {
      for (unsigned i_port = 0; i_port != precoding.get_nof_beams(); ++i_port) {
        if (first.mimo.get_coefficient(i_layer, i_port) != other.mimo.get_coefficient(i_layer, i_port)) {
          return false;
        }
      }
    }
  }
  return true;
}

} // namespace

dmrs_pdsch_processor_cuda_impl::dmrs_pdsch_processor_cuda_impl(std::unique_ptr<dmrs_pdsch_processor> host_processor_,
                                                               int                                   nvcuda_device_id) :
  host_processor(std::move(host_processor_))
{
  cudaStream_t cuda_stream = nullptr;
  if ((cudaSetDevice(nvcuda_device_id) == cudaSuccess) && (ocudu_pdsch_dmrs_init() != 0) &&
      (cudaStreamCreateWithFlags(&cuda_stream, cudaStreamNonBlocking) == cudaSuccess)) {
    stream = cuda_stream;
  } else {
    (void)cudaGetLastError();
  }
}

dmrs_pdsch_processor_cuda_impl::~dmrs_pdsch_processor_cuda_impl()
{
  if (stream != nullptr) {
    cudaStreamDestroy(static_cast<cudaStream_t>(stream));
  }
}

void dmrs_pdsch_processor_cuda_impl::map(resource_grid_writer& grid, const config_t& config)
{
  // The host processor also covers a device failure after maps_on_device() returned true; that write waits for
  // the device work already enqueued on the grid.
  if (!map_on_device(grid, config)) {
    host_processor->map(grid, config);
  }
}

bool dmrs_pdsch_processor_cuda_impl::maps_on_device(const resource_grid_writer& grid, const config_t& config) const
{
  // Only a grid whose device mapping is the host grid itself: a sidecar device grid is consumed in place of the
  // host grid only when the data was mapped on the device, which this processor cannot know.
  const precoding_beamforming_configuration& precoding = config.precoding_and_beamforming;
  if ((stream == nullptr) || !grid.supports_device_grid_mapping() || !grid.device_grid_mapping_aliases_host_grid() ||
      (precoding.get_nof_prg() == 0) || (precoding.get_nof_layers() == 0) ||
      (precoding.get_nof_layers() > PDSCH_PRECODING_MAX_LAYERS) || (precoding.get_nof_beams() == 0) ||
      (precoding.get_nof_beams() > PDSCH_PRECODING_MAX_PORTS) || !is_wideband(precoding) ||
      (config.dmrs_ports.count() != precoding.get_nof_layers()) ||
      (static_cast<unsigned>(config.dmrs_ports.find_highest()) >= dmrs_max_ports_type(config.type)) ||
      (config.rb_mask.count() == 0) || (config.symbols_mask.count() == 0) ||
      (config.symbols_mask.count() > OCUDU_PDSCH_DMRS_MAX_SYMBOLS)) {
    return false;
  }
  for (beam_identifier beam : precoding.get_prg(0).beams) {
    if (static_cast<unsigned>(beam) >= grid.get_nof_ports()) {
      return false;
    }
  }
  const int first_crb   = config.rb_mask.find_lowest(true);
  const int last_crb    = config.rb_mask.find_highest(true);
  const int last_symbol = config.symbols_mask.find_highest(true);
  return (first_crb >= 0) && (last_crb < 64 * OCUDU_PDSCH_DMRS_CRB_WORDS) &&
         (static_cast<unsigned>(last_crb + 1) * NOF_SUBCARRIERS_PER_RB <= grid.get_nof_subc()) && (last_symbol >= 0) &&
         (static_cast<unsigned>(last_symbol) < grid.get_nof_symbols()) &&
         (static_cast<unsigned>(first_crb) >= config.reference_point_k_rb);
}

bool dmrs_pdsch_processor_cuda_impl::map_on_device(resource_grid_writer& grid, const config_t& config)
{
  if (!maps_on_device(grid, config) || (grid.get_device_grid_bf16() == nullptr)) {
    return false;
  }
  const precoding_beamforming_configuration& precoding = config.precoding_and_beamforming;

  ocudu_pdsch_dmrs_params_t params = {};
  params.d_grid_bf16               = static_cast<uint16_t*>(grid.get_device_grid_bf16());
  params.nof_subc                  = static_cast<int>(grid.get_nof_subc());
  params.nof_grid_re_per_port      = static_cast<int>(grid.get_nof_symbols() * grid.get_nof_subc());
  params.dmrs_type                 = (config.type == dmrs_config_type::type1) ? 1 : 2;
  params.reference_point_k_rb      = static_cast<int>(config.reference_point_k_rb);
  params.amplitude                 = config.amplitude;

  // Grid ports of the beams, and the wideband precoding matrix.
  const precoding_beamforming_composite&                      composite = precoding.get_prg(0);
  static_vector<unsigned, precoding_constants::MAX_NOF_PORTS> ports;
  for (beam_identifier beam : composite.beams) {
    ports.push_back(static_cast<unsigned>(beam));
    params.grid_ports[ports.size() - 1] = static_cast<int>(ports.back());
  }
  params.nof_ports = static_cast<int>(ports.size());
  config.dmrs_ports.for_each(0, config.dmrs_ports.size(), [&params, i_layer = 0](unsigned dmrs_port) mutable {
    params.dmrs_ports[i_layer++] = static_cast<int>(dmrs_port);
  });
  params.weights.nof_layers = static_cast<int>(precoding.get_nof_layers());
  params.weights.nof_ports  = static_cast<int>(ports.size());
  for (unsigned i_port = 0; i_port != ports.size(); ++i_port) {
    for (unsigned i_layer = 0; i_layer != precoding.get_nof_layers(); ++i_layer) {
      const cf_t weight                  = composite.mimo.get_coefficient(i_layer, i_port);
      params.weights.re[i_port][i_layer] = weight.real();
      params.weights.im[i_port][i_layer] = weight.imag();
    }
  }

  // DM-RS symbols with their sequence initialisation (TS 38.211 Section 7.4.1.1.1).
  const unsigned nsymb        = get_nsymb_per_slot(cyclic_prefix::NORMAL);
  const unsigned nslot        = config.slot.slot_index();
  const unsigned nidnscid     = config.scrambling_id;
  const unsigned nscid        = config.n_scid ? 1 : 0;
  int            first_symbol = -1;
  int            last_symbol  = -1;
  for (unsigned symbol = 0; symbol != nsymb; ++symbol) {
    if (!config.symbols_mask.test(symbol)) {
      continue;
    }
    const int i       = params.nof_symbols++;
    params.symbols[i] = static_cast<int>(symbol);
    params.l_prime[i] = ((symbol != 0) && config.symbols_mask.test(symbol - 1)) ? 1 : 0;
    params.c_init[i] =
        ((nsymb * nslot + symbol + 1) * (2 * nidnscid + 1) * pow2(17) + (2 * nidnscid + nscid)) % pow2(31);
    first_symbol = (first_symbol < 0) ? static_cast<int>(symbol) : first_symbol;
    last_symbol  = static_cast<int>(symbol);
  }

  // Allocated resource blocks.
  const int first_crb = config.rb_mask.find_lowest(true);
  const int last_crb  = config.rb_mask.find_highest(true);
  params.first_crb    = first_crb;
  params.nof_crb      = last_crb - first_crb + 1;
  config.rb_mask.for_each(
      0, config.rb_mask.size(), [&params](unsigned crb) { params.crb_mask[crb / 64] |= 1ull << (crb % 64); });

  cudaStream_t cuda_stream = static_cast<cudaStream_t>(stream);
  if (!grid.prepare_device_grid_mapping(stream)) {
    return false;
  }
  if (ocudu_pdsch_dmrs_map_bf16_grid(&params, cuda_stream) == 0) {
    grid.cancel_device_grid_mapping();
    return false;
  }
  const resource_grid_writer::device_grid_mapping_region region = {
      .ports   = ports,
      .symbols = {static_cast<unsigned>(first_symbol), static_cast<unsigned>(last_symbol) + 1},
      .crbs    = {static_cast<unsigned>(first_crb), static_cast<unsigned>(last_crb) + 1}};
  if (!grid.on_device_grid_mapping_enqueued(stream, region)) {
    grid.cancel_device_grid_mapping();
    return false;
  }
  return true;
}
