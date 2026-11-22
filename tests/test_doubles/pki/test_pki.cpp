// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "test_pki.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <ftw.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <unistd.h>

using namespace ocudu;
using namespace ocudu::test_helpers;

namespace {

EVP_PKEY* make_key()
{
  return EVP_EC_gen("P-256");
}

bool write_key(EVP_PKEY* key, const std::string& path)
{
  FILE* file = std::fopen(path.c_str(), "w");
  if (file == nullptr) {
    return false;
  }
  const bool ok = PEM_write_PrivateKey(file, key, nullptr, nullptr, 0, nullptr, nullptr) == 1;
  std::fclose(file);
  return ok;
}

bool write_certificate(X509* certificate, const std::string& path)
{
  FILE* file = std::fopen(path.c_str(), "w");
  if (file == nullptr) {
    return false;
  }
  const bool ok = PEM_write_X509(file, certificate) == 1;
  std::fclose(file);
  return ok;
}

void add_extension(X509* certificate, X509* issuer, int nid, const char* value)
{
  X509V3_CTX context;
  X509V3_set_ctx_nodb(&context);
  X509V3_set_ctx(&context, issuer, certificate, nullptr, nullptr, 0);
  X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, &context, nid, value);
  if (extension != nullptr) {
    X509_add_ext(certificate, extension, -1);
    X509_EXTENSION_free(extension);
  }
}

/// Makes a certificate for \p key, signed by \p issuer_key (itself when \p issuer is null).
X509* make_certificate(EVP_PKEY*            key,
                       const std::string&   common_name,
                       X509*                issuer,
                       EVP_PKEY*            issuer_key,
                       bool                 authority,
                       std::chrono::seconds not_before,
                       std::chrono::seconds not_after,
                       long                 serial)
{
  X509* certificate = X509_new();
  X509_set_version(certificate, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(certificate), serial);
  X509_gmtime_adj(X509_getm_notBefore(certificate), static_cast<long>(not_before.count()));
  X509_gmtime_adj(X509_getm_notAfter(certificate), static_cast<long>(not_after.count()));
  X509_set_pubkey(certificate, key);
  X509_NAME* name = X509_get_subject_name(certificate);
  X509_NAME_add_entry_by_txt(name, "O", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("ocudu-test"), -1, -1, 0);
  X509_NAME_add_entry_by_txt(
      name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(common_name.c_str()), -1, -1, 0);
  X509_set_issuer_name(certificate, issuer != nullptr ? X509_get_subject_name(issuer) : name);
  X509* signer = issuer != nullptr ? issuer : certificate;
  if (authority) {
    add_extension(certificate, signer, NID_basic_constraints, "critical,CA:TRUE");
    add_extension(certificate, signer, NID_key_usage, "critical,keyCertSign,cRLSign");
  } else {
    add_extension(certificate, signer, NID_basic_constraints, "CA:FALSE");
    add_extension(certificate, signer, NID_subject_alt_name, ("DNS:" + common_name).c_str());
  }
  X509_sign(certificate, issuer_key, EVP_sha256());
  return certificate;
}

} // namespace

struct test_pki::implementation {
  std::string directory;
  EVP_PKEY*   ca_key       = nullptr;
  X509*       ca           = nullptr;
  EVP_PKEY*   other_ca_key = nullptr;
  X509*       other_ca     = nullptr;
  std::string ca_path;
  std::string other_ca_path;
  long        serial = 2;
  unsigned    issued = 0;
  bool        ok     = false;

  ~implementation()
  {
    X509_free(ca);
    X509_free(other_ca);
    EVP_PKEY_free(ca_key);
    EVP_PKEY_free(other_ca_key);
    if (not directory.empty()) {
      ::nftw(
          directory.c_str(),
          [](const char* path, const struct stat*, int, struct FTW*) { return ::remove(path); },
          8,
          FTW_DEPTH | FTW_PHYS);
    }
  }
};

test_pki::test_pki() : state(std::make_unique<implementation>())
{
  char pattern[] = "/tmp/ocudu-test-pki-XXXXXX";
  if (::mkdtemp(pattern) == nullptr) {
    return;
  }
  state->directory    = pattern;
  state->ca_key       = make_key();
  state->other_ca_key = make_key();
  state->ca           = make_certificate(
      state->ca_key, "ocudu-test-ca", nullptr, state->ca_key, true, std::chrono::hours(-1), std::chrono::hours(48), 1);
  state->other_ca      = make_certificate(state->other_ca_key,
                                     "ocudu-other-ca",
                                     nullptr,
                                     state->other_ca_key,
                                     true,
                                     std::chrono::hours(-1),
                                     std::chrono::hours(48),
                                     1);
  state->ca_path       = state->directory + "/ca.crt";
  state->other_ca_path = state->directory + "/other-ca.crt";
  state->ok = state->ca != nullptr and state->other_ca != nullptr and write_certificate(state->ca, state->ca_path) and
              write_certificate(state->other_ca, state->other_ca_path);
}

test_pki::~test_pki() = default;

bool test_pki::valid() const
{
  return state->ok;
}

const std::string& test_pki::ca_certificate() const
{
  return state->ca_path;
}

const std::string& test_pki::other_ca_certificate() const
{
  return state->other_ca_path;
}

test_credentials test_pki::issue(const std::string&   common_name,
                                 std::chrono::seconds not_before,
                                 std::chrono::seconds not_after,
                                 bool                 by_other_ca)
{
  test_credentials  result;
  EVP_PKEY*         key         = make_key();
  X509*             certificate = make_certificate(key,
                                       common_name,
                                       by_other_ca ? state->other_ca : state->ca,
                                       by_other_ca ? state->other_ca_key : state->ca_key,
                                       false,
                                       not_before,
                                       not_after,
                                       state->serial++);
  const std::string base        = state->directory + "/leaf" + std::to_string(state->issued++);
  result.certificate            = base + ".crt";
  result.private_key            = base + ".key";
  if (not write_certificate(certificate, result.certificate) or not write_key(key, result.private_key)) {
    result = {};
  }
  X509_free(certificate);
  EVP_PKEY_free(key);
  return result;
}

bool ocudu::test_helpers::sctp_auth_enabled()
{
  std::ifstream file("/proc/sys/net/sctp/auth_enable");
  int           value = 0;
  return file >> value and value == 1;
}
