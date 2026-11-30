// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the E2SM-KPM measurement labels and test conditions of the DU: the labels sliceID, fiveQI and plmnID
/// of the DRB measurements, the distribution of the DL PDCP SDU delay, and the test conditions 5QI and S-NSSAI, with a
/// scripted gNB of two UEs, three DRBs, two slices and two 5QIs. The reports go through the KPM core to a RIC over E2
/// and to a dApp over E3.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_impl.h"
#include "lib/ran_functions/core/octet_pair.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ran_functions/e3_core_function.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace ocudu::dapp::e3;
using namespace asn1::e2ap;
using namespace asn1::e2sm;

namespace {

/// S-NSSAI of a DRB of the scripted gNB.
struct test_slice {
  uint8_t  sst;
  uint32_t sd;
};

constexpr test_slice embb{1, 0x000001};
/// A slice without SD.
constexpr test_slice urllc{2, kpm_no_sd};

meas_label_s no_label()
{
  meas_label_s label;
  label.no_label_present = true;
  label.no_label         = meas_label_s::no_label_opts::true_value;
  return label;
}

meas_label_s slice_label(test_slice slice)
{
  meas_label_s label;
  label.slice_id_present = true;
  label.slice_id.sst.from_number(slice.sst);
  if (slice.sd != kpm_no_sd) {
    label.slice_id.sd_present = true;
    label.slice_id.sd.from_number(slice.sd);
  }
  return label;
}

meas_label_s five_qi_label(uint16_t five_qi)
{
  meas_label_s label;
  label.five_qi_present = true;
  label.five_qi         = five_qi;
  return label;
}

meas_label_s plmn_label(const char* plmn)
{
  meas_label_s                 label;
  const std::array<uint8_t, 3> bytes = plmn_identity::parse(plmn).value().to_bytes();
  label.plmn_id_present              = true;
  std::copy(bytes.begin(), bytes.end(), label.plmn_id.begin());
  return label;
}

meas_label_s bin_label(uint32_t bin, std::optional<meas_label_s> with = std::nullopt)
{
  meas_label_s label       = with.value_or(meas_label_s{});
  label.dist_bin_x_present = true;
  label.dist_bin_x         = bin;
  return label;
}

ue_id_c ue(uint64_t gnb_cu_ue_f1ap_id)
{
  ue_id_c        id;
  ue_id_gnb_du_s du{};
  du.gnb_cu_ue_f1ap_id  = gnb_cu_ue_f1ap_id;
  id.set_gnb_du_ue_id() = du;
  return id;
}

label_info_list_l labels_of(const std::vector<meas_label_s>& labels)
{
  label_info_list_l list;
  for (const meas_label_s& label : labels) {
    label_info_item_s item;
    item.meas_label = label;
    list.push_back(item);
  }
  return list;
}

template <class T>
std::vector<uint8_t> pack_e2sm(const T& value)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, value), asn1::OCUDUASN_SUCCESS);
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

template <class Octets>
std::vector<uint8_t> to_octets(const Octets& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

std::vector<uint8_t> trigger_of(uint32_t period_ms)
{
  e2sm_kpm_event_trigger_definition_s trigger;
  trigger.event_definition_formats.set_event_definition_format1().report_period = period_ms;
  return pack_e2sm(trigger);
}

e2sm_kpm_ind_msg_s decode_message(const std::vector<uint8_t>& octets)
{
  e2sm_kpm_ind_msg_s decoded;
  auto               buffer = byte_buffer::create(octets).value();
  asn1::cbit_ref     bref(buffer);
  EXPECT_EQ(asn1::unpack(decoded, bref), asn1::OCUDUASN_SUCCESS);
  return decoded;
}

/// Integer value of a record, or nothing for a record of another type.
std::optional<int64_t> int_of(const meas_record_item_c& item)
{
  if (item.type().value != meas_record_item_c::types_opts::integer) {
    return std::nullopt;
  }
  return static_cast<int64_t>(item.integer());
}

/// Real value of a record, or nothing for a record of another type.
std::optional<double> real_of(const meas_record_item_c& item)
{
  if (item.type().value != meas_record_item_c::types_opts::real) {
    return std::nullopt;
  }
  return item.real().value;
}

/// \brief Octets of the action definitions of the tests as the asn1tools codec of the E2 compliance suite of the SDK
/// encodes them from the O-RAN E2SM-KPM v03.00 module, and of the first report of the style 1 action as the node
/// encodes it, which that suite decodes. Both codecs read the same octets.
constexpr const char* sdk_style1_action =
    "00010100000201204452422e50646370536475566f6c756d65444c03080000808000000108000001020000000700a04452422e554554687"
    "0446c010400000901504452422e5064637053647544656c6179446c4469737402000100000308010080800000010000040063";
constexpr const char* sdk_style3_action = "00010340000001c04452422e526c635364755472616e736d6974746564566f6c756d65444c"
                                          "00011708010004040100000100800000070063";
constexpr const char* sdk_style4_action = "000104802d0000003820010000010900000001204452422e50646370536475566f6c756d6544"
                                          "4c0108000080800000010063";
constexpr const char* node_style1_message =
    "0c000000060812c008096008177020038004050000080188000201204452422e50646370536475566f6c756d65444c030800"
    "00808000000108000001020000000700a04452422e5545546870446c010400000901504452422e5064637053647544656c61"
    "79446c4469737402000100000308010080800000010000040063";

std::string to_hex(const std::vector<uint8_t>& octets)
{
  std::string out;
  for (uint8_t octet : octets) {
    out += fmt::format("{:02x}", octet);
  }
  return out;
}

std::vector<uint8_t> from_hex(const std::string& hex)
{
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

std::vector<uint64_t> cu_f1ap_ids(const std::vector<ue_id_c>& ues)
{
  std::vector<uint64_t> ids;
  for (const auto& id : ues) {
    ids.push_back(id.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
  }
  return ids;
}

test_cond_info_s five_qi_condition(test_cond_expression_e expr, int64_t value)
{
  test_cond_info_s cond;
  cond.test_type.set_five_qi()    = test_cond_type_c::five_qi_opts::true_value;
  cond.test_expr_present          = true;
  cond.test_expr                  = expr;
  cond.test_value_present         = true;
  cond.test_value.set_value_int() = value;
  return cond;
}

test_cond_info_s snssai_condition(std::vector<uint8_t> octets)
{
  test_cond_info_s cond;
  cond.test_type.set_snssai()       = test_cond_type_c::snssai_opts::true_value;
  cond.test_expr_present            = true;
  cond.test_expr                    = test_cond_expression_opts::equal;
  cond.test_value_present           = true;
  cond.test_value.set_value_oct_s() = byte_buffer::create(octets).value();
  return cond;
}

/// \brief DU provider of a gNB that runs the CU-UP in its process, with a scripted set of DRBs.
///
/// UE 3 (CU-UP UE 70) has DRB 1 (5QI 9, eMBB) and DRB 2 (5QI 7, URLLC); UE 4 (CU-UP UE 71) has DRB 1 (5QI 7, eMBB). The
/// DU serves PLMN 00101. The seams are drained by hand.
class e2sm_kpm_labels_test : public ::testing::Test
{
protected:
  struct drb {
    uint32_t   cu_up_ue;
    uint16_t   du_ue;
    uint8_t    drb_id;
    uint16_t   five_qi;
    test_slice slice;
    /// Scale of the traffic of the DRB.
    uint32_t scale;
  };

  e2sm_kpm_labels_test()
  {
    provider.add_pdcp_source(std::make_unique<e2sm_kpm_l2_aggregator>(worker));
    provider.set_plmn(plmn_identity::test_value().to_bcd());
    uint32_t teid = 100;
    for (const drb& d : drbs) {
      set_up_drb(d, teid++);
    }
    worker->run_once();
  }

  static void set_up_drb(const drb& d, uint32_t ul_teid)
  {
    seams::bearer_identity_record r{};
    r.source      = seams::bearer_identity_record::source_cu_up;
    r.event       = seams::bearer_identity_record::event_setup;
    r.ue_index    = d.cu_up_ue;
    r.drb_id      = d.drb_id;
    r.lcid        = seams::bearer_identity_record::no_lcid;
    r.f1u_ul_teid = ul_teid;
    r.five_qi     = d.five_qi;
    r.sst         = d.slice.sst;
    r.sd          = d.slice.sd;
    seams::emit(r);
    r.source   = seams::bearer_identity_record::source_du;
    r.ue_index = d.du_ue;
    r.lcid     = d.drb_id + 3;
    seams::emit(r);
  }

  /// One window of the PDCP entities of a DRB: 100 SDUs of 1500 bytes per unit of scale in DL, 2 of them dropped, the
  /// others with a delay of 1.5 ms; 99 PDUs and 1 lost COUNT in UL.
  static void pdcp_window(const drb& d)
  {
    // As OCUDU_SEAM does, the PDCP entities write their records only while a reader armed the seams.
    if (not seams::armed(seams::seam_id::pdcp_dl)) {
      return;
    }
    seams::pdcp_dl_record dl{};
    dl.ue_index         = d.cu_up_ue;
    dl.rb_id            = d.drb_id;
    dl.rb_type          = seams::l2_rb_drb;
    dl.nof_sdus         = 100 * d.scale;
    dl.sdu_bytes        = 150000 * d.scale;
    dl.nof_dropped_sdus = 2 * d.scale;
    dl.nof_pdus         = 98 * d.scale;
    dl.delay_sum_ns     = 98ULL * d.scale * 1500000;
    // 1.5 ms is in the bucket [1000, 2000) us.
    dl.delay_hist[4] = 98 * d.scale;
    seams::emit(dl);
    seams::pdcp_ul_record ul{};
    ul.ue_index      = d.cu_up_ue;
    ul.rb_id         = d.drb_id;
    ul.rb_type       = seams::l2_rb_drb;
    ul.nof_pdus      = 99 * d.scale;
    ul.nof_sdus      = 99 * d.scale;
    ul.sdu_bytes     = 25000 * d.scale;
    ul.nof_lost_pdus = 1 * d.scale;
    seams::emit(ul);
  }

  /// One RLC metrics report of a DRB over 1 s: 10 kB of SDUs in DL with 1 ms of delay each, 1 SDU dropped, and 5 kB in
  /// UL with 2 ms of delay each, per unit of scale.
  static rlc_metrics rlc_report(const drb& d)
  {
    rlc_metrics m{};
    m.ue_index                                = to_du_ue_index(d.du_ue);
    m.rb_id                                   = rb_id_t(uint_to_drb_id(d.drb_id));
    m.metrics_period                          = std::chrono::milliseconds(1000);
    m.tx.tx_high.num_sdus                     = 10 * d.scale;
    m.tx.tx_high.num_sdu_bytes                = 10000 * d.scale;
    m.tx.tx_high.num_dropped_sdus             = d.scale;
    m.tx.tx_low.num_pdu_bytes_no_segmentation = 10000 * d.scale;
    m.tx.tx_low.mode_specific                 = rlc_am_tx_metrics_lower{};
    m.tx.tx_low.num_of_pulled_sdus            = 10 * d.scale;
    m.tx.tx_low.sum_sdu_latency_us            = 10 * d.scale * 1000;
    m.rx.mode_specific                        = rlc_am_rx_metrics{};
    m.rx.num_pdu_bytes                        = 5000 * d.scale;
    m.rx.num_sdu_bytes                        = 5000 * d.scale;
    m.rx.num_sdus                             = 5 * d.scale;
    m.rx.sdu_latency_us                       = 5 * d.scale * 2000;
    return m;
  }

  /// Runs one window of traffic on every DRB.
  void traffic()
  {
    for (const drb& d : drbs) {
      pdcp_window(d);
      provider.report_metrics(rlc_report(d));
    }
    // The data bursts of the scheduler: 1 ms of bursts per UE, 80 bits per unit of scale of its first DRB in DL.
    scheduler_cell_metrics cell;
    cell.nof_prbs = 51;
    for (uint16_t du_ue : {uint16_t{3}, uint16_t{4}}) {
      const uint32_t       scale = du_ue == 3 ? 1 : 3;
      scheduler_ue_metrics ue{};
      ue.ue_index           = to_du_ue_index(du_ue);
      ue.dl_thp_volume_bits = 80 * scale;
      ue.dl_thp_time        = std::chrono::microseconds{1000};
      ue.ul_thp_volume_bits = 40 * scale;
      ue.ul_thp_time        = std::chrono::microseconds{1000};
      cell.ue_metrics.push_back(ue);
    }
    provider.report_metrics(cell);
    worker->run_once();
  }

  std::vector<meas_record_item_c>
  measure(const char* name, const std::vector<meas_label_s>& labels, const std::vector<ue_id_c>& ues)
  {
    meas_type_c type;
    type.set_meas_name().from_string(name);
    std::vector<meas_record_item_c> items;
    EXPECT_TRUE(provider.get_meas_data(type, labels_of(labels), ues, std::nullopt, items));
    return items;
  }

  bool admits(const char* name, const meas_label_s& label, e2sm_kpm_metric_level_enum level)
  {
    meas_type_c type;
    type.set_meas_name().from_string(name);
    return provider.is_metric_supported(type, label, level, false);
  }

  const std::vector<drb> drbs = {{70, 3, 1, 9, embb, 1}, {70, 3, 2, 7, urllc, 2}, {71, 4, 1, 7, embb, 3}};

  std::shared_ptr<seams::seam_drain_worker> worker = std::make_shared<seams::seam_drain_worker>();
  dummy_f1ap_ue_id_translator               translator;
  e2sm_kpm_du_meas_provider_impl            provider{translator};
};

} // namespace

// Each label of a PDCP measurement selects the DRBs of its S-NSSAI, its 5QI and its PLMN, at the node level and per UE.
// The records come one per label, for each UE in turn.
TEST_F(e2sm_kpm_labels_test, the_labels_of_a_pdcp_measurement_select_the_drbs_of_their_slice_and_5qi)
{
  const std::vector<std::string> names = {"DRB.PdcpSduVolumeDL", "DRB.PdcpSduDelayDl", "DRB.PdcpSduDelayDlDist"};
  ASSERT_TRUE(provider.start_stream(1, E2_NODE_LEVEL, names));
  traffic();
  provider.begin_collection(1);

  // kbit of DL SDUs: 1200 per unit of scale.
  const std::vector<meas_label_s> labels    = {slice_label(embb),
                                               slice_label(urllc),
                                               five_qi_label(7),
                                               five_qi_label(9),
                                               plmn_label("00101"),
                                               plmn_label("00102")};
  meas_label_s                    embb_5qi7 = slice_label(embb);
  embb_5qi7.five_qi_present                 = true;
  embb_5qi7.five_qi                         = 7;
  std::vector<meas_label_s> all             = labels;
  all.push_back(embb_5qi7);
  all.push_back(no_label());
  auto volume = measure("DRB.PdcpSduVolumeDL", all, {});
  ASSERT_EQ(volume.size(), all.size());
  EXPECT_EQ(int_of(volume[0]), 1200 * (1 + 3));
  EXPECT_EQ(int_of(volume[1]), 1200 * 2);
  EXPECT_EQ(int_of(volume[2]), 1200 * (2 + 3));
  EXPECT_EQ(int_of(volume[3]), 1200 * 1);
  EXPECT_EQ(int_of(volume[4]), 1200 * 6);
  EXPECT_EQ(int_of(volume[5]), 0);
  EXPECT_EQ(int_of(volume[6]), 1200 * 3);
  EXPECT_EQ(int_of(volume[7]), 1200 * 6);

  // Per UE: UE 3 then UE 4, each with the records of the three labels.
  auto per_ue = measure("DRB.PdcpSduVolumeDL", {slice_label(embb), five_qi_label(7), five_qi_label(9)}, {ue(3), ue(4)});
  ASSERT_EQ(per_ue.size(), 6U);
  EXPECT_EQ(int_of(per_ue[0]), 1200);
  EXPECT_EQ(int_of(per_ue[1]), 2400);
  EXPECT_EQ(int_of(per_ue[2]), 1200);
  EXPECT_EQ(int_of(per_ue[3]), 3600);
  EXPECT_EQ(int_of(per_ue[4]), 3600);
  EXPECT_EQ(int_of(per_ue[5]), 0);

  // A mean over the selected DRBs; a label that selects no DRB has no delay.
  auto delay = measure("DRB.PdcpSduDelayDl", {slice_label(urllc), five_qi_label(8)}, {});
  ASSERT_EQ(delay.size(), 2U);
  EXPECT_EQ(real_of(delay[0]), 15.0);
  EXPECT_EQ(delay[1].type().value, meas_record_item_c::types_opts::no_value);

  // The distribution: one bin per label, alone or with a slice.
  auto dist = measure("DRB.PdcpSduDelayDlDist",
                      {bin_label(5), bin_label(4), bin_label(5, slice_label(embb)), bin_label(5, five_qi_label(9))},
                      {});
  ASSERT_EQ(dist.size(), 4U);
  EXPECT_EQ(int_of(dist[0]), 98 * 6);
  EXPECT_EQ(int_of(dist[1]), 0);
  EXPECT_EQ(int_of(dist[2]), 98 * 4);
  EXPECT_EQ(int_of(dist[3]), 98 * 1);
  auto dist_ue = measure("DRB.PdcpSduDelayDlDist", {bin_label(5, slice_label(urllc))}, {ue(3), ue(4), ue(9)});
  ASSERT_EQ(dist_ue.size(), 3U);
  EXPECT_EQ(int_of(dist_ue[0]), 98 * 2);
  EXPECT_EQ(int_of(dist_ue[1]), 0);
  // A UE without PDCP records has no value.
  EXPECT_EQ(dist_ue[2].type().value, meas_record_item_c::types_opts::no_value);
  provider.end_collection(1);

  // The next report holds the next window only.
  for (const drb& d : drbs) {
    if (d.five_qi == 9) {
      pdcp_window(d);
    }
  }
  worker->run_once();
  provider.begin_collection(1);
  volume = measure("DRB.PdcpSduVolumeDL", {slice_label(embb), slice_label(urllc), no_label()}, {});
  EXPECT_EQ(int_of(volume[0]), 1200);
  EXPECT_EQ(int_of(volume[1]), 0);
  EXPECT_EQ(int_of(volume[2]), 1200);
  provider.end_collection(1);
  provider.stop_stream(1);
}

// The labels of a DRB measurement of the RLC metrics select the DRBs of the DU by the 5QI and the S-NSSAI that the DU
// stated on seam bearer.identity.
TEST_F(e2sm_kpm_labels_test, the_labels_of_an_rlc_measurement_select_the_drbs_of_their_slice_and_5qi)
{
  traffic();
  const std::vector<meas_label_s> labels = {slice_label(embb), slice_label(urllc), five_qi_label(7)};

  auto volume_dl = measure("DRB.RlcSduTransmittedVolumeDL", labels, {});
  ASSERT_EQ(volume_dl.size(), 3U);
  EXPECT_EQ(int_of(volume_dl[0]), 80 * (1 + 3));
  EXPECT_EQ(int_of(volume_dl[1]), 80 * 2);
  EXPECT_EQ(int_of(volume_dl[2]), 80 * (2 + 3));
  auto volume_ul = measure("DRB.RlcSduTransmittedVolumeUL", labels, {});
  EXPECT_EQ(int_of(volume_ul[0]), 40 * 4);
  // The average UE throughput of the scheduler bursts: a label selects the UEs with a DRB of its class, whose volumes
  // are summed over their summed times (TS 28.552, Section 5.1.1.3.1).
  auto thp_dl = measure("DRB.UEThpDl", labels, {});
  EXPECT_EQ(real_of(thp_dl[0]), (80.0 + 240.0) / 2);
  EXPECT_EQ(real_of(thp_dl[1]), 80.0);
  auto thp_ul = measure("DRB.UEThpUl", labels, {});
  EXPECT_EQ(real_of(thp_ul[2]), (40.0 + 120.0) / 2);
  // 1 dropped of 11 that entered, per unit of scale.
  auto drop = measure("DRB.RlcPacketDropRateDl", labels, {});
  EXPECT_EQ(int_of(drop[0]), 4 * 1000000 / 44);
  auto delay_dl = measure("DRB.RlcSduDelayDl", labels, {});
  EXPECT_EQ(real_of(delay_dl[1]), 10.0);
  auto delay_ul = measure("DRB.RlcDelayUl", labels, {});
  EXPECT_EQ(real_of(delay_ul[2]), 20.0);

  // Per UE, one record per label for each UE in turn. A UE that the DU does not have has no value.
  auto per_ue = measure("DRB.RlcSduTransmittedVolumeDL", {five_qi_label(7), five_qi_label(9)}, {ue(3), ue(4), ue(8)});
  ASSERT_EQ(per_ue.size(), 6U);
  EXPECT_EQ(int_of(per_ue[0]), 160);
  EXPECT_EQ(int_of(per_ue[1]), 80);
  EXPECT_EQ(int_of(per_ue[2]), 240);
  EXPECT_EQ(int_of(per_ue[3]), 0);
  EXPECT_EQ(per_ue[4].type().value, meas_record_item_c::types_opts::no_value);
  EXPECT_EQ(per_ue[5].type().value, meas_record_item_c::types_opts::no_value);

  // A removed DRB is selected by no label.
  seams::bearer_identity_record removal{};
  removal.source      = seams::bearer_identity_record::source_du;
  removal.event       = seams::bearer_identity_record::event_removal;
  removal.ue_index    = 4;
  removal.drb_id      = 1;
  removal.f1u_ul_teid = 102;
  seams::emit(removal);
  worker->run_once();
  volume_dl = measure("DRB.RlcSduTransmittedVolumeDL", {slice_label(embb)}, {});
  EXPECT_EQ(int_of(volume_dl[0]), 80);
}

// A label is admitted for a measurement at a level when each of its fields is served there; noLabel goes alone.
/// The log of the admitted actions names the fields of each label of each measurement.
TEST(e2sm_kpm_label_string_test, the_measurements_of_an_action_are_listed_with_their_labels)
{
  meas_info_list_l list;
  meas_info_item_s by_slice_and_5qi;
  by_slice_and_5qi.meas_type.set_meas_name().from_string("DRB.UEThpDl");
  label_info_item_s slice{};
  slice.meas_label.slice_id_present = true;
  label_info_item_s five_qi{};
  five_qi.meas_label.five_qi_present = true;
  label_info_item_s plmn_and_slice{};
  plmn_and_slice.meas_label.plmn_id_present  = true;
  plmn_and_slice.meas_label.slice_id_present = true;
  by_slice_and_5qi.label_info_list.push_back(slice);
  by_slice_and_5qi.label_info_list.push_back(five_qi);
  by_slice_and_5qi.label_info_list.push_back(plmn_and_slice);
  list.push_back(by_slice_and_5qi);
  meas_info_item_s without_label;
  without_label.meas_type.set_meas_name().from_string("RRU.PrbTotDl");
  label_info_item_s no_label{};
  no_label.meas_label.no_label_present = true;
  without_label.label_info_list.push_back(no_label);
  list.push_back(without_label);

  EXPECT_EQ(kpm_meas_info_list_to_string(list),
            "DRB.UEThpDl [SLICE_ID_LABEL, FIVE_QI_LABEL, PLMN_ID_LABEL|SLICE_ID_LABEL], RRU.PrbTotDl [NO_LABEL]");
  EXPECT_EQ(kpm_label_mask_to_string(0), "UNKNOWN_LABEL");
}

TEST_F(e2sm_kpm_labels_test, a_label_is_admitted_only_where_it_is_served)
{
  for (const auto level : {E2_NODE_LEVEL, UE_LEVEL}) {
    for (const char* name : {"DRB.PdcpSduVolumeDL", "DRB.UEThpDl", "DRB.RlcSduDelayDl"}) {
      EXPECT_TRUE(admits(name, slice_label(embb), level)) << name;
      EXPECT_TRUE(admits(name, five_qi_label(9), level)) << name;
      EXPECT_TRUE(admits(name, plmn_label("00101"), level)) << name;
      EXPECT_TRUE(admits(name, no_label(), level)) << name;
      meas_label_s both    = slice_label(embb);
      both.five_qi_present = true;
      both.five_qi         = 9;
      EXPECT_TRUE(admits(name, both, level)) << name;
      // noLabel with another field, a QFI, a sum and a bin are refused.
      meas_label_s mixed     = slice_label(embb);
      mixed.no_label_present = true;
      EXPECT_FALSE(admits(name, mixed, level)) << name;
      meas_label_s qfi{};
      qfi.qfi_present = true;
      qfi.qfi         = 1;
      EXPECT_FALSE(admits(name, qfi, level)) << name;
      meas_label_s sum{};
      sum.sum_present = true;
      EXPECT_FALSE(admits(name, sum, level)) << name;
      EXPECT_FALSE(admits(name, bin_label(1), level)) << name;
    }
    // The catalogue lists no PLMN label for the drop and the loss rate of PDCP.
    EXPECT_TRUE(admits("DRB.PdcpPacketDropRateDl", five_qi_label(9), level));
    EXPECT_FALSE(admits("DRB.PdcpPacketDropRateDl", plmn_label("00101"), level));
    // A distribution is served by bin, alone or with a selection, never without a bin.
    EXPECT_TRUE(admits("DRB.PdcpSduDelayDlDist", bin_label(1), level));
    EXPECT_TRUE(admits("DRB.PdcpSduDelayDlDist", bin_label(8, slice_label(urllc)), level));
    EXPECT_FALSE(admits("DRB.PdcpSduDelayDlDist", bin_label(9), level));
    EXPECT_FALSE(admits("DRB.PdcpSduDelayDlDist", bin_label(0), level));
    EXPECT_FALSE(admits("DRB.PdcpSduDelayDlDist", no_label(), level));
    EXPECT_FALSE(admits("DRB.PdcpSduDelayDlDist", slice_label(embb), level));
  }
  // The scheduler metrics have no DRB: the PRBs available and the air interface delay take noLabel only.
  EXPECT_FALSE(admits("RRU.PrbAvailDl", slice_label(embb), E2_NODE_LEVEL));
  EXPECT_FALSE(admits("DRB.AirIfDelayUl", five_qi_label(9), UE_LEVEL));
  // Without slot snapshots the DU has no PRBs per slice.
  EXPECT_FALSE(admits("RRU.PrbUsedDl", slice_label(embb), E2_NODE_LEVEL));

  // A DU whose cells serve different PLMNs states no PLMN of a DRB.
  provider.set_plmn(std::nullopt);
  EXPECT_FALSE(admits("DRB.PdcpSduVolumeDL", plmn_label("00101"), E2_NODE_LEVEL));
  EXPECT_TRUE(admits("DRB.PdcpSduVolumeDL", slice_label(embb), E2_NODE_LEVEL));

  // A DU without the source of the classes of its DRBs serves no label of a DRB.
  e2sm_kpm_du_meas_provider_impl plain{translator};
  meas_type_c                    type;
  type.set_meas_name().from_string("DRB.UEThpDl");
  EXPECT_FALSE(plain.is_metric_supported(type, slice_label(embb), E2_NODE_LEVEL, false));
  EXPECT_TRUE(plain.is_metric_supported(type, no_label(), E2_NODE_LEVEL, false));
}

// The test conditions 5QI and S-NSSAI select the UEs that have a DRB of the 5QI or of the S-NSSAI.
TEST_F(e2sm_kpm_labels_test, the_5qi_and_snssai_conditions_select_the_ues_with_such_a_drb)
{
  auto matching = [this](std::vector<test_cond_info_s> conds) {
    matching_ue_cond_per_sub_list_l list(conds.size());
    for (unsigned i = 0; i != conds.size(); ++i) {
      EXPECT_TRUE(provider.is_test_cond_supported(conds[i]));
      list[i].test_cond_info = conds[i];
    }
    std::vector<ue_id_c> ues;
    EXPECT_TRUE(provider.get_ues_matching_test_conditions(list, ues));
    return cu_f1ap_ids(ues);
  };
  // The UEs are known from their DRBs before they report RLC metrics.
  EXPECT_EQ(matching({five_qi_condition(test_cond_expression_opts::equal, 9)}), (std::vector<uint64_t>{3}));
  EXPECT_EQ(matching({five_qi_condition(test_cond_expression_opts::equal, 7)}), (std::vector<uint64_t>{3, 4}));
  EXPECT_EQ(matching({five_qi_condition(test_cond_expression_opts::greaterthan, 8)}), (std::vector<uint64_t>{3}));
  EXPECT_EQ(matching({five_qi_condition(test_cond_expression_opts::lessthan, 7)}), (std::vector<uint64_t>{}));
  EXPECT_EQ(matching({snssai_condition({1, 0, 0, 1})}), (std::vector<uint64_t>{3, 4}));
  EXPECT_EQ(matching({snssai_condition({2})}), (std::vector<uint64_t>{3}));
  // An S-NSSAI without SD is not one with an SD.
  EXPECT_EQ(matching({snssai_condition({1})}), (std::vector<uint64_t>{}));
  // 5QI 7 AND S-NSSAI (1, 1).
  EXPECT_EQ(matching({five_qi_condition(test_cond_expression_opts::equal, 7), snssai_condition({1, 0, 0, 1})}),
            (std::vector<uint64_t>{3, 4}));
  EXPECT_EQ(matching({five_qi_condition(test_cond_expression_opts::equal, 9), snssai_condition({2})}),
            (std::vector<uint64_t>{3}));

  // REPORT style 3: a condition of the action definition format 3.
  matching_cond_list_l cond_list(1);
  cond_list[0].matching_cond_choice.set_test_cond_info() = snssai_condition({2});
  std::vector<ue_id_c> ues;
  ASSERT_TRUE(provider.get_ues_matching_test_conditions(cond_list, ues));
  EXPECT_EQ(cu_f1ap_ids(ues), (std::vector<uint64_t>{3}));

  // The values and expressions that are not evaluated are not admitted.
  EXPECT_FALSE(provider.is_test_cond_supported(five_qi_condition(test_cond_expression_opts::contains, 7)));
  test_cond_info_s real_5qi                  = five_qi_condition(test_cond_expression_opts::equal, 7);
  real_5qi.test_value.set_value_real().value = 7;
  EXPECT_FALSE(provider.is_test_cond_supported(real_5qi));
  EXPECT_FALSE(provider.is_test_cond_supported(snssai_condition({1, 0, 0})));
  test_cond_info_s greater_snssai = snssai_condition({1});
  greater_snssai.test_expr        = test_cond_expression_opts::greaterthan;
  EXPECT_FALSE(provider.is_test_cond_supported(greater_snssai));
  // A DU without the classes of its DRBs evaluates neither.
  e2sm_kpm_du_meas_provider_impl plain{translator};
  EXPECT_FALSE(plain.is_test_cond_supported(five_qi_condition(test_cond_expression_opts::equal, 9)));
  EXPECT_FALSE(plain.is_test_cond_supported(snssai_condition({2})));
}

namespace {

/// The scripted gNB served by the KPM core, to a RIC over E2 and to a dApp over E3.
class e2sm_kpm_labels_core_test : public e2sm_kpm_labels_test
{
protected:
  static constexpr uint16_t ran_function_id = 2;

  void SetUp() override
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::warning);
    factory = timer_factory{timers, task_worker};
    kpm_function_core_config config;
    config.timers = factory;
    core          = create_kpm_function_core(provider, std::move(config));
    e3            = create_e3_core_function(
        {.ran_function_id = e3sm_kpm_ran_function_id, .ran_function_name = e3sm_kpm_ran_function_name, .core = core});

    cfg                  = config_helpers::make_default_e2ap_config();
    cfg.gnb_id           = {411, 22};
    cfg.plmn             = "00101";
    cfg.gnb_du_id        = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_kpm_enabled = false;
    auto collector       = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
    e2agent = create_e2_du_agent(cfg,
                                 e2ap_dependencies{.e2_client                      = client,
                                                   .e2_metrics_var                 = &du_metrics,
                                                   .f1ap_ue_id_translator          = &translator,
                                                   .du_configurator                = &du_configurator,
                                                   .timers                         = factory,
                                                   .e2_exec                        = task_worker,
                                                   .node_component_config_provider = std::move(collector),
                                                   .logger         = ocudulog::fetch_basic_logger("TEST"),
                                                   .function_cores = {{ran_function_id, core}}});
    task_worker.run_pending_tasks();
    e2agent->start();
    task_worker.run_pending_tasks();
    ASSERT_FALSE(client.tx_pdus.empty());
    e2_message setup_response = generate_e2_setup_response(get_transaction_id(client.tx_pdus.back().pdu).value());
    setup_response.pdu.successful_outcome()
        .value.e2setup_resp()
        ->ran_functions_accepted[0]
        ->ran_function_id_item()
        .ran_function_id = ran_function_id;
    e2agent->get_e2_interface().handle_message(setup_response);
    task_worker.run_pending_tasks();
    ASSERT_TRUE(e2agent->is_ric_connected());
    client.tx_pdus.clear();
  }

  void TearDown() override { e2agent.reset(); }

  void tick(unsigned nof_ms)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      task_worker.run_pending_tasks();
    }
  }

  /// Sends a RIC Subscription Request and returns the procedure outcome that the RIC got.
  e2ap_pdu_c
  subscribe_e2(uint32_t requestor_id, const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_request_id.ric_instance_id               = 0;
    req->ric_sub_details.ric_event_trigger_definition = byte_buffer::create(trigger).value();
    req->ric_sub_details.ric_action_to_be_setup_list.resize(1);
    auto& item                 = req->ric_sub_details.ric_action_to_be_setup_list[0]->ric_action_to_be_setup_item();
    item.ric_action_id         = 3;
    item.ric_action_type       = ric_action_type_e::report;
    item.ric_action_definition = byte_buffer::create(action).value();
    client.tx_pdus.clear();
    e2agent->get_e2_interface().handle_message(msg);
    task_worker.run_pending_tasks();
    EXPECT_EQ(client.tx_pdus.size(), 1U);
    e2ap_pdu_c outcome = client.tx_pdus.empty() ? e2ap_pdu_c{} : client.tx_pdus[0].pdu;
    client.tx_pdus.clear();
    return outcome;
  }

  e3_subscription_admission subscribe_e3(const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    e3ap_subscription_request request;
    request.ran_function_identifier = e3sm_kpm_ran_function_id;
    request.telemetry_identifiers   = {1};
    EXPECT_TRUE(pack_octet_pair(request.subscription_data, trigger, action));
    return e3->admit(e3_context, request);
  }

  class collecting_e3_sink final : public e3_indication_sink
  {
  public:
    bool ready() const noexcept override { return true; }
    bool send(const e3_indication& indication) noexcept override
    {
      payloads.emplace_back(indication.payload.begin(), indication.payload.end());
      return true;
    }
    void count_filtered() noexcept override {}
    void count_dropped() noexcept override {}

    std::vector<std::vector<uint8_t>> payloads;
  };

  class recording_e2_connection_client final : public e2_connection_client
  {
    class tx_notifier final : public e2_message_notifier
    {
    public:
      explicit tx_notifier(recording_e2_connection_client& parent_) : parent(parent_) {}
      void on_new_message(const e2_message& msg) override { parent.tx_pdus.push_back(msg); }

    private:
      recording_e2_connection_client& parent;
    };

  public:
    std::unique_ptr<e2_message_notifier>
    handle_e2_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier_) override
    {
      e2_rx_pdu_notifier = std::move(e2_rx_pdu_notifier_);
      return std::make_unique<tx_notifier>(*this);
    }

    std::vector<e2_message> tx_pdus;

  private:
    std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier;
  };

  timer_manager                      timers;
  manual_task_worker                 task_worker{256};
  timer_factory                      factory;
  std::shared_ptr<kpm_function_core> core;
  std::shared_ptr<e3_ran_function>   e3;
  e3_subscription_context            e3_context;
  e2ap_config                        cfg;
  recording_e2_connection_client     client;
  dummy_e2_du_metrics                du_metrics;
  dummy_du_configurator              du_configurator;
  std::unique_ptr<e2_agent>          e2agent;
};

} // namespace

// REPORT style 1 with labelled items: the RIC over E2 and the dApp over E3 receive the same octets, one record per
// label, with the values of the slices and 5QIs of each report period.
TEST_F(e2sm_kpm_labels_core_test, labelled_node_reports_are_the_same_octets_over_e2_and_e3)
{
  e2sm_kpm_action_definition_s action;
  action.ric_style_type = 1;
  auto& format1         = action.action_definition_formats.set_action_definition_format1();
  format1.granul_period = 100;
  meas_info_item_s volume;
  volume.meas_type.set_meas_name().from_string("DRB.PdcpSduVolumeDL");
  volume.label_info_list = labels_of({slice_label(embb), slice_label(urllc), five_qi_label(7)});
  format1.meas_info_list.push_back(volume);
  meas_info_item_s thp;
  thp.meas_type.set_meas_name().from_string("DRB.UEThpDl");
  thp.label_info_list = labels_of({five_qi_label(9)});
  format1.meas_info_list.push_back(thp);
  meas_info_item_s dist;
  dist.meas_type.set_meas_name().from_string("DRB.PdcpSduDelayDlDist");
  dist.label_info_list = labels_of({bin_label(4), bin_label(5, slice_label(embb))});
  format1.meas_info_list.push_back(dist);
  const std::vector<uint8_t> trigger = trigger_of(20);
  const std::vector<uint8_t> encoded = pack_e2sm(action);
  // The node encodes the labels as the asn1tools codec of the SDK does.
  EXPECT_EQ(to_hex(encoded), sdk_style1_action);

  ASSERT_EQ(subscribe_e2(11, trigger, encoded).type().value, e2ap_pdu_c::types_opts::successful_outcome);
  auto dapp = subscribe_e3(trigger, encoded);
  ASSERT_NE(dapp.subscription, nullptr) << dapp.detail;
  EXPECT_EQ(core->stats().nof_streams, 1U);
  // The stream arms the PDCP seams for its life.
  EXPECT_TRUE(seams::armed(seams::seam_id::pdcp_dl));

  collecting_e3_sink sink;
  for (unsigned period = 0; period != 2; ++period) {
    traffic();
    tick(20);
    dapp.subscription->drain(sink);
  }
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  ASSERT_EQ(sink.payloads.size(), 2U);
  for (unsigned period = 0; period != 2; ++period) {
    SCOPED_TRACE(fmt::format("report {}", period));
    const ric_ind_s&     indication = client.tx_pdus[period].pdu.init_msg().value.ric_ind();
    std::vector<uint8_t> header;
    std::vector<uint8_t> message;
    ASSERT_TRUE(unpack_octet_pair(header, message, sink.payloads[period]));
    EXPECT_EQ(header, to_octets(indication->ric_ind_hdr));
    EXPECT_EQ(message, to_octets(indication->ric_ind_msg));
    // The octets that the E2 compliance suite of the SDK decodes with asn1tools.
    EXPECT_EQ(to_hex(message), node_style1_message);

    const e2sm_kpm_ind_msg_s decoded = decode_message(message);
    const auto&              format  = decoded.ind_msg_formats.ind_msg_format1();
    ASSERT_EQ(format.meas_data.size(), 1U);
    const auto& records = format.meas_data[0].meas_record;
    ASSERT_EQ(records.size(), 6U);
    EXPECT_EQ(int_of(records[0]), 1200 * 4);
    EXPECT_EQ(int_of(records[1]), 1200 * 2);
    EXPECT_EQ(int_of(records[2]), 1200 * 5);
    EXPECT_EQ(real_of(records[3]), 80.0);
    EXPECT_EQ(int_of(records[4]), 0);
    EXPECT_EQ(int_of(records[5]), 98 * 4);
    // The labels of the items are those of the action definition.
    ASSERT_EQ(format.meas_info_list.size(), 3U);
    EXPECT_EQ(format.meas_info_list[0].label_info_list.size(), 3U);
    EXPECT_EQ(format.meas_info_list[0].label_info_list[1].meas_label.slice_id.sst.to_number(), urllc.sst);
  }

  // The definition advertises the distribution with its bins.
  e2sm_kpm_ra_nfunction_description_s description;
  auto                                definition = byte_buffer::create(core->definition().encoded).value();
  asn1::cbit_ref                      bref(definition);
  ASSERT_EQ(asn1::unpack(description, bref), asn1::OCUDUASN_SUCCESS);
  bool found = false;
  for (const auto& item : description.ric_report_style_list[0].meas_info_action_list) {
    if (item.meas_name.to_string() == "DRB.PdcpSduDelayDlDist") {
      found = true;
      ASSERT_TRUE(item.bin_range_def.is_present());
      ASSERT_EQ(item.bin_range_def->bin_range_list_x.size(), seams::nof_l2_delay_buckets);
      EXPECT_EQ(item.bin_range_def->bin_range_list_x[4].start_value.value_int(), 1000);
      EXPECT_EQ(item.bin_range_def->bin_range_list_x[4].end_value.value_int(), 2000);
    }
  }
  EXPECT_TRUE(found);

  dapp.subscription.reset();
  // The E2 subscription keeps the stream.
  EXPECT_TRUE(seams::armed(seams::seam_id::pdcp_dl));
}

// UE-level styles with labels: style 5 holds one record per label for each UE, style 3 selects the UEs of an S-NSSAI
// condition and reports the sub-counter of its label condition, style 4 selects the UEs of a 5QI condition.
TEST_F(e2sm_kpm_labels_core_test, labelled_ue_reports_hold_one_record_per_label_for_each_ue)
{
  const std::vector<uint8_t> trigger = trigger_of(20);

  // Style 5: UEs 3 and 4, an RLC and a PDCP measurement with two labels each.
  e2sm_kpm_action_definition_s style5;
  style5.ric_style_type = 5;
  auto& format5         = style5.action_definition_formats.set_action_definition_format5();
  format5.matching_ue_id_list.resize(2);
  format5.matching_ue_id_list[0].ue_id = ue(3);
  format5.matching_ue_id_list[1].ue_id = ue(4);
  format5.sub_info.granul_period       = 100;
  meas_info_item_s volume;
  volume.meas_type.set_meas_name().from_string("DRB.RlcSduTransmittedVolumeDL");
  volume.label_info_list = labels_of({five_qi_label(7), five_qi_label(9)});
  format5.sub_info.meas_info_list.push_back(volume);
  meas_info_item_s pdcp;
  pdcp.meas_type.set_meas_name().from_string("DRB.PdcpSduVolumeUL");
  pdcp.label_info_list = labels_of({slice_label(embb), slice_label(urllc)});
  format5.sub_info.meas_info_list.push_back(pdcp);
  ASSERT_EQ(subscribe_e2(21, trigger, pack_e2sm(style5)).type().value, e2ap_pdu_c::types_opts::successful_outcome);

  // Style 4: the UEs with a DRB of 5QI 9, with the DL PDCP volume of eMBB.
  e2sm_kpm_action_definition_s style4;
  style4.ric_style_type = 4;
  auto& format4         = style4.action_definition_formats.set_action_definition_format4();
  format4.matching_ue_cond_list.resize(1);
  format4.matching_ue_cond_list[0].test_cond_info = five_qi_condition(test_cond_expression_opts::equal, 9);
  format4.sub_info.granul_period                  = 100;
  meas_info_item_s embb_volume;
  embb_volume.meas_type.set_meas_name().from_string("DRB.PdcpSduVolumeDL");
  embb_volume.label_info_list = labels_of({slice_label(embb)});
  format4.sub_info.meas_info_list.push_back(embb_volume);
  // The asn1tools codec of the SDK encodes the same action to the same octets.
  EXPECT_EQ(to_hex(pack_e2sm(style4)), sdk_style4_action);
  ASSERT_EQ(subscribe_e2(22, trigger, from_hex(sdk_style4_action)).type().value,
            e2ap_pdu_c::types_opts::successful_outcome);

  // Style 3: the UEs of S-NSSAI (1, 1), with the DL RLC volume of their 5QI 7 DRBs.
  e2sm_kpm_action_definition_s style3;
  style3.ric_style_type = 3;
  auto& format3         = style3.action_definition_formats.set_action_definition_format3();
  format3.granul_period = 100;
  format3.meas_cond_list.resize(1);
  format3.meas_cond_list[0].meas_type.set_meas_name().from_string("DRB.RlcSduTransmittedVolumeDL");
  format3.meas_cond_list[0].matching_cond.resize(2);
  format3.meas_cond_list[0].matching_cond[0].matching_cond_choice.set_test_cond_info() = snssai_condition({1, 0, 0, 1});
  format3.meas_cond_list[0].matching_cond[1].matching_cond_choice.set_meas_label()     = five_qi_label(7);
  EXPECT_EQ(to_hex(pack_e2sm(style3)), sdk_style3_action);
  ASSERT_EQ(subscribe_e2(23, trigger, from_hex(sdk_style3_action)).type().value,
            e2ap_pdu_c::types_opts::successful_outcome);

  traffic();
  tick(20);
  ASSERT_EQ(client.tx_pdus.size(), 3U);
  std::map<uint32_t, e2sm_kpm_ind_msg_s> by_requestor;
  for (const e2_message& msg : client.tx_pdus) {
    const ric_ind_s& indication                               = msg.pdu.init_msg().value.ric_ind();
    by_requestor[indication->ric_request_id.ric_requestor_id] = decode_message(to_octets(indication->ric_ind_msg));
  }

  {
    SCOPED_TRACE("style 5");
    const auto& reports = by_requestor.at(21).ind_msg_formats.ind_msg_format3().ue_meas_report_list;
    ASSERT_EQ(reports.size(), 2U);
    const auto& ue3 = reports[0].meas_report.meas_data[0].meas_record;
    const auto& ue4 = reports[1].meas_report.meas_data[0].meas_record;
    ASSERT_EQ(ue3.size(), 4U);
    ASSERT_EQ(ue4.size(), 4U);
    EXPECT_EQ(int_of(ue3[0]), 160);
    EXPECT_EQ(int_of(ue3[1]), 80);
    // 200 kbit of UL PDCP SDUs per unit of scale.
    EXPECT_EQ(int_of(ue3[2]), 200);
    EXPECT_EQ(int_of(ue3[3]), 400);
    EXPECT_EQ(int_of(ue4[0]), 240);
    EXPECT_EQ(int_of(ue4[1]), 0);
    EXPECT_EQ(int_of(ue4[2]), 600);
    EXPECT_EQ(int_of(ue4[3]), 0);
  }
  {
    SCOPED_TRACE("style 4");
    const auto& reports = by_requestor.at(22).ind_msg_formats.ind_msg_format3().ue_meas_report_list;
    ASSERT_EQ(reports.size(), 1U);
    EXPECT_EQ(reports[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 3U);
    EXPECT_EQ(int_of(reports[0].meas_report.meas_data[0].meas_record[0]), 1200);
  }
  {
    SCOPED_TRACE("style 3");
    const auto& format2 = by_requestor.at(23).ind_msg_formats.ind_msg_format2();
    ASSERT_EQ(format2.meas_cond_ue_id_list.size(), 1U);
    ASSERT_EQ(format2.meas_cond_ue_id_list[0].matching_ue_id_list.size(), 2U);
    const auto& records = format2.meas_data[0].meas_record;
    ASSERT_EQ(records.size(), 2U);
    EXPECT_EQ(int_of(records[0]), 160);
    EXPECT_EQ(int_of(records[1]), 240);
  }
}

// A subscription that names a label, a level or a test condition that the node does not serve is refused with the
// cause action-not-supported, over E2 and over E3.
TEST_F(e2sm_kpm_labels_core_test, a_label_that_is_not_served_is_refused)
{
  const std::vector<uint8_t> trigger = trigger_of(20);
  auto                       refused = [&](const e2sm_kpm_action_definition_s& action) {
    const std::vector<uint8_t> encoded = pack_e2sm(action);
    const e2ap_pdu_c           outcome = subscribe_e2(31, trigger, encoded);
    EXPECT_EQ(outcome.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
    if (outcome.type().value == e2ap_pdu_c::types_opts::unsuccessful_outcome) {
      const auto& failure = outcome.unsuccessful_outcome().value.ric_sub_fail();
      EXPECT_EQ(failure->cause.type().value, cause_c::types_opts::ric_request);
      EXPECT_EQ(failure->cause.ric_request().value, cause_ric_request_e::action_not_supported);
    }
    auto dapp = subscribe_e3(trigger, encoded);
    EXPECT_EQ(dapp.subscription, nullptr);
  };

  e2sm_kpm_action_definition_s action;
  action.ric_style_type = 1;
  auto& format1         = action.action_definition_formats.set_action_definition_format1();
  format1.granul_period = 100;
  meas_info_item_s item;
  item.meas_type.set_meas_name().from_string("DRB.PdcpSduVolumeDL");
  meas_label_s qfi{};
  qfi.qfi_present      = true;
  qfi.qfi              = 1;
  item.label_info_list = labels_of({slice_label(embb), qfi});
  format1.meas_info_list.push_back(item);
  refused(action);

  // A label that the catalogue does not list for the measurement.
  format1.meas_info_list[0].meas_type.set_meas_name().from_string("RRU.PrbAvailDl");
  format1.meas_info_list[0].label_info_list = labels_of({slice_label(embb)});
  refused(action);

  // Two label conditions for one measurement of style 3.
  e2sm_kpm_action_definition_s style3;
  style3.ric_style_type = 3;
  auto& format3         = style3.action_definition_formats.set_action_definition_format3();
  format3.granul_period = 100;
  format3.meas_cond_list.resize(1);
  format3.meas_cond_list[0].meas_type.set_meas_name().from_string("DRB.UEThpDl");
  format3.meas_cond_list[0].matching_cond.resize(2);
  format3.meas_cond_list[0].matching_cond[0].matching_cond_choice.set_meas_label() = five_qi_label(7);
  format3.meas_cond_list[0].matching_cond[1].matching_cond_choice.set_meas_label() = five_qi_label(9);
  refused(style3);

  // A test condition that the DU does not evaluate.
  e2sm_kpm_action_definition_s style4;
  style4.ric_style_type = 4;
  auto& format4         = style4.action_definition_formats.set_action_definition_format4();
  format4.matching_ue_cond_list.resize(1);
  format4.matching_ue_cond_list[0].test_cond_info.test_type.set_qci()        = test_cond_type_c::qci_opts::true_value;
  format4.matching_ue_cond_list[0].test_cond_info.test_expr_present          = true;
  format4.matching_ue_cond_list[0].test_cond_info.test_expr                  = test_cond_expression_opts::equal;
  format4.matching_ue_cond_list[0].test_cond_info.test_value_present         = true;
  format4.matching_ue_cond_list[0].test_cond_info.test_value.set_value_int() = 9;
  format4.sub_info.granul_period                                             = 100;
  meas_info_item_s ue_item;
  ue_item.meas_type.set_meas_name().from_string("DRB.UEThpDl");
  ue_item.label_info_list = labels_of({no_label()});
  format4.sub_info.meas_info_list.push_back(ue_item);
  refused(style4);
  EXPECT_EQ(core->stats().nof_streams, 0U);
}

/// Returns the measurements of the REPORT styles of an encoded E2SM-KPM RAN Function Definition, with whether each
/// states its bins.
static std::vector<std::pair<std::string, bool>> measurements_of(const std::vector<uint8_t>& definition)
{
  e2sm_kpm_ra_nfunction_description_s description;
  byte_buffer                         buffer = byte_buffer::create(definition).value();
  asn1::cbit_ref                      bref(buffer);
  EXPECT_EQ(asn1::unpack(description, bref), asn1::OCUDUASN_SUCCESS);
  std::vector<std::pair<std::string, bool>> out;
  for (const auto& style : description.ric_report_style_list) {
    for (const auto& item : style.meas_info_action_list) {
      out.emplace_back(item.meas_name.to_string(), item.bin_range_def.is_present());
    }
  }
  return out;
}

// F-2, e2.e2sm_kpm_advertise_bin_ranges: false leaves the bins of the distributions out of the definition that the
// module announces, and nothing else; a RIC still subscribes to a distribution by its bin labels. True announces the
// definition of the core.
TEST_F(e2sm_kpm_labels_core_test, without_advertised_bins_a_distribution_is_still_served_by_its_bin_labels)
{
  const std::vector<std::pair<std::string, bool>> full = measurements_of(core->definition().encoded);
  ASSERT_TRUE(std::any_of(full.begin(), full.end(), [](const auto& item) { return item.second; }));

  e2ap_config with_bins;
  ASSERT_TRUE(with_bins.e2sm_kpm_advertise_bin_ranges);
  e2sm_module announced =
      create_e2sm_kpm_core_module(with_bins, core, task_worker, ocudulog::fetch_basic_logger("TEST"));
  const auto with_octets = announced.e2sm_packer->pack_ran_function_description();
  EXPECT_EQ(std::vector<uint8_t>(with_octets.begin(), with_octets.end()), core->definition().encoded);

  e2ap_config without_bins;
  without_bins.e2sm_kpm_advertise_bin_ranges = false;
  e2sm_module module =
      create_e2sm_kpm_core_module(without_bins, core, task_worker, ocudulog::fetch_basic_logger("TEST"));
  const auto                                      octets = module.e2sm_packer->pack_ran_function_description();
  const std::vector<std::pair<std::string, bool>> stripped =
      measurements_of(std::vector<uint8_t>(octets.begin(), octets.end()));
  ASSERT_EQ(stripped.size(), full.size());
  for (unsigned i = 0; i != full.size(); ++i) {
    EXPECT_EQ(stripped[i].first, full[i].first);
    EXPECT_FALSE(stripped[i].second) << stripped[i].first;
  }
  EXPECT_EQ(module.e2sm_packer->get_ran_function_revision(), core->definition().revision);
  // A definition that does not decode has nothing to strip.
  EXPECT_TRUE(e2sm_kpm_definition_without_bin_ranges(std::vector<uint8_t>{0xff, 0xff}).empty());

  // The distribution, by its bin labels, alone and with a slice.
  e2sm_kpm_action_definition_s action;
  action.ric_style_type = 1;
  auto& format1         = action.action_definition_formats.set_action_definition_format1();
  format1.granul_period = 100;
  meas_info_item_s dist;
  dist.meas_type.set_meas_name().from_string("DRB.PdcpSduDelayDlDist");
  dist.label_info_list = labels_of({bin_label(4), bin_label(5, slice_label(embb))});
  format1.meas_info_list.push_back(dist);
  ric_action_to_be_setup_item_s item;
  item.ric_action_id         = 1;
  item.ric_action_type       = ric_action_type_e::report;
  item.ric_action_definition = byte_buffer::create(pack_e2sm(action)).value();
  EXPECT_TRUE(module.e2sm_iface->action_supported(item, byte_buffer::create(trigger_of(20)).value()));
}
