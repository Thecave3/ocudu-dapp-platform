# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

set_directory_properties(PROPERTIES LABELS "dapp")

add_executable(dapp_runtime_benchmark dapp_runtime_benchmark.cpp)
target_include_directories(dapp_runtime_benchmark PRIVATE
  ${PROJECT_SOURCE_DIR}/tests/unittests/dapp)
target_link_libraries(dapp_runtime_benchmark PRIVATE
  ocudu_dapp_runtime
  ocudu_phy_dapp_adapters
  ocudu_sched
  ocudu_support
  ocudulog)
add_dependencies(dapp_runtime_benchmark dapp_class_a_fixture dapp_class_c_fixture dapp_class_c_process_worker)
target_compile_definitions(dapp_runtime_benchmark PRIVATE
  DAPP_TEST_CATALOG="$<TARGET_FILE_DIR:dapp_class_c_fixture>"
  DAPP_CLASS_A_FIXTURE="$<TARGET_FILE:dapp_class_a_fixture>"
  DAPP_CLASS_C_FIXTURE="$<TARGET_FILE:dapp_class_c_fixture>"
  DAPP_CLASS_C_PROCESS_WORKER="$<TARGET_FILE:dapp_class_c_process_worker>")

# Stand-alone: the backings of a by-reference region (named shared memory, sealed memory file).
add_executable(shared_region_backing_benchmark shared_region_backing_benchmark.cpp)
target_include_directories(shared_region_backing_benchmark PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(shared_region_backing_benchmark PRIVATE Threads::Threads rt)
if(CUDA_ACCEL_FOUND)
  target_compile_definitions(shared_region_backing_benchmark PRIVATE SRB_WITH_CUDA)
  target_link_libraries(shared_region_backing_benchmark PRIVATE CUDA::cudart)
endif()
add_test(NAME shared_region_backing_benchmark.shm
  COMMAND shared_region_backing_benchmark -m pingpong -b shm -r process -s 1500000 -n 500)
add_test(NAME shared_region_backing_benchmark.memfd
  COMMAND shared_region_backing_benchmark -m pingpong -b memfd -r process -s 1500000 -n 500)

if(TARGET ocudu_dapp_e3_sctp)
  # Cost of one record of each product of E3SM-ISAC on the worker of the E3 agent.
  add_executable(isac_product_benchmark isac_product_benchmark.cpp)
  target_include_directories(isac_product_benchmark PRIVATE ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(isac_product_benchmark PRIVATE ocudu_dapp_e3_sctp ocudu_dapp_e3ap_codec ocudu_dapp_e3_codec
    ocudu_dapp_runtime ocudu_support ocudulog)
  add_test(NAME isac_product_benchmark COMMAND isac_product_benchmark 20)

  # Replaces the allocator of the benchmarks that link it, to count their heap allocations.
  add_library(dapp_bench_allocation_counter STATIC allocation_counter.cpp)

  # Cost of the authority checks of the E2 and E3 agents.
  add_executable(authority_benchmark authority_benchmark.cpp)
  target_link_libraries(authority_benchmark PRIVATE dapp_bench_allocation_counter ocudu_ran_function_core)
  add_test(NAME authority_benchmark COMMAND authority_benchmark 1000000)
  set_tests_properties(authority_benchmark PROPERTIES LABELS "dapp;e3;e2ap")

  add_executable(e3ap_codec_benchmark e3ap_codec_benchmark.cpp)
  target_link_libraries(e3ap_codec_benchmark PRIVATE
    dapp_bench_allocation_counter
    ocudu_dapp_e3ap_codec
    ocudu_support)
  add_test(NAME e3ap_codec_benchmark COMMAND e3ap_codec_benchmark -R 200)

  add_executable(e3_agent_benchmark e3_agent_benchmark.cpp)
  target_link_libraries(e3_agent_benchmark PRIVATE
    dapp_bench_allocation_counter
    ocudu_dapp_e3_sctp
    ocudu_dapp_e3ap_codec
    ocudu_dapp_e3_codec
    ocudu_dapp_runtime
    ocudu_support
    Threads::Threads
    rt)
  target_compile_definitions(e3_agent_benchmark PRIVATE
    DAPP_TEST_CATALOG="$<TARGET_FILE_DIR:dapp_class_c_fixture>")
  add_dependencies(e3_agent_benchmark dapp_class_c_fixture)
  if (OPENSSL_HAS_DTLS_SCTP)
    target_link_libraries(e3_agent_benchmark PRIVATE ocudu_test_pki)
  endif ()
  add_test(NAME e3_agent_benchmark.indication
    COMMAND e3_agent_benchmark -m indication -r 0 -n 2000)
  add_test(NAME e3_agent_benchmark.by_reference
    COMMAND e3_agent_benchmark -m indication -p large -d by_reference -r 0 -n 50)
  add_test(NAME e3_agent_benchmark.control
    COMMAND e3_agent_benchmark -m control -n 500)
  set_tests_properties(e3_agent_benchmark.indication e3_agent_benchmark.by_reference e3_agent_benchmark.control
    PROPERTIES LABELS "dapp;e3;sctp" RUN_SERIAL TRUE)
endif()

if(OCUDU_DAPP_REFERENCE_BUILD_DIR)
  if(NOT OCUDU_DAPP_REFERENCE_INCLUDE_DIR)
    get_filename_component(OCUDU_DAPP_REFERENCE_INCLUDE_DIR
      "${OCUDU_DAPP_REFERENCE_BUILD_DIR}/../include" ABSOLUTE)
  endif()
  if(NOT EXISTS "${OCUDU_DAPP_REFERENCE_INCLUDE_DIR}/ocudu_dapp_sdk/reference_scheduler_pipeline.h")
    message(FATAL_ERROR
      "OCUDU_DAPP_REFERENCE_INCLUDE_DIR does not contain the reference SDK headers: "
      "${OCUDU_DAPP_REFERENCE_INCLUDE_DIR}")
  endif()
  add_executable(dapp_class_b_cpu_benchmark dapp_class_b_cpu_benchmark.cpp)
  target_include_directories(dapp_class_b_cpu_benchmark PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/tests/unittests/scheduler
    ${OCUDU_DAPP_REFERENCE_INCLUDE_DIR})
  target_link_libraries(dapp_class_b_cpu_benchmark PRIVATE
    ocudu_dapp_runtime
    ocudu_sched
    sched_rrm
    scheduler_test_suite
    scheduler_test_utils
    sched_test_doubles
    test_rng
    ocudu_support
    ocudulog)
  target_compile_definitions(dapp_class_b_cpu_benchmark PRIVATE
    OCUDU_DAPP_REFERENCE_BUILD_DIR="${OCUDU_DAPP_REFERENCE_BUILD_DIR}")
endif()

if(CUDA_ACCEL_FOUND AND OCUDU_DAPP_REFERENCE_CUDA_DIR)
  find_path(OCUDU_DAPP_NVML_INCLUDE_DIR NAMES nvml.h HINTS ${CUDAToolkit_INCLUDE_DIRS})
  find_library(OCUDU_DAPP_NVML_LIBRARY NAMES nvidia-ml)
  add_executable(dapp_class_a_cuda_benchmark dapp_class_a_cuda_benchmark.cpp)
  target_include_directories(dapp_class_a_cuda_benchmark PRIVATE
    ${PROJECT_SOURCE_DIR}/tests/unittests/phy)
  target_link_libraries(dapp_class_a_cuda_benchmark PRIVATE
    ocudu_dapp_app_service
    ocudu_phy_dapp_adapters
    ocudu_channel_equalizer
    ocudu_dft
    ocudu_transform_precoding
    ocudu_pusch_demodulator
    ocudu_sequence_generators
    ocudu_support
    ocudu_versioning
    CUDA::cudart)
  target_compile_definitions(dapp_class_a_cuda_benchmark PRIVATE
    ENABLE_CUDA
    OCUDU_DAPP_REFERENCE_CUDA_DIR="${OCUDU_DAPP_REFERENCE_CUDA_DIR}"
    OCUDU_DAPP_PREFLIGHT_HELPER="$<TARGET_FILE:ocudu-dapp-preflight>")
  add_dependencies(dapp_class_a_cuda_benchmark ocudu-dapp-preflight)
  if(OCUDU_DAPP_NVML_INCLUDE_DIR AND OCUDU_DAPP_NVML_LIBRARY)
    target_include_directories(dapp_class_a_cuda_benchmark PRIVATE ${OCUDU_DAPP_NVML_INCLUDE_DIR})
    target_link_libraries(dapp_class_a_cuda_benchmark PRIVATE ${OCUDU_DAPP_NVML_LIBRARY})
    target_compile_definitions(dapp_class_a_cuda_benchmark PRIVATE OCUDU_DAPP_HAS_NVML)
  endif()
endif()
