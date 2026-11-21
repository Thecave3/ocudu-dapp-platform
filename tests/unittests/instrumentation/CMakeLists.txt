# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

set_directory_properties(PROPERTIES LABELS "instrumentation")

add_executable(seam_registry_test seam_registry_test.cpp)
target_link_libraries(seam_registry_test ocudu_seams ocudu_support GTest::gtest ocudu_gtest_main)
gtest_discover_tests(seam_registry_test PROPERTIES LABELS "tsan")

add_executable(seam_bulk_area_test seam_bulk_area_test.cpp)
target_link_libraries(seam_bulk_area_test ocudu_seams ocudu_support GTest::gtest ocudu_gtest_main)
gtest_discover_tests(seam_bulk_area_test PROPERTIES LABELS "tsan")
