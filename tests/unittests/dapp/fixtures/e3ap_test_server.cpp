// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
// Loopback E3 agent for cross-language tests: hosts the management service, the
// portable data store, the telemetry publisher and the E3AP SCTP endpoint.
// Synthetic PUSCH symbol, CRC, SRS and gNB JSON telemetry is published every
// few milliseconds until stdin is closed. The bound port is printed as
// "e3ap_port N". The endpoint listens on 127.0.0.1 unless --bind-address names
// another address (0.0.0.0 to serve other containers or hosts).
//
// SYNTHETIC RAN (--synthetic-ran 1; off by default). There is no scheduler behind
// this agent. A synthetic cell (tests/unittests/dapp/fixtures/synthetic_slot_cell.h)
// stands in for it so that clients can exercise RAN functions 15 (E3SM-RC) and
// 17 (E3SM-OCUDU-RAN-EVENTS), and 12 (E3SM-ISAC) with its sensing tasks over
// the scene of isac_synthetic_scene (fixtures/isac_test_source.h): cell 0, 30 kHz, 51 RBs, two slices
// {001/01, SST 1, SD 1} and {001/01, SST 1, SD 2}, one slot every 500 us of
// wall-clock time from frame 0 slot 0. It publishes the slot clock, applies the
// slot mailbox, writes the slot snapshot and emits slice.allocation records,
// and the telemetry producer below also emits fapi.crc records. It schedules
// nothing: the snapshot has no grant and no UE.
//
// E3SM-KPM (--kpm 1, with --synthetic-ran 1; off by default). The agent also
// serves RAN function 14 (E3SM-KPM) from the KPM core of a DU. Its measurements
// are SYNTHETIC: the core is fed scheduler metrics of a cell of 51 RBs without
// UEs every 100 ms.
//
// E3SM-LLC (--llc 1, with --synthetic-ran 1; off by default). The agent also
// serves RAN function 13 (E3SM-LLC) from a Lower Layers Control core over the
// plane and the seams of the synthetic RAN. Its reports are
// SYNTHETIC: two UEs (gNB-CU UE F1AP ID 1000 and 1001, C-RNTI 0x4601 and 0x4602)
// whose buffers, head-of-line ages, HARQ counters and CSI bits are patterns that
// synthetic_slot_cell.h describes, not measurements of a radio.
//
// RAN FUNCTION NUMBERS (--ran-function-ids T,M,R,E[,I]; default 10,11,15,17,12). The
// agent serves its service models (telemetry, management, E3SM-RC, RAN events, E3SM-ISAC)
// under these numbers. A client that finds a function by its advertised name
// works whatever they are.

#include "isac_test_source.h"
#include "synthetic_slot_cell.h"
#include "ocudu/dapp/e3/e3_connection_registry.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/embedded_agent.h"
#include "ocudu/dapp/e3/management_service.h"
#include "ocudu/dapp/e3/telemetry_publisher.h"
#include "ocudu/dapp/runtime/instance_manager.h"
#include "ocudu/dapp/runtime/pusch_route_table.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ran_functions/e3_core_function.h"
#include "ocudu/ran_functions/llc/e3sm_llc_function.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include "ocudu/support/executors/inline_task_executor.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

/// Identifiers of the synthetic UEs of the Lower Layers Control reports: 1000 plus the DU UE index.
class synthetic_ue_ids final : public llc::ue_id_resolver
{
public:
  std::optional<uint64_t> gnb_cu_ue_f1ap_id(du_ue_index_t ue_index) override
  {
    return static_cast<uint64_t>(1000U + static_cast<unsigned>(ue_index));
  }
};

struct options {
  std::string catalog{"/tmp"};
  std::string bind_address{"127.0.0.1"};
  std::string data_channel_path;
  uint16_t    e3ap_port{0};
  unsigned    period_ms{10};
  /// libe3 ZMQ link layer instead of SCTP: an ipc directory (setup/e3_socket/dapp_socket inside it) or
  /// a TCP base port (setup = base, publisher = base + 1, subscriber = base + 9, as libe3's 9990/9991/9999).
  std::string zmq_ipc_dir;
  uint16_t    zmq_tcp_port{0};
  /// ZMQ link encoding: "asn1" (APER, default) or "protobuf". SCTP detects it per association.
  std::string zmq_encoding{"asn1"};
  /// Synthetic cell behind RAN functions 15 and 17, see the head of this file.
  bool synthetic_ran{false};
  /// With the synthetic RAN: also serve RAN function 1, the Spectrum service model, which creates /e3_l2_sensing.
  bool spectrum_sm{false};
  bool llc{false};
  /// With the synthetic RAN: also serve RAN function 14, E3SM-KPM, over the KPM core of a DU that is fed synthetic
  /// scheduler metrics.
  bool kpm{false};
  /// Identifiers of the RAN functions: telemetry, management, RC, RAN events.
  e3ap_ran_function_identifiers ran_function_ids;
};

options parse(int argc, char** argv)
{
  options result;
  for (int index = 1; index + 1 < argc; index += 2) {
    const std::string option = argv[index];
    const std::string value  = argv[index + 1];
    if (option == "--catalog") {
      result.catalog = value;
    } else if (option == "--bind-address") {
      result.bind_address = value;
    } else if (option == "--e3ap-port") {
      result.e3ap_port = static_cast<uint16_t>(std::stoul(value));
    } else if (option == "--period-ms") {
      result.period_ms = static_cast<unsigned>(std::stoul(value));
    } else if (option == "--zmq-ipc-dir") {
      result.zmq_ipc_dir = value;
    } else if (option == "--zmq-tcp-port") {
      result.zmq_tcp_port = static_cast<uint16_t>(std::stoul(value));
    } else if (option == "--zmq-encoding") {
      if (value != "asn1" && value != "protobuf") {
        std::fprintf(stderr, "--zmq-encoding must be asn1 or protobuf\n");
        std::exit(2);
      }
      result.zmq_encoding = value;
    } else if (option == "--ran-function-ids") {
      unsigned ids[5] = {0, 0, 0, 0, e3ap_ran_function_isac};
      if (std::sscanf(value.c_str(), "%u,%u,%u,%u,%u", &ids[0], &ids[1], &ids[2], &ids[3], &ids[4]) < 4) {
        std::fprintf(stderr, "--ran-function-ids takes telemetry,management,rc,ran-events[,isac]\n");
        std::exit(2);
      }
      result.ran_function_ids = {static_cast<uint16_t>(ids[0]),
                                 static_cast<uint16_t>(ids[1]),
                                 static_cast<uint16_t>(ids[2]),
                                 static_cast<uint16_t>(ids[3]),
                                 static_cast<uint16_t>(ids[4])};
    } else if (option == "--llc") {
      result.llc = value != "0" && value != "off";
    } else if (option == "--kpm") {
      result.kpm = value != "0" && value != "off";
    } else if (option == "--synthetic-ran") {
      result.synthetic_ran = value != "0" && value != "off";
    } else if (option == "--spectrum-sm") {
      result.spectrum_sm = value != "0" && value != "off";
    } else if (option == "--data-channel-path") {
      result.data_channel_path = value;
    } else if (option == "--e3dp" || option == "--e3dp-port") {
      // Accepted and ignored: external test launchers pass them.
    } else {
      std::fprintf(stderr, "unknown option %s\n", option.c_str());
      std::exit(2);
    }
  }
  return result;
}

} // namespace

int main(int argc, char** argv)
{
  const options opts = parse(argc, argv);

  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  instance_manager           manager(opts.catalog, host, api, 32);
  embedded_agent             agent(manager, 8, 32);
  portable_data_store_config store_config;
  store_config.maximum_subscriptions  = 16;
  store_config.maximum_retained_bytes = 64 * 1024 * 1024;
  store_config.maximum_object_bytes   = 4 * 1024 * 1024;
  store_config.maximum_metadata_bytes = 64 * 1024;
  store_config.minimum_chunk_bytes    = 1024;
  store_config.maximum_chunk_bytes    = 64 * 1024;
  store_config.minimum_lease_us       = 100'000;
  store_config.maximum_lease_us       = 60'000'000;
  auto store                          = portable_data_store::create(store_config);
  if (!store.first) {
    std::fprintf(stderr, "store: %s\n", store.second.c_str());
    return 1;
  }
  auto               connections = std::make_shared<e3_connection_registry>();
  // Per-UE PUSCH routing with no bound instances: queries, validation and stock/primary routes only.
  auto               pusch_routes = std::make_shared<pusch_route_table>(2);
  management_service service(agent, store.first, connections, {}, pusch_routes);

  telemetry_publisher_config publisher_config;
  publisher_config.store                          = store.first;
  publisher_config.pusch_symbols_minimum_interval = std::chrono::microseconds(0);
  publisher_config.pusch_crc_minimum_interval     = std::chrono::microseconds(0);
  publisher_config.srs_channel_minimum_interval   = std::chrono::microseconds(0);
  auto publisher                                  = telemetry_publisher::create(publisher_config);
  if (!publisher.first) {
    std::fprintf(stderr, "publisher: %s\n", publisher.second.c_str());
    return 1;
  }

  e3ap_sctp_server_config e3ap_config;
  e3ap_config.transport.bind_address = opts.bind_address;
  e3ap_config.transport.port         = opts.e3ap_port;
  e3ap_config.transport.timer_period = std::chrono::milliseconds(2);
  e3ap_config.ran_identifier         = "ocudu-e3-test-agent";
  e3ap_config.cell_ids               = {0};
  e3ap_config.ran_function_ids       = opts.ran_function_ids;
  // Empty: an abstract address of the network namespace. A path serves a dApp in another container.
  e3ap_config.data_channel.path      = opts.data_channel_path;
  const bool zmq                     = !opts.zmq_ipc_dir.empty() || opts.zmq_tcp_port != 0;
  if (!opts.zmq_ipc_dir.empty()) {
    zmq_carrier_config zmq_config;
    zmq_config.setup_endpoint      = "ipc://" + opts.zmq_ipc_dir + "/setup";
    zmq_config.publisher_endpoint  = "ipc://" + opts.zmq_ipc_dir + "/e3_socket";
    zmq_config.subscriber_endpoint = "ipc://" + opts.zmq_ipc_dir + "/dapp_socket";
    zmq_config.timer_period        = std::chrono::milliseconds(2);
    zmq_config.encoding = opts.zmq_encoding == "protobuf" ? e3ap_encoding::protobuf : e3ap_encoding::aper;
    e3ap_config.zmq                = zmq_config;
  } else if (opts.zmq_tcp_port != 0) {
    const std::string  bind = "tcp://" + opts.bind_address + ":";
    zmq_carrier_config zmq_config;
    zmq_config.setup_endpoint      = bind + std::to_string(opts.zmq_tcp_port);
    zmq_config.publisher_endpoint  = bind + std::to_string(opts.zmq_tcp_port + 1);
    zmq_config.subscriber_endpoint = bind + std::to_string(opts.zmq_tcp_port + 9);
    zmq_config.timer_period        = std::chrono::milliseconds(2);
    zmq_config.encoding = opts.zmq_encoding == "protobuf" ? e3ap_encoding::protobuf : e3ap_encoding::aper;
    e3ap_config.zmq                = zmq_config;
  }
  // Synthetic RAN: a slot control plane without a scheduler and the seam drain worker of the process.
  std::shared_ptr<slot_control_plane>       plane;
  std::shared_ptr<seams::seam_drain_worker> seam_worker;
  std::unique_ptr<synthetic_slot_cell>      synthetic_cell;
  synthetic_ue_ids                          llc_ue_ids;
  std::shared_ptr<llc::llc_service>         llc_core;
  if (opts.synthetic_ran) {
    plane          = create_slot_control_plane();
    seam_worker    = std::make_shared<seams::seam_drain_worker>();
    synthetic_cell = std::make_unique<synthetic_slot_cell>(*plane, to_du_cell_index(0), slot_point{1, 0, 0});
    // The first slot runs before any dApp connects, so that the cell has a clock.
    synthetic_cell->run_slot();
    seam_worker->start(std::chrono::milliseconds(1));
    e3ap_config.slot_control       = plane;
    e3ap_config.seams              = seam_worker;
    e3ap_config.rc_control.enabled = true;
    e3ap_config.rc_control.cells   = {{0, synthetic_slot_cell::cell_nof_rbs}};
    // RAN function 12 over the sensing scene of isac_synthetic_scene, with the tasks that dApps may set.
    e3ap_config.isac.enabled          = true;
    e3ap_config.isac.spectrum_source  = true;
    e3ap_config.isac.srs_source       = true;
    e3ap_config.isac.default_interval = std::chrono::microseconds(0);
    e3ap_isac_config::cell_config context;
    context.cell                        = 0;
    context.pci                         = 1;
    context.carrier_frequency_hz        = isac_synthetic_scene::carrier_hz;
    context.subcarrier_spacing_hz       = 30000;
    context.nof_prbs                    = isac_synthetic_scene::nof_blocks;
    context.nof_rx_ports                = isac_synthetic_scene::nof_rx_ports;
    context.element_spacing_wavelengths = 0.5F;
    context.ul_point_a_arfcn            = 640000;
    context.ul_offset_to_carrier        = 0;
    context.tdd_pattern                 = "DDDSUDDDSU";
    e3ap_config.isac.cells              = {context};
    e3ap_config.isac.tasks_enabled      = true;
    e3ap_config.spectrum_compatibility  = opts.spectrum_sm;
  }
  if (opts.synthetic_ran && opts.llc) {
    // RAN function 13 over the synthetic cell.
    llc::service_config llc_config;
    llc_config.slot_control = plane;
    llc_config.seams        = seam_worker;
    llc::cell_config llc_cell;
    llc_cell.scs  = subcarrier_spacing::kHz30;
    llc_cell.plmn = plmn_identity::test_value().to_bytes();
    llc_cell.nci  = 0x66c000;
    llc_config.cells.push_back(llc_cell);
    llc_core = llc::create_llc_service(std::move(llc_config));
    llc_core->set_ue_id_resolver(&llc_ue_ids);
    e3ap_config.ran_functions.push_back(llc::create_e3sm_llc_function({.service = llc_core}));
  }
  // RAN function 14 over the KPM core of a DU. The core runs on a timer thread of this process; its measurements
  // come from scheduler metrics that the thread makes up: 51 RBs, a PRB usage that follows a ramp.
  timer_manager                         kpm_timers;
  inline_task_executor                  kpm_executor;
  std::shared_ptr<du_kpm_function_core> kpm_core;
  if (opts.synthetic_ran && opts.kpm) {
    kpm_core = create_du_kpm_function_core(kpm_function_core_config{timer_factory{kpm_timers, kpm_executor}, plane});
    e3ap_config.ran_functions.push_back(
        ran_functions::create_e3_core_function({.ran_function_id   = e3sm_kpm_ran_function_id,
                                                .ran_function_name = e3sm_kpm_ran_function_name,
                                                .core              = kpm_core}));
  }
  auto e3ap                          = e3ap_sctp_server::create(&service, store.first, e3ap_config, connections);
  if (!e3ap) {
    std::fprintf(stderr, "e3ap: %s\n", e3ap.detail.c_str());
    return 1;
  }
  std::printf("e3ap_transport %s\n", zmq ? "zmq" : "sctp");
  std::printf("e3ap_port %u\n", e3ap.server->port());
  // Reports surface on stdout so interop tests can check what the RAN decoded (e.g. the libe3 sequenceId).
  e3ap.server->set_dapp_report_handler([](const e3ap_dapp_report_event& event) {
    std::printf("report %u %u %u %zu\n",
                static_cast<unsigned>(event.dapp_identifier),
                static_cast<unsigned>(event.ran_function_identifier),
                static_cast<unsigned>(event.sequence_identifier.value_or(0)),
                event.report_data.size());
    std::fflush(stdout);
  });
  e3ap.server->set_xapp_control_response_handler([](const e3ap_xapp_control_response_event& event) {
    // Only a dApp's answer is printed: a control that ended without one carries no response.
    if (event.status != e3ap_xapp_control_status::answered) {
      return;
    }
    std::printf("xapp_response %u %u %s %zu\n",
                static_cast<unsigned>(event.dapp_identifier),
                static_cast<unsigned>(event.response.request_id),
                event.response.response_code == e3ap_response_code::positive ? "positive" : "negative",
                event.response.control_outcome.size());
    // A refusal says why on a line of its own: the wire value of the cause, then the text.
    if (event.response.response_code != e3ap_response_code::positive) {
      std::printf("xapp_cause %u %u %u %s\n",
                  static_cast<unsigned>(event.dapp_identifier),
                  static_cast<unsigned>(event.response.request_id),
                  static_cast<unsigned>(event.response.cause.value_or(e3ap_cause::unspecified)),
                  event.response.detail.c_str());
    }
    std::fflush(stdout);
  });
  std::printf("ready\n");
  std::fflush(stdout);

  std::atomic<bool> stop{false};
  // Synthetic RAN: one slot every 500 us of wall-clock time.
  std::thread slot_thread;
  if (synthetic_cell) {
    slot_thread = std::thread([&] {
      auto next = std::chrono::steady_clock::now();
      while (!stop.load(std::memory_order_acquire)) {
        next += std::chrono::microseconds(500);
        std::this_thread::sleep_until(next);
        synthetic_cell->run_slot();
      }
    });
  }
  // Timers of the KPM core, one tick per millisecond, and the synthetic scheduler metrics every 100 ms.
  std::thread kpm_thread;
  if (kpm_core) {
    kpm_thread = std::thread([&] {
      auto     next = std::chrono::steady_clock::now();
      unsigned tick = 0;
      while (!stop.load(std::memory_order_acquire)) {
        next += std::chrono::milliseconds(1);
        std::this_thread::sleep_until(next);
        if (tick++ % 100 == 0) {
          scheduler_cell_metrics metrics;
          metrics.nof_prbs     = synthetic_slot_cell::cell_nof_rbs;
          metrics.nof_dl_slots = 140;
          metrics.nof_ul_slots = 60;
          kpm_core->metrics_notifier().report_metrics(metrics);
        }
        kpm_timers.tick();
      }
    });
  }
  // Sensing scene of the synthetic RAN: it follows the slots of the cell and the sensing state that tasks set.
  std::thread scene_thread;
  if (synthetic_cell) {
    scene_thread = std::thread([&] {
      isac_synthetic_scene scene(store.first);
      slot_cell_control*   control = plane->cell(to_du_cell_index(0));
      uint64_t             last    = 0;
      std::vector<uint8_t> quiet(isac_synthetic_scene::nof_blocks);
      while (scene.available() && !stop.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::microseconds(200));
        slot_clock_reading now;
        slot_sensing_state sensing;
        if (!control->read_clock(now) || now.slot_count == last || !control->read_sensing_state(sensing)) {
          continue;
        }
        // Every slot since the last look, also when this thread was held up: the scene has one grid per frame.
        const slot_point current{now.slot.numerology, now.slot.sfn, now.slot.slot};
        for (uint64_t count = std::max(last + 1, now.slot_count > 64 ? now.slot_count - 64 : 0);
             count <= now.slot_count;
             ++count) {
          const slot_point slot = current - static_cast<int>(now.slot_count - count);
          std::fill(quiet.begin(), quiet.end(), uint8_t{0});
          const auto* schedule = sensing.schedule_at(count);
          if (schedule != nullptr && schedule->schedule.contains(slot)) {
            std::fill(quiet.begin(), quiet.end(), uint8_t{1});
          }
          const auto* window = sensing.quiet_at(count);
          for (unsigned i = 0; window != nullptr && i != window->nof_ranges; ++i) {
            const unsigned end = window->ranges[i].first_prb + window->ranges[i].nof_prbs;
            for (unsigned prb = window->ranges[i].first_prb; prb < quiet.size() && prb != end; ++prb) {
              quiet[prb] = 1;
            }
          }
          scene.on_slot(static_cast<uint16_t>(slot.sfn()), static_cast<uint16_t>(slot.slot_index()), count, quiet);
        }
        last = now.slot_count;
      }
    });
  }
  std::thread producer([&] {
    std::vector<std::complex<float>> symbols(52 * 12 * 12);
    std::vector<std::complex<float>> coefficient(1);
    uint32_t                         counter = 0;
    while (!stop.load(std::memory_order_acquire)) {
      ++counter;
      const uint16_t   rnti = 0x4601 + (counter % 2);
      const slot_point slot{1, counter % 1024, counter % 20};
      for (std::size_t index = 0; index != symbols.size(); ++index) {
        const float phase = static_cast<float>((index + counter) % 4) * 1.5707963F;
        symbols[index]    = {std::cos(phase), std::sin(phase)};
      }
      if (publisher.first->should_collect(phy_diagnostic_stream::pusch_symbols, rnti)) {
        pusch_symbols_diagnostic event;
        event.rnti              = rnti;
        event.slot              = slot;
        event.nof_prb           = 52;
        event.nof_data_symbols  = 12;
        event.nof_layers        = 1;
        event.mod_bits          = 2;
        event.sinr_dB           = 20.0F + static_cast<float>(counter % 5);
        event.epre_dB           = -60.0F;
        event.rsrp_dB           = -62.0F;
        event.evm               = 0.1F;
        event.time_alignment_us = 0.5F;
        event.cfo_Hz            = 12.0F;
        event.target_code_rate  = 0.5F;
        event.equalized_symbols = symbols;
        publisher.first->on_pusch_symbols(event);
      }
      if (publisher.first->should_collect(phy_diagnostic_stream::pusch_crc, rnti)) {
        publisher.first->on_pusch_crc({rnti, slot, counter % 7 != 0});
      }
      // Synthetic RAN: the same CRC outcome as a record of seam fapi.crc, while a subscription arms it.
      if (OCUDU_UNLIKELY(seams::armed(seams::seam_id::fapi_crc))) {
        seams::fapi_crc_record crc{};
        crc.handle  = counter;
        crc.rnti    = rnti;
        crc.harq_id = static_cast<uint8_t>(counter % 16);
        crc.crc_ok  = counter % 7 != 0 ? 1 : 0;
        crc.rapid   = 0xff;
        crc.valid   = seams::fapi_valid_sinr;
        crc.sinr_db = 20.0F + static_cast<float>(counter % 5);
        seams::seam_point where;
        where.cell       = 0;
        where.rnti       = rnti;
        where.sfn        = static_cast<uint16_t>(slot.sfn());
        where.slot       = static_cast<uint16_t>(slot.slot_index());
        where.numerology = static_cast<uint8_t>(slot.numerology());
        seams::emit(crc, where);
      }
      if (publisher.first->should_collect(phy_diagnostic_stream::srs_channel, rnti)) {
        coefficient[0] = {0.7F, -0.2F};
        srs_channel_diagnostic srs;
        srs.rnti              = rnti;
        srs.slot              = slot;
        srs.nof_subcarriers   = 1;
        srs.comb_size         = 2;
        srs.nof_rx_ports      = 1;
        srs.nof_tx_ports      = 1;
        srs.rsrp_dB           = -70.0F;
        srs.epre_dB           = -68.0F;
        srs.noise_variance    = 1e-3F;
        srs.time_alignment_ns = 150.0F;
        srs.h_coefficients    = coefficient;
        publisher.first->on_srs_channel(srs);
      }
      if (counter % 50 == 0 && publisher.first->metrics_json_active()) {
        const std::string json =
            "{\"timestamp\":" + std::to_string(counter) +
            ",\"ue_list\":[{\"ue_container\":{\"rnti\":17921,\"pusch_snr_db\":21.5,\"ul_mcs\":16}}]}";
        publisher.first->publish_metrics_json(json);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(opts.period_ms));
    }
  });

  // Run until stdin closes so the parent test controls the lifetime. "xapp <dapp id> <ran function>
  // <hex> [<sequence> [ack]]" queues an E3-XAppControlAction to that dApp (the interop tests drive the
  // xApp -> dApp direction this way) and answers "xapp sent" or "xapp refused" on stdout; with "ack"
  // the control asks the dApp for an E3-ControlResponse, printed as "xapp_response <dApp> <request>
  // <positive|negative> <outcome octets>" when it arrives, followed for a negative one by "xapp_cause
  // <dApp> <request> <cause> <detail>".
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line == "quit") {
      break;
    }
    if (line.rfind("xapp ", 0) == 0) {
      unsigned    dapp_id = 0, ran_function = 0, sequence = 0;
      std::string hex, ask;
      std::istringstream(line.substr(5)) >> dapp_id >> ran_function >> hex >> sequence >> ask;
      std::vector<uint8_t> data;
      for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
        data.push_back(static_cast<uint8_t>(std::stoul(hex.substr(index, 2), nullptr, 16)));
      }
      const bool sent =
          e3ap.server->send_xapp_control_action(static_cast<uint16_t>(dapp_id),
                                                static_cast<uint16_t>(ran_function),
                                                std::move(data),
                                                0,
                                                sequence != 0 ? std::optional<uint32_t>(sequence) : std::nullopt,
                                                ask == "ack");
      std::cout << (sent ? "xapp sent" : "xapp refused") << std::endl;
    }
  }
  stop.store(true, std::memory_order_release);
  producer.join();
  if (slot_thread.joinable()) {
    slot_thread.join();
  }
  if (kpm_thread.joinable()) {
    kpm_thread.join();
  }
  if (scene_thread.joinable()) {
    scene_thread.join();
  }
  const auto metrics = e3ap.server->metrics();
  // The agent releases its subscriptions, and with them the seams, before the drain worker stops.
  e3ap.server->stop();
  if (seam_worker) {
    seam_worker->stop();
  }
  std::fprintf(stderr,
               "e3ap: setups=%llu subscriptions=%llu indications=%llu dropped=%llu filtered=%llu\n",
               static_cast<unsigned long long>(metrics.setups_completed),
               static_cast<unsigned long long>(metrics.subscriptions_created),
               static_cast<unsigned long long>(metrics.indications_sent),
               static_cast<unsigned long long>(metrics.indications_dropped),
               static_cast<unsigned long long>(metrics.indications_filtered));
  return 0;
}
