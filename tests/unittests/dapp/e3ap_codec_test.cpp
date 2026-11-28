// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include "ocudu/dapp/e3/e3ap_codec.h"
#include "ocudu/dapp/e3/telemetry_types.h"
#include <cmath>
#include <cstring>
#include <gtest/gtest.h>
#include <set>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

template <typename T>
const T& body(const codec_result<e3ap_pdu>& decoded)
{
  return std::get<T>(decoded.value->message);
}

std::vector<uint8_t> samples(std::size_t count, float seed)
{
  std::vector<uint8_t> bytes(count * 2 * sizeof(float));
  for (std::size_t index = 0; index != count * 2; ++index) {
    const float value = seed + static_cast<float>(index) * 0.5F;
    std::memcpy(bytes.data() + index * sizeof(float), &value, sizeof(float));
  }
  return bytes;
}

} // namespace

TEST(dapp_e3ap_codec, setup_procedure_round_trips_with_ran_functions)
{
  e3ap_pdu request;
  request.id = 7;
  e3ap_setup_request setup;
  setup.dapp_name    = "example-dash";
  setup.dapp_version = "0.1.0";
  setup.vendor       = "OCUDU";
  request.message    = setup;
  auto encoded       = e3ap_asn1_codec::encode(request);
  ASSERT_TRUE(encoded) << encoded.detail;
  auto decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(decoded.value->id, 7U);
  EXPECT_EQ(body<e3ap_setup_request>(decoded).dapp_name, "example-dash");
  EXPECT_EQ(body<e3ap_setup_request>(decoded).e3ap_protocol_version, "1.0.0");

  telemetry_ran_function_data function;
  function.streams                           = default_telemetry_streams();
  function.streams[2].hard_floor_interval_us = 2'000;
  function.maximum_object_bytes              = 4 * 1024 * 1024;
  function.maximum_subscriptions             = 16;
  auto function_bytes                        = e3ap_codec::encode(function);
  ASSERT_TRUE(function_bytes) << function_bytes.detail;
  auto function_back = e3ap_codec::decode_telemetry_function(*function_bytes.value);
  ASSERT_TRUE(function_back) << function_back.detail;
  ASSERT_EQ(function_back.value->streams.size(), function.streams.size());
  EXPECT_EQ(function_back.value->streams[0].name, "pusch.symbols");
  // The Class-C snapshots (identifiers 6 and 7) are retired: E3SM-ISAC serves the sensing data.
  EXPECT_EQ(function_back.value->streams[5].name, "pusch.grid");
  EXPECT_EQ(function_back.value->streams[5].telemetry_id, telemetry_id_pusch_grid);
  ASSERT_TRUE(function_back.value->streams[2].hard_floor_interval_us);
  EXPECT_EQ(*function_back.value->streams[2].hard_floor_interval_us, 2'000U);
  EXPECT_FALSE(function_back.value->streams[1].hard_floor_interval_us);

  e3ap_pdu response;
  response.id = 7;
  e3ap_setup_response setup_response;
  setup_response.request_id            = 7;
  setup_response.response_code         = e3ap_response_code::positive;
  setup_response.ran_identifier        = "ocudu-gnb";
  setup_response.dapp_identifier       = 3;
  setup_response.ran_functions_present = true;
  e3ap_ran_function_definition definition;
  definition.ran_function_identifier = e3ap_ran_function_telemetry;
  definition.telemetry_identifiers   = {1, 2, 3, 4, 5, 6, 7};
  definition.ran_function_data       = *function_bytes.value;
  definition.ran_function_name       = "OCUDU-TELEMETRY-SM";
  setup_response.ran_functions.push_back(definition);
  setup_response.maximum_payload_bytes  = 4 * 1024 * 1024;
  setup_response.maximum_fragment_bytes = 32768;
  response.message                      = setup_response;
  encoded                               = e3ap_asn1_codec::encode(response);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& back = body<e3ap_setup_response>(decoded);
  EXPECT_EQ(back.response_code, e3ap_response_code::positive);
  ASSERT_TRUE(back.dapp_identifier);
  EXPECT_EQ(*back.dapp_identifier, 3U);
  ASSERT_EQ(back.ran_functions.size(), 1U);
  EXPECT_EQ(back.ran_functions[0].telemetry_identifiers.size(), 7U);
  EXPECT_EQ(back.ran_functions[0].ran_function_data, *function_bytes.value);
  ASSERT_TRUE(back.maximum_fragment_bytes);
  EXPECT_EQ(*back.maximum_fragment_bytes, 32768U);
}

TEST(dapp_e3ap_codec, setup_request_matches_the_python_golden_vector)
{
  // python/tests/test_e3ap_client.py pins the same bytes, which are libe3 0.6.0's setup request (a
  // setup without additions); a change here is a wire change.
  e3ap_pdu pdu;
  pdu.id = 1;
  e3ap_setup_request setup;
  setup.dapp_name    = "x";
  setup.dapp_version = "0";
  setup.vendor       = "v";
  pdu.message        = setup;
  auto encoded       = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  const std::vector<uint8_t> golden = {
      0x00, 0x00, 0x00, 0x80, 0x31, 0x2e, 0x30, 0x2e, 0x30, 0x00, 0x78, 0x00, 0x30, 0x00, 0x76};
  EXPECT_EQ(*encoded.value, golden);
}

TEST(dapp_e3ap_codec, shared_grammar_additions_match_the_python_golden_vectors)
{
  // The kinds of addition a second ASN.1 tool could plausibly encode differently from asn1c: a named
  // BIT STRING (E3-Capabilities), an OBJECT IDENTIFIER (ranFunctionOid) and a CHOICE with a NULL
  // alternative behind an extension marker (E3-TimeTarget). python/tests/test_e3ap_client.py
  // (OfflineCodecTests.test_additions_match_the_cpp_golden_vectors) pins the same bytes for
  // asn1tools, so the Python client and this codec agree on them octet for octet.
  const auto hex = [](const std::vector<uint8_t>& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string       text;
    for (const uint8_t byte : bytes) {
      text.push_back(digits[byte >> 4]);
      text.push_back(digits[byte & 15]);
    }
    return text;
  };
  management::identifier instance;
  for (std::size_t index = 0; index != instance.bytes.size(); ++index) {
    instance.bytes[index] = static_cast<uint8_t>(index);
  }

  e3ap_pdu pdu;
  pdu.id = 1;
  e3ap_setup_request setup;
  setup.dapp_name    = "x";
  setup.dapp_version = "0";
  setup.vendor       = "v";
  setup.capabilities = e3ap_capabilities{
      e3ap_capability::fragmentation, e3ap_capability::by_reference, e3ap_capability::subscription_modification};
  setup.dapp_instance = instance;
  pdu.message         = setup;
  auto encoded        = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_EQ(hex(*encoded.value), "00000480312e302e3000780030007603800210c810000102030405060708090a0b0c0d0e0f");

  // Present and empty is not absent: it says the dApp knows the shared grammar.
  setup.capabilities = e3ap_capabilities{};
  setup.dapp_instance.reset();
  pdu.message = setup;
  encoded     = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_EQ(hex(*encoded.value), "00000480312e302e300078003000760300020000");

  e3ap_setup_response response;
  response.request_id            = 1;
  response.response_code         = e3ap_response_code::positive;
  response.ran_identifier        = "r";
  response.e3ap_protocol_version = "1.0.0";
  response.dapp_identifier       = 7;
  e3ap_ran_function_definition function;
  function.ran_function_identifier = 10;
  function.telemetry_identifiers   = {1};
  function.ran_function_data       = {0x01};
  function.ran_function_name       = "OCUDU-TELEMETRY-SM";
  function.ran_function_version    = "1.0.0";
  function.ran_function_oid        = {1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 10};
  response.ran_functions.push_back(function);
  response.ran_functions_present  = true;
  response.capabilities           = e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::service_update};
  response.ran_instance           = instance;
  response.maximum_payload_bytes  = 4U * 1024U * 1024U;
  response.maximum_fragment_bytes = 32768;
  pdu.message                     = response;
  encoded                         = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_EQ(hex(*encoded.value),
            "00000f8000007220312e302e300006030009000100000000010105c013444f435544552d54454c454d455452592d534d0620312e30"
            "2e300d0c2b06010401839f1c0101020a0c7802148410000102030405060708090a0b0c0d0e0f04803fffff027fff");
  auto decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(body<e3ap_setup_response>(decoded).ran_functions.at(0).ran_function_oid, function.ran_function_oid);

  e3ap_dapp_control_action control;
  control.dapp_identifier         = 7;
  control.ran_function_identifier = 11;
  control.control_identifier      = 1;
  control.action_data             = {0xaa};
  control.request_ack             = true;
  control.validity_slots          = 5;
  e3ap_radio_time absolute;
  absolute.frame                                           = 1023;
  absolute.slot                                            = 19;
  absolute.slots_per_frame                                 = 20;
  absolute.cell                                            = 3;
  const std::pair<e3ap_time_target, const char*> targets[] = {
      {e3ap_next_slot{}, "0000340006000a00000000aa0b1801800100020005"},
      {absolute, "0000340006000a00000000aa0b180180092203ff001300130003020005"},
      {e3ap_relative_slots{20480}, "0000340006000a00000000aa0b18018003404fff020005"},
  };
  for (const auto& [target, golden] : targets) {
    control.target_time = target;
    pdu.message         = control;
    encoded             = e3ap_asn1_codec::encode(pdu);
    ASSERT_TRUE(encoded) << encoded.detail;
    EXPECT_EQ(hex(*encoded.value), golden);
    decoded = e3ap_asn1_codec::decode(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_EQ(body<e3ap_dapp_control_action>(decoded).target_time->index(), target.index());
  }
}

TEST(dapp_e3ap_codec, subscription_and_control_messages_round_trip)
{
  telemetry_subscription_data   data;
  telemetry_subscription_config config;
  config.telemetry_id        = telemetry_id_pusch_symbols;
  config.cell_id             = 0;
  config.sample_every_n      = 4;
  config.drop_policy         = telemetry_drop_policy::drop_oldest;
  config.minimum_interval_ms = 100;
  config.rnti_filter         = {0x4601, 0x4602};
  data.configs.push_back(config);
  auto data_bytes = e3ap_codec::encode(data);
  ASSERT_TRUE(data_bytes) << data_bytes.detail;
  auto data_back = e3ap_codec::decode_subscription(*data_bytes.value);
  ASSERT_TRUE(data_back) << data_back.detail;
  ASSERT_EQ(data_back.value->configs.size(), 1U);
  EXPECT_EQ(data_back.value->configs[0].sample_every_n, 4U);
  EXPECT_EQ(data_back.value->configs[0].drop_policy, telemetry_drop_policy::drop_oldest);
  EXPECT_EQ(data_back.value->configs[0].rnti_filter.size(), 2U);

  e3ap_pdu pdu;
  pdu.id = 2;
  e3ap_subscription_request subscription;
  subscription.dapp_identifier         = 3;
  subscription.ran_function_identifier = e3ap_ran_function_telemetry;
  subscription.telemetry_identifiers   = {1, 2, 5};
  subscription.periodicity             = std::chrono::microseconds(50);
  subscription.subscription_data       = *data_bytes.value;
  pdu.message                          = subscription;
  auto encoded                         = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  auto decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(body<e3ap_subscription_request>(decoded).telemetry_identifiers.size(), 3U);
  EXPECT_EQ(body<e3ap_subscription_request>(decoded).subscription_data, *data_bytes.value);

  e3ap_dapp_control_action action;
  action.dapp_identifier         = 3;
  action.ran_function_identifier = e3ap_ran_function_management;
  action.control_identifier      = e3ap_management_control_request;
  action.action_data             = {1, 2, 3, 4};
  action.fragment_index          = 1;
  action.fragment_count          = 2;
  action.payload_bytes           = 8;
  pdu.message                    = action;
  encoded                        = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(body<e3ap_dapp_control_action>(decoded).fragment_index, 1U);
  EXPECT_EQ(body<e3ap_dapp_control_action>(decoded).fragment_count, 2U);
  ASSERT_TRUE(body<e3ap_dapp_control_action>(decoded).payload_bytes);
  EXPECT_EQ(*body<e3ap_dapp_control_action>(decoded).payload_bytes, 8U);

  e3ap_control_response outcome;
  outcome.request_id              = 2;
  outcome.dapp_identifier         = 3;
  outcome.ran_function_identifier = e3ap_ran_function_management;
  outcome.control_identifier      = 1;
  outcome.response_code           = e3ap_response_code::negative;
  outcome.cause                   = e3ap_cause::invalid_request;
  outcome.detail                  = "rejected";
  pdu.message                     = outcome;
  encoded                         = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(body<e3ap_control_response>(decoded).detail, "rejected");
  ASSERT_TRUE(body<e3ap_control_response>(decoded).cause);
  EXPECT_EQ(*body<e3ap_control_response>(decoded).cause, e3ap_cause::invalid_request);

  e3ap_message_ack ack;
  ack.request_id    = 9;
  ack.response_code = e3ap_response_code::positive;
  pdu.message       = ack;
  encoded           = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(body<e3ap_message_ack>(decoded).request_id, 9U);
}

TEST(dapp_e3ap_codec, rejects_invalid_identifiers_and_malformed_pdus)
{
  e3ap_pdu pdu;
  pdu.id      = 0;
  pdu.message = e3ap_release_message{1};
  EXPECT_FALSE(e3ap_asn1_codec::encode(pdu));
  pdu.id      = 1;
  pdu.message = e3ap_release_message{0};
  EXPECT_FALSE(e3ap_asn1_codec::encode(pdu));

  e3ap_indication_message indication;
  indication.dapp_identifier         = 1;
  indication.ran_function_identifier = 10;
  indication.protocol_data           = std::vector<uint8_t>(e3ap_maximum_fragment_bytes + 1, 0x11);
  pdu.message                        = indication;
  EXPECT_FALSE(e3ap_asn1_codec::encode(pdu));

  const uint8_t garbage[] = {0xff, 0xfe, 0xfd, 0x00};
  EXPECT_FALSE(e3ap_asn1_codec::decode(garbage));
  EXPECT_FALSE(e3ap_asn1_codec::decode({}));
  EXPECT_FALSE(e3ap_codec::decode_telemetry(garbage));
}

TEST(dapp_e3ap_codec, telemetry_indications_round_trip_every_record_kind)
{
  telemetry_indication indication;
  indication.telemetry_id    = telemetry_id_pusch_symbols;
  indication.cell_id         = 0;
  indication.sequence        = 42;
  indication.route_epoch     = 17;
  indication.monotonic_ns    = 1'000;
  indication.dropped_objects = 1;
  pusch_symbols_record symbols;
  symbols.rnti              = 0x4601;
  symbols.radio_slot        = {512, 7, 1};
  symbols.nof_prb           = 106;
  symbols.nof_data_symbols  = 12;
  symbols.nof_layers        = 1;
  symbols.modulation_bits   = 6;
  symbols.sinr_db           = 21.5;
  symbols.evm               = 0.05;
  symbols.equalized_symbols = samples(106 * 12, 0.25F);
  pusch_grant_parameters grant;
  grant.harq_id              = 3;
  grant.n_id                 = 1;
  grant.tbs_bytes            = 1234;
  grant.rv                   = 2;
  grant.new_data             = false;
  grant.ldpc_base_graph      = 2;
  grant.tbs_lbrm_bytes       = 65536;
  grant.mcs_index            = 16;
  grant.mcs_table            = 1;
  grant.start_symbol         = 0;
  grant.nof_symbols          = 14;
  grant.dmrs_symbol_mask     = 0x0804;
  grant.dmrs_scrambling_id   = 1;
  grant.bwp_size_rb          = 106;
  grant.prb_mask[0]          = 0xff;
  grant.prb_mask[13]         = 0x03;
  grant.nof_rx_ports         = 1;
  grant.nof_layers           = 1;
  grant.dc_position          = 636;
  grant.nof_harq_ack_bits    = 2;
  grant.alpha_scaling        = 1.0;
  grant.beta_offset_harq_ack = 12.625;
  symbols.grant              = grant;
  symbols.crc_ok             = true;
  symbols.symbols_truncated  = false;
  indication.object          = symbols;
  auto encoded               = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  auto decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& back = std::get<pusch_symbols_record>(decoded.value->object);
  EXPECT_EQ(back.rnti, 0x4601);
  EXPECT_EQ(back.radio_slot.sfn, 512U);
  EXPECT_EQ(back.equalized_symbols, symbols.equalized_symbols);
  ASSERT_TRUE(back.sinr_db);
  EXPECT_DOUBLE_EQ(*back.sinr_db, 21.5);
  EXPECT_FALSE(back.epre_db);
  EXPECT_EQ(decoded.value->sequence, 42U);
  ASSERT_TRUE(back.grant);
  EXPECT_EQ(back.grant->tbs_bytes, 1234U);
  EXPECT_EQ(back.grant->ldpc_base_graph, 2U);
  EXPECT_FALSE(back.grant->new_data);
  ASSERT_TRUE(back.grant->mcs_index);
  EXPECT_EQ(*back.grant->mcs_index, 16U);
  ASSERT_TRUE(back.grant->mcs_table);
  EXPECT_EQ(*back.grant->mcs_table, 1U);
  EXPECT_EQ(back.grant->dmrs_symbol_mask, 0x0804U);
  EXPECT_EQ(back.grant->prb_mask, grant.prb_mask);
  ASSERT_TRUE(back.grant->dc_position);
  EXPECT_EQ(*back.grant->dc_position, 636U);
  EXPECT_DOUBLE_EQ(back.grant->beta_offset_harq_ack, 12.625);
  ASSERT_TRUE(back.crc_ok);
  EXPECT_TRUE(*back.crc_ok);
  EXPECT_FALSE(back.symbols_truncated);

  pusch_grid_record grid;
  grid.rnti               = 0x4601;
  grid.radio_slot         = {512, 7, 1};
  grid.nof_prb            = 8;
  grid.nof_rx_ports       = 2;
  grid.start_symbol       = 0;
  grid.nof_symbols        = 14;
  grid.grant              = grant;
  grid.resource_elements  = samples(8 * 12 * 14 * 2, 0.5F);
  indication.telemetry_id = telemetry_id_pusch_grid;
  indication.object       = grid;
  encoded                 = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& grid_back = std::get<pusch_grid_record>(decoded.value->object);
  EXPECT_EQ(grid_back.nof_rx_ports, 2U);
  EXPECT_EQ(grid_back.grant.tbs_bytes, 1234U);
  EXPECT_EQ(grid_back.resource_elements, grid.resource_elements);

  pusch_crc_record crc{0x4601, {1, 2, 1}, true};
  indication.telemetry_id = telemetry_id_pusch_crc;
  indication.object       = crc;
  encoded                 = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_TRUE(std::get<pusch_crc_record>(decoded.value->object).crc_ok);
  // The code block count is an extension addition: absent unless the decoder reported it.
  EXPECT_FALSE(std::get<pusch_crc_record>(decoded.value->object).nof_codeblocks);
  const std::size_t bytes_without_count = encoded.value->size();
  crc.nof_codeblocks                    = 37;
  indication.object                     = crc;
  encoded                               = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_GT(encoded.value->size(), bytes_without_count);
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  ASSERT_TRUE(std::get<pusch_crc_record>(decoded.value->object).nof_codeblocks);
  EXPECT_EQ(*std::get<pusch_crc_record>(decoded.value->object).nof_codeblocks, 37U);
  EXPECT_TRUE(std::get<pusch_crc_record>(decoded.value->object).crc_ok);

  srs_channel_record srs;
  srs.rnti                = 0x4601;
  srs.nof_subcarriers     = 1;
  srs.nof_rx_ports        = 2;
  srs.nof_tx_ports        = 1;
  srs.rx_port_index       = 1;
  srs.rsrp_db             = -70.0;
  srs.comb_offset         = 2;
  srs.coefficients        = samples(1, 1.0F);
  indication.telemetry_id = telemetry_id_srs_channel;
  indication.object       = srs;
  encoded                 = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  ASSERT_TRUE(std::get<srs_channel_record>(decoded.value->object).comb_offset);
  EXPECT_EQ(*std::get<srs_channel_record>(decoded.value->object).comb_offset, 2U);
  EXPECT_FALSE(std::get<srs_channel_record>(decoded.value->object).sequence_id);
  EXPECT_TRUE(std::get<srs_channel_record>(decoded.value->object).received_pilots.empty());
  srs.received_pilots   = samples(3, 0.5F);
  srs.reference_symbols = samples(1, -1.0F);
  indication.object     = srs;
  encoded               = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<srs_channel_record>(decoded.value->object).received_pilots, srs.received_pilots);
  EXPECT_EQ(std::get<srs_channel_record>(decoded.value->object).reference_symbols, srs.reference_symbols);

  pusch_dmrs_channel_record dmrs;
  dmrs.rnti               = 0x4601;
  dmrs.nof_prb            = 4;
  dmrs.nof_subcarriers    = 24;
  dmrs.dmrs_type          = 1;
  dmrs.nof_rx_ports       = 1;
  dmrs.nof_tx_layers      = 1;
  dmrs.estimates          = samples(24, 2.0F);
  indication.telemetry_id = telemetry_id_pusch_dmrs_channel;
  indication.object       = dmrs;
  encoded                 = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<pusch_dmrs_channel_record>(decoded.value->object).estimates.size(), 24U * 8U);

  gnb_metrics_json_record json;
  const std::string       text = "{\"cell\":1}";
  json.json.assign(text.begin(), text.end());
  indication.telemetry_id = telemetry_id_gnb_metrics_json;
  indication.object       = json;
  encoded                 = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<gnb_metrics_json_record>(decoded.value->object).json, json.json);

  // An object of several fragments.
  json.json         = std::vector<uint8_t>(300'000, 'a');
  indication.object = json;
  encoded           = e3ap_codec::encode(indication);
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_GT(encoded.value->size(), 300'000U);
  decoded = e3ap_codec::decode_telemetry(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<gnb_metrics_json_record>(decoded.value->object).json.size(), 300'000U);

  const auto fragments = e3ap_codec::fragment(*encoded.value, e3ap_maximum_fragment_bytes);
  ASSERT_EQ(fragments.size(), (encoded.value->size() + e3ap_maximum_fragment_bytes - 1) / e3ap_maximum_fragment_bytes);
  std::size_t total = 0;
  for (const auto& fragment : fragments) {
    total += fragment.size();
  }
  EXPECT_EQ(total, encoded.value->size());
}

TEST(dapp_e3ap_codec, converts_packed_store_metadata_into_records)
{
  pusch_symbols_metadata_v1 metadata;
  metadata.header.monotonic_ns = 99;
  metadata.rnti                = 0x1234;
  metadata.radio_slot          = {10, 3, 1};
  metadata.nof_prb             = 12;
  metadata.nof_data_symbols    = 11;
  metadata.nof_layers          = 1;
  metadata.modulation_bits     = 4;
  metadata.sinr_db             = 12.5F;
  metadata.epre_db             = std::nanf("");
  const auto  tensor           = samples(12 * 12 * 11, 0.0F);
  const auto* bytes            = reinterpret_cast<const uint8_t*>(&metadata);
  auto        converted =
      e3ap_codec::from_publication(telemetry_stream_pusch_symbols, 0, 5, 7, 0, {bytes, sizeof(metadata)}, tensor);
  ASSERT_TRUE(converted) << converted.detail;
  EXPECT_EQ(converted.value->telemetry_id, telemetry_id_pusch_symbols);
  EXPECT_EQ(converted.value->monotonic_ns, 99U);
  const auto& record = std::get<pusch_symbols_record>(converted.value->object);
  EXPECT_EQ(record.rnti, 0x1234);
  ASSERT_TRUE(record.sinr_db);
  EXPECT_FLOAT_EQ(static_cast<float>(*record.sinr_db), 12.5F);
  EXPECT_FALSE(record.epre_db);
  EXPECT_EQ(record.equalized_symbols, tensor);

  // A header that names the wrong kind or a truncated record is rejected.
  metadata.header.kind = static_cast<uint16_t>(telemetry_kind::pusch_crc);
  EXPECT_FALSE(
      e3ap_codec::from_publication(telemetry_stream_pusch_symbols, 0, 5, 7, 0, {bytes, sizeof(metadata)}, tensor));
  metadata.header.kind = static_cast<uint16_t>(telemetry_kind::pusch_symbols);
  EXPECT_FALSE(
      e3ap_codec::from_publication(telemetry_stream_pusch_symbols, 0, 5, 7, 0, {bytes, sizeof(metadata) - 1}, tensor));

  // The Class-C publications of the store are no telemetry of this function: E3SM-ISAC serves them.
  const std::vector<uint8_t> envelope = {0x4f, 0x43, 0x43, 0x33};
  EXPECT_FALSE(e3ap_codec::from_publication(0x00010002, 1, 9, 3, 2, envelope, tensor));
}

TEST(dapp_e3ap_codec, envelope_timestamp_round_trips_and_matches_the_python_golden_vector)
{
  // The timestamp is libe3's root OPTIONAL field. python/tests/test_e3ap_client.py pins the same bytes.
  e3ap_pdu pdu;
  pdu.id           = 1;
  pdu.timestamp_ns = 1756800000000000000LL;
  e3ap_setup_request setup;
  setup.dapp_name    = "x";
  setup.dapp_version = "0";
  setup.vendor       = "v";
  pdu.message        = setup;
  auto encoded       = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  const std::vector<uint8_t> golden = {0x40, 0x00, 0x08, 0x18, 0x61, 0x68, 0x4a, 0xc5, 0x68, 0x00, 0x00, 0x00,
                                       0x80, 0x31, 0x2e, 0x30, 0x2e, 0x30, 0x00, 0x78, 0x00, 0x30, 0x00, 0x76};
  EXPECT_EQ(*encoded.value, golden);
  auto decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  ASSERT_TRUE(decoded.value->timestamp_ns);
  EXPECT_EQ(*decoded.value->timestamp_ns, 1756800000000000000LL);

  // Without a timestamp the presence bit is clear and the rest is unchanged.
  pdu.timestamp_ns.reset();
  auto plain = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(plain) << plain.detail;
  const std::vector<uint8_t> plain_golden = {
      0x00, 0x00, 0x00, 0x80, 0x31, 0x2e, 0x30, 0x2e, 0x30, 0x00, 0x78, 0x00, 0x30, 0x00, 0x76};
  EXPECT_EQ(*plain.value, plain_golden);
  auto plain_decoded = e3ap_asn1_codec::decode(*plain.value);
  ASSERT_TRUE(plain_decoded) << plain_decoded.detail;
  EXPECT_FALSE(plain_decoded.value->timestamp_ns);
}

TEST(dapp_e3ap_codec, by_reference_descriptors_and_regions_round_trip)
{
  // Subscription request asks for by-reference delivery.
  e3ap_pdu pdu;
  pdu.id = 7;
  e3ap_subscription_request request;
  request.dapp_identifier            = 3;
  request.ran_function_identifier    = e3ap_ran_function_telemetry;
  request.telemetry_identifiers      = {telemetry_id_pusch_symbols};
  request.delivery_mode              = e3ap_delivery_mode::by_reference;
  request.minimum_by_reference_bytes = 4096;
  pdu.message                        = request;
  auto encoded                       = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  auto decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& back = std::get<e3ap_subscription_request>(decoded.value->message);
  ASSERT_TRUE(back.delivery_mode);
  EXPECT_EQ(*back.delivery_mode, e3ap_delivery_mode::by_reference);
  ASSERT_TRUE(back.minimum_by_reference_bytes);
  EXPECT_EQ(*back.minimum_by_reference_bytes, 4096U);

  // Subscription response advertises the region.
  e3ap_subscription_response response;
  response.request_id      = 7;
  response.dapp_identifier = 3;
  response.response_code   = e3ap_response_code::positive;
  response.subscription_id = 1;
  e3ap_shared_region region;
  region.region_name     = "e3r-1";
  region.region_bytes    = 64 + 4 * (64 + 4 * 1024 * 1024);
  region.row_bytes       = 64 + 4 * 1024 * 1024;
  region.nof_rows        = 4;
  response.shared_region = region;
  pdu.message            = response;
  encoded                = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& response_back = std::get<e3ap_subscription_response>(decoded.value->message);
  ASSERT_TRUE(response_back.shared_region);
  EXPECT_EQ(response_back.shared_region->region_name, region.region_name);
  EXPECT_EQ(response_back.shared_region->region_bytes, region.region_bytes);
  EXPECT_EQ(response_back.shared_region->row_bytes, region.row_bytes);
  EXPECT_EQ(response_back.shared_region->nof_rows, 4U);
  EXPECT_EQ(response_back.shared_region->memory_domain, e3ap_memory_domain::shared_fd);

  // Indication carries the descriptor of a row of the region.
  e3ap_indication_message indication;
  indication.dapp_identifier         = 3;
  indication.ran_function_identifier = e3ap_ran_function_telemetry;
  indication.protocol_data           = {0x01, 0x02, 0x03};
  indication.subscription_id         = 1;
  indication.telemetry_identifier    = telemetry_id_pusch_symbols;
  indication.sequence                = 42;
  e3ap_tensor_descriptor descriptor;
  descriptor.memory_domain   = e3ap_memory_domain::shared_fd;
  descriptor.location        = e3ap_posix_shared_location{"e3r-1", 2, 64 + 2 * (64 + 4 * 1024 * 1024) + 64};
  descriptor.byte_length     = 734208;
  descriptor.generation      = 10;
  descriptor.element_type    = e3ap_element_type::complex_fp32;
  descriptor.dimensions      = {4, 14, 3276};
  descriptor.byte_strides    = {14 * 3276 * 8, 3276 * 8, 8};
  descriptor.layout_id       = 2;
  descriptor.lease_expiry_ns = 123456789ULL;
  indication.by_reference    = descriptor;
  pdu.message                = indication;
  encoded                    = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& indication_back = std::get<e3ap_indication_message>(decoded.value->message);
  ASSERT_TRUE(indication_back.by_reference);
  const auto& d = *indication_back.by_reference;
  EXPECT_EQ(d.memory_domain, e3ap_memory_domain::shared_fd);
  ASSERT_TRUE(std::holds_alternative<e3ap_posix_shared_location>(d.location));
  const auto& location = std::get<e3ap_posix_shared_location>(d.location);
  EXPECT_EQ(location.region_name, "e3r-1");
  EXPECT_EQ(location.row_index, 2U);
  EXPECT_EQ(location.byte_offset, 64U + 2 * (64 + 4 * 1024 * 1024) + 64);
  EXPECT_EQ(d.byte_length, 734208U);
  EXPECT_EQ(d.generation, 10U);
  ASSERT_TRUE(d.element_type);
  EXPECT_EQ(*d.element_type, e3ap_element_type::complex_fp32);
  EXPECT_EQ(d.dimensions, (std::vector<uint32_t>{4, 14, 3276}));
  EXPECT_EQ(d.byte_strides, (std::vector<uint64_t>{14 * 3276 * 8, 3276 * 8, 8}));
  ASSERT_TRUE(d.layout_id);
  EXPECT_EQ(*d.layout_id, 2U);
  ASSERT_TRUE(d.lease_expiry_ns);
  EXPECT_EQ(*d.lease_expiry_ns, 123456789ULL);

  // And an accelerator IPC descriptor for GPU consumers.
  e3ap_accelerator_ipc_location ipc;
  ipc.device_ordinal = 1;
  ipc.allocation_id  = 77;
  for (std::size_t index = 0; index != ipc.memory_handle.size(); ++index) {
    ipc.memory_handle[index] = static_cast<uint8_t>(index);
  }
  std::array<uint8_t, 64> event{};
  event.fill(0xee);
  ipc.ready_event_handle   = event;
  ipc.byte_offset          = 4096;
  descriptor.memory_domain = e3ap_memory_domain::accelerator_ipc_export;
  descriptor.location      = ipc;
  descriptor.dimensions.clear();
  descriptor.byte_strides.clear();
  indication.by_reference = descriptor;
  pdu.message             = indication;
  encoded                 = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(encoded) << encoded.detail;
  decoded = e3ap_asn1_codec::decode(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& ipc_back = std::get<e3ap_indication_message>(decoded.value->message);
  ASSERT_TRUE(ipc_back.by_reference);
  EXPECT_EQ(ipc_back.by_reference->memory_domain, e3ap_memory_domain::accelerator_ipc_export);
  ASSERT_TRUE(std::holds_alternative<e3ap_accelerator_ipc_location>(ipc_back.by_reference->location));
  const auto& ipc_location = std::get<e3ap_accelerator_ipc_location>(ipc_back.by_reference->location);
  EXPECT_EQ(ipc_location.device_ordinal, 1U);
  EXPECT_EQ(ipc_location.allocation_id, 77U);
  EXPECT_EQ(ipc_location.memory_handle, ipc.memory_handle);
  ASSERT_TRUE(ipc_location.ready_event_handle);
  EXPECT_EQ(*ipc_location.ready_event_handle, event);
  EXPECT_EQ(ipc_location.byte_offset, 4096U);
  EXPECT_TRUE(ipc_back.by_reference->dimensions.empty());
}

TEST(dapp_e3ap_protocol, every_cause_has_its_own_name_and_an_unknown_value_has_none)
{
  std::set<std::string> names;
  for (unsigned value = 0; value <= static_cast<unsigned>(e3ap_last_cause); ++value) {
    const std::string name = to_string(static_cast<e3ap_cause>(value));
    EXPECT_NE(name, "unknown cause") << "cause " << value;
    EXPECT_TRUE(names.insert(name).second) << "cause " << value << " repeats " << name;
  }
  EXPECT_STREQ(to_string(static_cast<e3ap_cause>(static_cast<unsigned>(e3ap_last_cause) + 1)), "unknown cause");
}

TEST(dapp_e3ap_protocol, telemetry_identifiers_and_stream_interfaces_map_one_to_one)
{
  const std::vector<telemetry_stream_record> streams = default_telemetry_streams();
  ASSERT_FALSE(streams.empty());
  std::set<uint16_t>    ids;
  std::set<uint32_t>    interfaces;
  std::set<std::string> names;
  for (const telemetry_stream_record& stream : streams) {
    EXPECT_TRUE(ids.insert(stream.telemetry_id).second) << stream.name;
    EXPECT_TRUE(interfaces.insert(stream.interface_id).second) << stream.name;
    EXPECT_TRUE(names.insert(stream.name).second) << stream.name;
    EXPECT_FALSE(stream.description.empty()) << stream.name;
    EXPECT_EQ(telemetry_interface_for(stream.telemetry_id), stream.interface_id) << stream.name;
    EXPECT_EQ(telemetry_id_for(stream.interface_id), stream.telemetry_id) << stream.name;
  }
  // Identifiers that name no stream map to nothing.
  uint16_t unused_id = 0;
  while (ids.count(unused_id) != 0) {
    ++unused_id;
  }
  EXPECT_FALSE(telemetry_interface_for(unused_id).has_value());
  EXPECT_FALSE(telemetry_id_for(0xffffffffU).has_value());
}
