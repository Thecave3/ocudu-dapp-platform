# SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.


set_directory_properties(PROPERTIES LABELS "phy;tsan;NO_MEMCHECK")

add_executable(pxsch_bler_test pxsch_bler_test.cpp)

set(PXSCH_BLER_TEST_LIBRARIES ocudu_ran
        ocudu_upper_phy
        ocudu_upper_phy_support
        ocudu_channel_precoder
        ocudulog
        ocuduvec)

if (ENABLE_PDSCH_HWACC AND ENABLE_PUSCH_HWACC)
    set_source_files_properties(pxsch_bler_test.cpp pxsch_bler_test_factories.cpp PROPERTIES COMPILE_DEFINITIONS "HWACC_PDSCH_ENABLED; HWACC_PUSCH_ENABLED")
    list(APPEND PXSCH_BLER_TEST_LIBRARIES ocudu_hal_pusch
            ocudu_hal_pdsch
            ocudu_hal_bbdev)
endif (ENABLE_PDSCH_HWACC AND ENABLE_PUSCH_HWACC)

add_library(ocudu_pxsch_bler_test_helpers STATIC
        pxsch_bler_test_channel_emulator.cpp
        pxsch_bler_test_factories.cpp
        pxsch_bler_test_parse.cpp)
target_link_libraries(ocudu_pxsch_bler_test_helpers ${PXSCH_BLER_TEST_LIBRARIES})

target_link_libraries(pxsch_bler_test ocudu_pxsch_bler_test_helpers)
add_test(pxsch_bler_test pxsch_bler_test -R 10)
# BLER test - single codeblock (1 RB), 32 repetitions.
add_test(pxsch_bler_test_1CBs_32reps pxsch_bler_test -m 0 -R 10 -V [0,2,3,1,0,2,3,1,0,2,3,1,0,2,3,1,0,2,3,1,0,2,3,1,0,2,3,1,0,2,3,1] -B 1)
# BLER test - many codeblocks, one thread.
add_test(pxsch_bler_test_manyCBs_4rep pxsch_bler_test -m 28 -R 10 -V [0,2,3,1] -j 1)
# BLER test - 1024QAM
add_test(pxsch_bler_test_1024QAM pxsch_bler_test -M qam1024 -m 25 -R 10 -V [0,2,3,1] -j 1)
# BLER test - TDLA with Doppler and medium MIMO correlation.
add_test(pxsch_bler_test_tdla_doppler pxsch_bler_test -C TDLA -F rayleigh --doppler-hz 10 --mimo-correlation medium -R 10)
# BLER test - two layers on four receive ports, host receiver and CUDA receiver (-T gpu).
add_test(pxsch_bler_test_2layers pxsch_bler_test -L 2 -P 4 -R 10)
if (CUDA_ACCEL_FOUND)
  add_test(pxsch_bler_test_gpu_2layers pxsch_bler_test -L 2 -P 4 -T gpu -R 10)
endif ()

add_executable(pxsch_chain_test pxsch_chain_test.cpp)
target_link_libraries(pxsch_chain_test
        ocudu_ran
        ocudu_channel_processors
        ocudulog
        ocuduvec
        gtest
        gtest_main
)
gtest_discover_tests(pxsch_chain_test)

add_executable(pusch_gpu_cpu_comparison_test pusch_gpu_cpu_comparison_test.cpp)
target_link_libraries(pusch_gpu_cpu_comparison_test ocudu_pxsch_bler_test_helpers)
if (CUDA_ACCEL_FOUND)
    target_compile_definitions(pusch_gpu_cpu_comparison_test PRIVATE ENABLE_CUDA)
endif ()
add_test(pusch_gpu_cpu_comparison_test pusch_gpu_cpu_comparison_test -R 10)
add_test(pusch_gpu_cpu_cfo_interpolation_test pusch_gpu_cpu_comparison_test -L -P 27 -R 10 -S 30 -N 1)
add_test(pusch_gpu_cpu_sync_sinr_test pusch_gpu_cpu_comparison_test -L -H -P 27 -R 10 -S 30 -N 1)
# Resident GPU DM-RS SINR against the host channel estimator, with and without the DM-RS power boost.
add_test(pusch_gpu_cpu_estimator_sinr_test pusch_gpu_cpu_comparison_test -C -F TDLA -P 52 -R 10 -S 10,25 -N 1,2,4,8)
add_test(pusch_gpu_cpu_estimator_sinr_no_boost_test
         pusch_gpu_cpu_comparison_test -C -D 1 -P 52 -R 10 -S 10,25 -N 1,2,4,8)
# The same for two layers on 2, 4 and 8 receive ports.
add_test(pusch_gpu_cpu_estimator_sinr_2layers_test
         pusch_gpu_cpu_comparison_test -C -l 2 -F TDLA -P 52 -R 10 -S 10,25 -N 2,4,8)
# Nothing received: the GPU must not report a SINR it did not measure, nor a decoded transport block.
add_test(pusch_gpu_empty_grid_sinr_test pusch_gpu_cpu_comparison_test -Z -P 52 -R 5 -S 10 -N 1,2)
# Post-equalization SINR and BLER of the GPU within the tolerance of the CPU's: one layer on 8 receive ports, and two
# layers on 4 and 8 receive ports. Two layers on two ports are left to the pipeline, sweep and MIMO parity tests: with
# random phases some 2x2 channels are close to singular, and the mean SINR of ten such trials varies by more than the
# tolerance on both paths.
add_test(pusch_gpu_cpu_comparison_8ports_test pusch_gpu_cpu_comparison_test -T -N 8 -P 25,52 -R 10 -S 10,20)
add_test(pusch_gpu_cpu_comparison_2layers_test pusch_gpu_cpu_comparison_test -T -l 2 -N 4,8 -P 25,52 -R 10 -S 10,20)
set_tests_properties(pusch_gpu_cpu_estimator_sinr_test pusch_gpu_cpu_estimator_sinr_no_boost_test
                     pusch_gpu_cpu_estimator_sinr_2layers_test pusch_gpu_empty_grid_sinr_test
                     pusch_gpu_cpu_comparison_8ports_test pusch_gpu_cpu_comparison_2layers_test
                     PROPERTIES SKIP_RETURN_CODE 77)

add_executable(pdsch_gpu_e2e_test pdsch_gpu_e2e_test.cpp)
target_link_libraries(pdsch_gpu_e2e_test
        ocudu_upper_phy
        ocudu_ran
        ocudu_channel_processors
        ocudu_phy_support
        ocudu_upper_phy_support
        ocudu_channel_precoder
        ocudulog
        ocuduvec
        gtest
        gtest_main
)
add_test(pdsch_gpu_e2e_test pdsch_gpu_e2e_test)
if(CUDA_ACCEL_FOUND)
  target_include_directories(pdsch_gpu_e2e_test PRIVATE
          ${CMAKE_SOURCE_DIR}/lib/phy/upper
          ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc)
  target_link_libraries(pdsch_gpu_e2e_test ocudu_ldpc_cuda ocudu_ofh_compression CUDA::cudart CUDA::cuda_driver)
  target_compile_definitions(pdsch_gpu_e2e_test PRIVATE ENABLE_CUDA)
  # Device-grid PDSCH mapping, identity and codebook precoding. Discrete GPUs enable the device mapper only on request
  # (OCUDU_PDSCH_DIRECT_DEVICE_GRID, or a block processor created for device grid mapping), so these run in a process
  # of their own with the variable set.
  add_test(NAME pdsch_gpu_device_grid_precoding_test
           COMMAND pdsch_gpu_e2e_test --gtest_filter=Layers/PdschGpuDeviceGridWriter.*:PdschGpuDeviceGridWriterPmi*)
  set_tests_properties(pdsch_gpu_device_grid_precoding_test PROPERTIES ENVIRONMENT OCUDU_PDSCH_DIRECT_DEVICE_GRID=1)
  # Codebook precoding through captured CUDA graphs: a transmission with a new PMI must not replay another's graph.
  add_test(NAME pdsch_gpu_pmi_cuda_graph_test
           COMMAND pdsch_gpu_e2e_test --gtest_filter=PdschGpuDeviceGridWriterPmi.ReusedProcessorAppliesEachTransmissionPrecoding)
  set_tests_properties(pdsch_gpu_pmi_cuda_graph_test
                       PROPERTIES ENVIRONMENT "OCUDU_PDSCH_CUDA_GRAPHS=1;OCUDU_PDSCH_DIRECT_DEVICE_GRID=1")
  add_test(NAME pdsch_gpu_issue_1_regression
           COMMAND pdsch_gpu_e2e_test --gtest_filter=PdschGpuIssueProfile.*)
  set_tests_properties(pdsch_gpu_issue_1_regression PROPERTIES LABELS "cuda;pdsch;regression" TIMEOUT 120)
endif()

add_executable(pdsch_gpu_latency_benchmark pdsch_gpu_latency_benchmark.cpp)
target_link_libraries(pdsch_gpu_latency_benchmark
        ocudu_ran
        ocudu_channel_processors
        ocudu_phy_support
        ocudu_upper_phy_support
        ocudu_channel_precoder
        ocudulog
        ocuduvec
)
if(CUDA_ACCEL_FOUND)
  target_include_directories(pdsch_gpu_latency_benchmark PRIVATE
          ${CMAKE_SOURCE_DIR}/lib/phy/upper
          ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc)
  target_link_libraries(pdsch_gpu_latency_benchmark ocudu_ldpc_cuda ocudu_cuda_grid_snapshot CUDA::cudart)
  target_compile_definitions(pdsch_gpu_latency_benchmark PRIVATE ENABLE_CUDA)
endif()

add_executable(pusch_gpu_cpu_result_parity_test pusch_gpu_cpu_result_parity_test.cpp)
target_link_libraries(pusch_gpu_cpu_result_parity_test ocudu_pxsch_bler_test_helpers)
add_test(pusch_gpu_cpu_result_parity_test pusch_gpu_cpu_result_parity_test)

add_executable(pusch_64qam_stress_test pusch_64qam_stress_test.cpp)
target_link_libraries(pusch_64qam_stress_test ocudu_pxsch_bler_test_helpers)
if(CUDA_ACCEL_FOUND)
  target_compile_definitions(pusch_64qam_stress_test PRIVATE ENABLE_CUDA)
  # Add include paths to access internal headers for timing profiling
  target_include_directories(pusch_64qam_stress_test PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc
  )
endif()
add_test(pusch_64qam_stress_test pusch_64qam_stress_test)


add_executable(pusch_e2e_pipeline_test pusch_e2e_pipeline_test.cpp)
target_link_libraries(pusch_e2e_pipeline_test ocudu_pxsch_bler_test_helpers)
# The pooled PUSCH processor test helper includes the library headers from the source root.
target_include_directories(pusch_e2e_pipeline_test PRIVATE ${CMAKE_SOURCE_DIR})
if(CUDA_ACCEL_FOUND)
  target_compile_definitions(pusch_e2e_pipeline_test PRIVATE ENABLE_CUDA)
  target_sources(pusch_e2e_pipeline_test PRIVATE pusch_test_pilot_admission_trace.cpp)
  target_link_options(pusch_e2e_pipeline_test PRIVATE -Wl,--wrap=pusch_e2e_validate_pilot_metrics)
  target_include_directories(pusch_e2e_pipeline_test PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc
  )
  target_link_libraries(pusch_e2e_pipeline_test ocudu_ldpc_cuda CUDA::cudart CUDA::cuda_driver)
  if(TARGET ocudu_dapp_app_service AND TARGET ocudu-dapp-preflight)
    # Test-only receipt/query diagnostics. Internal C++ symbols are pinned to
    # this host build; an ABI name drift fails the link, never changes dispatch.
    target_sources(pusch_e2e_pipeline_test PRIVATE dapp/pusch_test_receiver_retirement_trace.cpp dapp/pusch_test_receiver_capture.cpp)
    target_link_options(pusch_e2e_pipeline_test PRIVATE
      -Wl,--wrap=cudaStreamQuery
      -Wl,--wrap=_ZN5ocudu4dapp17native_hook_point24invoke_receiver_deferredEjRK28ocudu_dapp_receiver_input_v1R29ocudu_dapp_receiver_output_v1RNS0_22native_receiver_ticketERSt10shared_ptrINS0_13native_workerEE
      -Wl,--wrap=scrambler_descramble_llr_half_inplace
      -Wl,--wrap=rate_matcher_deinterleave_and_dematch_batch_half
      -Wl,--wrap=ldpc_decoder_decode_batch_half_from_rate_matched
      -Wl,--wrap=_ZN5ocudu4dapp13native_worker16inspect_receiverERKNS0_22native_receiver_ticketER40ocudu_dapp_receiver_completion_result_v1
      -Wl,--wrap=_ZN5ocudu4dapp13native_worker16release_receiverERKNS0_22native_receiver_ticketE)
    target_link_libraries(pusch_e2e_pipeline_test ocudu_dapp_app_service ocudu_phy_dapp_adapters)
    target_compile_definitions(pusch_e2e_pipeline_test PRIVATE
      OCUDU_PUSCH_TEST_DAPP
      OCUDU_DAPP_PREFLIGHT_HELPER="$<TARGET_FILE:ocudu-dapp-preflight>")
    add_dependencies(pusch_e2e_pipeline_test ocudu-dapp-preflight)
  endif()
endif()
add_test(pusch_e2e_pipeline_test pusch_e2e_pipeline_test)
add_test(pusch_e2e_pipeline_1layer_2ports_test pusch_e2e_pipeline_test --layers 1 --ports 2)
add_test(pusch_e2e_pipeline_1layer_8ports_test pusch_e2e_pipeline_test --layers 1 --ports 8)
add_test(pusch_e2e_pipeline_2layers_2ports_test
         pusch_e2e_pipeline_test --layers 2 --ports 2 --sinr 23 --fading-distribution butler)
add_test(pusch_e2e_pipeline_2layers_4ports_test
         pusch_e2e_pipeline_test --layers 2 --ports 4 --sinr 23 --fading-distribution butler)
add_test(pusch_e2e_pipeline_2layers_8ports_test
         pusch_e2e_pipeline_test --layers 2 --ports 8 --sinr 23 --fading-distribution butler)
# Two layers share the transmit power: their runs are 3 dB above the single-layer 20 dB, on the orthogonal (butler)
# channel, so that no transport block is near the decoding threshold. With random phases some trials of two layers are
# close to singular, and a transport block on the threshold can decode on one path only. Two layers with other DM-RS:
# one type 1 symbol, and type 2 (two and four symbols).
add_test(pusch_e2e_pipeline_2layers_4ports_dmrs1sym_test
         pusch_e2e_pipeline_test --layers 2 --ports 4 --sinr 23 --fading-distribution butler --dmrs-symbols 2)
add_test(pusch_e2e_pipeline_2layers_4ports_dmrs_type2_test
         pusch_e2e_pipeline_test --layers 2 --ports 4 --sinr 23 --fading-distribution butler --dmrs-type type2)
# Every CSI metric of the CPU reported by the GPU and within tolerance, with a timing offset and a CFO (DM-RS type 1).
add_test(pusch_e2e_pipeline_csi_1layer_2ports_test
         pusch_e2e_pipeline_test --layers 1 --ports 2 --ta-offset 0.5 --cfo-std 200 --check-csi)
add_test(pusch_e2e_pipeline_csi_2layers_4ports_test
         pusch_e2e_pipeline_test --layers 2 --ports 4 --sinr 23 --fading-distribution butler
                                 --ta-offset 0.5 --cfo-std 200
                                 --check-csi)
add_test(pusch_e2e_pipeline_csi_2layers_8ports_test
         pusch_e2e_pipeline_test --layers 2 --ports 8 --sinr 23 --fading-distribution butler
                                 --ta-offset 0.5 --cfo-std 200
                                 --check-csi)
add_test(pusch_e2e_pipeline_2layers_8ports_dmrs_type2_4sym_test
         pusch_e2e_pipeline_test --layers 2 --ports 8 --sinr 23 --fading-distribution butler --dmrs-type type2
                                 --dmrs-symbols 2,5,8,11)

if(CUDA_ACCEL_FOUND)
  add_executable(pusch_resident_dematch_scramble_test pusch_resident_dematch_scramble_test.cpp)
  target_include_directories(pusch_resident_dematch_scramble_test PRIVATE
    ${CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES}
    ${CUDA_ACCEL_INCLUDE_DIRS}
  )
  target_link_libraries(pusch_resident_dematch_scramble_test ocudu_ldpc_cuda CUDA::cudart)
  target_compile_definitions(pusch_resident_dematch_scramble_test PRIVATE ENABLE_CUDA)
  add_test(pusch_resident_dematch_scramble_test pusch_resident_dematch_scramble_test)
endif()

add_executable(pusch_mimo_eq_parity_test pusch_mimo_eq_parity_test.cpp)
target_link_libraries(pusch_mimo_eq_parity_test
  ocudu_pxsch_bler_test_helpers
  ocudu_channel_processors
  ocudu_phy_support
  ocudu_upper_phy_support
  ocudu_channel_precoder
  ocudu_channel_equalizer
  ocudu_dft
  ocudulog
  ocuduvec
)
if(CUDA_ACCEL_FOUND)
  target_compile_definitions(pusch_mimo_eq_parity_test PRIVATE ENABLE_CUDA)
  target_include_directories(pusch_mimo_eq_parity_test PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc
    ${CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES}
    ${CUDA_ACCEL_INCLUDE_DIRS}
  )
  target_link_libraries(pusch_mimo_eq_parity_test ocudu_ldpc_cuda CUDA::cudart)
  # CPU and CUDA MIMO channel estimates, equalized symbols and noise of a two-layer PUSCH.
  add_test(pusch_mimo_eq_parity_2layers_2ports_test pusch_mimo_eq_parity_test --layers 2 --ports 2)
  add_test(pusch_mimo_eq_parity_2layers_4ports_test pusch_mimo_eq_parity_test --layers 2 --ports 4)
  add_test(pusch_mimo_eq_parity_2layers_8ports_test pusch_mimo_eq_parity_test --layers 2 --ports 8)
  # One, three and four DM-RS symbols (type 1). Type 2 is not compared here: the host estimator has an error floor
  # with two layers of type 2 DM-RS (about ten times the noise at this test's 45 dB SINR) that the CUDA one has not.
  add_test(pusch_mimo_eq_parity_2layers_2ports_dmrs1sym_test
           pusch_mimo_eq_parity_test --layers 2 --ports 2 --dmrs-symbols 2)
  add_test(pusch_mimo_eq_parity_2layers_4ports_dmrs3sym_test
           pusch_mimo_eq_parity_test --layers 2 --ports 4 --dmrs-symbols 2,7,11)
  add_test(pusch_mimo_eq_parity_2layers_8ports_dmrs4sym_test
           pusch_mimo_eq_parity_test --layers 2 --ports 8 --dmrs-symbols 2,5,8,11)
endif()

add_executable(pusch_e2e_correctness_sweep pusch_e2e_correctness_sweep.cpp)
target_link_libraries(pusch_e2e_correctness_sweep ocudu_pxsch_bler_test_helpers)
target_include_directories(pusch_e2e_correctness_sweep PRIVATE
  ${CMAKE_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc
)
if(CUDA_ACCEL_FOUND)
  target_compile_definitions(pusch_e2e_correctness_sweep PRIVATE ENABLE_CUDA)
  target_include_directories(pusch_e2e_correctness_sweep PRIVATE
    ${CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES}
    ${CUDA_ACCEL_INCLUDE_DIRS}
  )
endif()
add_test(pusch_e2e_correctness_sweep pusch_e2e_correctness_sweep)
# Two layers share the transmit power: their sweeps run 3 dB above the single-layer correctness points, so that every
# trial decodes on both paths. Two layers on two ports need a channel that can separate them on every trial: the
# orthogonal (butler) channel. With random phases a 2x2 channel is close to singular in some trials, and both the CPU
# and the GPU fail to decode those.
add_test(pusch_e2e_correctness_sweep_2layers_2ports
         pusch_e2e_correctness_sweep --layers 2 --ports 2 --fading butler --sinr-offset 3)
add_test(pusch_e2e_correctness_sweep_2layers_4ports pusch_e2e_correctness_sweep --layers 2 --ports 4 --sinr-offset 3)
add_test(pusch_e2e_correctness_sweep_2layers_8ports pusch_e2e_correctness_sweep --layers 2 --ports 8 --sinr-offset 3)
# Two layers with 1 to 4 DM-RS symbols (--dmrs-matrix), type 1 on 8 ports and type 2 on 4 ports.
add_test(pusch_e2e_correctness_sweep_2layers_8ports_dmrs_matrix
         pusch_e2e_correctness_sweep --layers 2 --ports 8 --dmrs-matrix --sinr-offset 3)
add_test(pusch_e2e_correctness_sweep_2layers_4ports_dmrs_type2_matrix
         pusch_e2e_correctness_sweep --layers 2 --ports 4 --dmrs-type type2 --dmrs-matrix --sinr-offset 3)
add_test(pusch_e2e_correctness_sweep_1layer_2ports pusch_e2e_correctness_sweep --layers 1 --ports 2)
add_test(pusch_e2e_correctness_sweep_1layer_8ports pusch_e2e_correctness_sweep --layers 1 --ports 8)

add_executable(pusch_e2e_sensitivity_sweep pusch_e2e_sensitivity_sweep.cpp)
target_link_libraries(pusch_e2e_sensitivity_sweep ocudu_pxsch_bler_test_helpers)
target_include_directories(pusch_e2e_sensitivity_sweep PRIVATE
  ${CMAKE_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/lib/phy/upper/channel_coding/ldpc
)
if(CUDA_ACCEL_FOUND)
  target_compile_definitions(pusch_e2e_sensitivity_sweep PRIVATE ENABLE_CUDA)
  target_include_directories(pusch_e2e_sensitivity_sweep PRIVATE
    ${CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES}
    ${CUDA_ACCEL_INCLUDE_DIRS}
  )
endif()
# The built-in default sweep covers 8 PRB/MCS configs up to 273PRB and takes hours: run a reduced set in CI and
# leave the full sweep for manual invocation. See --help for the knobs.
add_test(NAME pusch_e2e_sensitivity_sweep
         COMMAND pusch_e2e_sensitivity_sweep --nof_prb 25 --mcs_index 11,27 --nof_frames 20)
set_tests_properties(pusch_e2e_sensitivity_sweep PROPERTIES TIMEOUT 600)
# Two layers on 4 and 8 receive ports. The orthogonal channel gives a steep BLER curve: with random phases the
# two-layer curve has a long tail that the coarse scan of the sweep can stop short of.
add_test(NAME pusch_e2e_sensitivity_sweep_2layers_4ports
         COMMAND pusch_e2e_sensitivity_sweep --layers 2 --ports 4 --fading butler --nof_prb 52 --mcs_index 11,20
                 --nof_frames 100)
add_test(NAME pusch_e2e_sensitivity_sweep_2layers_8ports
         COMMAND pusch_e2e_sensitivity_sweep --layers 2 --ports 8 --fading butler --nof_prb 52 --mcs_index 11,20
                 --nof_frames 100)
set_tests_properties(pusch_e2e_sensitivity_sweep_2layers_4ports pusch_e2e_sensitivity_sweep_2layers_8ports
                     PROPERTIES TIMEOUT 600)

# GPU tests must not run concurrently with each other. The CUDA runtime rejects allocations with
# cudaErrorDevicesUnavailable while several exclusive device contexts are active, which surfaces as intermittent ctest
# failures that look like defects in the accelerated code. The shared lock lets ctest keep running the rest of the suite
# in parallel while serialising the tests that drive the GPU.
if (CUDA_ACCEL_FOUND)
    set_tests_properties(
            pusch_gpu_cpu_comparison_test
            pusch_gpu_cpu_cfo_interpolation_test
            pusch_gpu_cpu_sync_sinr_test
            pusch_gpu_cpu_estimator_sinr_test
            pusch_gpu_cpu_estimator_sinr_no_boost_test
            pusch_gpu_empty_grid_sinr_test
            pdsch_gpu_e2e_test
            pdsch_gpu_device_grid_precoding_test
            pdsch_gpu_pmi_cuda_graph_test
            pdsch_gpu_issue_1_regression
            pusch_gpu_cpu_result_parity_test
            pusch_64qam_stress_test
            pusch_e2e_pipeline_test
            pusch_e2e_pipeline_1layer_2ports_test
            pusch_e2e_pipeline_1layer_8ports_test
            pusch_e2e_pipeline_2layers_2ports_test
            pusch_e2e_pipeline_2layers_4ports_test
            pusch_e2e_pipeline_2layers_8ports_test
            pusch_e2e_pipeline_2layers_4ports_dmrs1sym_test
            pusch_e2e_pipeline_2layers_4ports_dmrs_type2_test
            pusch_e2e_pipeline_2layers_8ports_dmrs_type2_4sym_test
            pusch_e2e_pipeline_csi_1layer_2ports_test
            pusch_e2e_pipeline_csi_2layers_4ports_test
            pusch_e2e_pipeline_csi_2layers_8ports_test
            pusch_gpu_cpu_estimator_sinr_2layers_test
            pusch_resident_dematch_scramble_test
            pusch_e2e_correctness_sweep
            pusch_e2e_correctness_sweep_2layers_2ports
            pusch_e2e_correctness_sweep_2layers_4ports
            pusch_e2e_correctness_sweep_2layers_8ports
            pusch_e2e_correctness_sweep_2layers_8ports_dmrs_matrix
            pusch_e2e_correctness_sweep_2layers_4ports_dmrs_type2_matrix
            pusch_e2e_correctness_sweep_1layer_2ports
            pusch_e2e_correctness_sweep_1layer_8ports
            pusch_gpu_cpu_comparison_8ports_test
            pusch_gpu_cpu_comparison_2layers_test
            pusch_mimo_eq_parity_2layers_2ports_test
            pusch_mimo_eq_parity_2layers_4ports_test
            pusch_mimo_eq_parity_2layers_8ports_test
            pusch_mimo_eq_parity_2layers_2ports_dmrs1sym_test
            pusch_mimo_eq_parity_2layers_4ports_dmrs3sym_test
            pusch_mimo_eq_parity_2layers_8ports_dmrs4sym_test
            pusch_e2e_sensitivity_sweep
            pusch_e2e_sensitivity_sweep_2layers_4ports
            pusch_e2e_sensitivity_sweep_2layers_8ports
            pxsch_bler_test_gpu_2layers
            PROPERTIES RESOURCE_LOCK ocudu_cuda_device)
endif ()
