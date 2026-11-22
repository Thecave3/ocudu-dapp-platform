# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

set_directory_properties(PROPERTIES LABELS "instrumentation")

add_executable(seam_hook_benchmark seam_hook_benchmark.cpp)
target_link_libraries(seam_hook_benchmark ocudu_seams ocudu_support)
add_test(seam_hook_benchmark seam_hook_benchmark -R 1000000)

add_executable(msg_copy_benchmark msg_copy_benchmark.cpp)
target_link_libraries(msg_copy_benchmark ocudu_seams f1ap_asn1 ocudu_support)
add_test(msg_copy_benchmark msg_copy_benchmark -R 20000)
