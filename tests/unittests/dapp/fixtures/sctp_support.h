// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ocudu::dapp::test {

/// Whether the kernel provides SCTP sockets (the sctp module). Probed once per process.
inline bool sctp_sockets_available()
{
  static const bool available = [] {
    const int fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_SCTP);
    if (fd < 0) {
      return false;
    }
    ::close(fd);
    return true;
  }();
  return available;
}

} // namespace ocudu::dapp::test

/// Skips the current test on a host whose kernel has no SCTP: the E3 transports and the agents behind them need it.
#define OCUDU_SKIP_WITHOUT_SCTP()                                                                                      \
  if (!ocudu::dapp::test::sctp_sockets_available())                                                                    \
  GTEST_SKIP() << "SCTP sockets are unavailable in this kernel (load the sctp module)"
