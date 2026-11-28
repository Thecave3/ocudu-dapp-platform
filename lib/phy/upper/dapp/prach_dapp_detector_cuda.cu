// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "prach_dapp_detector_cuda.h"
#include <cuda_runtime_api.h>

namespace ocudu::dapp {
namespace {

constexpr uint32_t gather_threads = 256;

__device__ float bfloat16_to_float(uint16_t value)
{
  return __uint_as_float(static_cast<uint32_t>(value) << 16U);
}

/// One block per (rx port, symbol) sequence, rx port major; each block writes its sequence's energy to its own entry.
__global__ void prach_rx_symbol_gather_kernel(const uint32_t* __restrict__ buffer,
                                              float2* __restrict__ rx_symbols,
                                              float* __restrict__ energy,
                                              prach_rx_symbol_gather_config config)
{
  __shared__ float partial[gather_threads];
  const uint32_t   row    = blockIdx.x;
  const uint32_t   offset = config.first_offset + (row / config.nof_symbols) * config.port_stride +
                          (row % config.nof_symbols) * config.symbol_stride;
  const uint32_t* source = buffer + offset;
  float2*         output = rx_symbols + static_cast<uint64_t>(row) * config.sequence_length;
  float           sum    = 0.0F;
  for (uint32_t k = threadIdx.x; k < config.sequence_length; k += blockDim.x) {
    const uint32_t packed = source[k];
    const float2   value  = {bfloat16_to_float(static_cast<uint16_t>(packed)),
                             bfloat16_to_float(static_cast<uint16_t>(packed >> 16U))};
    output[k]             = value;
    sum += value.x * value.x + value.y * value.y;
  }
  partial[threadIdx.x] = sum;
  __syncthreads();
  for (uint32_t stride = blockDim.x / 2; stride != 0; stride /= 2) {
    if (threadIdx.x < stride) {
      partial[threadIdx.x] += partial[threadIdx.x + stride];
    }
    __syncthreads();
  }
  if (threadIdx.x == 0) {
    energy[row] = partial[0];
  }
}

} // namespace

bool launch_prach_rx_symbol_gather(const void*                          device_buffer_cbf16,
                                   void*                                device_rx_symbols_cf32,
                                   float*                               device_energy,
                                   const prach_rx_symbol_gather_config& config,
                                   void*                                stream) noexcept
{
  if (device_buffer_cbf16 == nullptr || device_rx_symbols_cf32 == nullptr || device_energy == nullptr ||
      stream == nullptr || config.nof_rx_ports == 0 || config.nof_rx_ports > 8 || config.nof_symbols == 0 ||
      config.nof_symbols > 12 || config.sequence_length == 0) {
    return false;
  }
  prach_rx_symbol_gather_kernel<<<config.nof_rx_ports * config.nof_symbols,
                                  gather_threads,
                                  0,
                                  static_cast<cudaStream_t>(stream)>>>(
      static_cast<const uint32_t*>(device_buffer_cbf16),
      static_cast<float2*>(device_rx_symbols_cf32),
      device_energy,
      config);
  return cudaGetLastError() == cudaSuccess;
}

} // namespace ocudu::dapp
