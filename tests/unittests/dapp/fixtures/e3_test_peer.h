// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#pragma once

#include "ocudu/dapp/e3/data_channel_client.h"
#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/dapp/e3/portable_data_store.h"
#include <arpa/inet.h>
#include <cerrno>
#include <deque>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <optional>
#include <sys/socket.h>
#include <tuple>
#include <unistd.h>
#include <vector>

namespace ocudu::dapp::e3 {

/// Creates the portable data store that an E3AP endpoint under test requires.
inline std::shared_ptr<portable_data_store> make_test_store()
{
  portable_data_store_config config;
  config.maximum_subscriptions  = 16;
  config.maximum_retained_bytes = 16 * 1024 * 1024;
  config.maximum_object_bytes   = 4 * 1024 * 1024;
  config.maximum_metadata_bytes = 64 * 1024;
  config.minimum_chunk_bytes    = 1024;
  config.maximum_chunk_bytes    = 64 * 1024;
  config.minimum_lease_us       = 100'000;
  config.maximum_lease_us       = 60'000'000;
  return portable_data_store::create(config).first;
}

/// One reassembled indication.
struct e3_test_indication {
  e3ap_indication_message head;
  std::vector<uint8_t>    payload;
};

/// \brief Blocking E3AP dApp over a one-to-one SCTP association, in APER, for tests.
///
/// Indications that arrive while the peer waits for a response are kept and returned by \c next_indication().
class e3_test_peer
{
public:
  e3_test_peer(uint16_t port, std::optional<e3ap_capabilities> capabilities_) : capabilities(capabilities_)
  {
    descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port   = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    // Acknowledge every chunk: the delayed-SACK default stalls the sender of the agent.
    sctp_sack_info sack{};
    sack.sack_delay = 0;
    sack.sack_freq  = 1;
    ::setsockopt(descriptor, IPPROTO_SCTP, SCTP_DELAYED_SACK, &sack, sizeof(sack));
    const int buffer_bytes = 8 * 1024 * 1024;
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVBUF, &buffer_bytes, sizeof(buffer_bytes));
    ::setsockopt(descriptor, SOL_SOCKET, SO_SNDBUF, &buffer_bytes, sizeof(buffer_bytes));
    connected = descriptor >= 0 && ::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    // Longer than the initial retransmission timeout of SCTP (3 s).
    set_timeout(std::chrono::seconds(5));
  }
  ~e3_test_peer()
  {
    if (descriptor >= 0) {
      ::close(descriptor);
    }
  }
  e3_test_peer(const e3_test_peer&)            = delete;
  e3_test_peer& operator=(const e3_test_peer&) = delete;

  /// Data channel of the session, connected at setup when the agent granted it.
  e3_data_channel_client channel;

  bool ok() const { return connected; }

  void set_timeout(std::chrono::milliseconds timeout)
  {
    timeval value{static_cast<time_t>(timeout.count() / 1000), static_cast<suseconds_t>((timeout.count() % 1000) * 1000)};
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof(value));
  }

  /// Sends a message under a fresh PDU identifier and returns that identifier, or zero.
  uint32_t post(e3ap_message message)
  {
    e3ap_pdu pdu;
    pdu.id       = next_pdu_id++;
    pdu.message  = std::move(message);
    auto encoded = e3ap_asn1_codec::encode(pdu);
    if (!encoded) {
      ADD_FAILURE() << "peer cannot encode: " << encoded.detail;
      return 0;
    }
    return ::send(descriptor, encoded.value->data(), encoded.value->size(), MSG_NOSIGNAL) ==
                   static_cast<ssize_t>(encoded.value->size())
               ? pdu.id
               : 0;
  }

  /// Sets the association up and returns the response.
  std::optional<e3ap_setup_response> setup()
  {
    e3ap_setup_request request;
    request.dapp_name    = "test-dapp";
    request.dapp_version = "0.0.1";
    request.vendor       = "OCUDU";
    request.capabilities = capabilities;
    auto response        = request_as<e3ap_setup_response>(std::move(request));
    if (response && response->dapp_identifier) {
      dapp_id = *response->dapp_identifier;
      if (response->data_channel) {
        // The agent sends the regions of a subscription by reference here.
        EXPECT_EQ(channel.connect(response->data_channel->path, response->data_channel->token.bytes, dapp_id), "");
      }
    }
    return response;
  }

  /// Sends a message and returns the next message of type \c T. Indications in between are kept.
  template <typename T>
  std::optional<T> request_as(e3ap_message message)
  {
    last_request_id = post(std::move(message));
    return last_request_id != 0 ? receive_as<T>() : std::nullopt;
  }

  /// Returns the next message of type \c T. Indications in between are kept.
  template <typename T>
  std::optional<T> receive_as()
  {
    // A message that arrived while the peer waited for an indication is taken first.
    for (auto it = others.begin(); it != others.end(); ++it) {
      if (auto* body = std::get_if<T>(&it->message)) {
        T result = std::move(*body);
        others.erase(it);
        return result;
      }
    }
    while (auto pdu = receive()) {
      if (auto* body = std::get_if<T>(&pdu->message)) {
        return *body;
      }
      keep(*pdu);
    }
    return std::nullopt;
  }

  /// Returns the next indication, reassembled, or nullopt after the receive timeout.
  std::optional<e3_test_indication> next_indication()
  {
    while (indications.empty()) {
      auto pdu = receive();
      if (!pdu) {
        return std::nullopt;
      }
      keep(*pdu);
    }
    e3_test_indication indication = std::move(indications.front());
    indications.pop_front();
    return indication;
  }

  /// Gives back indications that a reader took but did not use: the next calls of \c next_indication() return them
  /// first, in their order.
  void put_back(std::vector<e3_test_indication> unused)
  {
    indications.insert(
        indications.begin(), std::make_move_iterator(unused.begin()), std::make_move_iterator(unused.end()));
  }

  /// Messages other than indications that arrived while the peer waited for something else.
  std::deque<e3ap_pdu> others;

  uint16_t dapp_id         = 0;
  uint32_t last_request_id = 0;

private:
  std::optional<e3ap_pdu> receive()
  {
    std::vector<uint8_t> message;
    std::vector<uint8_t> chunk(64 * 1024);
    while (true) {
      iovec  vector{chunk.data(), chunk.size()};
      msghdr header{};
      header.msg_iov         = &vector;
      header.msg_iovlen      = 1;
      const ssize_t received = ::recvmsg(descriptor, &header, 0);
      if (received <= 0) {
        return std::nullopt;
      }
      if ((header.msg_flags & MSG_NOTIFICATION) != 0) {
        continue;
      }
      message.insert(message.end(), chunk.begin(), chunk.begin() + received);
      if ((header.msg_flags & MSG_EOR) != 0) {
        break;
      }
    }
    auto decoded = e3ap_asn1_codec::decode(message);
    if (!decoded) {
      ADD_FAILURE() << "peer cannot decode: " << decoded.detail;
      return std::nullopt;
    }
    return *decoded.value;
  }

  void keep(e3ap_pdu& pdu)
  {
    auto* indication = std::get_if<e3ap_indication_message>(&pdu.message);
    if (indication == nullptr) {
      others.push_back(std::move(pdu));
      return;
    }
    if (indication->fragment_count == 1) {
      indications.push_back({*indication, indication->protocol_data});
      return;
    }
    // The fragments of one indication share the subscription, the telemetry and the sequence, and arrive in order.
    const assembly_key key{indication->subscription_id.value_or(0),
                           indication->telemetry_identifier.value_or(0),
                           indication->sequence.value_or(0)};
    auto&              pending = assembly[key];
    if (indication->fragment_index == 0) {
      pending.head = *indication;
      pending.payload.clear();
    }
    pending.payload.insert(pending.payload.end(), indication->protocol_data.begin(), indication->protocol_data.end());
    if (indication->fragment_index + 1U == indication->fragment_count) {
      indications.push_back(std::move(pending));
      assembly.erase(key);
    }
  }

  int                                                         descriptor = -1;
  bool                                                        connected  = false;
  std::optional<e3ap_capabilities>                            capabilities;
  uint32_t                                                    next_pdu_id = 1;
  std::deque<e3_test_indication>                              indications;
  /// Subscription, telemetry and sequence of an indication.
  using assembly_key = std::tuple<uint16_t, uint16_t, uint64_t>;
  std::map<assembly_key, e3_test_indication> assembly;
};

} // namespace ocudu::dapp::e3
