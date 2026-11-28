# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

add_executable(ocudu-dappctl main.cpp)
target_link_libraries(ocudu-dappctl PRIVATE ocudu_dapp_e3_client)
install(TARGETS ocudu-dappctl RUNTIME COMPONENT dapp_sdk)
install(PROGRAMS ocudu_dappctl.py DESTINATION ${CMAKE_INSTALL_BINDIR} RENAME ocudu-dappctl.py
  COMPONENT dapp_sdk)
notify_binary_target(ocudu-dappctl)
