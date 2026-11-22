# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

# Test certificate authorities, for the tests of DTLS over SCTP. Only with OpenSSL with SCTP support.
if (OPENSSL_HAS_DTLS_SCTP)
  add_library(ocudu_test_pki STATIC test_pki.cpp)
  target_include_directories(ocudu_test_pki PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(ocudu_test_pki PUBLIC OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(ocudu_test_pki PUBLIC OCUDU_TEST_HAVE_DTLS=1)
endif ()
