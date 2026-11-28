// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

namespace ocudu::dapp::test {

/// True in a build with AddressSanitizer or ThreadSanitizer. Their slowdown voids the wall-clock bounds of the tests
/// of real-time behaviour, which loosen those bounds or skip in such a build.
inline constexpr bool sanitized_build =
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    true;
#else
    false;
#endif

} // namespace ocudu::dapp::test
