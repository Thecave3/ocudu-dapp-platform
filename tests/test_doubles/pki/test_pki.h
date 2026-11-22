// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include <chrono>
#include <memory>
#include <string>

namespace ocudu {
namespace test_helpers {

/// Certificate and private key of a test, as PEM files.
struct test_credentials {
  std::string certificate;
  std::string private_key;
};

/// \brief Two test certificate authorities and the certificates that they sign, in a temporary directory.
///
/// The keys are ECDSA P-256. The directory goes with the object.
class test_pki
{
public:
  test_pki();
  ~test_pki();
  test_pki(const test_pki&)            = delete;
  test_pki& operator=(const test_pki&) = delete;

  /// False when the authorities could not be made.
  bool valid() const;

  /// Certificate of the authority that the endpoints trust.
  const std::string& ca_certificate() const;
  /// Certificate of an authority that no endpoint trusts.
  const std::string& other_ca_certificate() const;

  /// \brief Issues a certificate with the given common name and DNS subject alternative name.
  ///
  /// \p not_before and \p not_after are offsets from now. \p by_other_ca signs it with the authority that no endpoint
  /// trusts.
  test_credentials issue(const std::string&   common_name,
                         std::chrono::seconds not_before  = std::chrono::hours(-1),
                         std::chrono::seconds not_after   = std::chrono::hours(24),
                         bool                 by_other_ca = false);

private:
  struct implementation;
  std::unique_ptr<implementation> state;
};

/// True when the network namespace authenticates SCTP chunks (net.sctp.auth_enable), which DTLS over SCTP needs.
bool sctp_auth_enabled();

} // namespace test_helpers
} // namespace ocudu
