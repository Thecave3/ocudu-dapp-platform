// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "phy_acceleration_prach_buffer_factory.h"
#include "phy_acceleration_runtime_options.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/ran/prach/prach_constants.h"

#ifdef ENABLE_CUDA
#include "prach_buffer_cuda_visible_impl.h"
#include <cstdlib>
#include <cstring>
#include <cuda_runtime.h>
#endif

using namespace ocudu;

namespace {

#ifdef ENABLE_CUDA
bool should_use_managed_prach_buffer_auto(int device_id)
{
  // Use the same capability-derived memory-model policy as CUDA-visible resource grids: managed memory only on
  // integrated unified-memory GPUs (GB10, Jetson Thor/Orin) and fully coherent CPU-GPU superchips (GH200/GB200).
  // Discrete PCIe GPUs fall back to host PRACH buffers so host/device accesses never trigger PCIe page migrations.
  (void)cudaGetLastError();
  auto query = [device_id](cudaDeviceAttr attribute) {
    int value = 0;
    if (cudaDeviceGetAttribute(&value, attribute, device_id) != cudaSuccess) {
      (void)cudaGetLastError();
      return false;
    }
    return value != 0;
  };
  return query(cudaDevAttrManagedMemory) &&
         cuda_visible_grid_auto_uses_managed_memory(query(cudaDevAttrIntegrated),
                                                    query(cudaDevAttrConcurrentManagedAccess),
                                                    query(cudaDevAttrPageableMemoryAccessUsesHostPageTables),
                                                    query(cudaDevAttrDirectManagedMemAccessFromHost));
}

bool mode_uses_managed_prach_buffer(int device_id)
{
  const char* mode = std::getenv("OCUDU_UL_CUDA_VISIBLE_PRACH_BUFFER");
  if (mode == nullptr) {
    mode = phy_acceleration_cuda_visible_grid_mode("OCUDU_UL_CUDA_VISIBLE_GRID");
  }
  if (mode == nullptr) {
    return should_use_managed_prach_buffer_auto(device_id);
  }

  if (phy_acceleration_env_mode_is_managed(mode)) {
    return true;
  }
  if ((std::strcmp(mode, "pinned") == 0) || (std::strcmp(mode, "off") == 0) || (std::strcmp(mode, "disabled") == 0)) {
    return false;
  }
  return should_use_managed_prach_buffer_auto(device_id);
}
bool resolve_use_managed_prach_buffer(phy_acceleration_resource_grid_memory_mode memory_mode, int device_id)
{
  switch (memory_mode) {
    case phy_acceleration_resource_grid_memory_mode::managed:
      return true;
    case phy_acceleration_resource_grid_memory_mode::pinned:
      return false;
    case phy_acceleration_resource_grid_memory_mode::auto_select:
      return mode_uses_managed_prach_buffer(device_id);
  }
  return mode_uses_managed_prach_buffer(device_id);
}
#endif

} // namespace

std::unique_ptr<prach_buffer>
ocudu::create_phy_acceleration_prach_buffer_long(unsigned                                   max_nof_ports,
                                                 unsigned                                   max_nof_fd_occasions,
                                                 bool                                       enable_accelerated_buffer,
                                                 int                                        nvcuda_device_id,
                                                 phy_acceleration_resource_grid_memory_mode memory_mode)
{
#ifdef ENABLE_CUDA
  if (enable_accelerated_buffer && resolve_use_managed_prach_buffer(memory_mode, nvcuda_device_id)) {
    auto buffer = std::make_unique<cuda_visible_prach_buffer>(max_nof_ports,
                                                              1,
                                                              max_nof_fd_occasions,
                                                              prach_constants::LONG_SEQUENCE_MAX_NOF_SYMBOLS,
                                                              prach_constants::LONG_SEQUENCE_LENGTH,
                                                              nvcuda_device_id);
    if (buffer->is_valid()) {
      return buffer;
    }
  }
#else
  (void)enable_accelerated_buffer;
  (void)nvcuda_device_id;
  (void)memory_mode;
#endif

  return create_prach_buffer_long(max_nof_ports, max_nof_fd_occasions);
}

std::unique_ptr<prach_buffer>
ocudu::create_phy_acceleration_prach_buffer_short(unsigned                                   max_nof_ports,
                                                  unsigned                                   max_nof_td_occasions,
                                                  unsigned                                   max_nof_fd_occasions,
                                                  bool                                       enable_accelerated_buffer,
                                                  int                                        nvcuda_device_id,
                                                  phy_acceleration_resource_grid_memory_mode memory_mode)
{
#ifdef ENABLE_CUDA
  if (enable_accelerated_buffer && resolve_use_managed_prach_buffer(memory_mode, nvcuda_device_id)) {
    auto buffer = std::make_unique<cuda_visible_prach_buffer>(max_nof_ports,
                                                              max_nof_td_occasions,
                                                              max_nof_fd_occasions,
                                                              prach_constants::SHORT_SEQUENCE_MAX_NOF_SYMBOLS,
                                                              prach_constants::SHORT_SEQUENCE_LENGTH,
                                                              nvcuda_device_id);
    if (buffer->is_valid()) {
      return buffer;
    }
  }
#else
  (void)enable_accelerated_buffer;
  (void)nvcuda_device_id;
  (void)memory_mode;
#endif

  return create_prach_buffer_short(max_nof_ports, max_nof_td_occasions, max_nof_fd_occasions);
}
