// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief CPU cost of the E2 report path for several Near-RT RICs and of delivery by reference to a co-located
/// RIC.
///
/// One measurement is one report of a RAN function core, from the call of its sink to the packed E2AP PDU of every
/// RIC: the copy of the report in the adapter, the hand-over to the E2 executor, the RIC Indication, its encoding as
/// the SCTP gateway encodes it, and, by reference, the write of the row and the encoding of the header. Everything runs
/// on the thread of the benchmark; nothing of it runs on a radio thread.

#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/core/scripted_function_core.h"
#include "ocudu/e2/e2_bulk.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/support/benchmark_utils.h"
#ifdef OCUDU_E2_BULK_BENCHMARK
#include "ocudu/dapp/e3/data_channel_client.h"
#endif
#include <getopt.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace asn1::e2ap;

namespace {

unsigned nof_repetitions = 10000;

/// Sender of a RIC that encodes each PDU as the SCTP gateway does, and keeps the octets of the last one.
class packing_tx final : public e2_message_notifier
{
public:
  void on_new_message(const e2_message& msg) override
  {
    byte_buffer   sdu{byte_buffer::fallback_allocation_tag{}};
    asn1::bit_ref bref(sdu);
    if (asn1::pack(bref, msg.pdu) != asn1::OCUDUASN_SUCCESS) {
      fmt::print(stderr, "Failed to pack an E2AP PDU\n");
      std::abort();
    }
    last_bytes = sdu.length();
    ++nof_pdus;
  }

  size_t   last_bytes = 0;
  uint64_t nof_pdus   = 0;
  /// The decoded PDUs during the setup, to answer the E2 Setup.
  std::vector<e2_message> decoded;
};

class bench_ric final : public e2_connection_client
{
public:
  class tx_forwarder final : public e2_message_notifier
  {
  public:
    explicit tx_forwarder(bench_ric& parent_) : parent(parent_) {}
    void on_new_message(const e2_message& msg) override
    {
      if (parent.keep) {
        parent.kept.push_back(msg);
      }
      parent.tx.on_new_message(msg);
    }

  private:
    bench_ric& parent;
  };

  std::unique_ptr<e2_message_notifier> handle_e2_connection_request(std::unique_ptr<e2_message_notifier> rx_) override
  {
    rx = std::move(rx_);
    return std::make_unique<tx_forwarder>(*this);
  }

  packing_tx                           tx;
  bool                                 keep = true;
  std::vector<e2_message>              kept;
  std::unique_ptr<e2_message_notifier> rx;
};

class multi_client final : public e2_connection_client
{
public:
  explicit multi_client(std::vector<bench_ric*> rics_) : rics(std::move(rics_)) {}
  std::unique_ptr<e2_message_notifier> handle_e2_connection_request(std::unique_ptr<e2_message_notifier> rx) override
  {
    return rics.front()->handle_e2_connection_request(std::move(rx));
  }
  unsigned              nof_rics() const override { return static_cast<unsigned>(rics.size()); }
  e2_connection_client& ric_client(unsigned index) override { return *rics.at(index); }

private:
  std::vector<bench_ric*> rics;
};

byte_buffer to_buffer(const std::vector<uint8_t>& octets)
{
  return byte_buffer::create(octets).value();
}

/// A node with an agent of \c nof_rics RICs on one scripted core, each RIC subscribed to one action of it.
struct bench_node {
  static constexpr uint16_t ran_function_id = 77;

  bench_node(unsigned nof_rics, std::shared_ptr<e2_bulk_plane> plane, const std::vector<uint8_t>& action_definition) :
    rics(nof_rics)
  {
    cfg                  = config_helpers::make_default_e2ap_config();
    cfg.gnb_du_id        = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_kpm_enabled = false;
    cfg.e2sm_rc_enabled  = false;
    cfg.e2sm_ccc_enabled = false;
    factory              = timer_factory{timers, worker};
    std::vector<bench_ric*> clients;
    for (auto& ric : rics) {
      clients.push_back(&ric);
    }
    client         = std::make_unique<multi_client>(clients);
    auto collector = std::make_unique<e2_node_component_config_collector>(worker, 1);
    collector->deliver(e2_node_component_interface_type::f1,
                       byte_buffer::create({0x01}).value(),
                       byte_buffer::create({0x02}).value(),
                       static_cast<gnb_du_id_t>(5));
    agent = create_e2_du_agent(cfg,
                               e2ap_dependencies{.e2_client                      = *client,
                                                 .e2_metrics_var                 = &du_metrics,
                                                 .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                 .du_configurator                = &du_configurator,
                                                 .timers                         = factory,
                                                 .e2_exec                        = worker,
                                                 .node_component_config_provider = std::move(collector),
                                                 .logger         = ocudulog::fetch_basic_logger("BENCH"),
                                                 .function_cores = {{ran_function_id, core}},
                                                 .bulk_plane     = std::move(plane)});
    worker.run_pending_tasks();
    agent->start();
    worker.run_pending_tasks();
    for (unsigned i = 0; i != nof_rics; ++i) {
      setup(i);
      subscribe(i, action_definition);
      rics[i].keep = false;
      rics[i].kept.clear();
    }
  }

  void setup(unsigned ric)
  {
    const e2_message& request = rics[ric].kept.back();
    e2_message        response;
    response.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2SETUP);
    e2setup_resp_s& resp = response.pdu.successful_outcome().value.e2setup_resp();
    resp->transaction_id = request.pdu.init_msg().value.e2setup_request()->transaction_id;
    resp->global_ric_id.plmn_id.from_number(0x00f110);
    resp->global_ric_id.ric_id.from_number(699598);
    resp->ran_functions_accepted_present = true;
    resp->ran_functions_accepted.resize(1);
    resp->ran_functions_accepted[0].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
    resp->ran_functions_accepted[0]->ran_function_id_item().ran_function_id       = ran_function_id;
    resp->ran_functions_accepted[0]->ran_function_id_item().ran_function_revision = 3;
    agent->ric_agent(ric).get_e2_interface().handle_message(response);
    worker.run_pending_tasks();
  }

  void subscribe(unsigned ric, const std::vector<uint8_t>& action_definition)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = ran_function_id;
    req->ric_request_id.ric_requestor_id              = 1;
    req->ric_sub_details.ric_event_trigger_definition = to_buffer({0x11});
    auto& list                                        = req->ric_sub_details.ric_action_to_be_setup_list;
    list.resize(1);
    list.back().load_info_obj(ASN1_E2AP_ID_RIC_ACTION_TO_BE_SETUP_ITEM);
    auto& item                 = list.back()->ric_action_to_be_setup_item();
    item.ric_action_id         = 1;
    item.ric_action_type       = ric_action_type_e::report;
    item.ric_action_definition = to_buffer(action_definition);
    agent->ric_agent(ric).get_e2_interface().handle_message(msg);
    worker.run_pending_tasks();
  }

  /// One report of the core, through to the packed PDU of every RIC.
  void report(const std::vector<uint8_t>& header, const std::vector<uint8_t>& message)
  {
    core->emit(header, message);
    worker.run_pending_tasks();
  }

  e2ap_config                             cfg;
  timer_manager                           timers;
  manual_task_worker                      worker{64};
  timer_factory                           factory;
  dummy_e2_du_metrics                     du_metrics;
  dummy_f1ap_ue_id_translator             f1ap_ue_id_mapper;
  dummy_du_configurator                   du_configurator;
  std::shared_ptr<scripted_function_core> core = std::make_shared<scripted_function_core>();
  std::vector<bench_ric>                  rics;
  std::unique_ptr<multi_client>           client;
  std::unique_ptr<e2_agent>               agent;
};

void usage(const char* prog)
{
  fmt::print("Usage: {} [-R repetitions]\n", prog);
}

} // namespace

int main(int argc, char** argv)
{
  int opt = 0;
  while ((opt = ::getopt(argc, argv, "R:h")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtol(optarg, nullptr, 10);
        break;
      case 'h':
      default:
        usage(argv[0]);
        return 0;
    }
  }
  ocudulog::fetch_basic_logger("BENCH").set_level(ocudulog::basic_levels::warning);
  ocudulog::fetch_basic_logger("E2-SUBSCRIBER").set_level(ocudulog::basic_levels::warning);
  ocudulog::fetch_basic_logger("E2AP").set_level(ocudulog::basic_levels::warning);
  ocudulog::init();

  const std::vector<uint8_t> header = {0xab, 0xcd, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06};

  // The cost of a report for 1, 2 and 4 RICs. The core makes the report once; each RIC adds the work of its
  // own subscriber.
  {
    benchmarker bm("report fan-out to several RICs", nof_repetitions);
    for (size_t size : {100, 8000}) {
      const std::vector<uint8_t> message(size, 0x5a);
      for (unsigned nof_rics : {1U, 2U, 4U}) {
        bench_node node(nof_rics, nullptr, {0x22});
        bm.new_measure(
            fmt::format("{} RIC(s), {} B report", nof_rics, size), nof_rics, [&]() { node.report(header, message); });
        if (node.rics.back().tx.nof_pdus < nof_repetitions) {
          fmt::print(stderr, "The last RIC received {} indications\n", node.rics.back().tx.nof_pdus);
          return 1;
        }
      }
    }
    bm.print_percentiles_time("nanoseconds");
  }

#ifdef OCUDU_E2_BULK_BENCHMARK
  // In band against by reference, for one co-located RIC that reads every row.
  {
    e2_bulk_plane_config plane_cfg;
    plane_cfg.rows          = 8;
    plane_cfg.row_bytes     = 2 * 1024 * 1024;
    plane_cfg.row_retention = std::chrono::microseconds{0};
    std::string detail;
    auto        plane = create_e2_bulk_plane(plane_cfg, &detail);
    if (plane == nullptr) {
      fmt::print(stderr, "No bulk plane: {}\n", detail);
      return 1;
    }
    bench_node in_band(1, nullptr, {0x22});
    bench_node by_reference(1, plane, encode_e2_bulk_action_definition({0, {0x22}}));
    // The offer of the channel is in the header of the first indication.
    by_reference.rics[0].keep = true;
    by_reference.report(header, std::vector<uint8_t>(10, 0));
    auto offered = decode_e2_bulk_indication_header(
        std::vector<uint8_t>(by_reference.rics[0].kept.back().pdu.init_msg().value.ric_ind()->ric_ind_hdr.begin(),
                             by_reference.rics[0].kept.back().pdu.init_msg().value.ric_ind()->ric_ind_hdr.end()));
    by_reference.rics[0].keep              = false;
    const e2_bulk_data_channel       offer = *std::get<e2_bulk_in_band>(offered->delivery).data_channel;
    dapp::e3::e3_data_channel_client reader;
    if (not reader.connect(offer.path, offer.token, offer.peer_identifier).empty()) {
      fmt::print(stderr, "The reader cannot connect\n");
      return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    benchmarker bm("in band against by reference (node side, one report)", nof_repetitions);
    benchmarker rd("by reference, reader side: copy of the row and check of its generation", nof_repetitions);
    for (size_t size : {30000, 60000, 245000, 1048576}) {
      const std::vector<uint8_t> message(size, 0x3c);
      if (size + 600 < e2sm_maximum_report_bytes) {
        bm.new_measure(fmt::format("in band, {} B", size), size, [&]() { in_band.report(header, message); });
      }
      bm.new_measure(fmt::format("by reference, {} B", size), size, [&]() { by_reference.report(header, message); });
      // The last row written, read as the RIC reads it.
      by_reference.rics[0].keep = true;
      by_reference.report(header, message);
      const auto& ind = by_reference.rics[0].kept.back().pdu.init_msg().value.ric_ind();
      auto        parsed =
          decode_e2_bulk_indication_header(std::vector<uint8_t>(ind->ric_ind_hdr.begin(), ind->ric_ind_hdr.end()));
      by_reference.rics[0].keep = false;
      by_reference.rics[0].kept.clear();
      if (not parsed.has_value() or not std::holds_alternative<e2_bulk_reference>(parsed->delivery)) {
        fmt::print(stderr, "A report of {} B did not go by reference\n", size);
        return 1;
      }
      const e2_bulk_reference ref = std::get<e2_bulk_reference>(parsed->delivery);
      reader.poll(50);
      const dapp::e3::e3_region_mapping* mapping = reader.region(ref.region_name);
      if (mapping == nullptr) {
        fmt::print(stderr, "The reader has no mapping of {}\n", ref.region_name);
        return 1;
      }
      std::vector<uint8_t> copy(ref.byte_length);
      rd.new_measure(fmt::format("read, {} B", size), size, [&]() {
        mapping->read(ref.row_index, ref.byte_offset, ref.byte_length, ref.generation, copy.data());
      });
      fmt::print("{} B: in-band PDU {} B, by-reference PDU {} B\n",
                 size,
                 size + 600 < e2sm_maximum_report_bytes ? in_band.rics[0].tx.last_bytes : 0,
                 by_reference.rics[0].tx.last_bytes);
    }
    bm.print_percentiles_time("nanoseconds");
    bm.print_percentiles_throughput("bytes");
    rd.print_percentiles_time("nanoseconds");
    rd.print_percentiles_throughput("bytes");
  }
#endif
  return 0;
}
