# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

set_directory_properties(PROPERTIES LABELS "fapi_adaptor")

add_executable(fapi_translator_benchmark fapi_translator_benchmark.cpp)
target_include_directories(fapi_translator_benchmark PRIVATE
  ${PROJECT_SOURCE_DIR}/lib/fapi_adaptor/mac/p7
  ${PROJECT_SOURCE_DIR}/lib/fapi_adaptor/phy/p7
  ${PROJECT_SOURCE_DIR}/tests/unittests/fapi_adaptor/mac/p7)
target_link_libraries(fapi_translator_benchmark PRIVATE
  ocudu_mac_to_fapi_p7_fastpath_translator
  ocudu_phy_to_fapi_p7_fastpath_translator
  ocudu_fapi_precoding_codebook_tools
  ocudu_fapi_uci_part2_tools
  ocudu_mac_translator_helpers
  ocudu_upper_phy_support
  ocudu_support
  ocudulog)
if (TARGET ocudu_seams)
  target_link_libraries(fapi_translator_benchmark PRIVATE ocudu_seams)
endif ()
add_test(fapi_translator_benchmark fapi_translator_benchmark -R 2000)
