# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

set_directory_properties(PROPERTIES LABELS "phy")

if(CUDA_ACCEL_FOUND)
    add_executable(ofdm_demodulator_cuda_benchmark ofdm_demodulator_cuda_benchmark.cpp)
    target_link_libraries(ofdm_demodulator_cuda_benchmark
            ocudu_lower_phy_modulation
            ocudu_phy_support
            ocudu_dft
            ocuduvec
            ocudulog
            ${CUDA_ACCEL_LIBRARIES}
            CUDA::cudart)
endif()

if(CUDA_ACCEL_FOUND)
    add_executable(ofdm_modulator_cuda_benchmark ofdm_modulator_cuda_benchmark.cpp)
    target_include_directories(ofdm_modulator_cuda_benchmark PRIVATE
            ${PROJECT_SOURCE_DIR}/lib/phy/lower/processors/downlink/pdxch)
    target_link_libraries(ofdm_modulator_cuda_benchmark
            ocudu_lower_phy_pdxch_processor
            ocudu_lower_phy_modulation
            ocudu_phy_support
            ocudu_ran
            ocudulog
            CUDA::cudart)

    add_executable(ofdm_prach_demodulator_cuda_benchmark ofdm_prach_demodulator_cuda_benchmark.cpp)
    target_include_directories(ofdm_prach_demodulator_cuda_benchmark PRIVATE ${PROJECT_SOURCE_DIR}/lib/phy/upper)
    target_link_libraries(ofdm_prach_demodulator_cuda_benchmark
            ocudu_lower_phy_modulation
            ocudu_upper_phy
            ocudulog
            CUDA::cudart)
endif()
