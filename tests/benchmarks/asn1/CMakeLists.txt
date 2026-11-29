# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

set_directory_properties(PROPERTIES LABELS "asn1")

add_executable(asn1_per_benchmark asn1_per_benchmark.cpp)
target_link_libraries(asn1_per_benchmark f1ap_asn1 ocudulog ocudu_support)
add_test(asn1_per_benchmark asn1_per_benchmark -R 2000)
