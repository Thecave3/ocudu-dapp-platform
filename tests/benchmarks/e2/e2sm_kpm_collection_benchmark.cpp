// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Cost of one E2SM-KPM report of a DU, collection and encoding, with and without measurement labels, and cost
/// of the PDCP summaries that the drain worker of the seams hands to the KPM source. Then the report of a CU-CP with
/// every counter that it serves, and the cost of one metrics report of the CU-CP to the provider.
///
/// The DU runs the CU-UP in its process and has a number of UEs with two DRBs each: one of eMBB with 5QI 9 and one
/// of URLLC with 5QI 7. Every DRB has RLC metrics and PDCP windows.

#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_cu_meas_provider_impl.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_impl.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/support/benchmark_utils.h"
#include <getopt.h>

using namespace ocudu;
using namespace asn1::e2sm;

namespace {

unsigned nof_repetitions = 2000;
unsigned nof_ues         = 64;

void usage(const char* prog)
{
  fmt::print("Usage: {} [-R repetitions] [-U UEs]\n", prog);
}

void parse_args(int argc, char** argv)
{
  int opt;
  while ((opt = ::getopt(argc, argv, "R:U:h")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtol(optarg, nullptr, 10);
        break;
      case 'U':
        nof_ues = std::strtol(optarg, nullptr, 10);
        break;
      default:
        usage(argv[0]);
        std::exit(0);
    }
  }
}

meas_label_s no_label()
{
  meas_label_s label;
  label.no_label_present = true;
  label.no_label         = meas_label_s::no_label_opts::true_value;
  return label;
}

meas_label_s slice_label(uint8_t sst, std::optional<uint32_t> sd)
{
  meas_label_s label;
  label.slice_id_present = true;
  label.slice_id.sst.from_number(sst);
  if (sd.has_value()) {
    label.slice_id.sd_present = true;
    label.slice_id.sd.from_number(*sd);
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

const std::vector<std::string> drb_measurements = {"DRB.PdcpSduDelayDl",
                                                   "DRB.PdcpSduVolumeDL",
                                                   "DRB.PdcpSduVolumeUL",
                                                   "DRB.PdcpPacketDropRateDl",
                                                   "DRB.PacketLossRateUl",
                                                   "DRB.UEThpDl",
                                                   "DRB.UEThpUl",
                                                   "DRB.RlcSduTransmittedVolumeDL",
                                                   "DRB.RlcSduTransmittedVolumeUL",
                                                   "DRB.RlcPacketDropRateDl",
                                                   "DRB.RlcSduDelayDl",
                                                   "DRB.RlcDelayUl"};

meas_info_list_l meas_info_list(const std::vector<meas_label_s>& labels)
{
  meas_info_list_l list;
  for (const std::string& name : drb_measurements) {
    meas_info_item_s item;
    item.meas_type.set_meas_name().from_string(name);
    for (const meas_label_s& label : labels) {
      label_info_item_s info;
      info.meas_label = label;
      item.label_info_list.push_back(info);
    }
    list.push_back(item);
  }
  return list;
}

byte_buffer style1(const std::vector<meas_label_s>& labels)
{
  e2sm_kpm_action_definition_s action;
  action.ric_style_type  = 1;
  auto& format1          = action.action_definition_formats.set_action_definition_format1();
  format1.granul_period  = 100;
  format1.meas_info_list = meas_info_list(labels);
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  report_fatal_error_if_not(asn1::pack(bref, action) == asn1::OCUDUASN_SUCCESS, "pack");
  return buffer;
}

byte_buffer style5(const std::vector<meas_label_s>& labels)
{
  e2sm_kpm_action_definition_s action;
  action.ric_style_type = 5;
  auto& format5         = action.action_definition_formats.set_action_definition_format5();
  for (unsigned ue = 0; ue != nof_ues; ++ue) {
    matching_ue_id_per_sub_item_s item;
    ue_id_gnb_du_s                du{};
    du.gnb_cu_ue_f1ap_id          = ue;
    item.ue_id.set_gnb_du_ue_id() = du;
    format5.matching_ue_id_list.push_back(item);
  }
  format5.sub_info.granul_period  = 100;
  format5.sub_info.meas_info_list = meas_info_list(labels);
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  report_fatal_error_if_not(asn1::pack(bref, action) == asn1::OCUDUASN_SUCCESS, "pack");
  return buffer;
}

/// PDCP summaries of one window of every DRB.
void pdcp_windows()
{
  for (unsigned ue = 0; ue != nof_ues; ++ue) {
    for (uint8_t drb = 1; drb <= 2; ++drb) {
      seams::pdcp_dl_record dl{};
      dl.ue_index      = 100 + ue;
      dl.rb_id         = drb;
      dl.rb_type       = seams::l2_rb_drb;
      dl.nof_sdus      = 100;
      dl.sdu_bytes     = 150000;
      dl.nof_pdus      = 100;
      dl.delay_sum_ns  = 100ULL * 1500000;
      dl.delay_hist[4] = 100;
      seams::emit(dl);
      seams::pdcp_ul_record ul{};
      ul.ue_index  = 100 + ue;
      ul.rb_id     = drb;
      ul.rb_type   = seams::l2_rb_drb;
      ul.nof_pdus  = 50;
      ul.nof_sdus  = 50;
      ul.sdu_bytes = 25000;
      seams::emit(ul);
    }
  }
}

} // namespace

int main(int argc, char** argv)
{
  parse_args(argc, argv);
  ocudulog::fetch_basic_logger("E2SM-KPM").set_level(ocudulog::basic_levels::warning);

  auto                           worker = std::make_shared<seams::seam_drain_worker>();
  dummy_f1ap_ue_id_translator    translator;
  e2sm_kpm_du_meas_provider_impl provider(translator, 1);
  provider.add_pdcp_source(std::make_unique<e2sm_kpm_l2_aggregator>(worker));
  provider.set_plmn(plmn_identity::test_value().to_bcd());

  // Two DRBs per UE, stated by the CU-UP and by the DU.
  uint32_t teid = 1;
  for (unsigned ue = 0; ue != nof_ues; ++ue) {
    for (uint8_t drb = 1; drb <= 2; ++drb) {
      seams::bearer_identity_record r{};
      r.source      = seams::bearer_identity_record::source_cu_up;
      r.event       = seams::bearer_identity_record::event_setup;
      r.ue_index    = 100 + ue;
      r.drb_id      = drb;
      r.f1u_ul_teid = teid++;
      r.five_qi     = drb == 1 ? 9 : 7;
      r.sst         = drb;
      r.sd          = drb == 1 ? 1 : seams::bearer_identity_record::no_sd;
      seams::emit(r);
      r.source   = seams::bearer_identity_record::source_du;
      r.ue_index = ue;
      seams::emit(r);

      rlc_metrics m{};
      m.ue_index                                = to_du_ue_index(ue);
      m.rb_id                                   = rb_id_t(uint_to_drb_id(drb));
      m.metrics_period                          = std::chrono::milliseconds(1000);
      m.tx.tx_high.num_sdus                     = 10;
      m.tx.tx_high.num_sdu_bytes                = 10000;
      m.tx.tx_low.num_pdu_bytes_no_segmentation = 10000;
      m.tx.tx_low.mode_specific                 = rlc_am_tx_metrics_lower{};
      m.tx.tx_low.num_of_pulled_sdus            = 10;
      m.tx.tx_low.sum_sdu_latency_us            = 10000;
      m.rx.mode_specific                        = rlc_am_rx_metrics{};
      m.rx.num_pdu_bytes                        = 5000;
      m.rx.num_sdu_bytes                        = 5000;
      m.rx.num_sdus                             = 5;
      m.rx.sdu_latency_us                       = 10000;
      provider.report_metrics(m);
    }
  }
  worker->run_once();
  report_fatal_error_if_not(provider.start_stream(1, E2_NODE_LEVEL, drb_measurements), "stream");
  pdcp_windows();
  worker->run_once();

  e2sm_kpm_asn1_packer packer(provider);
  e2sm_kpm_impl        kpm(ocudulog::fetch_basic_logger("E2SM-KPM"), packer, provider);

  benchmarker                                            bm("E2SM-KPM report of a DU", nof_repetitions);
  const std::vector<std::pair<std::string, byte_buffer>> actions = {
      {"style 1, 12 DRB measurements, noLabel", style1({no_label()})},
      {"style 1, 12 DRB measurements, 3 labels each",
       style1({slice_label(1, 1), slice_label(2, {}), five_qi_label(9)})},
      {fmt::format("style 5, {} UEs, 12 DRB measurements, noLabel", nof_ues), style5({no_label()})},
      {fmt::format("style 5, {} UEs, 12 DRB measurements, 2 labels each", nof_ues),
       style5({slice_label(1, 1), five_qi_label(7)})}};
  for (const auto& [description, action] : actions) {
    auto collector = kpm.get_e2sm_report_service(action);
    report_fatal_error_if_not(collector != nullptr, "collector");
    size_t nof_octets = 0;
    bm.new_measure(
        description,
        1,
        [&]() {
          provider.begin_collection(1);
          collector->collect_measurements();
          provider.end_collection(1);
          report_fatal_error_if_not(collector->is_ind_msg_ready(), "report");
          byte_buffer message = collector->get_indication_message();
          nof_octets          = message.length();
        },
        [&]() {
          // Every report period has PDCP traffic on every DRB, out of the measured time.
          pdcp_windows();
          worker->run_once();
        });
    fmt::print("{}: {} octets\n", description, nof_octets);
  }

  // The drain worker hands every PDCP summary to the source: per summary, with the classes of the DRBs.
  const unsigned nof_records = 4 * nof_ues;
  bm.new_measure(fmt::format("drain of {} PDCP summaries", nof_records), nof_records, [&]() {
    pdcp_windows();
    worker->run_once();
  });

  // CU-CP: four DUs and two AMFs with four S-NSSAIs each; every counter of the CU-CP moves in every metrics report.
  e2sm_kpm_cu_cp_meas_provider_impl cu_cp;
  cu_cp_metrics_report              cu_cp_report;
  cu_cp_report.dus.resize(4);
  for (unsigned du = 0; du != cu_cp_report.dus.size(); ++du) {
    cu_cp_report.dus[du].id = int_to_gnb_du_id(du + 1);
  }
  cu_cp_report.ngaps.resize(2);
  for (unsigned amf = 0; amf != cu_cp_report.ngaps.size(); ++amf) {
    cu_cp_report.ngaps[amf].amf_name = fmt::format("amf{}", amf);
    for (uint8_t sst = 1; sst != 5; ++sst) {
      cu_cp_report.ngaps[amf].metrics.pdu_session_metrics[s_nssai_t{slice_service_type{sst}, {}}] = {};
    }
  }
  const auto advance_cu_cp = [&cu_cp_report]() {
    for (auto& du : cu_cp_report.dus) {
      du.rrc_metrics.attempted_rrc_connection_establishments.increase(establishment_cause_t::mo_data);
      du.rrc_metrics.attempted_rrc_connection_resumes.increase(resume_cause_t::mo_data);
      ++du.rrc_metrics.attempted_rrc_connection_reestablishments;
    }
    for (auto& amf : cu_cp_report.ngaps) {
      for (auto& [snssai, sessions] : amf.metrics.pdu_session_metrics) {
        ++sessions.nof_pdu_sessions_requested_to_setup;
      }
      ++amf.metrics.nof_cn_initiated_paging_requests;
    }
    ++cu_cp_report.mobility.nof_handover_executions_requested;
  };
  advance_cu_cp();
  cu_cp.report_metrics(cu_cp_report);
  const std::vector<std::string> cu_cp_names = cu_cp.get_supported_metric_names(E2_NODE_LEVEL);
  report_fatal_error_if_not(cu_cp.start_stream(2, E2_NODE_LEVEL, cu_cp_names), "CU-CP stream");
  e2sm_kpm_action_definition_s cu_cp_action;
  cu_cp_action.ric_style_type = 1;
  auto& cu_cp_format          = cu_cp_action.action_definition_formats.set_action_definition_format1();
  cu_cp_format.granul_period  = 100;
  for (const std::string& name : cu_cp_names) {
    meas_info_item_s item;
    item.meas_type.set_meas_name().from_string(name);
    label_info_item_s label;
    label.meas_label = no_label();
    item.label_info_list.push_back(label);
    if (name == "SM.PDUSessionSetupReq" or name == "SM.PDUSessionSetupSucc") {
      for (uint8_t sst = 1; sst != 5; ++sst) {
        label.meas_label = slice_label(sst, {});
        item.label_info_list.push_back(label);
      }
    }
    cu_cp_format.meas_info_list.push_back(item);
  }
  byte_buffer   cu_cp_octets;
  asn1::bit_ref cu_cp_bref(cu_cp_octets);
  report_fatal_error_if_not(asn1::pack(cu_cp_bref, cu_cp_action) == asn1::OCUDUASN_SUCCESS, "pack");
  e2sm_kpm_asn1_packer cu_cp_packer(cu_cp);
  e2sm_kpm_impl        cu_cp_kpm(ocudulog::fetch_basic_logger("E2SM-KPM"), cu_cp_packer, cu_cp);
  auto                 cu_cp_collector = cu_cp_kpm.get_e2sm_report_service(cu_cp_octets);
  report_fatal_error_if_not(cu_cp_collector != nullptr, "CU-CP collector");
  size_t     cu_cp_message_octets = 0;
  const auto cu_cp_description    = fmt::format("CU-CP style 1, {} measurements, 8 S-NSSAI labels", cu_cp_names.size());
  bm.new_measure(
      cu_cp_description,
      1,
      [&]() {
        cu_cp.begin_collection(2);
        cu_cp_collector->collect_measurements();
        cu_cp.end_collection(2);
        report_fatal_error_if_not(cu_cp_collector->is_ind_msg_ready(), "CU-CP report");
        cu_cp_message_octets = cu_cp_collector->get_indication_message().length();
      },
      [&]() {
        advance_cu_cp();
        cu_cp.report_metrics(cu_cp_report);
      });
  fmt::print("{}: {} octets\n", cu_cp_description, cu_cp_message_octets);
  // The metrics executor hands every report of the CU-CP to the provider, which adds its increments.
  bm.new_measure("CU-CP metrics report to the provider, 4 DUs, 2 AMFs", 1, [&]() {
    advance_cu_cp();
    cu_cp.report_metrics(cu_cp_report);
  });
  cu_cp.stop_stream(2);

  bm.print_percentiles_time("microseconds", 1e-3);
  provider.stop_stream(1);
  return 0;
}
