// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Codec of E2SM-OCUDU-BULK-IEs against encodings that an independent aligned PER encoder (asn1tools
/// 0.169, from schemas/e2/e2sm-ocudu-bulk.asn) made. The SDK suite checks the same vectors from the RIC side.

#include "ocudu/e2/e2_bulk.h"
#include <gtest/gtest.h>

using namespace ocudu;

namespace {

std::vector<uint8_t> from_hex(const std::string& hex)
{
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

// OCUDU-BulkActionDefinition {minimumBytes 4096, actionDefinition '000102'H}.
const char* golden_action = "004f43425240100003000102";
// Header in band, channel not connected, with the data channel "@ocudu-e2-data", token 00..0f, peer 1, header 'AABB'H.
const char* golden_in_band = "004f434252110d406f637564752d65322d64617461000102030405060708090a0b0c0d0e0f000102aabb";
// Header in band, below the minimum, empty header of the service model.
const char* golden_in_band_short = "004f4342520000";
// Header by reference: region "e2-r0-f5-1", row 3, offset 12583168, length 300000, generation 42, lease
// 1700000000123456789, header '01020304'H.
const char* golden_reference =
    "004f434252524065322d72302d66352d31000380c00100800493e0000000000000002a17979cfe3d85cd150401020304";

} // namespace

TEST(e2_bulk_codec_test, action_definition_matches_the_independent_encoder_and_round_trips)
{
  e2_bulk_action_definition definition;
  definition.minimum_bytes     = 4096;
  definition.action_definition = {0x00, 0x01, 0x02};
  EXPECT_EQ(encode_e2_bulk_action_definition(definition), from_hex(golden_action));

  std::optional<e2_bulk_action_definition> decoded = decode_e2_bulk_action_definition(from_hex(golden_action));
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(decoded->minimum_bytes, 4096U);
  EXPECT_EQ(decoded->action_definition, definition.action_definition);

  // Extremes of the fields: a minimum of zero and of 2^32 - 1, an action definition beyond 127 octets.
  for (uint32_t minimum : {0U, 255U, 65536U, 0xffffffffU}) {
    definition.minimum_bytes = minimum;
    definition.action_definition.assign(300, 0x5a);
    decoded = decode_e2_bulk_action_definition(encode_e2_bulk_action_definition(definition));
    ASSERT_TRUE(decoded.has_value()) << minimum;
    EXPECT_EQ(decoded->minimum_bytes, minimum);
    EXPECT_EQ(decoded->action_definition, definition.action_definition);
  }
}

TEST(e2_bulk_codec_test, an_action_definition_of_a_service_model_is_not_taken_for_the_wrapper)
{
  // Action definitions of E2SM-KPM and E2SM-LLC start with the RIC Style Type, an unconstrained INTEGER.
  EXPECT_FALSE(decode_e2_bulk_action_definition(from_hex("000101000a")).has_value());
  EXPECT_FALSE(decode_e2_bulk_action_definition(from_hex("00010200")).has_value());
  EXPECT_FALSE(decode_e2_bulk_action_definition({}).has_value());
  // The magic alone, a cut wrapper and a wrapper with octets after it are not wrappers either.
  EXPECT_FALSE(decode_e2_bulk_action_definition(from_hex("004f434252")).has_value());
  std::vector<uint8_t> cut = from_hex(golden_action);
  cut.pop_back();
  EXPECT_FALSE(decode_e2_bulk_action_definition(cut).has_value());
  std::vector<uint8_t> longer = from_hex(golden_action);
  longer.push_back(0x00);
  EXPECT_FALSE(decode_e2_bulk_action_definition(longer).has_value());
  // Another magic.
  std::vector<uint8_t> other = from_hex(golden_action);
  other[4]                   = 'S';
  EXPECT_FALSE(decode_e2_bulk_action_definition(other).has_value());
}

TEST(e2_bulk_codec_test, indication_headers_match_the_independent_encoder_and_round_trip)
{
  e2_bulk_in_band in_band;
  in_band.reason = e2_bulk_in_band_reason::channel_not_connected;
  e2_bulk_data_channel channel;
  channel.path = "@ocudu-e2-data";
  for (uint8_t i = 0; i != 16; ++i) {
    channel.token[i] = i;
  }
  channel.peer_identifier = 1;
  in_band.data_channel    = channel;
  e2_bulk_indication_header header{in_band, {0xaa, 0xbb}};
  EXPECT_EQ(encode_e2_bulk_indication_header(header), from_hex(golden_in_band));

  e2_bulk_indication_header short_header{e2_bulk_in_band{e2_bulk_in_band_reason::below_minimum, std::nullopt}, {}};
  EXPECT_EQ(encode_e2_bulk_indication_header(short_header), from_hex(golden_in_band_short));

  e2_bulk_reference reference;
  reference.region_name     = "e2-r0-f5-1";
  reference.row_index       = 3;
  reference.byte_offset     = 64 + 3 * 4194368;
  reference.byte_length     = 300000;
  reference.generation      = 42;
  reference.lease_expiry_ns = 1700000000123456789ULL;
  e2_bulk_indication_header by_reference{reference, {1, 2, 3, 4}};
  EXPECT_EQ(encode_e2_bulk_indication_header(by_reference), from_hex(golden_reference));

  std::optional<e2_bulk_indication_header> decoded = decode_e2_bulk_indication_header(from_hex(golden_in_band));
  ASSERT_TRUE(decoded.has_value());
  const auto& decoded_in_band = std::get<e2_bulk_in_band>(decoded->delivery);
  EXPECT_EQ(decoded_in_band.reason, e2_bulk_in_band_reason::channel_not_connected);
  ASSERT_TRUE(decoded_in_band.data_channel.has_value());
  EXPECT_EQ(decoded_in_band.data_channel->path, "@ocudu-e2-data");
  EXPECT_EQ(decoded_in_band.data_channel->token, channel.token);
  EXPECT_EQ(decoded_in_band.data_channel->peer_identifier, 1U);
  EXPECT_EQ(decoded->indication_header, (std::vector<uint8_t>{0xaa, 0xbb}));

  decoded = decode_e2_bulk_indication_header(from_hex(golden_reference));
  ASSERT_TRUE(decoded.has_value());
  const auto& decoded_reference = std::get<e2_bulk_reference>(decoded->delivery);
  EXPECT_EQ(decoded_reference.region_name, reference.region_name);
  EXPECT_EQ(decoded_reference.row_index, reference.row_index);
  EXPECT_EQ(decoded_reference.byte_offset, reference.byte_offset);
  EXPECT_EQ(decoded_reference.byte_length, reference.byte_length);
  EXPECT_EQ(decoded_reference.generation, reference.generation);
  EXPECT_EQ(decoded_reference.lease_expiry_ns, reference.lease_expiry_ns);

  // Every reason round trips; a lease is optional; generations of 64 bits keep every bit.
  for (uint8_t reason = 0; reason != 6; ++reason) {
    e2_bulk_indication_header item{e2_bulk_in_band{static_cast<e2_bulk_in_band_reason>(reason), std::nullopt},
                                   std::vector<uint8_t>(200, reason)};
    decoded = decode_e2_bulk_indication_header(encode_e2_bulk_indication_header(item));
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(std::get<e2_bulk_in_band>(decoded->delivery).reason, static_cast<e2_bulk_in_band_reason>(reason));
    EXPECT_EQ(decoded->indication_header, item.indication_header);
  }
  reference.lease_expiry_ns.reset();
  reference.generation = 0xfedcba9876543210ULL;
  decoded              = decode_e2_bulk_indication_header(encode_e2_bulk_indication_header({reference, {}}));
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(std::get<e2_bulk_reference>(decoded->delivery).generation, 0xfedcba9876543210ULL);
  EXPECT_FALSE(std::get<e2_bulk_reference>(decoded->delivery).lease_expiry_ns.has_value());
}

TEST(e2_bulk_codec_test, a_header_that_breaks_its_constraints_is_not_encoded_or_decoded)
{
  e2_bulk_reference reference;
  reference.region_name = std::string(64, 'r');
  EXPECT_TRUE(encode_e2_bulk_indication_header({reference, {}}).empty());
  reference.region_name.clear();
  EXPECT_TRUE(encode_e2_bulk_indication_header({reference, {}}).empty());
  e2_bulk_in_band in_band;
  in_band.data_channel.emplace();
  in_band.data_channel->path = std::string(109, 'p');
  EXPECT_TRUE(encode_e2_bulk_indication_header({in_band, {}}).empty());

  std::vector<uint8_t> cut = from_hex(golden_reference);
  cut.resize(cut.size() - 3);
  EXPECT_FALSE(decode_e2_bulk_indication_header(cut).has_value());
  EXPECT_FALSE(decode_e2_bulk_indication_header(from_hex("0001020304")).has_value());
}
