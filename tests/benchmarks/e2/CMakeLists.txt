# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

set_directory_properties(PROPERTIES LABELS "e2ap")

include_directories(../../..)

add_executable(e2sm_kpm_collection_benchmark e2sm_kpm_collection_benchmark.cpp)
target_link_libraries(e2sm_kpm_collection_benchmark ocudu_e2 ocudu_seams e2ap_asn1 e2_test_helpers ocudu_support ocudulog)
add_test(e2sm_kpm_collection_benchmark e2sm_kpm_collection_benchmark -R 100)

add_executable(e2_multi_ric_benchmark e2_multi_ric_benchmark.cpp)
target_link_libraries(e2_multi_ric_benchmark ocudu_e2 ocudu_ran_function_core e2ap_asn1 e2_test_helpers ocudu_support ocudulog)
if (TARGET ocudu_e2_bulk)
  target_link_libraries(e2_multi_ric_benchmark ocudu_e2_bulk)
  target_compile_definitions(e2_multi_ric_benchmark PRIVATE OCUDU_E2_BULK_BENCHMARK=1)
endif ()
add_test(e2_multi_ric_benchmark e2_multi_ric_benchmark -R 200)
