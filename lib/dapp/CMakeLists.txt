# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-License-Identifier: BSD-3-Clause-Clear

include(GNUInstallDirs)

add_library(ocudu_dapp_sdk INTERFACE)
add_library(OCUDU::DAppSDK ALIAS ocudu_dapp_sdk)
set_target_properties(ocudu_dapp_sdk PROPERTIES EXPORT_NAME DAppSDK)
target_include_directories(ocudu_dapp_sdk INTERFACE
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

add_library(ocudu_dapp_management STATIC management/types.cpp)
add_library(OCUDU::DAppManagement ALIAS ocudu_dapp_management)
set_target_properties(ocudu_dapp_management PROPERTIES
  EXPORT_NAME DAppManagement
  # Required so static archives can be linked into shared modules (pybind, etc.).
  POSITION_INDEPENDENT_CODE ON)
target_include_directories(ocudu_dapp_management PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

add_library(ocudu_dapp_runtime STATIC
  ipc/shared_spsc_ring.cpp
  ipc/seqpacket_channel.cpp
  ipc/publication_route.cpp
  runtime/artifact_verifier.cpp
  runtime/abi_validation.cpp
  runtime/circuit_breaker.cpp
  runtime/class_c_process_instance.cpp
  runtime/class_c_process_supervisor.cpp
  runtime/class_c_process_supervisor_support.cpp
  runtime/incident.cpp
  runtime/incident_store.cpp
  runtime/instance_manager.cpp
  runtime/instance_manager_lifecycle.cpp
  runtime/package_catalog.cpp
  runtime/job_dispatcher.cpp
  runtime/lifecycle.cpp
  runtime/module_loader.cpp
  runtime/native_hook_point.cpp
  runtime/native_hook_registry.cpp
  runtime/native_instance.cpp
  runtime/native_preflight.cpp
  runtime/native_hook_slot.cpp
  runtime/native_worker.cpp
  runtime/native_worker_validation.cpp
  runtime/package_manifest.cpp
  runtime/package_provenance.cpp
  runtime/package_signature.cpp
  runtime/prepared_output.cpp
  runtime/quiescence_tracker.cpp)

target_include_directories(ocudu_dapp_runtime PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(ocudu_dapp_runtime PUBLIC ocudu_dapp_management ${CMAKE_DL_LIBS})

if (NOT DISABLE_MBEDTLS)
  find_package(MbedTLS REQUIRED)
  target_compile_definitions(ocudu_dapp_runtime PRIVATE OCUDU_DAPP_PACKAGE_SIGNATURE_CRYPTO=1)
  target_include_directories(ocudu_dapp_runtime PRIVATE ${MBEDTLS_INCLUDE_DIRS})
  target_link_libraries(ocudu_dapp_runtime PRIVATE ${MBEDTLS_LIBRARIES})
endif ()

find_program(FLATC_EXECUTABLE flatc)
find_path(FLATBUFFERS_INCLUDE_DIR flatbuffers/verifier.h)
if (FLATC_EXECUTABLE AND FLATBUFFERS_INCLUDE_DIR)
  set(CLASS_C_SCHEMA ${PROJECT_SOURCE_DIR}/schemas/dapp/class-c-publication-v1.fbs)
  set(CLASS_C_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
  set(CLASS_C_GENERATED_HEADER ${CLASS_C_GENERATED_DIR}/class-c-publication-v1_generated.h)
  add_custom_command(
    OUTPUT ${CLASS_C_GENERATED_HEADER}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CLASS_C_GENERATED_DIR}
    COMMAND ${FLATC_EXECUTABLE} --cpp --scoped-enums -o ${CLASS_C_GENERATED_DIR} ${CLASS_C_SCHEMA}
    DEPENDS ${CLASS_C_SCHEMA}
    COMMENT "Validating OCUDU Class-C publication FlatBuffers schema")
  add_custom_target(ocudu_dapp_class_c_schema DEPENDS ${CLASS_C_GENERATED_HEADER})
  add_dependencies(ocudu_dapp_runtime ocudu_dapp_class_c_schema)
  target_sources(ocudu_dapp_runtime PRIVATE
    ipc/class_c_metadata.cpp
    ipc/class_c_publication_encoder.cpp)
  target_include_directories(ocudu_dapp_runtime PRIVATE ${CLASS_C_GENERATED_DIR} ${FLATBUFFERS_INCLUDE_DIR})
else ()
  target_sources(ocudu_dapp_runtime PRIVATE ipc/class_c_publication_encoder_unavailable.cpp)
  message(WARNING "flatc or FlatBuffers headers not found; OCUDU Class-C metadata validation is unavailable")
endif ()

if (ENABLE_EXPORT)
  add_dependencies(ocudu_exported_libs ocudu_dapp_runtime)
endif ()
