# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

# Per-occasion latency of the Class-A PRACH dApp detector path; takes the packages to measure on the command line.
add_executable(prach_dapp_detector_benchmark prach_dapp_detector_benchmark.cpp)
target_include_directories(prach_dapp_detector_benchmark PRIVATE ${PROJECT_SOURCE_DIR}/lib)
target_link_libraries(prach_dapp_detector_benchmark
        ocudu_phy_dapp_adapters
        ocudu_dapp_runtime
        ocudu_prach_detector
        ocudu_upper_phy
        ocudu_phy_support
        ocudu_dft
        ocudulog)
if(CUDA_ACCEL_FOUND)
  target_link_libraries(prach_dapp_detector_benchmark CUDA::cudart)
  target_compile_definitions(prach_dapp_detector_benchmark PRIVATE ENABLE_CUDA)
endif()
if(OCUDU_DAPP_PRACH_PROFILE)
  target_compile_definitions(prach_dapp_detector_benchmark PRIVATE OCUDU_DAPP_PRACH_PROFILE)
endif()

# Per-reception latency of the Class-A PUCCH dApp detector path against OCUDU's PUCCH processor; takes the packages to
# measure on the command line.
add_executable(pucch_dapp_detector_benchmark pucch_dapp_detector_benchmark.cpp)
target_link_libraries(pucch_dapp_detector_benchmark
        ocudu_phy_dapp_adapters
        ocudu_dapp_runtime
        ocudu_phy_support
        ocudu_channel_equalizer
        ocudu_transform_precoding
        ocudu_short_block
        ocudu_dft
        ocudulog)
if(CUDA_ACCEL_FOUND)
  target_link_libraries(pucch_dapp_detector_benchmark CUDA::cudart)
  target_compile_definitions(pucch_dapp_detector_benchmark PRIVATE ENABLE_CUDA)
endif()
