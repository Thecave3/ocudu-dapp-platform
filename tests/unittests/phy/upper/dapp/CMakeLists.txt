# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

# Tests of the upper-PHY dApp adapters, built with the dApp platform only.

add_executable(dapp_resource_grid_tensor_adapter_test dapp_resource_grid_tensor_adapter_test.cpp)
target_link_libraries(dapp_resource_grid_tensor_adapter_test
        ocudu_phy_dapp_adapters
        ocudu_dapp_runtime
        ocudu_phy_support
        ocudulog
        GTest::gtest
        GTest::gtest_main)
if(ENABLE_CUDA)
  # The adapter enqueues cudaStreamWaitEvent on the owned-snapshot event, so
  # the fixtures must supply real CUDA objects in accelerated builds.
  target_link_libraries(dapp_resource_grid_tensor_adapter_test ocudu_upper_phy CUDA::cudart)
  target_include_directories(dapp_resource_grid_tensor_adapter_test PRIVATE ${PROJECT_SOURCE_DIR}/lib/phy/upper)
  target_compile_definitions(dapp_resource_grid_tensor_adapter_test PRIVATE ENABLE_CUDA)
endif()
gtest_discover_tests(dapp_resource_grid_tensor_adapter_test)

add_executable(dapp_hook_provider_test
        dapp_channel_estimator_test.cpp
        dapp_demodulator_test.cpp
        dapp_data_router_test.cpp
        dapp_hook_provider_test.cpp
        dapp_prach_detector_test.cpp
        dapp_process_target_test.cpp
        dapp_pucch_detector_test.cpp
        dapp_srs_channel_estimator_test.cpp)
if(ENABLE_E3)
  target_sources(dapp_hook_provider_test PRIVATE dapp_portable_e3_target_test.cpp)
endif()
if(CUDA_ACCEL_FOUND)
  # The PRACH, PUCCH, and SRS adapter tests exchange device tensors or fall back to CUDA estimators.
  target_link_libraries(dapp_hook_provider_test CUDA::cudart)
  set_source_files_properties(dapp_prach_detector_test.cpp dapp_pucch_detector_test.cpp dapp_srs_channel_estimator_test.cpp
          PROPERTIES COMPILE_DEFINITIONS ENABLE_CUDA)
endif()
target_link_libraries(dapp_hook_provider_test
        ocudu_phy_dapp_adapters
        ocudu_phy_support
        ocudu_srs_estimator
        ocudu_channel_equalizer
        ocudu_transform_precoding
        ocudu_short_block
        ocudu_dft
        ocudu_support
        ocudulog
        GTest::gtest
        GTest::gtest_main)
gtest_discover_tests(dapp_hook_provider_test PROPERTIES LABELS "tsan")

# End-to-end parity of an SRS channel-estimator dApp with the host estimator (skipped unless
# OCUDU_DAPP_SRS_REFERENCE_MODULE names a module, e.g. the SDK's ref_srs_channel_estimator_cpu.so).
add_executable(srs_dapp_reference_parity_test srs_dapp_reference_parity_test.cpp)
target_link_libraries(srs_dapp_reference_parity_test
        ocudu_phy_dapp_adapters
        ocudu_dapp_runtime
        ocudu_srs_estimator
        ocudu_phy_support
        ocudu_sequence_generators
        ocudu_dft
        ocudulog
        GTest::gtest
        GTest::gtest_main)
if(CUDA_ACCEL_FOUND)
  target_link_libraries(srs_dapp_reference_parity_test ocudu_upper_phy)
  target_compile_definitions(srs_dapp_reference_parity_test PRIVATE ENABLE_CUDA)
endif()
gtest_discover_tests(srs_dapp_reference_parity_test PROPERTIES RESOURCE_LOCK ocudu_cuda_device)

# End-to-end parity of a PRACH detector dApp served through the adapter with the module itself (skipped unless
# OCUDU_DAPP_PRACH_VECTORS and OCUDU_DAPP_PRACH_REFERENCE_MODULE or OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE are set).
add_executable(prach_dapp_reference_parity_test prach_dapp_reference_parity_test.cpp)
target_link_libraries(prach_dapp_reference_parity_test
        ocudu_phy_dapp_adapters
        ocudu_dapp_runtime
        ocudu_phy_support
        ocudu_dft
        ocudulog
        GTest::gtest
        GTest::gtest_main)
if(CUDA_ACCEL_FOUND)
  target_link_libraries(prach_dapp_reference_parity_test ocudu_upper_phy CUDA::cudart)
  target_compile_definitions(prach_dapp_reference_parity_test PRIVATE ENABLE_CUDA)
endif()
gtest_discover_tests(prach_dapp_reference_parity_test PROPERTIES RESOURCE_LOCK ocudu_cuda_device)

# Parity of a PUCCH detector dApp that reproduces OCUDU's receiver, served through the adapter, with OCUDU's PUCCH
# processor (skipped unless the module named by OCUDU_DAPP_PUCCH_REFERENCE_MODULE or
# OCUDU_DAPP_PUCCH_REFERENCE_CUDA_MODULE, or found at its default path, exists).
add_executable(pucch_dapp_reference_parity_test pucch_dapp_reference_parity_test.cpp)
target_link_libraries(pucch_dapp_reference_parity_test
        ocudu_phy_dapp_adapters
        ocudu_dapp_runtime
        ocudu_phy_support
        ocudu_channel_equalizer
        ocudu_transform_precoding
        ocudu_short_block
        ocudu_dft
        ocudulog
        GTest::gtest
        GTest::gtest_main)
if(CUDA_ACCEL_FOUND)
  target_link_libraries(pucch_dapp_reference_parity_test CUDA::cudart)
  target_compile_definitions(pucch_dapp_reference_parity_test PRIVATE ENABLE_CUDA)
endif()
gtest_discover_tests(pucch_dapp_reference_parity_test PROPERTIES RESOURCE_LOCK ocudu_cuda_device)

# Golden vectors for SRS channel-estimator dApps (the SDK's reference parity tests read them).
add_executable(srs_dapp_channel_estimator_vectors srs_dapp_channel_estimator_vectors.cpp)
target_link_libraries(srs_dapp_channel_estimator_vectors
        ocudu_phy_dapp_adapters
        ocudu_srs_estimator
        ocudu_phy_support
        ocudu_sequence_generators
        ocudu_dft
        ocudulog)

add_executable(srs_diagnostic_decorator_test srs_diagnostic_decorator_test.cpp)
target_include_directories(srs_diagnostic_decorator_test PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(srs_diagnostic_decorator_test
        ocudu_upper_phy
        ocudu_srs_estimator
        ocudu_phy_support
        ocudu_sequence_generators
        ocudu_dft
        ocudulog
        GTest::gtest
        GTest::gtest_main)
gtest_discover_tests(srs_diagnostic_decorator_test)

add_executable(pusch_resident_admission_test pusch_resident_admission_test.cpp)
target_link_libraries(pusch_resident_admission_test ocudulog GTest::gtest GTest::gtest_main)
gtest_discover_tests(pusch_resident_admission_test)

add_executable(pusch_inline_replacement_test pusch_inline_replacement_test.cpp)
target_include_directories(pusch_inline_replacement_test PRIVATE ${PROJECT_SOURCE_DIR}/lib/phy/upper/dapp)
target_link_libraries(pusch_inline_replacement_test PRIVATE ocudu_support GTest::gtest GTest::gtest_main)
gtest_discover_tests(pusch_inline_replacement_test)

if(CUDA_ACCEL_FOUND)
  add_executable(pusch_resident_dapp_adapter_test pusch_resident_dapp_adapter_test.cpp)
  target_include_directories(pusch_resident_dapp_adapter_test PRIVATE ${PROJECT_SOURCE_DIR}/lib/phy/upper/dapp)
  target_link_libraries(pusch_resident_dapp_adapter_test
          ocudu_dapp_app_service
          ocudu_phy_dapp_adapters
          ocudu_channel_equalizer
          ocudu_dft
          ocudu_transform_precoding
          ocudu_pusch_demodulator
          ocudu_sequence_generators
          CUDA::cudart
          GTest::gtest
          GTest::gtest_main)
  target_compile_definitions(pusch_resident_dapp_adapter_test PRIVATE ENABLE_CUDA)
  add_dependencies(pusch_resident_dapp_adapter_test ocudu-dapp-preflight)
  target_compile_definitions(pusch_resident_dapp_adapter_test PRIVATE
          OCUDU_DAPP_PREFLIGHT_HELPER="$<TARGET_FILE:ocudu-dapp-preflight>")
  if(OCUDU_DAPP_REFERENCE_CUDA_DIR)
    target_compile_definitions(pusch_resident_dapp_adapter_test PRIVATE
            OCUDU_DAPP_REFERENCE_CUDA_DIR="${OCUDU_DAPP_REFERENCE_CUDA_DIR}")
  endif()
  if(OCUDU_DAPP_SCAFFOLD_CUDA_DIR)
    target_compile_definitions(pusch_resident_dapp_adapter_test PRIVATE
            OCUDU_DAPP_SCAFFOLD_CUDA_DIR="${OCUDU_DAPP_SCAFFOLD_CUDA_DIR}")
  endif()
  gtest_discover_tests(pusch_resident_dapp_adapter_test PROPERTIES RUN_SERIAL TRUE)

  add_executable(pusch_test_receiver_retirement_trace_test
          pusch_test_receiver_retirement_trace_test.cpp
          ${PROJECT_SOURCE_DIR}/tests/integrationtests/phy/upper/channel_processors/dapp/pusch_test_receiver_retirement_trace.cpp)
  target_include_directories(pusch_test_receiver_retirement_trace_test PRIVATE
          ${PROJECT_SOURCE_DIR}/tests/integrationtests/phy/upper/channel_processors/dapp
          ${CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES})
  # Only headers and fake entry points: no CUDA runtime or GPU work in this test.
  target_link_libraries(pusch_test_receiver_retirement_trace_test ocudulog ${CMAKE_DL_LIBS}
          GTest::gtest GTest::gtest_main)
  gtest_discover_tests(pusch_test_receiver_retirement_trace_test)
endif()
