// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Benchmark of the FAPI fastpath translators that host the FAPI seams.
///
/// One repetition is the translator work of one slot. The MAC side translates the downlink scheduler results, the
/// downlink data and the uplink scheduler results of a slot into the four FAPI requests. The PHY side translates one
/// PUSCH data result, one PUSCH control result, one PUCCH result and one PRACH result into the FAPI indications.
///
/// The environment variable \c OCUDU_BENCH_OBSERVE selects the state of the FAPI seams:
/// - \c off (default) and \c idle: no seam is armed.
/// - \c all: every FAPI seam is armed. The rings are drained after each repetition, outside the measured interval, so
///   that no record is dropped.
///
/// The source also builds on a tree without seams, where it measures the translators alone.

#include "mac_to_fapi_fastpath_translator.h"
#include "pdu_translators/helpers.h"
#include "phy_to_fapi_results_event_fastpath_translator.h"
#include "ocudu/fapi/p7/messages/crc_indication.h"
#include "ocudu/fapi/p7/messages/dl_tti_request.h"
#include "ocudu/fapi/p7/messages/rach_indication.h"
#include "ocudu/fapi/p7/messages/rx_data_indication.h"
#include "ocudu/fapi/p7/messages/srs_indication.h"
#include "ocudu/fapi/p7/messages/tx_data_request.h"
#include "ocudu/fapi/p7/messages/uci_indication.h"
#include "ocudu/fapi/p7/messages/ul_dci_request.h"
#include "ocudu/fapi/p7/messages/ul_tti_request.h"
#include "ocudu/fapi/p7/p7_indications_notifier.h"
#include "ocudu/fapi/p7/p7_last_request_notifier.h"
#include "ocudu/fapi/p7/p7_requests_gateway.h"
#include "ocudu/fapi_adaptor/precoding_codebook_generator.h"
#include "ocudu/fapi_adaptor/uci_part2_correspondence_generator.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/support/benchmark_utils.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <getopt.h>

#if __has_include("ocudu/instrumentation/seams/seam_registry.h")
#include "ocudu/instrumentation/seams/seam_registry.h"
#define FAPI_BENCH_HAS_SEAMS 1
#else
#define FAPI_BENCH_HAS_SEAMS 0
#endif

using namespace ocudu;
using namespace fapi_adaptor;
using namespace unittests;

namespace {

/// Gateway that reads one field of each request, as the least a consumer of the message does.
class p7_requests_gateway_sink : public fapi::p7_requests_gateway
{
public:
  void send_dl_tti_request(const fapi::dl_tti_request& msg) override
  {
    sum += msg.pdcch_pdus.size() + msg.pdsch_pdus.size() + msg.ssb_pdus.size() + msg.csi_rs_pdus.size() +
           msg.prs_pdus.size();
  }
  void send_ul_tti_request(const fapi::ul_tti_request& msg) override
  {
    sum += msg.prach_pdus.size() + msg.pusch_pdus.size() + msg.pucch_pdus.size() + msg.srs_pdus.size();
  }
  void send_ul_dci_request(const fapi::ul_dci_request& msg) override { sum += msg.pdus.size(); }
  void send_tx_data_request(const fapi::tx_data_request& msg) override { sum += msg.pdus.size(); }

  uint64_t sum = 0;
};

class p7_last_request_notifier_sink : public fapi::p7_last_request_notifier
{
public:
  void on_last_message(slot_point slot) override { last = slot; }

  slot_point last;
};

/// Notifier that reads one field of each indication.
class p7_indications_notifier_sink : public fapi::p7_indications_notifier
{
public:
  void on_rx_data_indication(const fapi::rx_data_indication& msg) override { sum += msg.pdu.handle; }
  void on_crc_indication(const fapi::crc_indication& msg) override { sum += msg.pdu.handle; }
  void on_uci_indication(const fapi::uci_indication& msg) override { sum += msg.pdu.index(); }
  void on_srs_indication(const fapi::srs_indication& msg) override { sum += msg.pdu.handle; }
  void on_rach_indication(const fapi::rach_indication& msg) override { sum += msg.pdu.preambles.size(); }

  uint64_t sum = 0;
};

#if FAPI_BENCH_HAS_SEAMS
constexpr seams::seam_id fapi_seams[] = {seams::seam_id::fapi_dl_tti,
                                         seams::seam_id::fapi_ul_tti,
                                         seams::seam_id::fapi_ul_dci,
                                         seams::seam_id::fapi_tx_data,
                                         seams::seam_id::fapi_crc,
                                         seams::seam_id::fapi_uci,
                                         seams::seam_id::fapi_srs,
                                         seams::seam_id::fapi_rach,
                                         seams::seam_id::fapi_rx_data};

struct counting_visitor final : seams::seam_record_visitor {
  void     on_record(const seams::seam_record_header&, span<const uint8_t>) noexcept override { ++count; }
  uint64_t count = 0;
};
#endif

/// Arms the FAPI seams for the life of the object when the observation state asks for it.
class fapi_seam_observation
{
public:
  fapi_seam_observation()
  {
    const char* value = std::getenv("OCUDU_BENCH_OBSERVE");
    armed             = value != nullptr and std::strcmp(value, "all") == 0;
#if FAPI_BENCH_HAS_SEAMS
    if (armed) {
      for (seams::seam_id id : fapi_seams) {
        if (not seams::seam_registry::instance().arm(id)) {
          std::fprintf(stderr, "Cannot arm a FAPI seam\n");
          std::exit(1);
        }
      }
    }
#else
    if (armed) {
      std::fprintf(stderr, "This tree has no seams: OCUDU_BENCH_OBSERVE=all is not available\n");
      std::exit(1);
    }
#endif
  }

  ~fapi_seam_observation()
  {
#if FAPI_BENCH_HAS_SEAMS
    if (armed) {
      uint64_t dropped = 0;
      for (seams::seam_id id : fapi_seams) {
        dropped += seams::seam_registry::instance().stats(id).dropped;
        seams::seam_registry::instance().disarm(id);
      }
      std::printf("observation=all seam_records=%llu dropped=%llu\n",
                  static_cast<unsigned long long>(visitor.count),
                  static_cast<unsigned long long>(dropped));
    }
#endif
  }

  /// Empties the rings of the armed seams.
  void drain()
  {
#if FAPI_BENCH_HAS_SEAMS
    if (armed) {
      for (seams::seam_id id : fapi_seams) {
        seams::seam_registry::instance().drain(id, visitor);
      }
    }
#endif
  }

  /// Returns the number of records drained so far.
  uint64_t nof_records() const
  {
#if FAPI_BENCH_HAS_SEAMS
    return visitor.count;
#else
    return 0;
#endif
  }

  bool armed = false;

private:
#if FAPI_BENCH_HAS_SEAMS
  counting_visitor visitor;
#endif
};

/// Returns the mean time of one call in nanoseconds, measured over one interval so that the tick of the clock does not
/// limit the resolution. The best of a few runs rejects the noise of a shared machine.
template <typename Func, typename Drain>
double mean_ns(uint64_t nof_repetitions, uint64_t records_per_call, Func&& func, Drain&& drain)
{
  // The records of one batch stay below the smallest ring of the FAPI seams.
  const uint64_t batch = std::clamp<uint64_t>(1024 / std::max<uint64_t>(records_per_call, 1), 1, 32);
  double         best  = 1e30;
  for (unsigned run = 0; run != 7; ++run) {
    std::chrono::nanoseconds elapsed{0};
    uint64_t                 done = 0;
    while (done < nof_repetitions) {
      const auto start = std::chrono::steady_clock::now();
      for (uint64_t i = 0; i != batch; ++i) {
        func();
      }
      elapsed += std::chrono::steady_clock::now() - start;
      done += batch;
      drain();
    }
    best = std::min(best, static_cast<double>(elapsed.count()) / static_cast<double>(done));
  }
  return best;
}

/// Uplink results of one slot as the upper PHY reports them.
struct phy_results {
  phy_results()
  {
    const slot_point slot(subcarrier_spacing::kHz30, 77, 13);

    pusch_data.slot                       = slot;
    pusch_data.rnti                       = to_rnti(0x4602);
    pusch_data.harq_id                    = to_harq_id(5);
    pusch_data.decoder_result.input_valid = true;
    pusch_data.decoder_result.tb_crc_ok   = true;
    pusch_data.payload                    = payload;
    pusch_data.csi.set_sinr_dB(channel_state_information::sinr_type::channel_estimator, 17.5F);
    pusch_data.csi.set_time_alignment(phy_time_unit::from_seconds(260e-9));
    pusch_data.csi.set_epre(-21.F);

    pusch_control.slot = slot;
    pusch_control.rnti = to_rnti(0x4602);
    pusch_control.csi.set_sinr_dB(channel_state_information::sinr_type::channel_estimator, 9.F);
    pusch_control.harq_ack.emplace();
    pusch_control.harq_ack->status = uci_status::valid;
    pusch_control.harq_ack->payload.resize(3);
    pusch_control.csi1.emplace();
    pusch_control.csi1->status = uci_status::valid;
    pusch_control.csi1->payload.resize(11);

    ul_pucch_context pucch_context;
    pucch_context.slot   = slot;
    pucch_context.rnti   = to_rnti(0x4603);
    pucch_context.format = pucch_format::FORMAT_2;
    pucch                = ul_pucch_results::create_discarded(
        pucch_context, {.nof_sr = 1, .nof_harq_ack = 2, .nof_csi_part1 = 11, .nof_csi_part2 = 0});
    pucch.processor_result.message.set_status(uci_status::valid);
    pucch.processor_result.csi.set_sinr_dB(channel_state_information::sinr_type::channel_estimator, 12.F);

    prach.context.slot                                    = slot;
    prach.context.start_symbol                            = 0;
    prach.context.format                                  = prach_format_type::B4;
    prach.result.rssi_dB                                  = -30.F;
    prach_detection_result::preamble_indication& preamble = prach.result.preambles.emplace_back();
    preamble.preamble_index                               = 3;
    preamble.time_advance                                 = phy_time_unit::from_seconds(300e-9);
    preamble.preamble_power_dB                            = -13.F;
  }

  std::array<uint8_t, 1500> payload{};
  ul_pusch_results_data     pusch_data{};
  ul_pusch_results_control  pusch_control{};
  ul_pucch_results          pucch{};
  ul_prach_results          prach{};
};

} // namespace

int main(int argc, char** argv)
{
  uint64_t nof_repetitions = 100000;
  int      opt             = 0;
  while ((opt = getopt(argc, argv, "R:h")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtoull(optarg, nullptr, 10);
        break;
      default:
        std::printf("Usage: %s [-R repetitions]\n", argv[0]);
        return 0;
    }
  }

  ocudulog::init();
  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("FAPI");
  // The translators format every message at debug level, which is not the state of a running gNB.
  logger.set_level(ocudulog::basic_levels::warning);

  fapi_seam_observation observation;

  // MAC side.
  p7_requests_gateway_sink      gateway;
  p7_last_request_notifier_sink last_request;
  auto pm_tools  = generate_precoding_codebooks(pmi_codebook_one_port{}, antenna_topology::one_port, 0);
  auto uci_tools = generate_uci_part2_correspondence(1);
  mac_to_fapi_fastpath_translator mac_translator(
      mac_to_fapi_fastpath_translator_config{.cell_nof_prbs = 51U, .sector_id = 0U},
      mac_to_fapi_fastpath_translator_dependencies{.p7_gateway           = gateway,
                                                   .p7_last_req_notifier = last_request,
                                                   .pm_mapper            = std::move(pm_tools.first),
                                                   .part2_mapper         = std::move(uci_tools.first),
                                                   .fapi_logger          = logger});

  mac_dl_sched_result_test_helper dl_small   = build_valid_mac_dl_sched_result();
  mac_ul_sched_result_test_helper ul_small   = build_valid_mac_ul_sched_result();
  mac_dl_data_result_test_helper  data_small = build_valid_mac_data_result();
  mac_dl_sched_result_test_helper dl_full    = build_valid_mac_dl_sched_result_with_all_supported_pdus();
  mac_ul_sched_result_test_helper ul_full    = build_valid_mac_ul_sched_result_with_all_supported_pdus();
  mac_dl_data_result_test_helper  data_full  = build_valid_mac_data_result_with_all_supported_pdu();

  auto mac_slot_small = [&]() {
    mac_translator.on_new_downlink_scheduler_results(dl_small.result);
    mac_translator.on_new_downlink_data(data_small.result);
    mac_translator.on_new_uplink_scheduler_results(ul_small.result);
  };
  auto mac_slot_full = [&]() {
    mac_translator.on_new_downlink_scheduler_results(dl_full.result);
    mac_translator.on_new_downlink_data(data_full.result);
    mac_translator.on_new_uplink_scheduler_results(ul_full.result);
  };

  // PHY side.
  p7_indications_notifier_sink                  notifier;
  phy_to_fapi_results_event_fastpath_translator phy_translator(
      phy_to_fapi_results_event_fastpath_translator_config{.sector_id                     = 0,
                                                           .dbfs_to_dbm_conversion_factor = 0.F,
                                                           .db_to_dbfs_conversion_factor  = 0.F,
                                                           .msg1_scs                      = subcarrier_spacing::kHz30},
      phy_to_fapi_results_event_fastpath_translator_dependencies{.logger = logger});
  phy_translator.set_p7_indications_notifier(notifier);

  phy_results results;
  auto        phy_slot = [&]() {
    phy_translator.on_new_pusch_results_control(results.pusch_control);
    phy_translator.on_new_pusch_results_data(results.pusch_data);
    phy_translator.on_new_pucch_results(results.pucch);
    phy_translator.on_new_prach_results(results.prach);
  };

  auto drain = [&observation]() { observation.drain(); };

  // Per-slot distribution, one clock read pair per repetition.
  benchmarker perf_meas("FAPI fastpath translators, one slot", nof_repetitions);
  perf_meas.new_measure("MAC to FAPI, few PDUs", 1, mac_slot_small, drain);
  perf_meas.new_measure("MAC to FAPI, all PDU types", 1, mac_slot_full, drain);
  perf_meas.new_measure("PHY to FAPI, PUSCH+UCI+PUCCH+PRACH", 1, phy_slot, drain);
  perf_meas.print_percentiles_time();

  // Mean per slot over batches, and the number of seam records of one slot.
  struct row {
    const char* name;
    double      ns;
    uint64_t    records;
  };
  row rows[3];
  {
    observation.drain();
    uint64_t before = observation.nof_records();
    mac_slot_small();
    observation.drain();
    rows[0].records = observation.nof_records() - before;
    before          = observation.nof_records();
    mac_slot_full();
    observation.drain();
    rows[1].records = observation.nof_records() - before;
    before          = observation.nof_records();
    phy_slot();
    observation.drain();
    rows[2].records = observation.nof_records() - before;
  }
  rows[0].name = "mac_few_pdus";
  rows[0].ns   = mean_ns(nof_repetitions, rows[0].records, mac_slot_small, drain);
  rows[1].name = "mac_all_pdu_types";
  rows[1].ns   = mean_ns(nof_repetitions, rows[1].records, mac_slot_full, drain);
  rows[2].name = "phy_results";
  rows[2].ns   = mean_ns(nof_repetitions, rows[2].records, phy_slot, drain);

  std::printf("Mean per slot, best of 7 runs of %llu slots, nanoseconds\n",
              static_cast<unsigned long long>(nof_repetitions));
  for (const row& r : rows) {
    std::printf(
        "mean %-20s %10.2f ns  seam_records_per_slot=%llu\n", r.name, r.ns, static_cast<unsigned long long>(r.records));
  }
  do_not_optimize(gateway.sum);
  do_not_optimize(notifier.sum);
  return 0;
}
