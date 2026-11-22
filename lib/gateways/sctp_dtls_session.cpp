// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/gateways/sctp_dtls_session.h"
#include "sctp_dtls.h"
#include "sctp_dtls_ssl.h"
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <sys/stat.h>

#ifdef OCUDU_HAVE_OPENSSL_DTLS
#include <openssl/x509v3.h>
#endif

using namespace ocudu;

#ifdef OCUDU_HAVE_OPENSSL_DTLS

static_assert(dtls_ssl::dtls_max_len == 9100, "the E3 carrier states the same bound");

namespace {

std::string openssl_errors()
{
  std::string   text;
  unsigned long code;
  while ((code = ERR_get_error()) != 0) {
    char buffer[256];
    ERR_error_string_n(code, buffer, sizeof(buffer));
    if (not text.empty()) {
      text += "; ";
    }
    text += buffer;
  }
  return text;
}

std::string name_text(X509_NAME* name)
{
  if (name == nullptr) {
    return {};
  }
  BIO* memory = BIO_new(BIO_s_mem());
  if (memory == nullptr) {
    return {};
  }
  X509_NAME_print_ex(memory, name, 0, XN_FLAG_RFC2253);
  char*       data   = nullptr;
  const long  length = BIO_get_mem_data(memory, &data);
  std::string text(data != nullptr && length > 0 ? std::string(data, static_cast<size_t>(length)) : std::string());
  BIO_free(memory);
  return text;
}

std::string common_name_of(X509_NAME* name)
{
  const int index = X509_NAME_get_index_by_NID(name, NID_commonName, -1);
  if (index < 0) {
    return {};
  }
  ASN1_STRING*   value  = X509_NAME_ENTRY_get_data(X509_NAME_get_entry(name, index));
  unsigned char* utf8   = nullptr;
  const int      length = ASN1_STRING_to_UTF8(&utf8, value);
  if (length < 0) {
    return {};
  }
  std::string text(reinterpret_cast<const char*>(utf8), static_cast<size_t>(length));
  OPENSSL_free(utf8);
  return text;
}

class openssl_sctp_dtls_session final : public sctp_dtls_session
{
public:
  openssl_sctp_dtls_session(SSL* ssl_, BIO* bio_, dtls_mode mode_) : ssl(ssl_), bio(bio_), mode(mode_) {}

  ~openssl_sctp_dtls_session() override { SSL_free(ssl); }

  dtls_io_result handshake() override
  {
    ERR_clear_error();
    const int ret = mode == dtls_mode::server ? SSL_accept(ssl) : SSL_connect(ssl);
    if (ret == 1) {
      if (SSL_get_verify_result(ssl) != X509_V_OK) {
        error =
            std::string("peer certificate not verified: ") + X509_verify_cert_error_string(SSL_get_verify_result(ssl));
        return dtls_io_result::failed;
      }
      return dtls_io_result::done;
    }
    return failure(ret, "handshake");
  }

  dtls_io_result read(span<uint8_t> buffer, size_t& length) override
  {
    ERR_clear_error();
    const int ret = SSL_read(ssl, buffer.data(), static_cast<int>(buffer.size()));
    if (ret > 0) {
      length = static_cast<size_t>(ret);
      return dtls_io_result::done;
    }
    return failure(ret, "read");
  }

  dtls_io_result write(span<const uint8_t> message, uint16_t stream, uint32_t ppid) override
  {
    ERR_clear_error();
    bio_dgram_sctp_sndinfo info{};
    info.snd_sid  = stream;
    info.snd_ppid = htonl(ppid);
    BIO_ctrl(bio, BIO_CTRL_DGRAM_SCTP_SET_SNDINFO, sizeof(info), &info);
    const int ret = SSL_write(ssl, message.data(), static_cast<int>(message.size()));
    if (ret > 0) {
      return dtls_io_result::done;
    }
    return failure(ret, "write");
  }

  std::optional<dtls_peer_certificate> peer_certificate() const override
  {
    X509* certificate = SSL_get1_peer_certificate(ssl);
    if (certificate == nullptr) {
      return std::nullopt;
    }
    dtls_peer_certificate result;
    result.subject     = name_text(X509_get_subject_name(certificate));
    result.common_name = common_name_of(X509_get_subject_name(certificate));
    result.issuer      = name_text(X509_get_issuer_name(certificate));
    auto* names = static_cast<GENERAL_NAMES*>(X509_get_ext_d2i(certificate, NID_subject_alt_name, nullptr, nullptr));
    if (names != nullptr) {
      for (int i = 0, e = sk_GENERAL_NAME_num(names); i != e; ++i) {
        const GENERAL_NAME* name = sk_GENERAL_NAME_value(names, i);
        if (name->type == GEN_DNS || name->type == GEN_URI) {
          const ASN1_STRING* value = name->type == GEN_DNS ? name->d.dNSName : name->d.uniformResourceIdentifier;
          result.alt_names.push_back(std::string(name->type == GEN_DNS ? "dns:" : "uri:") +
                                     std::string(reinterpret_cast<const char*>(ASN1_STRING_get0_data(value)),
                                                 static_cast<size_t>(ASN1_STRING_length(value))));
        }
      }
      GENERAL_NAMES_free(names);
    }
    X509_free(certificate);
    return result;
  }

  const std::string& last_error() const override { return error; }

  void shutdown() override
  {
    ERR_clear_error();
    SSL_shutdown(ssl);
  }

private:
  dtls_io_result failure(int ret, const char* operation)
  {
    const int saved_errno = errno;
    const int code        = SSL_get_error(ssl, ret);
    switch (code) {
      case SSL_ERROR_WANT_READ:
        return dtls_io_result::want_read;
      case SSL_ERROR_WANT_WRITE:
        return dtls_io_result::want_write;
      case SSL_ERROR_ZERO_RETURN:
        error = std::string(operation) + ": the peer closed the session";
        return dtls_io_result::closed;
      default:
        break;
    }
    error             = std::string(operation) + " failed";
    const long verify = SSL_get_verify_result(ssl);
    if (verify != X509_V_OK) {
      error += std::string(": ") + X509_verify_cert_error_string(verify);
    }
    const std::string details = openssl_errors();
    if (not details.empty()) {
      error += ": " + details;
    } else if (code == SSL_ERROR_SYSCALL && saved_errno != 0) {
      error += std::string(": ") + std::strerror(saved_errno);
    }
    return code == SSL_ERROR_SYSCALL && (saved_errno == ENOTCONN || saved_errno == ESHUTDOWN || saved_errno == 0)
               ? dtls_io_result::closed
               : dtls_io_result::failed;
  }

  SSL*        ssl;
  BIO*        bio;
  dtls_mode   mode;
  std::string error;
};

class openssl_sctp_dtls_endpoint final : public sctp_dtls_endpoint
{
public:
  explicit openssl_sctp_dtls_endpoint(const dtls_context_config& config) : context(config) {}

  bool init(int socket) { return context.init(socket); }

  std::unique_ptr<sctp_dtls_session> create_session(int socket, dtls_mode mode, std::string& error) override
  {
    SSL* ssl = SSL_new(context.get_ssl_ctx());
    if (ssl == nullptr) {
      error = "cannot create a DTLS session: " + openssl_errors();
      return nullptr;
    }
    SSL_set_mode(ssl, SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    BIO* bio = BIO_new_dgram_sctp(socket, BIO_NOCLOSE);
    if (bio == nullptr) {
      SSL_free(ssl);
      error = "cannot create the SCTP BIO of a DTLS session (is net.sctp.auth_enable=1?): " + openssl_errors();
      return nullptr;
    }
    SSL_set_bio(ssl, bio, bio);
    return std::make_unique<openssl_sctp_dtls_session>(ssl, bio, mode);
  }

private:
  openssl_dtls_context context;
};

bool readable_file(const std::string& path)
{
  struct stat info {};
  return not path.empty() and ::stat(path.c_str(), &info) == 0 and S_ISREG(info.st_mode);
}

} // namespace

bool ocudu::sctp_dtls_supported() noexcept
{
  return true;
}

std::unique_ptr<sctp_dtls_endpoint>
ocudu::create_sctp_dtls_endpoint(const dtls_context_config& config, int socket, std::string& error)
{
  for (const auto& [what, path] : {std::pair<const char*, const std::string&>{"certificate", config.cert_filename},
                                   {"private key", config.key_filename},
                                   {"CA certificate", config.ca_cert_filename}}) {
    if (not readable_file(path)) {
      error = std::string("DTLS ") + what + " file '" + path + "' cannot be read";
      return nullptr;
    }
  }
  auto endpoint = std::make_unique<openssl_sctp_dtls_endpoint>(config);
  if (not endpoint->init(socket)) {
    error = "cannot initialise the DTLS context (certificate, key, CA or SCTP-AUTH; net.sctp.auth_enable must be 1), "
            "see the SCTP log";
    return nullptr;
  }
  return endpoint;
}

#else

bool ocudu::sctp_dtls_supported() noexcept
{
  return false;
}

std::unique_ptr<sctp_dtls_endpoint>
ocudu::create_sctp_dtls_endpoint(const dtls_context_config& config, int socket, std::string& error)
{
  error = "DTLS over SCTP needs OpenSSL with SCTP support, which this build does not have";
  return nullptr;
}

#endif
