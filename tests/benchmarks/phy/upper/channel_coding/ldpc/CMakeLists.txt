# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.


add_executable(ldpc_encoder_benchmark ldpc_encoder_benchmark.cpp)
target_link_libraries(ldpc_encoder_benchmark ocudu_channel_coding ocudulog)
add_test(ldpc_encoder_benchmark ldpc_encoder_benchmark -s -R 1 -T generic)

add_executable(ldpc_decoder_benchmark ldpc_decoder_benchmark.cpp)
target_link_libraries(ldpc_decoder_benchmark ocudu_channel_coding ocudulog)
add_test(ldpc_decoder_benchmark ldpc_decoder_benchmark -s -R 1 -I 2 -T generic)
add_test(ldpc_decoder_benchmark_crc ldpc_decoder_benchmark -s -R 1 -I 2 -C -T generic)

if (CUDA_ACCEL_FOUND)
    add_executable(pusch_resident_decode_gpu_benchmark pusch_resident_decode_gpu_benchmark.cpp)
    target_include_directories(pusch_resident_decode_gpu_benchmark PRIVATE
            ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc/cuda)
    target_link_libraries(pusch_resident_decode_gpu_benchmark
            ocudu_channel_coding
            ocudu_ldpc_cuda
            ocudu_sequence_generators
            ocudu_ran
            ocudulog
            CUDA::cudart)
endif ()
