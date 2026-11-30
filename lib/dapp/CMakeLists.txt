# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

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

# Sealed memory regions and the local data channel that passes their descriptors (docs/dapp/e3_data_channel.md). The
# E3 agent and the bulk plane of the E2 agent both deliver by reference through them.
add_library(ocudu_dapp_data_channel STATIC
  e3/shared_region.cpp
  e3/data_channel.cpp)
target_include_directories(ocudu_dapp_data_channel PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(ocudu_dapp_data_channel PUBLIC ocudu_dapp_management ocudu_support)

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
  runtime/pusch_route_table.cpp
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
if (OCUDU_DAPP_PRACH_PROFILE)
  set_property(SOURCE runtime/native_worker.cpp APPEND PROPERTY COMPILE_DEFINITIONS OCUDU_DAPP_PRACH_PROFILE)
endif ()
target_link_libraries(ocudu_dapp_runtime PUBLIC ocudu_dapp_management ${CMAKE_DL_LIBS})

if (NOT DISABLE_MBEDTLS)
  find_package(MbedTLS REQUIRED)
  target_compile_definitions(ocudu_dapp_runtime PRIVATE OCUDU_DAPP_PACKAGE_SIGNATURE_CRYPTO=1)
  target_include_directories(ocudu_dapp_runtime PRIVATE ${MBEDTLS_INCLUDE_DIRS})
  target_link_libraries(ocudu_dapp_runtime PRIVATE ${MBEDTLS_LIBRARIES})
endif ()

if (ENABLE_E3)
  target_sources(ocudu_dapp_runtime PRIVATE
    e3/embedded_agent.cpp
    e3/management_service.cpp
    e3/portable_data_store.cpp)
  set(E3_SCHEMA ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1)
  # Additional modules carried over the SCTP E3AP endpoint. Every module is
  # compiled into the same asn1c library so the codecs share one runtime.
  set(E3_SCHEMAS
    ${E3_SCHEMA}
    ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-telemetry-v1.asn1
    ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-dapp-mgmt-carrier-v1.asn1
    ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-ocudu-ran-events-v1.asn1
    ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-rc-v1.asn1
    ${PROJECT_SOURCE_DIR}/schemas/e3/e3sm-isac-v1.asn1
    ${PROJECT_SOURCE_DIR}/schemas/e3/interop/libe3/e3sm-spectrum-v1.asn1)
  find_program(ASN1TOOLS_EXECUTABLE asn1tools)
  if (ASN1TOOLS_EXECUTABLE)
    set(E3_SCHEMA_IR ${CMAKE_CURRENT_BINARY_DIR}/e3-schemas.json)
    add_custom_command(
      OUTPUT ${E3_SCHEMA_IR}
      COMMAND ${ASN1TOOLS_EXECUTABLE} parse ${E3_SCHEMAS} ${E3_SCHEMA_IR}
      DEPENDS ${E3_SCHEMAS}
      COMMENT "Validating OCUDU E3 ASN.1 modules")
    add_custom_target(ocudu_e3_schema_check DEPENDS ${E3_SCHEMA_IR})
    add_dependencies(ocudu_dapp_runtime ocudu_e3_schema_check)
  else ()
    message(WARNING "asn1tools not found; OCUDU E3 ASN.1 validation is unavailable")
  endif ()

  if (ENABLE_E3_ASN1_CODEC)
    # The pinned generator (third_party/asn1c) is built at configure time; see
    # cmake/modules/OCUDUAsn1c.cmake for the overrides.
    include(${PROJECT_SOURCE_DIR}/cmake/modules/OCUDUAsn1c.cmake)
    if (NOT ASN1C_EXECUTABLE)
      message(FATAL_ERROR "ENABLE_E3_ASN1_CODEC requires asn1c: check out third_party/asn1c "
        "(git submodule update --init) or set ASN1C_EXECUTABLE")
    endif ()
    # The vendored libe3 grammar must be the submodule's file.
    set(E3_LIBE3_SUBMODULE_SCHEMA ${PROJECT_SOURCE_DIR}/third_party/libe3/messages/asn1/V1/e3ap-1.0.0.asn1)
    if (EXISTS ${E3_LIBE3_SUBMODULE_SCHEMA})
      file(READ ${E3_LIBE3_SUBMODULE_SCHEMA} E3_LIBE3_UPSTREAM_TEXT)
      file(READ ${PROJECT_SOURCE_DIR}/schemas/e3/interop/libe3/e3ap-1.0.0.asn1 E3_LIBE3_VENDORED_TEXT)
      string(FIND "${E3_LIBE3_VENDORED_TEXT}" "${E3_LIBE3_UPSTREAM_TEXT}" E3_LIBE3_VENDORED_MATCH)
      if (E3_LIBE3_VENDORED_MATCH EQUAL -1)
        message(FATAL_ERROR "schemas/e3/interop/libe3/e3ap-1.0.0.asn1 differs from third_party/libe3; re-vendor it")
      endif ()
    endif ()
    # Likewise its Protobuf schema (schemas/e3/protobuf/e3ap-shared-1.0.0.proto is a wire superset of it).
    set(E3_LIBE3_SUBMODULE_PROTO ${PROJECT_SOURCE_DIR}/third_party/libe3/messages/proto/V1/e3ap-1.0.0.proto)
    if (EXISTS ${E3_LIBE3_SUBMODULE_PROTO})
      file(READ ${E3_LIBE3_SUBMODULE_PROTO} E3_LIBE3_UPSTREAM_PROTO)
      file(READ ${PROJECT_SOURCE_DIR}/schemas/e3/interop/libe3/e3ap-1.0.0.proto E3_LIBE3_VENDORED_PROTO)
      string(FIND "${E3_LIBE3_VENDORED_PROTO}" "${E3_LIBE3_UPSTREAM_PROTO}" E3_LIBE3_VENDORED_PROTO_MATCH)
      if (E3_LIBE3_VENDORED_PROTO_MATCH EQUAL -1)
        message(FATAL_ERROR "schemas/e3/interop/libe3/e3ap-1.0.0.proto differs from third_party/libe3; re-vendor it")
      endif ()
    endif ()

    set(E3_ASN1_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/e3sm_asn1)
    math(EXPR E3_ASN1_LONG_BITS "${CMAKE_SIZEOF_VOID_P} * 8")
    if (NOT E3_ASN1_LONG_BITS EQUAL 32 AND NOT E3_ASN1_LONG_BITS EQUAL 64)
      message(FATAL_ERROR "Unsupported target long width for E3 ASN.1 generation")
    endif ()
    file(MAKE_DIRECTORY ${E3_ASN1_GENERATED_DIR})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${E3_SCHEMAS})
    file(GLOB E3_ASN1_STALE ${E3_ASN1_GENERATED_DIR}/*.c ${E3_ASN1_GENERATED_DIR}/*.h)
    if (E3_ASN1_STALE)
      file(REMOVE ${E3_ASN1_STALE})
    endif ()
    execute_process(
      COMMAND ${ASN1C_EXECUTABLE}
        -pdu=ManagementRequest -pdu=ManagementResponse
        -pdu=Telemetry-IndicationData -pdu=Telemetry-RanFunctionData
        -pdu=Telemetry-SubscriptionData -pdu=Mgmt-RanFunctionData
        -pdu=RanEvents-IndicationData -pdu=RanEvents-RanFunctionData
        -pdu=RanEvents-SubscriptionData
        -pdu=E3RC-ControlMessage -pdu=E3RC-ControlOutcome -pdu=E3RC-RanFunctionData
        -pdu=ISAC-IndicationData -pdu=ISAC-SubscriptionData -pdu=ISAC-RanFunctionData
        -pdu=ISAC-TaskRequest -pdu=ISAC-TaskOutcome
        -pdu=Spectrum-RanFunctionData -pdu=Spectrum-Indication -pdu=Spectrum-DAppControlData
        -pdu=Spectrum-ApplyOutcomeData
        -gen-APER -no-gen-UPER -no-gen-JER -no-gen-BER -no-gen-XER
        -no-gen-CBOR -no-gen-OER -no-gen-print -no-gen-random-fill
        -fgen-only-pdu-deps -fno-include-deps -fcompound-names
        -findirect-choice -flong-size=${E3_ASN1_LONG_BITS} -no-gen-example
        -D ${E3_ASN1_GENERATED_DIR} ${E3_SCHEMAS}
      RESULT_VARIABLE E3_ASN1C_RESULT
      OUTPUT_QUIET ERROR_VARIABLE E3_ASN1C_ERROR)
    if (NOT E3_ASN1C_RESULT EQUAL 0)
      message(FATAL_ERROR "asn1c failed to generate the E3 APER codec: ${E3_ASN1C_ERROR}")
    endif ()

    file(GLOB E3_ASN1_SOURCES CONFIGURE_DEPENDS ${E3_ASN1_GENERATED_DIR}/*.c)
    add_library(ocudu_dapp_e3sm_asn1 STATIC ${E3_ASN1_SOURCES})
    set_target_properties(ocudu_dapp_e3sm_asn1 PROPERTIES
      EXPORT_NAME DAppE3Asn1
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(ocudu_dapp_e3sm_asn1 SYSTEM PRIVATE ${E3_ASN1_GENERATED_DIR})
    target_compile_definitions(ocudu_dapp_e3sm_asn1 PRIVATE
      ASN_DISABLE_BER_SUPPORT ASN_DISABLE_XER_SUPPORT ASN_DISABLE_OER_SUPPORT
      ASN_DISABLE_UPER_SUPPORT ASN_DISABLE_PRINT_SUPPORT ASN_DISABLE_RFILL_SUPPORT
      ASN_DISABLE_JER_SUPPORT ASN_DISABLE_CBOR_SUPPORT)
    target_compile_options(ocudu_dapp_e3sm_asn1 PRIVATE -w)
    target_link_libraries(ocudu_dapp_e3sm_asn1 PUBLIC m)

    # The shared E3AP grammar (schemas/e3/e3ap-shared-1.0.0.asn1): libe3's E3AP 1.0.0
    # root with the additions libe3 and OCUDU both declare. Generated with a type
    # prefix (E3AP_) so its names never meet the service-model modules'. Only the
    # prefixed module files are compiled here; the asn1c runtime is shared with
    # ocudu_dapp_e3sm_asn1 (same generator, same skeletons), except for the few
    # runtime units the service models never needed.
    set(E3_LIBE3_SCHEMA ${PROJECT_SOURCE_DIR}/schemas/e3/e3ap-shared-1.0.0.asn1)
    set(E3_LIBE3_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/e3ap_asn1)
    file(MAKE_DIRECTORY ${E3_LIBE3_GENERATED_DIR})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${E3_LIBE3_SCHEMA})
    file(GLOB E3_LIBE3_STALE ${E3_LIBE3_GENERATED_DIR}/*.c ${E3_LIBE3_GENERATED_DIR}/*.h)
    if (E3_LIBE3_STALE)
      file(REMOVE ${E3_LIBE3_STALE})
    endif ()
    execute_process(
      COMMAND ${ASN1C_EXECUTABLE}
        -pdu=E3-PDU
        -gen-APER -no-gen-UPER -no-gen-JER -no-gen-BER -no-gen-XER
        -no-gen-CBOR -no-gen-OER -no-gen-print -no-gen-random-fill
        -fgen-only-pdu-deps -fno-include-deps -fcompound-names
        -findirect-choice -flong-size=${E3_ASN1_LONG_BITS} -no-gen-example
        -fprefix=E3AP_
        -D ${E3_LIBE3_GENERATED_DIR} ${E3_LIBE3_SCHEMA}
      RESULT_VARIABLE E3_LIBE3_ASN1C_RESULT
      OUTPUT_QUIET ERROR_VARIABLE E3_LIBE3_ASN1C_ERROR)
    if (NOT E3_LIBE3_ASN1C_RESULT EQUAL 0)
      message(FATAL_ERROR "asn1c failed to generate the E3AP codec: ${E3_LIBE3_ASN1C_ERROR}")
    endif ()
    file(GLOB E3_LIBE3_MODULE_SOURCES CONFIGURE_DEPENDS ${E3_LIBE3_GENERATED_DIR}/E3AP_*.c)
    file(GLOB E3_LIBE3_RUNTIME_SOURCES CONFIGURE_DEPENDS ${E3_LIBE3_GENERATED_DIR}/*.c)
    foreach (runtime_source ${E3_LIBE3_RUNTIME_SOURCES})
      get_filename_component(runtime_name ${runtime_source} NAME)
      if (runtime_name MATCHES "^E3AP_" OR EXISTS ${E3_ASN1_GENERATED_DIR}/${runtime_name})
        continue()
      endif ()
      list(APPEND E3_LIBE3_MODULE_SOURCES ${runtime_source})
    endforeach ()
    add_library(ocudu_dapp_libe3_asn1 STATIC ${E3_LIBE3_MODULE_SOURCES})
    set_target_properties(ocudu_dapp_libe3_asn1 PROPERTIES
      EXPORT_NAME DAppLibE3Asn1
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(ocudu_dapp_libe3_asn1 SYSTEM PRIVATE ${E3_ASN1_GENERATED_DIR} ${E3_LIBE3_GENERATED_DIR})
    target_compile_definitions(ocudu_dapp_libe3_asn1 PRIVATE
      ASN_DISABLE_BER_SUPPORT ASN_DISABLE_XER_SUPPORT ASN_DISABLE_OER_SUPPORT
      ASN_DISABLE_UPER_SUPPORT ASN_DISABLE_PRINT_SUPPORT ASN_DISABLE_RFILL_SUPPORT
      ASN_DISABLE_JER_SUPPORT ASN_DISABLE_CBOR_SUPPORT)
    target_compile_options(ocudu_dapp_libe3_asn1 PRIVATE -w)
    target_link_libraries(ocudu_dapp_libe3_asn1 PUBLIC ocudu_dapp_e3sm_asn1)

    add_library(ocudu_dapp_e3_codec STATIC e3/aper_codec.cpp)
    set_target_properties(ocudu_dapp_e3_codec PROPERTIES
      EXPORT_NAME DAppE3Codec
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(ocudu_dapp_e3_codec PRIVATE ${PROJECT_SOURCE_DIR}/include)
    target_include_directories(ocudu_dapp_e3_codec SYSTEM PRIVATE ${E3_ASN1_GENERATED_DIR})
    target_link_libraries(ocudu_dapp_e3_codec PUBLIC ocudu_dapp_e3sm_asn1 ocudu_dapp_management)

    # Management client used by out-of-tree consumers (ref_*_e3_cpu, Python pybind).
    # PUBLIC link of codec so a shared MODULE that links only the client still
    # pulls the full APER stack; PIC so that MODULE is linkable.
    add_library(ocudu_dapp_e3_client STATIC e3/local_client.cpp)
    add_library(OCUDU::DAppManagementClient ALIAS ocudu_dapp_e3_client)
    set_target_properties(ocudu_dapp_e3_client PROPERTIES
      EXPORT_NAME DAppManagementClient
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(ocudu_dapp_e3_client PUBLIC
      $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_link_libraries(ocudu_dapp_e3_client PUBLIC ocudu_dapp_e3_codec)

    add_library(ocudu_dapp_e3_local STATIC e3/local_connector.cpp)
    target_include_directories(ocudu_dapp_e3_local PUBLIC ${PROJECT_SOURCE_DIR}/include)
    target_link_libraries(ocudu_dapp_e3_local PUBLIC ocudu_dapp_e3_codec PRIVATE ocudu_dapp_runtime fmt)

    # E3AP codecs: the shared grammar in APER and Protobuf, plus the telemetry and
    # management-carrier service models. Independent clients may link it without the runtime.
    add_library(ocudu_dapp_e3ap_codec STATIC
      e3/e3ap_codec.cpp e3/e3ap_asn1_codec.cpp e3/e3ap_protobuf_codec.cpp
      e3/e3ap_protocol.cpp)
    set_target_properties(ocudu_dapp_e3ap_codec PROPERTIES
      EXPORT_NAME DAppE3apCodec
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(ocudu_dapp_e3ap_codec PUBLIC
      $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_include_directories(ocudu_dapp_e3ap_codec SYSTEM PRIVATE ${E3_ASN1_GENERATED_DIR} ${E3_LIBE3_GENERATED_DIR})
    target_link_libraries(ocudu_dapp_e3ap_codec PUBLIC ocudu_dapp_e3sm_asn1 ocudu_dapp_libe3_asn1 ocudu_dapp_management)

    # SCTP carriers: shared association core and E3AP endpoint. The telemetry
    # publisher bridges upper-PHY diagnostics into the portable data store; it
    # depends only on headers from the PHY tree.
    add_library(ocudu_dapp_e3_sctp STATIC
      e3/sctp_association_server.cpp
      e3/e3ap_sctp_server.cpp
      e3/zmq_association_server.cpp
      e3/telemetry_publisher.cpp
      e3/ran_functions/ran_function.cpp
      e3/ran_functions/management_function.cpp
      e3/ran_functions/telemetry_function.cpp
      e3/ran_functions/ran_events_codec.cpp
      e3/ran_functions/ran_events_function.cpp
      e3/ran_functions/rc_codec.cpp
      e3/ran_functions/rc_function.cpp
      e3/ran_functions/isac_codec.cpp
      e3/ran_functions/isac_processing.cpp
      e3/ran_functions/isac_function.cpp
      e3/ran_functions/isac_tasks.cpp
      e3/ran_functions/spectrum_function.cpp)
    target_include_directories(ocudu_dapp_e3_sctp SYSTEM PRIVATE ${E3_ASN1_GENERATED_DIR})
    target_include_directories(ocudu_dapp_e3_sctp PUBLIC ${PROJECT_SOURCE_DIR}/include)
    target_link_libraries(ocudu_dapp_e3_sctp
      PUBLIC ocudu_dapp_e3ap_codec ocudu_dapp_e3_codec ocudu_dapp_data_channel ocudu_slot_control ocudu_seams ocudu_slice_policy ocudu_ran_function_core
      PRIVATE ocudu_dapp_runtime ocudu_gateway)
    # libe3's ZMQ link layer (RAN side), for libe3 dApps that do not speak SCTP. Compiled in only with
    # libzmq; instantiated only when the E3AP server configuration asks for it.
    if (ZEROMQ_FOUND)
      target_compile_definitions(ocudu_dapp_e3_sctp PRIVATE OCUDU_DAPP_E3_HAVE_ZMQ=1)
      target_include_directories(ocudu_dapp_e3_sctp SYSTEM PRIVATE ${ZEROMQ_INCLUDE_DIRS})
      target_link_libraries(ocudu_dapp_e3_sctp PRIVATE ${ZEROMQ_LIBRARIES})
    endif ()

  endif ()
endif ()

if (ENABLE_SCHEDTRACE)
  set(CLASS_C_SCHEMA ${PROJECT_SOURCE_DIR}/schemas/dapp/class-c-publication-v1.fbs)
  set(CLASS_C_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
  set(CLASS_C_GENERATED_HEADER ${CLASS_C_GENERATED_DIR}/class-c-publication-v1_generated.h)
  add_custom_command(
    OUTPUT ${CLASS_C_GENERATED_HEADER}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CLASS_C_GENERATED_DIR}
    COMMAND $<TARGET_FILE:flatc> --cpp --scoped-enums -o ${CLASS_C_GENERATED_DIR} ${CLASS_C_SCHEMA}
    DEPENDS ${CLASS_C_SCHEMA}
    COMMENT "Validating OCUDU Class-C publication FlatBuffers schema")
  add_custom_target(ocudu_dapp_class_c_schema DEPENDS ${CLASS_C_GENERATED_HEADER})
  add_dependencies(ocudu_dapp_runtime ocudu_dapp_class_c_schema)
  target_sources(ocudu_dapp_runtime PRIVATE
    ipc/class_c_metadata.cpp
    ipc/class_c_publication_encoder.cpp)
  target_include_directories(ocudu_dapp_runtime PRIVATE ${CLASS_C_GENERATED_DIR})
  target_link_libraries(ocudu_dapp_runtime PRIVATE flatbuffers)
else ()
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
endif ()

if (ENABLE_EXPORT)
  add_dependencies(ocudu_exported_libs ocudu_dapp_runtime)
endif ()
