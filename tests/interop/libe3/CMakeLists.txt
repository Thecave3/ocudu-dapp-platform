# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-License-Identifier: BSD-3-Clause-Clear
#
# End-to-end OCUDU <-> libe3 interoperability. Builds the upstream libe3
# library (Northeastern University, Apache-2.0) at a pinned commit, plus the
# patches in ./patches, as an external project, then builds two small
# binaries that link libe3 only (never an OCUDU codec: both carry an asn1c
# runtime and an E3-PDU family, and must not share a process):
#
#   libe3_interop_dapp     a libe3 dApp over E3LinkLayer::SCTP_ASSOCIATION
#                          that drives a full session against e3ap_test_server
#   libe3_interop_vectors  libe3's own encoder/decoder as a command-line tool
#
# and registers the Python driver (python/tests/test_libe3_e2e.py) with CTest.
#
# Off by default: it needs the third_party/libe3 submodule (or network access
# for the fallback fetch), the SCTP headers, and a few minutes of build time.

if (NOT OCUDU_DAPP_LIBE3_INTEROP)
  return()
endif ()
if (NOT (ENABLE_E3 AND ENABLE_E3_ASN1_CODEC))
  message(FATAL_ERROR "OCUDU_DAPP_LIBE3_INTEROP requires ENABLE_E3 and ENABLE_E3_ASN1_CODEC")
endif ()
if (NOT DAPP_TEST_PYTHON_EXECUTABLE OR NOT DAPP_TEST_ASN1TOOLS_RESULT EQUAL 0)
  message(FATAL_ERROR "OCUDU_DAPP_LIBE3_INTEROP requires Python and asn1tools; interoperability must not silently skip")
endif ()

include(ExternalProject)

# The ZMQ interop leg runs the stock (unpatched) libe3 ZMQ connector against OCUDU's ZMQ carrier, so it
# needs libzmq; without it only the SCTP leg is built.
if (ZEROMQ_FOUND)
  set(OCUDU_LIBE3_ZMQ ON)
  set(OCUDU_LIBE3_HAS_ZMQ 1)
else ()
  set(OCUDU_LIBE3_ZMQ OFF)
  set(OCUDU_LIBE3_HAS_ZMQ 0)
  message(WARNING "libe3 interop: ZeroMQ not found; the ZMQ interop leg is not built")
endif ()

# The Protobuf legs run libe3 built with LIBE3_ENABLE_PROTOBUF (libprotobuf + protoc) against the agent's
# hand-written Protobuf codec; without Protobuf only the APER legs are built.
find_package(Protobuf QUIET)
if (Protobuf_FOUND AND Protobuf_PROTOC_EXECUTABLE)
  set(OCUDU_LIBE3_PROTOBUF ON)
  set(OCUDU_LIBE3_HAS_PROTOBUF 1)
else ()
  set(OCUDU_LIBE3_PROTOBUF OFF)
  set(OCUDU_LIBE3_HAS_PROTOBUF 0)
  message(WARNING "libe3 interop: Protobuf (libprotobuf-dev, protobuf-compiler) not found; the Protobuf interop legs are not built")
endif ()

# The source is the third_party/libe3 submodule (github.com/wineslab/libe3,
# pinned; the vendored grammar in schemas/e3/interop/libe3 is checked against
# it at configure time). It is copied into the build tree before the patches
# are applied so the submodule stays clean. OCUDU_LIBE3_SOURCE_DIR points at
# another checkout instead; the git fetch is a fallback for trees without the
# submodule.
set(OCUDU_LIBE3_GIT_REPOSITORY "https://github.com/wineslab/libe3.git" CACHE STRING "Upstream libe3 repository (fallback when the submodule is absent)")
# 0.6.0 with the asn1c e4ee5e4 runtime (upstream branch fix/109-asn1c-runtime). The immutable commit,
# not a movable tag or branch, for fallback builds.
set(OCUDU_LIBE3_GIT_TAG "2d337a4ab2f0dc4e0518e003e62019d7953bd48c" CACHE STRING "Upstream libe3 commit (fallback when the submodule is absent)")
set(OCUDU_LIBE3_SOURCE_DIR "" CACHE PATH "libe3 checkout to build instead of the submodule")
set(OCUDU_LIBE3_SUBMODULE_DIR ${PROJECT_SOURCE_DIR}/third_party/libe3)

# Record the source actually selected, rather than reporting an ignored fallback
# tag when a submodule is present. Never apply patches to a caller's checkout.
set(OCUDU_LIBE3_SELECTED_SOURCE "${OCUDU_LIBE3_SOURCE_DIR}")
if (NOT OCUDU_LIBE3_SELECTED_SOURCE AND EXISTS ${OCUDU_LIBE3_SUBMODULE_DIR}/CMakeLists.txt)
  set(OCUDU_LIBE3_SELECTED_SOURCE "${OCUDU_LIBE3_SUBMODULE_DIR}")
endif ()
set(OCUDU_LIBE3_REVISION "${OCUDU_LIBE3_GIT_TAG}")
set(OCUDU_LIBE3_VERSION "unknown (fallback fetch)")
if (OCUDU_LIBE3_SELECTED_SOURCE)
  execute_process(COMMAND git -C "${OCUDU_LIBE3_SELECTED_SOURCE}" rev-parse HEAD
    OUTPUT_VARIABLE OCUDU_LIBE3_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE OCUDU_LIBE3_GIT_RESULT)
  if (NOT OCUDU_LIBE3_GIT_RESULT EQUAL 0)
    message(FATAL_ERROR "libe3 interop source must be a git checkout with a verifiable revision")
  endif ()
  file(STRINGS "${OCUDU_LIBE3_SELECTED_SOURCE}/VERSION" OCUDU_LIBE3_VERSION LIMIT_COUNT 1)
endif ()
set(OCUDU_LIBE3_EFFECTIVE_REVISION "${OCUDU_LIBE3_REVISION}" CACHE INTERNAL "Selected libe3 source revision" FORCE)
set(OCUDU_LIBE3_EFFECTIVE_VERSION "${OCUDU_LIBE3_VERSION}" CACHE INTERNAL "Selected libe3 release version" FORCE)
set(OCUDU_LIBE3_EXPECTED_REVISION "" CACHE STRING "Require this exact libe3 revision (CI provenance guard)")
if (OCUDU_LIBE3_EXPECTED_REVISION AND NOT OCUDU_LIBE3_EXPECTED_REVISION STREQUAL OCUDU_LIBE3_REVISION)
  message(FATAL_ERROR "Selected libe3 ${OCUDU_LIBE3_REVISION}, expected ${OCUDU_LIBE3_EXPECTED_REVISION}")
endif ()
message(STATUS "libe3 interop source: ${OCUDU_LIBE3_VERSION} (${OCUDU_LIBE3_REVISION})")

file(GLOB OCUDU_LIBE3_PATCHES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/patches/*.patch)
list(SORT OCUDU_LIBE3_PATCHES)
# A CMake list would be split into separate arguments by the patch step; the
# script splits on '|' instead.
string(REPLACE ";" "|" OCUDU_LIBE3_PATCH_ARGUMENT "${OCUDU_LIBE3_PATCHES}")
find_package(Threads REQUIRED)

# Builds libe3 once per variant and the two tools against it:
#   upstream  the pinned libe3 as it is, with no patch: what a third party has today.
#   shared    the same libe3 with ./patches applied: the series proposed to libe3 that declares the
#             additions of the shared grammar and lets a libe3 dApp ask for capabilities.
# Both run against the same OCUDU agent, so the gate shows that the agent serves today's libe3 and
# the proposed one, and that the proposal breaks neither.
function(ocudu_libe3_variant variant patches suffix)
  # A changed pin or patch set must rebuild the external library even in an existing build tree.
  string(SHA256 key "${OCUDU_LIBE3_SELECTED_SOURCE}:${OCUDU_LIBE3_REVISION}:${variant}")
  foreach (patch ${OCUDU_LIBE3_PATCHES})
    if (patches)
      file(SHA256 ${patch} patch_hash)
      string(SHA256 key "${key}:${patch_hash}")
    endif ()
  endforeach ()
  string(SUBSTRING "${key}" 0 16 key)
  set(prefix ${CMAKE_CURRENT_BINARY_DIR}/libe3-${variant}-${key}-prefix)
  set(install_dir ${prefix}/install)
  set(library ${install_dir}/lib/liblibe3.a)
  set(asn1_library ${install_dir}/lib/libasn1_e3ap.a)
  set(pb_library ${install_dir}/lib/libpb_e3ap.a)
  set(byproducts ${library} ${asn1_library})
  if (OCUDU_LIBE3_PROTOBUF)
    list(APPEND byproducts ${pb_library})
  endif ()

  set(source_args)
  if (OCUDU_LIBE3_SELECTED_SOURCE)
    set(source_args
      # Remove Git metadata only from the private build copy: a submodule has a
      # gitfile, while an explicit source checkout may have a .git directory.
      DOWNLOAD_COMMAND ${CMAKE_COMMAND} -E rm -rf <SOURCE_DIR>
              COMMAND ${CMAKE_COMMAND} -E copy_directory ${OCUDU_LIBE3_SELECTED_SOURCE} <SOURCE_DIR>
              COMMAND ${CMAKE_COMMAND} -E rm -rf <SOURCE_DIR>/.git)
  else ()
    set(source_args
      GIT_REPOSITORY ${OCUDU_LIBE3_GIT_REPOSITORY}
      GIT_TAG ${OCUDU_LIBE3_GIT_TAG}
      GIT_SHALLOW OFF
      UPDATE_DISCONNECTED ON)
  endif ()
  set(patch_args)
  if (patches)
    set(patch_args PATCH_COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=<SOURCE_DIR>
      "-DPATCHES=${OCUDU_LIBE3_PATCH_ARGUMENT}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/apply_patches.cmake)
  endif ()

  ExternalProject_Add(libe3_${variant}
    PREFIX ${prefix}
    ${source_args}
    ${patch_args}
    CMAKE_ARGS
      -DCMAKE_BUILD_TYPE=Release
      -DCMAKE_INSTALL_PREFIX=${install_dir}
      -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
      -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
      -DASN1C_EXEC=${ASN1C_EXECUTABLE}
      -DLIBE3_ENABLE_ASN1=ON
      -DLIBE3_ENABLE_JSON=OFF
      -DLIBE3_ENABLE_PROTOBUF=${OCUDU_LIBE3_PROTOBUF}
      -DProtobuf_PROTOC_EXECUTABLE=${Protobuf_PROTOC_EXECUTABLE}
      -DLIBE3_ENABLE_ZMQ=${OCUDU_LIBE3_ZMQ}
      -DLIBE3_ENABLE_SCTP=ON
      -DLIBE3_BUILD_TESTS=OFF
      -DLIBE3_BUILD_EXAMPLES=OFF
      -DLIBE3_BUILD_INTEGRATION_TESTS=OFF
    BUILD_BYPRODUCTS ${byproducts})

  add_library(libe3_${variant}_asn1 STATIC IMPORTED)
  set_target_properties(libe3_${variant}_asn1 PROPERTIES IMPORTED_LOCATION ${asn1_library})
  set(interface_libraries libe3_${variant}_asn1)
  set(definitions LIBE3_ENABLE_ASN1 LIBE3_ENABLE_SCTP LIBE3_HAS_ZMQ=${OCUDU_LIBE3_HAS_ZMQ}
      LIBE3_HAS_PROTOBUF=${OCUDU_LIBE3_HAS_PROTOBUF})
  if (patches)
    list(APPEND definitions OCUDU_LIBE3_SHARED_GRAMMAR)
  endif ()
  if (OCUDU_LIBE3_PROTOBUF)
    add_library(libe3_${variant}_pb STATIC IMPORTED)
    set_target_properties(libe3_${variant}_pb PROPERTIES IMPORTED_LOCATION ${pb_library})
    list(APPEND interface_libraries libe3_${variant}_pb protobuf::libprotobuf)
    list(APPEND definitions LIBE3_ENABLE_PROTOBUF)
  endif ()
  add_library(libe3_${variant}_lib STATIC IMPORTED)
  file(MAKE_DIRECTORY ${install_dir}/include)
  set_target_properties(libe3_${variant}_lib PROPERTIES
    IMPORTED_LOCATION ${library}
    INTERFACE_INCLUDE_DIRECTORIES ${install_dir}/include
    INTERFACE_COMPILE_DEFINITIONS "${definitions}"
    INTERFACE_LINK_LIBRARIES "${interface_libraries};Threads::Threads;$<$<BOOL:${OCUDU_LIBE3_ZMQ}>:${ZEROMQ_LIBRARIES}>")
  add_dependencies(libe3_${variant}_lib libe3_${variant})

  foreach (tool libe3_interop_dapp libe3_interop_vectors libe3_spectrum_dapp)
    add_executable(${tool}${suffix} ${tool}.cpp)
    target_link_libraries(${tool}${suffix} PRIVATE libe3_${variant}_lib)
    # Third-party headers: keep the project's warning set off them.
    target_compile_options(${tool}${suffix} PRIVATE -w)
    add_dependencies(${tool}${suffix} libe3_${variant})
  endforeach ()
endfunction()

if (NOT OCUDU_LIBE3_SELECTED_SOURCE)
  message(STATUS "libe3 submodule not checked out; fetching ${OCUDU_LIBE3_GIT_TAG} from ${OCUDU_LIBE3_GIT_REPOSITORY}")
endif ()
ocudu_libe3_variant(upstream OFF "")
ocudu_libe3_variant(shared ON "_shared")

if (DAPP_TEST_PYTHON_EXECUTABLE AND TARGET e3ap_test_server)
  # One end-to-end suite per libe3 variant and link layer, so CI can run the ZMQ leg on runners
  # without kernel SCTP:
  #  - e2e_zmq:  libe3's ZMQ connector over ipc:// and tcp:// against the agent's ZMQ carrier, plus
  #              libe3's encoder vectors (APER and Protobuf). Needs only libzmq.
  #  - e2e_sctp: libe3's POSIX link over SCTP against the agent's SCTP carrier. Exits 77 (CTest:
  #              skipped) when the kernel cannot open SCTP sockets.
  # Each link layer runs once per encoding libe3 was built with: APER always, Protobuf with libprotobuf.
  if (OCUDU_LIBE3_PROTOBUF)
    set(OCUDU_LIBE3_ENCODINGS asn1,protobuf)
  else ()
    set(OCUDU_LIBE3_ENCODINGS asn1)
  endif ()
  foreach (variant upstream shared)
    if (variant STREQUAL "upstream")
      set(suffix "")
      set(name dapp_e3ap_libe3)
    else ()
      set(suffix "_shared")
      set(name dapp_e3ap_libe3_shared)
    endif ()
    set(command ${DAPP_TEST_PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/python/tests/test_libe3_e2e.py
        --server $<TARGET_FILE:e3ap_test_server> --dapp $<TARGET_FILE:libe3_interop_dapp${suffix}>
        --variant ${variant} --encodings ${OCUDU_LIBE3_ENCODINGS})
    if (OCUDU_LIBE3_ZMQ)
      add_test(NAME ${name}.e2e_zmq
        COMMAND ${command} --vectors $<TARGET_FILE:libe3_interop_vectors${suffix}> --transports zmq-ipc,zmq-tcp)
      set_tests_properties(${name}.e2e_zmq PROPERTIES
        ENVIRONMENT "OCUDU_E3_SCHEMA_DIR=${PROJECT_SOURCE_DIR}/schemas/e3"
        TIMEOUT 300
        LABELS "dapp;e3;python;interop;libe3;zmq")
      add_test(NAME ${name}.e2e_sctp COMMAND ${command} --transports sctp)
    else ()
      add_test(NAME ${name}.e2e_sctp
        COMMAND ${command} --vectors $<TARGET_FILE:libe3_interop_vectors${suffix}> --transports sctp)
    endif ()
    set_tests_properties(${name}.e2e_sctp PROPERTIES
      ENVIRONMENT "OCUDU_E3_SCHEMA_DIR=${PROJECT_SOURCE_DIR}/schemas/e3"
      TIMEOUT 300
      SKIP_RETURN_CODE 77
      LABELS "dapp;e3;python;interop;libe3;sctp")
    # The Spectrum service model of the OpenAirInterface dApp framework (RAN function 1) through a libe3 dApp:
    # the agent serves it as a compatibility function over E3SM-ISAC. The sensing ring is one object per host.
    add_test(NAME ${name}.spectrum_sm
      COMMAND ${DAPP_TEST_PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/python/tests/test_spectrum_sm.py
        --server $<TARGET_FILE:e3ap_test_server> --libe3-dapp $<TARGET_FILE:libe3_spectrum_dapp${suffix}>)
    set_tests_properties(${name}.spectrum_sm PROPERTIES
      ENVIRONMENT "OCUDU_E3_SCHEMA_DIR=${PROJECT_SOURCE_DIR}/schemas/e3"
      TIMEOUT 300
      RESOURCE_LOCK e3_l2_sensing
      LABELS "dapp;e3;python;interop;libe3;sctp")
  endforeach ()
  # Runs the fail-closed interop gate and renders its report (Markdown, and PDF when pdflatex is
  # present) into <build>/dapp-interop-report; see scripts/libe3_interop_report.py.
  add_custom_target(libe3_interop_report
    COMMAND ${DAPP_TEST_PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/libe3_interop_report.py --build ${PROJECT_BINARY_DIR}
    USES_TERMINAL
    COMMENT "libe3 interoperability gate + report")
  add_dependencies(libe3_interop_report libe3_interop_dapp libe3_interop_vectors libe3_interop_dapp_shared
                   libe3_interop_vectors_shared e3ap_test_server
                   dapp_runtime_test dapp_telemetry_allocation_test)
  if (TARGET dapp_e3ap_protobuf_conformance_test)
    add_dependencies(libe3_interop_report dapp_e3ap_protobuf_conformance_test)
  endif ()
endif ()
