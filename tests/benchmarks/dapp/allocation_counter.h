// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include <cstdint>

namespace ocudu::dapp::bench {

/// \brief Counts the heap allocations of a benchmark executable.
///
/// The executable that links allocation_counter.cpp replaces \c malloc and its relatives, so the count covers
/// \c operator \c new and the C allocations of the generated ASN.1 codecs alike. Frees are not counted.
struct allocation_counter {
  /// Returns the number of allocations that the calling thread made since it started.
  static uint64_t thread_count() noexcept;
  /// Returns the number of bytes that the calling thread asked for since it started.
  static uint64_t thread_bytes() noexcept;
  /// Returns the number of allocations that all threads made since the process started.
  static uint64_t process_count() noexcept;
};

} // namespace ocudu::dapp::bench
