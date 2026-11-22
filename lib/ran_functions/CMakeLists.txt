# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

# Transport-neutral cores of RAN functions: one implementation of a service model, which the E2 agent and the E3 agent
# each serve through an adapter.
add_library(ocudu_llc_service STATIC llc/llc_service.cpp llc/llc_control_executor.cpp llc/llc_srs_copy.cpp)
set_target_properties(ocudu_llc_service PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(ocudu_llc_service
        PUBLIC ocudu_ran ocudu_support
        PRIVATE e2sm_llc_asn1 ocudu_slot_control ocudu_seams Threads::Threads)
add_to_exported_libs(ocudu_llc_service)

# E3 adapter of the Lower Layers Control core: RAN function E3SM-LLC of the E3 agent.
if (TARGET ocudu_dapp_e3_sctp)
  add_library(ocudu_e3sm_llc STATIC llc/e3sm_llc_function.cpp)
  set_target_properties(ocudu_e3sm_llc PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_link_libraries(ocudu_e3sm_llc
          PUBLIC ocudu_llc_service ocudu_dapp_e3_sctp
          PRIVATE e2sm_llc_asn1)
endif ()

# Common interface of the RAN function cores and the codec of the containers that carry E2SM octets over E3.
add_library(ocudu_ran_function_core STATIC
        core/octet_pair.cpp
        core/function_counters.cpp
        core/authority.cpp
        core/audit_log.cpp)
set_target_properties(ocudu_ran_function_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(ocudu_ran_function_core PUBLIC ocudu_ran ocudu_support PRIVATE asn1_utils ocudulog Threads::Threads)
add_to_exported_libs(ocudu_ran_function_core)

# The Lower Layers Control core behind the common interface.
add_library(ocudu_llc_function_core STATIC core/llc_function_core.cpp)
set_target_properties(ocudu_llc_function_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(ocudu_llc_function_core PUBLIC ocudu_ran_function_core ocudu_llc_service)
add_to_exported_libs(ocudu_llc_function_core)

# E3 adapter of any RAN function core.
if (TARGET ocudu_dapp_e3_sctp)
  add_library(ocudu_e3_core_function STATIC core/e3_core_function.cpp)
  set_target_properties(ocudu_e3_core_function PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_link_libraries(ocudu_e3_core_function PUBLIC ocudu_ran_function_core ocudu_dapp_e3_sctp)
endif ()

# Core of the slice-level PRB quota: one path for E2SM-RC, E2SM-CCC, E3SM-RC and the operator command.
add_library(ocudu_slice_policy STATIC slice_policy/slice_policy_service.cpp)
set_target_properties(ocudu_slice_policy PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(ocudu_slice_policy PUBLIC ocudu_ran ocudu_support PRIVATE ocudu_slot_control)
add_to_exported_libs(ocudu_slice_policy)
