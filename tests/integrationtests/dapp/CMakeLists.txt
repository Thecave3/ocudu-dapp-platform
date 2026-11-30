# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

if (NOT ENABLE_E3 OR NOT ENABLE_E3_ASN1_CODEC)
  return()
endif ()
if (ENABLE_ASAN OR ENABLE_UBSAN OR ENABLE_TSAN OR ENABLE_RTSAN OR CMAKE_CXX_FLAGS MATCHES "-fsanitize=")
  return()
endif ()

# Sensing benchmark without a radio: a synthetic scene in the uplink grids, the SRS estimator
# and the Class-C route of the PHY, RAN function 12 over SCTP, and the products scored against the scene. The
# measured values are the lines of its output that start with "ISAC-BENCH".
if (TARGET ocudu_dapp_e3_sctp AND TARGET ocudu_phy_dapp_adapters AND TARGET ocudu_doa_estimator AND
    OCUDU_DAPP_CLASS_C_METADATA)
  add_executable(isac_sensing_benchmark_test isac_sensing_benchmark_test.cpp)
  target_include_directories(isac_sensing_benchmark_test PRIVATE ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(isac_sensing_benchmark_test
    ocudu_dapp_e3_sctp ocudu_dapp_e3ap_codec ocudu_dapp_e3_codec ocudu_dapp_runtime
    ocudu_phy_dapp_adapters ocudu_srs_estimator ocudu_doa_estimator ocudu_phy_support ocudu_sequence_generators
    ocudu_dft ocudu_slot_control ocudu_support ocudulog GTest::gtest ocudu_gtest_main)
  gtest_discover_tests(isac_sensing_benchmark_test PROPERTIES LABELS "dapp;e3;isac;benchmark" TIMEOUT 300)
endif ()

find_program(DAPP_E2E_PYTHON_EXECUTABLE python3)
if (NOT DAPP_E2E_PYTHON_EXECUTABLE)
  return()
endif ()

# The drivers below read the metrics of packages through dappctl: every kind of metric value must be readable.
add_test(NAME dapp_dummy_ru_e2e.metric_value_kinds
  COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/metric_value_test.py)
set_tests_properties(dapp_dummy_ru_e2e.metric_value_kinds PROPERTIES LABELS "dapp;integration;python" TIMEOUT 30)

# Slot timing over E3 against the scheduler of a real DU (dummy RU, test-mode UE): slot-aligned snapshots, the
# slice.allocation seam, a slice quota applied at exactly its target slot, and the control latency. It needs no
# reference package.
execute_process(
  COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} -c "import asn1tools"
  RESULT_VARIABLE DAPP_E3_SLOT_ASN1TOOLS_RESULT
  OUTPUT_QUIET ERROR_QUIET)
if (DAPP_E3_SLOT_ASN1TOOLS_RESULT EQUAL 0 AND TARGET odu AND TARGET ocudu-dapp-preflight)
  add_test(NAME dapp_dummy_ru_e2e.e3_slot_control
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/e3_slot_control_e2e_test.py
      --odu $<TARGET_FILE:odu>
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>)
  set_tests_properties(dapp_dummy_ru_e2e.e3_slot_control PROPERTIES
    SKIP_RETURN_CODE 77
    ENVIRONMENT "OCUDU_E3_SCHEMA_DIR=${PROJECT_SOURCE_DIR}/schemas/e3"
    LABELS "dapp;integration;e2e;ru_dummy;e3"
    RUN_SERIAL TRUE
    TIMEOUT 120)
  # The CONTROL services of E3SM-LLC against the same DU, whose test-mode UE carries its DL traffic on a data radio
  # bearer: delegation of the bearer, DL grants per slot from the buffer status, late grants, release.
  add_test(NAME dapp_dummy_ru_e2e.e3_llc_control
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/e3_llc_control_e2e_test.py
      --odu $<TARGET_FILE:odu>
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>)
  set_tests_properties(dapp_dummy_ru_e2e.e3_llc_control PROPERTIES
    SKIP_RETURN_CODE 77
    ENVIRONMENT "OCUDU_E3_SCHEMA_DIR=${PROJECT_SOURCE_DIR}/schemas/e3"
    LABELS "dapp;integration;e2e;ru_dummy;e3;e2ap"
    RUN_SERIAL TRUE
    TIMEOUT 180)
  # E3SM-LLC of the same DU: periodic measurements and CSI copies of the test-mode UE.
  add_test(NAME dapp_dummy_ru_e2e.e3_llc
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/e3_llc_e2e_test.py
      --odu $<TARGET_FILE:odu>
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>)
  set_tests_properties(dapp_dummy_ru_e2e.e3_llc PROPERTIES
    SKIP_RETURN_CODE 77
    ENVIRONMENT "OCUDU_E3_SCHEMA_DIR=${PROJECT_SOURCE_DIR}/schemas/e3"
    LABELS "dapp;integration;e2e;ru_dummy;e3;e2ap"
    RUN_SERIAL TRUE
    TIMEOUT 120)
endif ()

# The remaining dummy-RU cases load the reference dApps of the standalone OCUDU dApp SDK. Build the SDK against the
# dapp_sdk component of this build and point these cache variables at its build tree (see "Reference dApp
# end-to-end tests" in docs/doxygen/dapp_operations.dox):
#   OCUDU_DAPP_REFERENCE_BUILD_DIR  the seven CPU cases (catalog of the reference packages);
#   OCUDU_DAPP_REFERENCE_CUDA_DIR   the three CUDA cases (the same tree when the SDK was built with CUDA);
#   OCUDU_DAPP_REFERENCE_INCLUDE_DIR  the SDK headers (tests/benchmarks/dapp), unless they are in ../include of the tree.
# Without them only the four cases above run, which is easy to mistake for full coverage: say so.
set(OCUDU_DAPP_REFERENCE_BUILD_DIR "${OCUDU_DAPP_REFERENCE_BUILD_DIR}" CACHE PATH
    "Build tree of the OCUDU dApp SDK whose reference dApps the dummy-RU end-to-end tests load")
set(OCUDU_DAPP_REFERENCE_CUDA_DIR "${OCUDU_DAPP_REFERENCE_CUDA_DIR}" CACHE PATH
    "Build tree of the OCUDU dApp SDK with the CUDA reference dApps (the CUDA dummy-RU end-to-end tests)")
if (NOT OCUDU_DAPP_REFERENCE_BUILD_DIR)
  message(STATUS "dApp dummy-RU end-to-end tests: 10 reference-dApp cases skipped "
                 "(OCUDU_DAPP_REFERENCE_BUILD_DIR is not set)")
  return()
endif ()
execute_process(
  COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} -c "import asn1tools, jsonschema"
  RESULT_VARIABLE DAPP_E2E_ASN1TOOLS_RESULT
  OUTPUT_QUIET ERROR_QUIET)
if (NOT DAPP_E2E_ASN1TOOLS_RESULT EQUAL 0)
  message(STATUS "dApp dummy-RU end-to-end tests: 10 reference-dApp cases skipped "
                 "(${DAPP_E2E_PYTHON_EXECUTABLE} cannot import asn1tools and jsonschema)")
  return()
endif ()
if (NOT (CUDA_ACCEL_FOUND AND OCUDU_DAPP_REFERENCE_CUDA_DIR))
  message(STATUS "dApp dummy-RU end-to-end tests: 3 CUDA reference-dApp cases skipped "
                 "(needs CUDA and OCUDU_DAPP_REFERENCE_CUDA_DIR)")
endif ()

add_custom_target(dapp_dummy_ru_e2e_dependencies DEPENDS odu ocudu-dappctl ocudu-dapp-preflight)
add_test(NAME dapp_dummy_ru_e2e.native_process_restart_and_continuity
  COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
    --odu $<TARGET_FILE:odu>
    --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
    --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
    --catalog ${OCUDU_DAPP_REFERENCE_BUILD_DIR}
    --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>)
set_tests_properties(dapp_dummy_ru_e2e.native_process_restart_and_continuity PROPERTIES
  LABELS "dapp;integration;e2e;ru_dummy"
  RUN_SERIAL TRUE
  TIMEOUT 180)

add_test(NAME dapp_dummy_ru_e2e.declarative_initial_instances
  COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
    --odu $<TARGET_FILE:odu>
    --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
    --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
    --catalog ${OCUDU_DAPP_REFERENCE_BUILD_DIR}
    --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
    --initial-startup)
set_tests_properties(dapp_dummy_ru_e2e.declarative_initial_instances PROPERTIES
  LABELS "dapp;integration;e2e;ru_dummy;startup"
  RUN_SERIAL TRUE
  TIMEOUT 60)

add_test(NAME dapp_dummy_ru_e2e.multicell_cpu_six_interface_lifecycle
  COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
    --odu $<TARGET_FILE:odu>
    --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
    --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
    --catalog ${OCUDU_DAPP_REFERENCE_BUILD_DIR}
    --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
    --multicell-cpu)
set_tests_properties(dapp_dummy_ru_e2e.multicell_cpu_six_interface_lifecycle PROPERTIES
  LABELS "dapp;integration;e2e;ru_dummy;multicell;cpu"
  RUN_SERIAL TRUE
  TIMEOUT 180)

add_test(NAME dapp_dummy_ru_e2e.operator_failure_gallery
  COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_failure_gallery.py
    --driver ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
    --odu $<TARGET_FILE:odu>
    --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
    --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
    --catalog ${OCUDU_DAPP_REFERENCE_BUILD_DIR}
    --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
    --report-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/failure-gallery-report-v1.schema.json
    --output ${CMAKE_CURRENT_BINARY_DIR}/dapp-failure-gallery-report.json)
set_tests_properties(dapp_dummy_ru_e2e.operator_failure_gallery PROPERTIES
  LABELS "dapp;integration;e2e;ru_dummy;failure_gallery;safety"
  RUN_SERIAL TRUE
  TIMEOUT 240)

if(NOT DISABLE_MBEDTLS)
  add_dependencies(dapp_dummy_ru_e2e_dependencies ocudu-dapp-package)
  add_test(NAME dapp_dummy_ru_e2e.signed_sdk_catalog_lifecycle
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_signed_catalog.py
      --driver ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
      --package-tool $<TARGET_FILE:ocudu-dapp-package>
      --source-catalog ${OCUDU_DAPP_REFERENCE_BUILD_DIR}
      --odu $<TARGET_FILE:odu>
      --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
      --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
      --signature-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-signature-v1.schema.json
      --trust-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-trust-policy-v1.schema.json
      --manifest-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-manifest-v1.schema.json
      --sbom-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-spdx-sbom-profile-v1.schema.json)
  set_tests_properties(dapp_dummy_ru_e2e.signed_sdk_catalog_lifecycle PROPERTIES
    LABELS "dapp;integration;e2e;ru_dummy;security;signing"
    RUN_SERIAL TRUE
    TIMEOUT 240)

  add_test(NAME dapp_dummy_ru_e2e.signed_declarative_initial_instances
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_signed_catalog.py
      --driver ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
      --package-tool $<TARGET_FILE:ocudu-dapp-package>
      --source-catalog ${OCUDU_DAPP_REFERENCE_BUILD_DIR}
      --odu $<TARGET_FILE:odu>
      --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
      --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
      --signature-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-signature-v1.schema.json
      --trust-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-trust-policy-v1.schema.json
      --manifest-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-manifest-v1.schema.json
      --sbom-schema ${PROJECT_SOURCE_DIR}/schemas/dapp/package-spdx-sbom-profile-v1.schema.json
      --initial-startup)
  set_tests_properties(dapp_dummy_ru_e2e.signed_declarative_initial_instances PROPERTIES
    LABELS "dapp;integration;e2e;ru_dummy;startup;security;signing"
    RUN_SERIAL TRUE
    TIMEOUT 90)

  add_test(NAME dapp_dummy_ru_e2e.installed_release_provisioning_v1
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_installed_release_provisioning.py
      --cmake-command ${CMAKE_COMMAND}
      --build-dir ${PROJECT_BINARY_DIR}
      --source-catalog ${OCUDU_DAPP_REFERENCE_BUILD_DIR}
      --driver ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
      --odu $<TARGET_FILE:odu>
      --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
      --e3-schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
      --output ${CMAKE_CURRENT_BINARY_DIR}/release-provisioning-report-v1.json)
  set_tests_properties(dapp_dummy_ru_e2e.installed_release_provisioning_v1 PROPERTIES
    LABELS "dapp;integration;e2e;ru_dummy;security;signing;install"
    RUN_SERIAL TRUE
    TIMEOUT 180)
endif()

if(CUDA_ACCEL_FOUND AND OCUDU_DAPP_REFERENCE_CUDA_DIR)
  add_test(NAME dapp_dummy_ru_e2e.cuda_class_a_lifecycle_and_continuity
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
      --odu $<TARGET_FILE:odu>
      --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
      --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
      --catalog ${OCUDU_DAPP_REFERENCE_CUDA_DIR}
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
      --cuda-class-a)
  set_tests_properties(dapp_dummy_ru_e2e.cuda_class_a_lifecycle_and_continuity PROPERTIES
    LABELS "dapp;integration;e2e;ru_dummy;cuda"
    RUN_SERIAL TRUE
    TIMEOUT 180)

  add_test(NAME dapp_dummy_ru_e2e.cuda_loaded_l1_contention_and_recovery
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
      --odu $<TARGET_FILE:odu>
      --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
      --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
      --catalog ${OCUDU_DAPP_REFERENCE_CUDA_DIR}
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
      --cuda-class-a --cuda-class-c --cuda-contention --cuda-contention-cycles 3)
  set_tests_properties(dapp_dummy_ru_e2e.cuda_loaded_l1_contention_and_recovery PROPERTIES
    LABELS "dapp;integration;e2e;ru_dummy;cuda;contention"
    RUN_SERIAL TRUE
    TIMEOUT 150)

  add_test(NAME dapp_dummy_ru_e2e.multicell_cuda_bounded_endurance
    COMMAND ${DAPP_E2E_PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dummy_ru_e2e_test.py
      --odu $<TARGET_FILE:odu>
      --client ${PROJECT_SOURCE_DIR}/apps/tools/dappctl/ocudu_dappctl.py
      --schema ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1
      --catalog ${OCUDU_DAPP_REFERENCE_CUDA_DIR}
      --preflight-helper $<TARGET_FILE:ocudu-dapp-preflight>
      --cuda-class-a --cuda-class-c --cuda-contention --multicell-cuda --cuda-contention-cycles 3)
  set_tests_properties(dapp_dummy_ru_e2e.multicell_cuda_bounded_endurance PROPERTIES
    LABELS "dapp;integration;e2e;ru_dummy;cuda;contention;multicell;endurance"
    RUN_SERIAL TRUE
    TIMEOUT 240)
endif()
