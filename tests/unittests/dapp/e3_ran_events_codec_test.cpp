// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "e3_ran_events_vectors.h"
#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include "ocudu/ran/plmn_identity.h"
#include <cstring>
#include <gtest/gtest.h>
#include <memory>

using namespace ocudu;
using namespace ocudu::dapp::e3;

namespace {

std::string to_hex(const std::vector<uint8_t>& bytes)
{
  static const char digits[] = "0123456789abcdef";
  std::string       text;
  for (const uint8_t byte : bytes) {
    text.push_back(digits[byte >> 4U]);
    text.push_back(digits[byte & 0xfU]);
  }
  return text;
}

template <typename Record>
bool same_bytes(const Record& left, const Record& right)
{
  return std::memcmp(&left, &right, sizeof(Record)) == 0;
}

/// Encodes one record, decodes it and returns the body that came back.
template <typename Record>
Record round_trip(const Record& record, const ran_events_record_header& header)
{
  const ran_events_record sent{header, record};
  auto                    encoded = ran_events_codec::encode(span<const ran_events_record>(&sent, 1));
  EXPECT_TRUE(encoded) << encoded.detail;
  if (!encoded) {
    return {};
  }
  auto decoded = ran_events_codec::decode_indication(*encoded.value);
  EXPECT_TRUE(decoded) << decoded.detail;
  if (!decoded || decoded.value->size() != 1 || !std::holds_alternative<Record>(decoded.value->front().body)) {
    ADD_FAILURE() << "the record did not come back as its own kind";
    return {};
  }
  const auto& back = decoded.value->front().header;
  EXPECT_EQ(back.cell, header.cell);
  EXPECT_EQ(back.radio_time, header.radio_time);
  EXPECT_EQ(back.monotonic_ns, header.monotonic_ns);
  EXPECT_EQ(back.sequence, header.sequence);
  EXPECT_EQ(back.dropped, header.dropped);
  return std::get<Record>(decoded.value->front().body);
}

} // namespace

TEST(dapp_e3_ran_events_codec, every_seam_record_survives_the_wire)
{
  const auto header = ran_events_vectors::header();
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::ue_identity(), header), ran_events_vectors::ue_identity()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::dl_tti(), header), ran_events_vectors::dl_tti()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::ul_tti(), header), ran_events_vectors::ul_tti()));
  // The SRS resource parameters are extension additions that only an SRS PDU carries.
  const auto srs_pdu = round_trip(ran_events_vectors::ul_tti_srs(), header);
  EXPECT_TRUE(same_bytes(srs_pdu, ran_events_vectors::ul_tti_srs()));
  EXPECT_EQ(srs_pdu.srs_resource_type, 2U);
  EXPECT_EQ(srs_pdu.srs_periodicity_slots, 40U);
  EXPECT_EQ(srs_pdu.srs_slot_offset, 7U);
  EXPECT_EQ(srs_pdu.srs_nof_repetitions, 1U);
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::ul_dci(), header), ran_events_vectors::ul_dci()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::tx_data(), header), ran_events_vectors::tx_data()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::crc(), header), ran_events_vectors::crc()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::uci_pucch_f2(), header), ran_events_vectors::uci_pucch_f2()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::uci_pucch_f1(), header), ran_events_vectors::uci_pucch_f1()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::srs(), header), ran_events_vectors::srs()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::rach(), header), ran_events_vectors::rach()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::rx_data(), header), ran_events_vectors::rx_data()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::slice(), header), ran_events_vectors::slice()));

  for (const auto& input : {ran_events_vectors::sched_input_bsr(),
                            ran_events_vectors::sched_input_phr(),
                            ran_events_vectors::sched_input_dl_buffer_state(),
                            ran_events_vectors::sched_input_ta_report()}) {
    EXPECT_TRUE(same_bytes(round_trip(input, header), input)) << static_cast<unsigned>(input.kind);
  }

  EXPECT_TRUE(
      same_bytes(round_trip(ran_events_vectors::sched_harq_retx(), header), ran_events_vectors::sched_harq_retx()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::sched_harq_feedback(), header),
                         ran_events_vectors::sched_harq_feedback()));

  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::ue_lifecycle_creation(), header),
                         ran_events_vectors::ue_lifecycle_creation()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::ue_lifecycle_removal(), header),
                         ran_events_vectors::ue_lifecycle_removal()));

  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::rrc_procedure_started(), header),
                         ran_events_vectors::rrc_procedure_started()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::rrc_procedure_completed(), header),
                         ran_events_vectors::rrc_procedure_completed()));

  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::ngap_procedure_started(), header),
                         ran_events_vectors::ngap_procedure_started()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::ngap_procedure_completed(), header),
                         ran_events_vectors::ngap_procedure_completed()));

  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::e1ap_bearer_started(), header),
                         ran_events_vectors::e1ap_bearer_started()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::e1ap_bearer_completed(), header),
                         ran_events_vectors::e1ap_bearer_completed()));

  EXPECT_TRUE(
      same_bytes(round_trip(ran_events_vectors::pdcp_dl_summary(), header), ran_events_vectors::pdcp_dl_summary()));
  EXPECT_TRUE(
      same_bytes(round_trip(ran_events_vectors::pdcp_ul_summary(), header), ran_events_vectors::pdcp_ul_summary()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::rlc_dl_lower_summary(), header),
                         ran_events_vectors::rlc_dl_lower_summary()));
  EXPECT_TRUE(
      same_bytes(round_trip(ran_events_vectors::rlc_ul_summary(), header), ran_events_vectors::rlc_ul_summary()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::pdcp_event_discard(), header),
                         ran_events_vectors::pdcp_event_discard()));
  EXPECT_TRUE(
      same_bytes(round_trip(ran_events_vectors::rlc_event_retx(), header), ran_events_vectors::rlc_event_retx()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::bearer_identity_du_setup(), header),
                         ran_events_vectors::bearer_identity_du_setup()));
  EXPECT_TRUE(same_bytes(round_trip(ran_events_vectors::bearer_identity_cu_up_setup(), header),
                         ran_events_vectors::bearer_identity_cu_up_setup()));

  for (const auto& clock :
       {ran_events_vectors::slot_clock_synchronised(), ran_events_vectors::slot_clock_free_running()}) {
    EXPECT_TRUE(same_bytes(round_trip(clock, header), clock)) << clock.slot_count;
  }
  for (const auto& outcome :
       {ran_events_vectors::slot_control_missed(), ran_events_vectors::slot_control_applied_quiet_window()}) {
    EXPECT_TRUE(same_bytes(round_trip(outcome, header), outcome)) << outcome.request_id;
  }

  const auto stats = round_trip(ran_events_vectors::stats(), header);
  EXPECT_EQ(stats.name, "fapi.crc");
  EXPECT_TRUE(same_bytes(stats.counters, ran_events_vectors::stats().counters));
}

TEST(dapp_e3_ran_events_codec, optional_fields_are_absent_when_the_record_does_not_hold_them)
{
  // A record of the CU-CP knows neither the DU index nor the cell; a CRC without measurements carries none.
  seams::ue_identity_record identity{};
  identity.source         = seams::ue_identity_record::source_cu_cp;
  identity.event          = seams::ue_identity_record::event_remove;
  identity.valid          = seams::ue_identity_record::valid_cu_cp_ue_index;
  identity.cu_cp_ue_index = 9;
  ran_events_record_header header;
  header.monotonic_ns = 1;
  EXPECT_TRUE(same_bytes(round_trip(identity, header), identity));

  seams::fapi_crc_record crc{};
  crc.rnti  = 0x4601;
  crc.rapid = 0xff;
  EXPECT_TRUE(same_bytes(round_trip(crc, header), crc));

  // The smallest record: no cell, no slot, no optional field.
  const ran_events_record smallest{header, crc};
  auto                    encoded = ran_events_codec::encode(span<const ran_events_record>(&smallest, 1));
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_LT(encoded.value->size(), 40U);
}

TEST(dapp_e3_ran_events_codec, a_slot_snapshot_survives_the_wire_with_and_without_its_ue_list)
{
  const auto source = ran_events_vectors::snapshot();
  for (const bool with_ues : {true, false}) {
    SCOPED_TRACE(with_ues);
    const ran_events_record sent{ran_events_vectors::header(), ran_events_snapshot{source, with_ues}};
    auto                    encoded = ran_events_codec::encode(span<const ran_events_record>(&sent, 1));
    ASSERT_TRUE(encoded) << encoded.detail;
    auto decoded = ran_events_codec::decode_indication(*encoded.value);
    ASSERT_TRUE(decoded) << decoded.detail;
    ASSERT_EQ(decoded.value->size(), 1U);
    const auto& body = std::get<ran_events_snapshot>(decoded.value->front().body);
    ASSERT_NE(body.snapshot, nullptr);
    EXPECT_EQ(body.has_ues, with_ues);
    const slot_snapshot& back = *body.snapshot;
    EXPECT_EQ(back.clock.slot_count, source->clock.slot_count);
    EXPECT_EQ(back.decision_ns, source->decision_ns);
    EXPECT_EQ(back.flags, source->flags);
    EXPECT_EQ(back.cell_nof_dl_rbs, source->cell_nof_dl_rbs);
    EXPECT_EQ(back.cell_nof_ul_rbs, source->cell_nof_ul_rbs);
    EXPECT_EQ(back.dl_rbs_used, source->dl_rbs_used);
    EXPECT_EQ(back.ul_rbs_used, source->ul_rbs_used);
    ASSERT_EQ(back.nof_slices, source->nof_slices);
    ASSERT_EQ(back.nof_dl_grants, source->nof_dl_grants);
    ASSERT_EQ(back.nof_ul_grants, source->nof_ul_grants);
    ASSERT_EQ(back.nof_ues, with_ues ? source->nof_ues : 0U);
    for (unsigned i = 0; i != back.nof_slices; ++i) {
      EXPECT_TRUE(same_bytes(back.slices[i], source->slices[i])) << i;
    }
    for (unsigned i = 0; i != back.nof_dl_grants; ++i) {
      EXPECT_TRUE(same_bytes(back.dl_grants[i], source->dl_grants[i])) << i;
    }
    for (unsigned i = 0; i != back.nof_ul_grants; ++i) {
      EXPECT_TRUE(same_bytes(back.ul_grants[i], source->ul_grants[i])) << i;
    }
    for (unsigned i = 0; i != back.nof_ues; ++i) {
      EXPECT_TRUE(same_bytes(back.ues[i], source->ues[i])) << i;
    }
  }
}

TEST(dapp_e3_ran_events_codec, a_full_snapshot_of_the_largest_size_encodes)
{
  auto full = std::make_shared<slot_snapshot>();
  std::memset(static_cast<void*>(full.get()), 0, sizeof(slot_snapshot));
  full->nof_slices    = MAX_SLOT_SNAPSHOT_SLICES;
  full->nof_dl_grants = MAX_SLOT_SNAPSHOT_GRANTS;
  full->nof_ul_grants = MAX_SLOT_SNAPSHOT_GRANTS;
  full->nof_ues       = MAX_SLOT_SNAPSHOT_UES;
  for (auto& slice : full->slices) {
    slice.plmn_bcd = plmn_identity::test_value().to_bcd();
    slice.sd       = slot_snapshot_slice::no_sd;
  }
  const ran_events_record sent{ran_events_vectors::header(), ran_events_snapshot{full, true}};
  auto                    encoded = ran_events_codec::encode(span<const ran_events_record>(&sent, 1));
  ASSERT_TRUE(encoded) << encoded.detail;
  auto decoded = ran_events_codec::decode_indication(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<ran_events_snapshot>(decoded.value->front().body).snapshot->nof_ues, MAX_SLOT_SNAPSHOT_UES);
}

TEST(dapp_e3_ran_events_codec, subscription_and_function_data_survive_the_wire)
{
  ran_events_subscription_data data;
  data.cell                       = 3;
  data.rnti_filter                = {0x4601, 0x4602};
  data.sample_every_n             = 4;
  data.drop_policy                = telemetry_drop_policy::drop_newest;
  data.maximum_records_per_second = 2000;
  data.snapshot_ues               = true;
  auto encoded                    = ran_events_codec::encode(data);
  ASSERT_TRUE(encoded) << encoded.detail;
  auto decoded = ran_events_codec::decode_subscription(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(decoded.value->cell, data.cell);
  EXPECT_EQ(decoded.value->rnti_filter, data.rnti_filter);
  EXPECT_EQ(decoded.value->sample_every_n, 4U);
  EXPECT_EQ(decoded.value->drop_policy, telemetry_drop_policy::drop_newest);
  EXPECT_EQ(decoded.value->maximum_records_per_second, 2000U);
  EXPECT_TRUE(decoded.value->snapshot_ues);

  // The defaults are not written.
  auto defaults = ran_events_codec::encode(ran_events_subscription_data{});
  ASSERT_TRUE(defaults) << defaults.detail;
  auto read = ran_events_codec::decode_subscription(*defaults.value);
  ASSERT_TRUE(read) << read.detail;
  EXPECT_FALSE(read.value->cell);
  EXPECT_TRUE(read.value->rnti_filter.empty());
  EXPECT_EQ(read.value->sample_every_n, 1U);
  EXPECT_EQ(read.value->drop_policy, telemetry_drop_policy::drop_oldest);
  EXPECT_EQ(read.value->maximum_records_per_second, 0U);

  ran_events_function_data function;
  function.streams = {{11, "slice.allocation", 1, 1, false, false}, {13, "slot.snapshot", 1, 1, true, true}};
  function.cells   = {0, 1};
  function.maximum_records_per_indication = 64;
  function.queue_records                  = 2048;
  auto function_bytes                     = ran_events_codec::encode(function);
  ASSERT_TRUE(function_bytes) << function_bytes.detail;
  auto function_back = ran_events_codec::decode_function(*function_bytes.value);
  ASSERT_TRUE(function_back) << function_back.detail;
  ASSERT_EQ(function_back.value->streams.size(), 2U);
  EXPECT_EQ(function_back.value->streams[1].name, "slot.snapshot");
  EXPECT_TRUE(function_back.value->streams[1].slot_aligned);
  EXPECT_EQ(function_back.value->cells, function.cells);
  EXPECT_EQ(function_back.value->queue_records, 2048U);
}

TEST(dapp_e3_ran_events_codec, malformed_payloads_are_refused)
{
  EXPECT_FALSE(ran_events_codec::decode_indication({}));
  const uint8_t junk[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  EXPECT_FALSE(ran_events_codec::decode_indication(junk));
  EXPECT_FALSE(ran_events_codec::encode(span<const ran_events_record>{}));
  // A record that names no known seam does not become a body.
  EXPECT_FALSE(ran_events_body_from_seam(seams::seam_id::slot_clock, junk));
  EXPECT_FALSE(ran_events_body_from_seam(seams::seam_id::fapi_crc, junk));
}

// The same vectors are decoded by python/tests/test_ran_events.py: a change of one of them is a change of the wire.
TEST(dapp_e3_ran_events_codec, the_golden_vectors_are_the_octets_that_python_reads)
{
  const auto records = ran_events_vectors::golden_records();
  auto       encoded = ran_events_codec::encode(records);
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_EQ(to_hex(*encoded.value), ran_events_vectors::golden_indication_hex);

  // The streams appended to the service model have their own vector: the octets above never change.
  const auto appended = ran_events_vectors::golden_appended_records();
  auto       later    = ran_events_codec::encode(span<const ran_events_record>(appended));
  ASSERT_TRUE(later) << later.detail;
  EXPECT_EQ(to_hex(*later.value), ran_events_vectors::golden_appended_hex);

  // Streams 28 and 29.
  const auto slot_records = ran_events_vectors::golden_slot_records();
  auto       slot_streams = ran_events_codec::encode(span<const ran_events_record>(slot_records));
  ASSERT_TRUE(slot_streams) << slot_streams.detail;
  EXPECT_EQ(to_hex(*slot_streams.value), ran_events_vectors::golden_slot_hex);

  ran_events_subscription_data data;
  data.cell                       = 0;
  data.rnti_filter                = {0x4601};
  data.sample_every_n             = 2;
  data.drop_policy                = telemetry_drop_policy::coalesce_latest;
  data.maximum_records_per_second = 500;
  data.snapshot_ues               = true;
  auto subscription               = ran_events_codec::encode(data);
  ASSERT_TRUE(subscription) << subscription.detail;
  EXPECT_EQ(to_hex(*subscription.value), ran_events_vectors::golden_subscription_hex);
}

// The streams appended to the service model keep the three tables in step: the seam that feeds a stream, the
// alternative of the record body, and the telemetry identifier.
TEST(dapp_e3_ran_events_codec, every_appended_seam_feeds_the_stream_of_its_telemetry_identifier)
{
  const auto check = [](const auto& record, ran_events_stream stream, const char* name) {
    SCOPED_TRACE(name);
    const auto seam = std::remove_reference_t<decltype(record)>::id;
    EXPECT_EQ(ran_events_seam_of(stream), std::optional<seams::seam_id>(seam));
    EXPECT_EQ(ran_events_stream_of(seam), std::optional<ran_events_stream>(stream));
    EXPECT_STREQ(ran_events_stream_name(static_cast<uint16_t>(stream)), name);
    const auto* descriptor = seams::seam_registry::find(name);
    ASSERT_NE(descriptor, nullptr);
    EXPECT_EQ(descriptor->id, seam);
    EXPECT_EQ(descriptor->record_bytes, sizeof(record));

    const auto body =
        ran_events_body_from_seam(seam, span<const uint8_t>(reinterpret_cast<const uint8_t*>(&record), sizeof(record)));
    ASSERT_TRUE(body.has_value());
    EXPECT_EQ(ran_events_stream_of(*body), stream);
    EXPECT_TRUE(same_bytes(std::get<std::remove_cv_t<std::remove_reference_t<decltype(record)>>>(*body), record));
    // A payload of another size is not a record of the seam.
    EXPECT_FALSE(ran_events_body_from_seam(
                     seam, span<const uint8_t>(reinterpret_cast<const uint8_t*>(&record), sizeof(record) - 1))
                     .has_value());
  };
  check(ran_events_vectors::sched_input_bsr(), ran_events_stream::sched_input, "sched.input");
  check(ran_events_vectors::sched_harq_retx(), ran_events_stream::sched_harq, "sched.harq");
  check(ran_events_vectors::ue_lifecycle_creation(), ran_events_stream::ue_lifecycle, "ue.lifecycle");
  check(ran_events_vectors::rrc_procedure_completed(), ran_events_stream::rrc_procedure, "rrc.procedure");
  check(ran_events_vectors::ngap_procedure_completed(), ran_events_stream::ngap_procedure, "ngap.procedure");
  check(ran_events_vectors::e1ap_bearer_completed(), ran_events_stream::e1ap_bearer, "e1ap.bearer");
  check(ran_events_vectors::pdcp_dl_summary(), ran_events_stream::pdcp_dl, "pdcp.dl");
  check(ran_events_vectors::pdcp_ul_summary(), ran_events_stream::pdcp_ul, "pdcp.ul");
  check(ran_events_vectors::rlc_dl_lower_summary(), ran_events_stream::rlc_dl, "rlc.dl");
  check(ran_events_vectors::rlc_ul_summary(), ran_events_stream::rlc_ul, "rlc.ul");
  check(ran_events_vectors::pdcp_event_discard(), ran_events_stream::pdcp_event, "pdcp.event");
  check(ran_events_vectors::rlc_event_retx(), ran_events_stream::rlc_event, "rlc.event");
  check(ran_events_vectors::bearer_identity_du_setup(), ran_events_stream::bearer_identity, "bearer.identity");
  check(ran_events_vectors::slot_clock_synchronised(), ran_events_stream::slot_clock, "slot.clock");
  check(ran_events_vectors::slot_control_missed(), ran_events_stream::slot_control_applied, "slot.control_applied");
  EXPECT_STREQ(ran_events_stream_name(20), "msg.copy");
  EXPECT_EQ(ran_events_stream_name(30), nullptr);
}

/// Returns true if two message copies have the same fields and octets.
static bool same_copy(const ran_events_msg_copy& left, const ran_events_msg_copy& right)
{
  const auto& a = left.fixed;
  const auto& b = right.fixed;
  return a.interface == b.interface && a.direction == b.direction && a.message_type == b.message_type &&
         a.flags == b.flags && a.procedure_code == b.procedure_code && a.valid == b.valid &&
         (!(a.valid & seams::msg_copy_record::valid_crnti) || a.crnti == b.crnti) &&
         (!(a.valid & seams::msg_copy_record::valid_srb) || a.srb == b.srb) && a.message_bytes == b.message_bytes &&
         a.cu_cp_ue_index == b.cu_cp_ue_index && a.gnb_cu_ue_f1ap_id == b.gnb_cu_ue_f1ap_id &&
         a.gnb_du_ue_f1ap_id == b.gnb_du_ue_f1ap_id && a.amf_ue_ngap_id == b.amf_ue_ngap_id &&
         a.ran_ue_ngap_id == b.ran_ue_ngap_id && a.gnb_cu_cp_ue_e1ap_id == b.gnb_cu_cp_ue_e1ap_id &&
         a.gnb_cu_up_ue_e1ap_id == b.gnb_cu_up_ue_e1ap_id && left.octets == right.octets;
}

// Stream 20, msg.copy: a copy survives the wire with its octets and the identifiers that it states, and a seam record
// of any length that the registry made becomes a body.
TEST(dapp_e3_ran_events_codec, message_copies_survive_the_wire_and_come_from_records_of_any_length)
{
  const auto header = ran_events_vectors::header();
  for (const auto& copy : {ran_events_vectors::msg_copy_rrc(), ran_events_vectors::msg_copy_ngap_truncated()}) {
    EXPECT_TRUE(same_copy(round_trip(copy, header), copy));
  }
  EXPECT_EQ(ran_events_seam_of(ran_events_stream::msg_copy), std::optional<seams::seam_id>(seams::seam_id::msg_copy));
  EXPECT_EQ(ran_events_stream_of(seams::seam_id::msg_copy),
            std::optional<ran_events_stream>(ran_events_stream::msg_copy));

  auto record = std::make_unique<seams::msg_copy_record>();
  std::memset(record.get(), 0, sizeof(seams::msg_copy_record));
  record->interface         = seams::msg_copy_record::interface_f1ap;
  record->procedure_code    = 5;
  record->valid             = seams::msg_copy_record::valid_gnb_du_ue_f1ap_id;
  record->gnb_du_ue_f1ap_id = 9;
  record->message_bytes     = 3;
  record->copied_bytes      = 3;
  record->message[0]        = 0xaa;
  record->message[1]        = 0xbb;
  record->message[2]        = 0xcc;
  const auto* bytes         = reinterpret_cast<const uint8_t*>(record.get());
  const auto  body          = ran_events_body_from_seam(seams::seam_id::msg_copy,
                                              span<const uint8_t>(bytes, seams::msg_copy_record::fixed_bytes + 3));
  ASSERT_TRUE(body.has_value());
  EXPECT_EQ(ran_events_stream_of(*body), ran_events_stream::msg_copy);
  const auto& copy = std::get<ran_events_msg_copy>(*body);
  EXPECT_EQ(copy.fixed.interface, seams::msg_copy_record::interface_f1ap);
  EXPECT_EQ(copy.fixed.gnb_du_ue_f1ap_id, 9U);
  EXPECT_EQ(copy.octets, (std::vector<uint8_t>{0xaa, 0xbb, 0xcc}));
  // The length of the payload is that of the fixed part and of the octets that the record states.
  EXPECT_FALSE(ran_events_body_from_seam(seams::seam_id::msg_copy,
                                         span<const uint8_t>(bytes, seams::msg_copy_record::fixed_bytes + 2)));
  EXPECT_FALSE(ran_events_body_from_seam(seams::seam_id::msg_copy, span<const uint8_t>(bytes, 10)));

  // The golden vector of the stream, which python/tests/test_ran_events.py reads.
  const auto golden  = ran_events_vectors::golden_msg_copy_records();
  auto       encoded = ran_events_codec::encode(span<const ran_events_record>(golden));
  ASSERT_TRUE(encoded) << encoded.detail;
  EXPECT_EQ(to_hex(*encoded.value), ran_events_vectors::golden_msg_copy_hex);
}
