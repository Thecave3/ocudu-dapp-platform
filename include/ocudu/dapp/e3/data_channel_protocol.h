// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// Messages of the E3 data channel, version 1 (docs/dapp/e3_data_channel.md).
///
/// The channel is an AF_UNIX SOCK_SEQPACKET connection. Every message is one
/// packet: an 8-octet header followed by the body of its type. All integers
/// are little-endian. The structures below are the octets on the socket.

#ifndef OCUDU_DAPP_E3_DATA_CHANNEL_PROTOCOL_H
#define OCUDU_DAPP_E3_DATA_CHANNEL_PROTOCOL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// "E3DC" as a little-endian 32-bit integer.
#define OCUDU_E3_DATA_CHANNEL_MAGIC UINT32_C(0x43443345)
#define OCUDU_E3_DATA_CHANNEL_VERSION 1u
#define OCUDU_E3_DATA_CHANNEL_HEADER_BYTES 8u
/// Largest packet of the protocol.
#define OCUDU_E3_DATA_CHANNEL_MAXIMUM_PACKET_BYTES 128u
#define OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES 16u
/// Longest region name.
#define OCUDU_E3_DATA_CHANNEL_MAXIMUM_NAME_BYTES 63u

/// dApp to RAN, first packet of a connection: the token.
#define OCUDU_E3_DATA_CHANNEL_HELLO 1u
/// RAN to dApp: the answer to the hello.
#define OCUDU_E3_DATA_CHANNEL_HELLO_ACK 2u
/// RAN to dApp, with one descriptor in SCM_RIGHTS: a region that the dApp may map.
#define OCUDU_E3_DATA_CHANNEL_REGION 3u
/// RAN to dApp: a region that the dApp unmaps.
#define OCUDU_E3_DATA_CHANNEL_REVOKE 4u
/// Either way: the sender closes the connection.
#define OCUDU_E3_DATA_CHANNEL_BYE 5u

#define OCUDU_E3_DATA_CHANNEL_STATUS_ACCEPTED 0u
#define OCUDU_E3_DATA_CHANNEL_STATUS_REFUSED 1u

#define OCUDU_E3_DATA_CHANNEL_BYE_NORMAL 0u
#define OCUDU_E3_DATA_CHANNEL_BYE_PROTOCOL_ERROR 1u
#define OCUDU_E3_DATA_CHANNEL_BYE_TIMEOUT 2u
#define OCUDU_E3_DATA_CHANNEL_BYE_OVERLOADED 3u
#define OCUDU_E3_DATA_CHANNEL_BYE_SESSION_ENDED 4u

typedef struct {
  uint32_t magic;
  uint8_t  version;
  uint8_t  type;
  /// Octets that follow the header.
  uint16_t body_bytes;
} ocudu_e3_data_channel_header;

typedef struct {
  uint8_t token[OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES];
  /// dApp identifier of the setup response that carried the token.
  uint16_t dapp_identifier;
  uint16_t reserved;
} ocudu_e3_data_channel_hello;

typedef struct {
  uint8_t status;
  uint8_t reserved[3];
  /// Token of the next connection of the same session. Zero when refused.
  uint8_t resume_token[OCUDU_E3_DATA_CHANNEL_TOKEN_BYTES];
} ocudu_e3_data_channel_hello_ack;

/// Followed by name_bytes octets of the region name.
typedef struct {
  uint64_t region_bytes;
  uint64_t row_bytes;
  uint16_t header_bytes;
  uint16_t row_header_bytes;
  uint16_t nof_rows;
  uint16_t layout_version;
  uint8_t  name_bytes;
  uint8_t  reserved[7];
} ocudu_e3_data_channel_region;

/// Followed by name_bytes octets of the region name.
typedef struct {
  uint8_t name_bytes;
  uint8_t reserved[3];
} ocudu_e3_data_channel_revoke;

typedef struct {
  uint8_t reason;
  uint8_t reserved[3];
} ocudu_e3_data_channel_bye;

#if defined(__cplusplus)
static_assert(sizeof(ocudu_e3_data_channel_header) == 8, "E3 data channel header layout changed");
static_assert(sizeof(ocudu_e3_data_channel_hello) == 20, "E3 data channel hello layout changed");
static_assert(sizeof(ocudu_e3_data_channel_hello_ack) == 20, "E3 data channel hello ack layout changed");
static_assert(sizeof(ocudu_e3_data_channel_region) == 32, "E3 data channel region layout changed");
static_assert(sizeof(ocudu_e3_data_channel_revoke) == 4, "E3 data channel revoke layout changed");
static_assert(sizeof(ocudu_e3_data_channel_bye) == 4, "E3 data channel bye layout changed");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(ocudu_e3_data_channel_header) == 8, "E3 data channel header layout changed");
_Static_assert(sizeof(ocudu_e3_data_channel_hello) == 20, "E3 data channel hello layout changed");
_Static_assert(sizeof(ocudu_e3_data_channel_hello_ack) == 20, "E3 data channel hello ack layout changed");
_Static_assert(sizeof(ocudu_e3_data_channel_region) == 32, "E3 data channel region layout changed");
_Static_assert(sizeof(ocudu_e3_data_channel_revoke) == 4, "E3 data channel revoke layout changed");
_Static_assert(sizeof(ocudu_e3_data_channel_bye) == 4, "E3 data channel bye layout changed");
#endif

#ifdef __cplusplus
}
#endif

#endif
