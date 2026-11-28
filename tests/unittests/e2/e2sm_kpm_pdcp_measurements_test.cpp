// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/instrumentation/seams/seam.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace asn1::e2sm;

namespace {

/// DU KPM provider of a gNB that runs the CU-UP in its process. The seams are drained by hand.
class e2sm_kpm_pdcp_measurements_test : public ::testing::Test
{
protected:
  e2sm_kpm_pdcp_measurements_test()
  {
    provider.add_pdcp_source(std::make_unique<e2sm_kpm_l2_aggregator>(worker));
    label_info_item_s label           = {};
    label.meas_label.no_label_present = true;
    label.meas_label.no_label         = meas_label_s::no_label_e_::true_value;
    labels.push_back(label);
  }

  static ue_id_c ue(uint64_t gnb_cu_ue_f1ap_id)
  {
    ue_id_c        id;
    ue_id_gnb_du_s du{};
    du.gnb_cu_ue_f1ap_id  = gnb_cu_ue_f1ap_id;
    id.set_gnb_du_ue_id() = du;
    return id;
  }

  /// Reports a DRB as the CU-UP and as the DU do.
  static void set_up_drb(uint32_t cu_up_ue_index, uint16_t du_ue_index, uint8_t drb_id, uint32_t ul_teid)
  {
    seams::bearer_identity_record r{};
    r.source      = seams::bearer_identity_record::source_cu_up;
    r.event       = seams::bearer_identity_record::event_setup;
    r.ue_index    = cu_up_ue_index;
    r.drb_id      = drb_id;
    r.lcid        = seams::bearer_identity_record::no_lcid;
    r.f1u_ul_teid = ul_teid;
    seams::emit(r);
    r.source   = seams::bearer_identity_record::source_du;
    r.ue_index = du_ue_index;
    r.lcid     = drb_id + 3;
    seams::emit(r);
  }

  static void pdcp_window(uint32_t cu_up_ue_index, uint8_t drb_id, uint32_t scale)
  {
    seams::pdcp_dl_record dl{};
    dl.ue_index         = cu_up_ue_index;
    dl.rb_id            = drb_id;
    dl.rb_type          = seams::l2_rb_drb;
    dl.nof_sdus         = 100 * scale;
    dl.sdu_bytes        = 150000 * scale;
    dl.nof_dropped_sdus = 2 * scale;
    dl.nof_pdus         = 98 * scale;
    // 1.5 ms per SDU.
    dl.delay_sum_ns = 98ULL * scale * 1500000;
    seams::emit(dl);
    seams::pdcp_ul_record ul{};
    ul.ue_index      = cu_up_ue_index;
    ul.rb_id         = drb_id;
    ul.rb_type       = seams::l2_rb_drb;
    ul.nof_pdus      = 99 * scale;
    ul.nof_sdus      = 99 * scale;
    ul.sdu_bytes     = 25000 * scale;
    ul.nof_lost_pdus = 1 * scale;
    seams::emit(ul);
  }

  std::vector<meas_record_item_c> measure(const char* name, const std::vector<ue_id_c>& ues)
  {
    meas_type_c type;
    type.set_meas_name().from_string(name);
    std::vector<meas_record_item_c> items;
    EXPECT_TRUE(provider.get_meas_data(type, labels, ues, std::nullopt, items));
    return items;
  }

  std::shared_ptr<seams::seam_drain_worker> worker = std::make_shared<seams::seam_drain_worker>();
  dummy_f1ap_ue_id_translator               translator;
  e2sm_kpm_du_meas_provider_impl            provider{translator};
  label_info_list_l                         labels;
  const std::vector<std::string>            names = {"DRB.PdcpSduDelayDl",
                                                     "DRB.PdcpSduVolumeDL",
                                                     "DRB.PdcpSduVolumeUL",
                                                     "DRB.PdcpPacketDropRateDl",
                                                     "DRB.PacketLossRateUl"};
};

} // namespace

// The measurements are offered at the node and at the UE level.
TEST_F(e2sm_kpm_pdcp_measurements_test, the_pdcp_measurements_are_offered_at_both_levels)
{
  for (const auto level : {E2_NODE_LEVEL, UE_LEVEL}) {
    const std::vector<std::string> offered = provider.get_supported_metric_names(level);
    for (const std::string& name : names) {
      EXPECT_NE(std::find(offered.begin(), offered.end(), name), offered.end()) << name;
    }
  }
  // A provider without the PDCP source does not offer them.
  e2sm_kpm_du_meas_provider_impl plain{translator};
  const std::vector<std::string> offered = plain.get_supported_metric_names(UE_LEVEL);
  EXPECT_EQ(std::find(offered.begin(), offered.end(), "DRB.PdcpSduDelayDl"), offered.end());
}

// A report holds what the PDCP entities of the DRBs of each UE did since the previous report, and the node level holds
// every DRB.
TEST_F(e2sm_kpm_pdcp_measurements_test, a_ue_report_holds_the_pdcp_measurements_of_its_drbs)
{
  set_up_drb(70, 3, 1, 100);
  set_up_drb(70, 3, 2, 101);
  ASSERT_TRUE(provider.start_stream(1, UE_LEVEL, names));
  worker->run_once();

  // Two DRBs of UE 3 and a DRB that no UE of the DU carries.
  pdcp_window(70, 1, 1);
  pdcp_window(70, 2, 1);
  pdcp_window(71, 1, 1);
  worker->run_once();

  provider.begin_collection(1);
  const std::vector<ue_id_c> ues   = {ue(3), ue(5)};
  auto                       delay = measure("DRB.PdcpSduDelayDl", ues);
  ASSERT_EQ(delay.size(), 2U);
  ASSERT_EQ(delay[0].type().value, meas_record_item_c::types::real);
  EXPECT_DOUBLE_EQ(delay[0].real().value, 15.0);
  // A UE without PDCP records has no value.
  EXPECT_EQ(delay[1].type().value, meas_record_item_c::types::no_value);

  auto volume_dl = measure("DRB.PdcpSduVolumeDL", ues);
  EXPECT_EQ(volume_dl[0].integer(), 2U * 150000 * 8 / 1000);
  auto volume_ul = measure("DRB.PdcpSduVolumeUL", ues);
  EXPECT_EQ(volume_ul[0].integer(), 2U * 25000 * 8 / 1000);
  auto drop = measure("DRB.PdcpPacketDropRateDl", ues);
  EXPECT_EQ(drop[0].integer(), 20000U);
  auto loss = measure("DRB.PacketLossRateUl", ues);
  EXPECT_EQ(loss[0].integer(), 10000U);

  // The node level counts the DRB without a UE as well.
  auto node_volume = measure("DRB.PdcpSduVolumeDL", {});
  ASSERT_EQ(node_volume.size(), 1U);
  EXPECT_EQ(node_volume[0].integer(), 3U * 150000 * 8 / 1000);
  provider.end_collection(1);

  // The next report covers the windows since the previous one.
  pdcp_window(70, 1, 2);
  worker->run_once();
  provider.begin_collection(1);
  volume_dl = measure("DRB.PdcpSduVolumeDL", ues);
  EXPECT_EQ(volume_dl[0].integer(), 2U * 150000 * 8 / 1000);
  delay = measure("DRB.PdcpSduDelayDl", ues);
  EXPECT_DOUBLE_EQ(delay[0].real().value, 15.0);
  provider.end_collection(1);

  // A report without activity has no delay and no volume.
  provider.begin_collection(1);
  delay = measure("DRB.PdcpSduDelayDl", ues);
  EXPECT_EQ(delay[0].type().value, meas_record_item_c::types::no_value);
  volume_dl = measure("DRB.PdcpSduVolumeDL", ues);
  EXPECT_EQ(volume_dl[0].integer(), 0U);
  provider.end_collection(1);

  // The PDCP seams are armed while a stream measures them, and bearer.identity for the life of the source.
  EXPECT_TRUE(seams::armed(seams::seam_id::pdcp_dl));
  provider.stop_stream(1);
  EXPECT_FALSE(seams::armed(seams::seam_id::pdcp_dl));
  EXPECT_TRUE(seams::armed(seams::seam_id::bearer_identity));
}
