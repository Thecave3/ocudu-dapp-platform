# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

set_directory_properties(PROPERTIES LABELS "e2ap")

include_directories(../../..)

add_executable(e2sm_kpm_collection_benchmark e2sm_kpm_collection_benchmark.cpp)
target_link_libraries(e2sm_kpm_collection_benchmark ocudu_e2 ocudu_seams e2ap_asn1 e2_test_helpers ocudu_support ocudulog)
add_test(e2sm_kpm_collection_benchmark e2sm_kpm_collection_benchmark -R 100)
