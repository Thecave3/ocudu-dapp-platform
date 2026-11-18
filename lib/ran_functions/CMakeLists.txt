# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

# Transport-neutral cores of RAN functions: one implementation of a service model, which the E2 agent and the E3 agent
# each serve through an adapter.
add_library(ocudu_llc_service STATIC llc/llc_service.cpp)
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
