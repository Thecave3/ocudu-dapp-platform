// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "test_pki.h"
#include <arpa/inet.h>
#include <csignal>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <optional>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace ocudu {
namespace test_helpers {

/// What the client of a test presents and trusts.
struct dtls_client_options {
  /// Certificate and key of the client. Empty: the client presents none.
  test_credentials credentials;
  /// Authority that signs the certificate of the server.
  std::string ca_certificate;
};

/// \brief Blocking DTLS over SCTP client of a one-to-one association, written with OpenSSL directly.
class dtls_test_client
{
public:
  /// Connects to 127.0.0.1:port and runs the handshake.
  dtls_test_client(uint16_t port, const dtls_client_options& options)
  {
    // OpenSSL writes to the SCTP socket without MSG_NOSIGNAL.
    std::signal(SIGPIPE, SIG_IGN);
    descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
    if (descriptor < 0) {
      error = "socket";
      return;
    }
    const int buffer_bytes = 4 * 1024 * 1024;
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVBUF, &buffer_bytes, sizeof(buffer_bytes));
    ::setsockopt(descriptor, SOL_SOCKET, SO_SNDBUF, &buffer_bytes, sizeof(buffer_bytes));
    timeval timeout{5, 0};
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    // As every E3 client: a SACK for every chunk, and no Nagle delay (docs/dapp/e3_wire.md, "Socket options").
    sctp_sack_info sack{};
    sack.sack_delay = 0;
    sack.sack_freq  = 1;
    ::setsockopt(descriptor, IPPROTO_SCTP, SCTP_DELAYED_SACK, &sack, sizeof(sack));
    const int enabled = 1;
    ::setsockopt(descriptor, IPPROTO_SCTP, SCTP_NODELAY, &enabled, sizeof(enabled));
    context = SSL_CTX_new(DTLS_client_method());
    if (not options.credentials.certificate.empty() and
        (SSL_CTX_use_certificate_file(context, options.credentials.certificate.c_str(), SSL_FILETYPE_PEM) != 1 or
         SSL_CTX_use_PrivateKey_file(context, options.credentials.private_key.c_str(), SSL_FILETYPE_PEM) != 1)) {
      error = "client credentials";
      return;
    }
    SSL_CTX_load_verify_locations(context, options.ca_certificate.c_str(), nullptr);
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, nullptr);
    // SCTP-AUTH is set up on the socket before the association exists.
    BIO* probe = BIO_new_dgram_sctp(descriptor, BIO_NOCLOSE);
    if (probe == nullptr) {
      error = "SCTP-AUTH";
      return;
    }
    BIO_free(probe);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port   = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      error = "connect";
      return;
    }
    ssl = SSL_new(context);
    bio = BIO_new_dgram_sctp(descriptor, BIO_NOCLOSE);
    SSL_set_bio(ssl, bio, bio);
    ERR_clear_error();
    if (SSL_connect(ssl) != 1) {
      char text[256] = {};
      ERR_error_string_n(ERR_get_error(), text, sizeof(text));
      error = std::string("handshake: ") + text;
      return;
    }
    connected = true;
  }

  ~dtls_test_client()
  {
    if (ssl != nullptr) {
      SSL_free(ssl);
    }
    if (context != nullptr) {
      SSL_CTX_free(context);
    }
    if (descriptor >= 0) {
      ::close(descriptor);
    }
  }
  dtls_test_client(const dtls_test_client&)            = delete;
  dtls_test_client& operator=(const dtls_test_client&) = delete;

  bool               ok() const { return connected; }
  const std::string& failure() const { return error; }

  /// Sends one message on stream 0.
  bool send(const std::vector<uint8_t>& message)
  {
    ERR_clear_error();
    return connected and
           SSL_write(ssl, message.data(), static_cast<int>(message.size())) == static_cast<int>(message.size());
  }

  /// Receives one message; nothing when the session closed or stayed silent for 5 s.
  std::optional<std::vector<uint8_t>> receive()
  {
    if (not connected) {
      return std::nullopt;
    }
    std::vector<uint8_t> buffer(16384 + 256);
    ERR_clear_error();
    const int received = SSL_read(ssl, buffer.data(), static_cast<int>(buffer.size()));
    if (received <= 0) {
      closed = SSL_get_error(ssl, received) != SSL_ERROR_WANT_READ;
      return std::nullopt;
    }
    buffer.resize(static_cast<size_t>(received));
    return buffer;
  }

  /// The last \c receive() ended because the session closed.
  bool peer_closed() const { return closed; }

private:
  int         descriptor = -1;
  SSL_CTX*    context    = nullptr;
  SSL*        ssl        = nullptr;
  BIO*        bio        = nullptr;
  bool        connected  = false;
  bool        closed     = false;
  std::string error;
};

} // namespace test_helpers
} // namespace ocudu
