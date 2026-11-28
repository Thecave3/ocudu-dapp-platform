// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the slot-granularity E2SM-KPM measurements of the DU on the scheduler test bench: the PRB usage
/// and the transport block counts from the summary of the slot snapshots, against the results of the scheduler.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/ran_functions/core/octet_pair.h"
#include "scheduler_slot_control_test_bench.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/scheduler/test_utils/indication_generators.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ran_functions/e3_core_function.h"
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace ocudu::dapp::e3;
using namespace asn1::e2ap;
using namespace asn1::e2sm;

namespace {

constexpr unsigned nof_bins = 10;

/// RIC side of the connection that keeps every PDU the E2 agent sends.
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

/// Destination of E3 indications that keeps their payloads.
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

/// Sink of the core that keeps the octets of the indication messages.
class message_sink final : public report_sink
{
public:
  void on_report(const report& indication) noexcept override
  {
    messages.emplace_back(indication.indication_message.begin(), indication.indication_message.end());
  }

  std::vector<std::vector<uint8_t>> messages;
};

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

/// Measurement of an action definition: a name and, for a distribution, the bin.
struct meas_request {
  std::string name;
  unsigned    bin = 0;
};

/// Action definition of REPORT style 1 with one measurement information item per request.
e2sm_kpm_action_definition_s style1_action_of(const std::vector<meas_request>& requests)
{
  e2sm_kpm_action_definition_s action;
  action.ric_style_type          = 1;
  auto& format1                  = action.action_definition_formats.set_action_definition_format1();
  format1.cell_global_id_present = false;
  format1.granul_period          = 10;
  for (const meas_request& request : requests) {
    meas_info_item_s item;
    item.meas_type.set_meas_name().from_string(request.name);
    label_info_item_s label{};
    if (request.bin != 0) {
      label.meas_label.dist_bin_x_present = true;
      label.meas_label.dist_bin_x         = request.bin;
    } else {
      label.meas_label.no_label_present = true;
      label.meas_label.no_label         = meas_label_s::no_label_opts::true_value;
    }
    item.label_info_list.push_back(label);
    format1.meas_info_list.push_back(item);
  }
  return action;
}

std::vector<uint8_t> style1_action(const std::vector<meas_request>& requests)
{
  return pack_e2sm(style1_action_of(requests));
}

/// The two usage totals, the ten bins of each distribution and the four transport block counts.
std::vector<meas_request> all_slot_measurements()
{
  std::vector<meas_request> requests = {{"RRU.PrbTotDl"}, {"RRU.PrbTotUl"}};
  for (unsigned bin = 1; bin <= nof_bins; ++bin) {
    requests.push_back({"RRU.PrbTotDlDist", bin});
  }
  for (unsigned bin = 1; bin <= nof_bins; ++bin) {
    requests.push_back({"RRU.PrbTotUlDist", bin});
  }
  requests.push_back({"TB.TotNbrDlInitial"});
  requests.push_back({"TB.TotNbrDl"});
  requests.push_back({"TB.TotNbrUlInit"});
  requests.push_back({"TB.TotNbrUl"});
  return requests;
}

/// Values of the measurement record of an indication message of format 1. A record without a value is empty.
std::vector<std::optional<int64_t>> values_of(const std::vector<uint8_t>& message)
{
  std::vector<std::optional<int64_t>> values;
  e2sm_kpm_ind_msg_s                  decoded;
  auto                                buffer = byte_buffer::create(message).value();
  asn1::cbit_ref                      bref(buffer);
  EXPECT_EQ(asn1::unpack(decoded, bref), asn1::OCUDUASN_SUCCESS);
  const auto& format1 = decoded.ind_msg_formats.ind_msg_format1();
  EXPECT_EQ(format1.meas_data.size(), 1U);
  if (format1.meas_data.size() != 1) {
    return values;
  }
  for (const meas_record_item_c& item : format1.meas_data[0].meas_record) {
    if (item.type().value == meas_record_item_c::types_opts::integer) {
      values.emplace_back(static_cast<int64_t>(item.integer()));
    } else {
      values.emplace_back(std::nullopt);
    }
  }
  return values;
}

unsigned nof_rbs_of(const vrb_alloc& rbs)
{
  return rbs.is_type1() ? rbs.type1().length() : rbs.type0().count();
}

/// Returns the label of an S-NSSAI of the test bench.
meas_label_s slice_label(uint8_t sst, uint32_t sd)
{
  meas_label_s label;
  label.slice_id_present = true;
  label.slice_id.sst.from_number(sst);
  label.slice_id.sd_present = true;
  label.slice_id.sd.from_number(sd);
  return label;
}

/// Returns the label of the PLMN identity of the test bench, 00101.
meas_label_s plmn_label()
{
  meas_label_s label;
  label.plmn_id_present              = true;
  const std::array<uint8_t, 3> bytes = plmn_identity::test_value().to_bytes();
  std::copy(bytes.begin(), bytes.end(), label.plmn_id.begin());
  return label;
}

/// What the scheduler decided in one slot, taken from its result and not from the snapshot.
struct slot_record {
  bool     has_dl = false;
  bool     has_ul = false;
  unsigned dl_rbs = 0;
  unsigned ul_rbs = 0;
  /// PDSCHs of the slot, and those with new data.
  unsigned dl_tbs     = 0;
  unsigned dl_new_tbs = 0;
  /// PUSCHs that the scheduler granted in the slot, and those with new data. They are in the result of a later slot.
  unsigned ul_tbs     = 0;
  unsigned ul_new_tbs = 0;
  /// RBs times layers of the PDSCHs and PUSCHs, and their largest number of layers.
  unsigned dl_layer_rbs  = 0;
  unsigned ul_layer_rbs  = 0;
  unsigned dl_max_layers = 0;
  unsigned ul_max_layers = 0;
};

/// Sums of the slots of one report.
struct window_sums {
  uint64_t                       nof_dl_slots = 0;
  uint64_t                       nof_ul_slots = 0;
  uint64_t                       dl_rbs_used  = 0;
  uint64_t                       ul_rbs_used  = 0;
  std::array<uint64_t, nof_bins> dl_bins{};
  std::array<uint64_t, nof_bins> ul_bins{};
  uint64_t                       dl_tbs     = 0;
  uint64_t                       dl_new_tbs = 0;
  uint64_t                       ul_tbs     = 0;
  uint64_t                       ul_new_tbs = 0;
};

/// \brief Scheduler of the test bench with three UEs with downlink and uplink traffic, and the KPM core of a DU that
/// reads its slot snapshots.
///
/// One step is one slot of the scheduler and one millisecond of the core, so that a report period of n ms is n slots.
class scheduler_kpm_slot_test : public scheduler_slot_control_test_bench, public ::testing::Test
{
protected:
  static constexpr unsigned nof_ues         = 3;
  static constexpr uint16_t ran_function_id = 2;

  scheduler_kpm_slot_test()
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::warning);
    nof_prbs = cell_cfg().nof_dl_prbs;
    EXPECT_EQ(cell_cfg().nof_ul_prbs, nof_prbs);
    factory = timer_factory{timers, worker};
    core    = make_core();

    for (unsigned i = 0; i != nof_ues; ++i) {
      rntis.push_back(add_slice_ue(get_nssai(1, 2)));
    }
    auto_uci = true;
    // Every fifth HARQ-ACK report on PUCCH format 0 or 1 is negative, so that the scheduler retransmits.
    register_uci_handler([this](uci_indication& indication) {
      for (auto& uci : indication.ucis) {
        auto* f1 = std::get_if<uci_indication::uci_pdu::uci_pucch_f0_or_f1_pdu>(&uci.pdu);
        if (f1 != nullptr and not f1->harqs.empty() and ++nof_harq_reports % 5 == 0) {
          std::fill(f1->harqs.begin(), f1->harqs.end(), mac_harq_ack_report_status::nack);
        }
      }
    });
  }

  ~scheduler_kpm_slot_test() override
  {
    // The simulator runs slots while it stops: its feedback does not reach the members of the test any more.
    register_uci_handler([](uci_indication&) {});
    e2agent.reset();
    ocudulog::flush();
  }

  std::shared_ptr<du_kpm_function_core> make_core(bool with_plane = true)
  {
    kpm_function_core_config config;
    config.timers = factory;
    if (with_plane) {
      config.slot_control = plane;
    }
    config.cells.push_back(kpm_cell_config{to_du_cell_index(0), cell_cfg().params.tdd_cfg});
    config.snapshot_poll_period = std::chrono::microseconds(20);
    return create_du_kpm_function_core(std::move(config));
  }

  /// Runs one slot with traffic for every UE, then the seam drain worker (to show that no seam is armed), the reader of
  /// the snapshots and one millisecond of the core.
  void step()
  {
    const bool     reading   = core != nullptr and core->slot_source_stats().reads_snapshots;
    const uint64_t published = control->nof_snapshots();

    for (unsigned i = 0; i != nof_ues; ++i) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(i), LCID_MIN_DRB, 20000});
      if (slots.size() % 8 == 0) {
        ul_bsr_indication_message bsr{};
        bsr.cell_index = to_du_cell_index(0);
        bsr.ue_index   = to_du_ue_index(i);
        bsr.crnti      = rntis[i];
        bsr.type       = bsr_format::SHORT_BSR;
        bsr.reported_lcgs.push_back(ul_bsr_lcg_report{uint_to_lcg_id(2), 30000});
        push_bsr(bsr);
      }
    }
    run_slot();

    const sched_result_copy& result = *last_sched_result();
    slots.emplace_back();
    const size_t index  = slots.size() - 1;
    slots[index].has_dl = result.dl.nof_dl_symbols > 0;
    slots[index].has_ul = result.ul.nof_ul_symbols > 0;
    for (const dl_msg_alloc& grant : result.dl.ue_grants) {
      slots[index].dl_rbs += nof_rbs_of(grant.pdsch_cfg.rbs);
      slots[index].dl_layer_rbs += nof_rbs_of(grant.pdsch_cfg.rbs) * grant.pdsch_cfg.nof_layers;
      slots[index].dl_max_layers = std::max<unsigned>(slots[index].dl_max_layers, grant.pdsch_cfg.nof_layers);
      ++slots[index].dl_tbs;
      slots[index].dl_new_tbs += grant.pdsch_cfg.codewords[0].new_data ? 1 : 0;
    }
    ul_crc_indication crc;
    crc.cell_index = to_du_cell_index(0);
    crc.sl_rx      = last_result_slot();
    for (const ul_sched_info& grant : result.ul.puschs) {
      slots[index].ul_rbs += nof_rbs_of(grant.pusch_cfg.rbs);
      slots[index].ul_layer_rbs += nof_rbs_of(grant.pusch_cfg.rbs) * grant.pusch_cfg.nof_layers;
      slots[index].ul_max_layers = std::max<unsigned>(slots[index].ul_max_layers, grant.pusch_cfg.nof_layers);
      // A transport block counts in the slot of its PUSCH.
      ++slots[index].ul_tbs;
      slots[index].ul_new_tbs += grant.pusch_cfg.new_data ? 1 : 0;
      // Every fourth PUSCH fails its CRC, so that the scheduler retransmits.
      ul_crc_pdu_indication pdu = test_helper::create_crc_pdu_indication(grant);
      pdu.tb_crc_success        = ++nof_puschs % 4 != 0;
      crc.crcs.push_back(pdu);
    }
    if (not crc.crcs.empty()) {
      sched->handle_crc_indication(crc);
    }

    seam_worker->run_once();
    if (reading) {
      // The reader of the snapshots is a thread: the bench waits until it took the snapshot of the slot.
      nof_snapshots_due += control->nof_snapshots() - published;
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (core->slot_source_stats().nof_snapshots != nof_snapshots_due) {
        ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "the core did not take the snapshot of the slot";
        std::this_thread::yield();
      }
    }
    timers.tick();
    worker.run_pending_tasks();
  }

  void run(unsigned nof_slots)
  {
    for (unsigned i = 0; i != nof_slots; ++i) {
      step();
    }
  }

  /// Sums the slots [first, first + count) of the bench.
  window_sums sums_of(size_t first, size_t count) const
  {
    window_sums sums;
    for (size_t i = first; i != first + count; ++i) {
      const slot_record& slot = slots.at(i);
      if (slot.has_dl) {
        ++sums.nof_dl_slots;
        sums.dl_rbs_used += slot.dl_rbs;
        ++sums.dl_bins[std::min(slot.dl_rbs * nof_bins / nof_prbs, nof_bins - 1)];
      }
      if (slot.has_ul) {
        ++sums.nof_ul_slots;
        sums.ul_rbs_used += slot.ul_rbs;
        ++sums.ul_bins[std::min(slot.ul_rbs * nof_bins / nof_prbs, nof_bins - 1)];
      }
      sums.dl_tbs += slot.dl_tbs;
      sums.dl_new_tbs += slot.dl_new_tbs;
      sums.ul_tbs += slot.ul_tbs;
      sums.ul_new_tbs += slot.ul_new_tbs;
    }
    return sums;
  }

  /// Checks a report of \c all_slot_measurements() against the sums of its slots.
  void expect_report(const std::vector<uint8_t>& message, const window_sums& sums) const
  {
    const std::vector<std::optional<int64_t>> values = values_of(message);
    ASSERT_EQ(values.size(), 2 + 2 * nof_bins + 4);
    ASSERT_GT(sums.nof_dl_slots, 0U);
    ASSERT_GT(sums.nof_ul_slots, 0U);
    EXPECT_EQ(values[0], static_cast<int64_t>(100 * sums.dl_rbs_used / (sums.nof_dl_slots * nof_prbs)));
    EXPECT_EQ(values[1], static_cast<int64_t>(100 * sums.ul_rbs_used / (sums.nof_ul_slots * nof_prbs)));
    uint64_t dl_samples = 0;
    uint64_t ul_samples = 0;
    for (unsigned bin = 0; bin != nof_bins; ++bin) {
      EXPECT_EQ(values[2 + bin], static_cast<int64_t>(sums.dl_bins[bin])) << "DL bin " << bin + 1;
      EXPECT_EQ(values[2 + nof_bins + bin], static_cast<int64_t>(sums.ul_bins[bin])) << "UL bin " << bin + 1;
      dl_samples += values[2 + bin].value_or(0);
      ul_samples += values[2 + nof_bins + bin].value_or(0);
    }
    // Every slot of the direction is in one bin.
    EXPECT_EQ(dl_samples, sums.nof_dl_slots);
    EXPECT_EQ(ul_samples, sums.nof_ul_slots);
    EXPECT_EQ(values[2 + 2 * nof_bins], static_cast<int64_t>(sums.dl_new_tbs));
    EXPECT_EQ(values[3 + 2 * nof_bins], static_cast<int64_t>(sums.dl_tbs));
    EXPECT_EQ(values[4 + 2 * nof_bins], static_cast<int64_t>(sums.ul_new_tbs));
    EXPECT_EQ(values[5 + 2 * nof_bins], static_cast<int64_t>(sums.ul_tbs));
  }

  admission subscribe(uint32_t period_ms, const std::vector<meas_request>& requests, report_sink& sink)
  {
    const std::vector<uint8_t> trigger = trigger_of(period_ms);
    const std::vector<uint8_t> action  = style1_action(requests);
    subscription_request       request;
    request.event_trigger     = trigger;
    request.action_definition = action;
    return core->subscribe(request, sink);
  }

  /// Number of subscribers of seam sched.harq, which the core never arms.
  static unsigned harq_seam_subscribers()
  {
    return seams::seam_registry::instance().nof_subscribers(seams::seam_id::sched_harq);
  }

  /// Starts a DU E2 agent that serves the core, and completes its E2 Setup.
  void start_e2_agent()
  {
    cfg                  = config_helpers::make_default_e2ap_config();
    cfg.gnb_id           = {411, 22};
    cfg.plmn             = "00101";
    cfg.gnb_du_id        = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_kpm_enabled = false;
    auto collector       = std::make_unique<e2_node_component_config_collector>(worker, 1);
    collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
    e2agent = create_e2_du_agent(cfg,
                                 e2ap_dependencies{.e2_client                      = client,
                                                   .e2_metrics_var                 = &du_metrics,
                                                   .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                   .du_configurator                = &du_configurator,
                                                   .timers                         = factory,
                                                   .e2_exec                        = worker,
                                                   .node_component_config_provider = std::move(collector),
                                                   .logger         = ocudulog::fetch_basic_logger("TEST"),
                                                   .function_cores = {{ran_function_id, core}}});
    worker.run_pending_tasks();
    e2agent->start();
    worker.run_pending_tasks();
    ASSERT_FALSE(client.tx_pdus.empty());
    setup_request             = client.tx_pdus.back();
    e2_message setup_response = generate_e2_setup_response(get_transaction_id(setup_request.pdu).value());
    setup_response.pdu.successful_outcome()
        .value.e2setup_resp()
        ->ran_functions_accepted[0]
        ->ran_function_id_item()
        .ran_function_id = ran_function_id;
    e2agent->get_e2_interface().handle_message(setup_response);
    worker.run_pending_tasks();
    ASSERT_TRUE(e2agent->is_ric_connected());
    client.tx_pdus.clear();
  }

  /// Sends a RIC Subscription Request and returns true if the agent answered with a RIC Subscription Response.
  bool subscribe_e2(uint32_t requestor_id, const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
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
    worker.run_pending_tasks();
    EXPECT_EQ(client.tx_pdus.size(), 1U);
    const bool admitted =
        not client.tx_pdus.empty() and client.tx_pdus[0].pdu.type().value == e2ap_pdu_c::types_opts::successful_outcome;
    client.tx_pdus.clear();
    return admitted;
  }

  void unsubscribe_e2(uint32_t requestor_id)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_DELETE);
    ric_sub_delete_request_s& req        = msg.pdu.init_msg().value.ric_sub_delete_request();
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 0;
    e2agent->get_e2_interface().handle_message(msg);
    worker.run_pending_tasks();
    client.tx_pdus.clear();
  }

  timer_manager                             timers;
  manual_task_worker                        worker{256};
  timer_factory                             factory;
  std::shared_ptr<seams::seam_drain_worker> seam_worker = std::make_shared<seams::seam_drain_worker>();
  std::shared_ptr<du_kpm_function_core>     core;
  std::vector<rnti_t>                       rntis;
  unsigned                                  nof_prbs          = 0;
  unsigned                                  nof_harq_reports  = 0;
  unsigned                                  nof_puschs        = 0;
  uint64_t                                  nof_snapshots_due = 0;
  std::vector<slot_record>                  slots;

  e2ap_config                    cfg;
  recording_e2_connection_client client;
  dummy_e2_du_metrics            du_metrics;
  dummy_f1ap_ue_id_translator    f1ap_ue_id_mapper;
  dummy_du_configurator          du_configurator;
  std::unique_ptr<e2_agent>      e2agent;
  e2_message                     setup_request;
};

/// Names of the measurements that a RAN function definition advertises for REPORT style 1.
std::vector<std::string> node_level_names(const std::vector<uint8_t>& encoded)
{
  e2sm_kpm_ra_nfunction_description_s description;
  auto                                buffer = byte_buffer::create(encoded).value();
  asn1::cbit_ref                      bref(buffer);
  EXPECT_EQ(asn1::unpack(description, bref), asn1::OCUDUASN_SUCCESS);
  std::vector<std::string> names;
  for (const auto& style : description.ric_report_style_list) {
    if (style.ric_report_style_type == 1) {
      for (const auto& item : style.meas_info_action_list) {
        names.push_back(item.meas_name.to_string());
      }
    }
  }
  return names;
}

bool holds(const std::vector<std::string>& names, const std::string& name)
{
  return std::find(names.begin(), names.end(), name) != names.end();
}

} // namespace

/// The totals, the distributions and the transport block counts of each report are those of the slots of its report
/// period, computed from the results of the scheduler.
TEST_F(scheduler_kpm_slot_test, a_report_holds_the_usage_and_the_transport_blocks_of_the_slots_of_its_period)
{
  static constexpr unsigned period      = 40;
  static constexpr unsigned nof_reports = 5;
  run(20);

  message_sink sink;
  const size_t first      = slots.size();
  auto         subscribed = subscribe(period, all_slot_measurements(), sink);
  ASSERT_NE(subscribed.admitted, nullptr) << subscribed.detail;
  run(period * nof_reports);
  ASSERT_EQ(sink.messages.size(), nof_reports);
  const kpm_slot_source_stats stats = core->slot_source_stats();
  // The PUSCHs that the scheduler granted in the last slots are in the results of the next ones.
  run(20);

  window_sums total;
  for (unsigned i = 0; i != nof_reports; ++i) {
    SCOPED_TRACE(fmt::format("report {}", i));
    const window_sums sums = sums_of(first + i * period, period);
    expect_report(sink.messages[i], sums);
    total.dl_tbs += sums.dl_tbs;
    total.dl_new_tbs += sums.dl_new_tbs;
    total.ul_tbs += sums.ul_tbs;
    total.ul_new_tbs += sums.ul_new_tbs;
  }

  // The bench had traffic and retransmissions in both directions.
  EXPECT_GT(total.dl_new_tbs, 0U);
  EXPECT_GT(total.dl_tbs, total.dl_new_tbs);
  EXPECT_GT(total.ul_new_tbs, 0U);
  EXPECT_GT(total.ul_tbs, total.ul_new_tbs);

  // The counters of the sources are the sums of the same slots, and no snapshot was missed or truncated.
  const window_sums all = sums_of(first, period * nof_reports);
  EXPECT_EQ(stats.nof_snapshots, period * nof_reports);
  EXPECT_EQ(stats.nof_missed_snapshots, 0U);
  EXPECT_EQ(stats.nof_truncated_snapshots, 0U);
  EXPECT_EQ(stats.nof_dl_slots, all.nof_dl_slots);
  EXPECT_EQ(stats.nof_ul_slots, all.nof_ul_slots);
  EXPECT_EQ(stats.dl_rbs_available, all.nof_dl_slots * nof_prbs);
  EXPECT_EQ(stats.ul_rbs_available, all.nof_ul_slots * nof_prbs);
  EXPECT_EQ(stats.dl_rbs_used, all.dl_rbs_used);
  EXPECT_EQ(stats.ul_rbs_used, all.ul_rbs_used);
  EXPECT_EQ(stats.nof_dl_initial_tbs, all.dl_new_tbs);
  EXPECT_EQ(stats.nof_dl_tbs, all.dl_tbs);
  EXPECT_EQ(stats.nof_ul_initial_tbs, all.ul_new_tbs);
  EXPECT_EQ(stats.nof_ul_tbs, all.ul_tbs);
  EXPECT_GT(all.dl_rbs_used, 0U);
  EXPECT_GT(all.ul_rbs_used, 0U);
}

/// Two streams with different report periods read the same counters. Each one measures from its own previous report.
TEST_F(scheduler_kpm_slot_test, streams_with_different_periods_each_measure_their_own_window)
{
  static constexpr unsigned fast_period = 20;
  static constexpr unsigned slow_period = 50;
  run(10);

  message_sink fast_sink;
  message_sink slow_sink;
  const size_t fast_first = slots.size();
  auto         fast       = subscribe(fast_period, all_slot_measurements(), fast_sink);
  ASSERT_NE(fast.admitted, nullptr) << fast.detail;
  run(7);
  const size_t slow_first = slots.size();
  auto         slow       = subscribe(slow_period, all_slot_measurements(), slow_sink);
  ASSERT_NE(slow.admitted, nullptr) << slow.detail;
  EXPECT_EQ(core->stats().nof_streams, 2U);
  // The measurements read the summary of the snapshots, and no seam.
  EXPECT_EQ(harq_seam_subscribers(), 0U);

  run(200);
  ASSERT_EQ(fast_sink.messages.size(), 10U);
  ASSERT_EQ(slow_sink.messages.size(), 4U);
  run(20);

  for (unsigned i = 0; i != 10; ++i) {
    SCOPED_TRACE(fmt::format("report {} of the stream of {} slots", i, fast_period));
    expect_report(fast_sink.messages[i], sums_of(fast_first + i * fast_period, fast_period));
  }
  for (unsigned i = 0; i != 4; ++i) {
    SCOPED_TRACE(fmt::format("report {} of the stream of {} slots", i, slow_period));
    expect_report(slow_sink.messages[i], sums_of(slow_first + i * slow_period, slow_period));
  }

  // A stream that starts later measures from its start, not from the start of the counters.
  message_sink late_sink;
  const size_t late_first = slots.size();
  auto         late       = subscribe(30, all_slot_measurements(), late_sink);
  ASSERT_NE(late.admitted, nullptr) << late.detail;
  run(30);
  ASSERT_EQ(late_sink.messages.size(), 1U);
  run(20);
  expect_report(late_sink.messages[0], sums_of(late_first, 30));
}

/// Without a stream that asks for these measurements the scheduler writes no snapshot. With one it writes the summary
/// of the snapshots, which holds no list, and no seam is armed.
TEST_F(scheduler_kpm_slot_test, the_snapshots_are_read_only_while_a_stream_measures_them_and_only_their_summary)
{
  const auto expect_idle = [this]() {
    const uint64_t              published = control->nof_snapshots();
    const kpm_slot_source_stats before    = core->slot_source_stats();
    EXPECT_FALSE(before.reads_snapshots);
    run(30);
    // The scheduler wrote no snapshot.
    EXPECT_EQ(control->nof_snapshots(), published);
    EXPECT_EQ(core->slot_source_stats().nof_snapshots, before.nof_snapshots);
    EXPECT_EQ(harq_seam_subscribers(), 0U);
  };
  const auto expect_summary = [this]() {
    auto snapshot = std::make_unique<slot_snapshot>();
    ASSERT_TRUE(control->read_snapshot(*snapshot));
    EXPECT_EQ(snapshot->detail, slot_snapshot_detail::summary);
    EXPECT_EQ(snapshot->nof_ues, 0U);
    EXPECT_EQ(snapshot->nof_dl_grants, 0U);
    EXPECT_EQ(harq_seam_subscribers(), 0U);
  };

  // Before the first subscription.
  expect_idle();

  // A stream of measurements of the periodic metrics reads no snapshot.
  message_sink sink;
  auto         periodic = subscribe(10, {{"RRU.PrbAvailDl"}, {"RRU.PrbUsedDl"}}, sink);
  ASSERT_NE(periodic.admitted, nullptr) << periodic.detail;
  expect_idle();

  // A stream of transport block counts reads the summary of the snapshots.
  auto counts = subscribe(10, {{"TB.TotNbrDl"}, {"TB.TotNbrUlInit"}}, sink);
  ASSERT_NE(counts.admitted, nullptr) << counts.detail;
  EXPECT_TRUE(core->slot_source_stats().reads_snapshots);
  uint64_t published = control->nof_snapshots();
  run(30);
  EXPECT_EQ(control->nof_snapshots(), published + 30);
  expect_summary();

  // A stream of a distribution shares the reader. A stream of the usage total keeps it when the first two go.
  auto distribution = subscribe(10, {{"RRU.PrbTotUlDist", 1}}, sink);
  ASSERT_NE(distribution.admitted, nullptr) << distribution.detail;
  auto usage = subscribe(20, {{"RRU.PrbTotDl"}}, sink);
  ASSERT_NE(usage.admitted, nullptr) << usage.detail;
  distribution.admitted.reset();
  counts.admitted.reset();
  EXPECT_TRUE(core->slot_source_stats().reads_snapshots);
  run(30);
  EXPECT_EQ(control->nof_snapshots(), published + 60);
  expect_summary();

  // The reader goes with the last stream that measures from the snapshots.
  usage.admitted.reset();
  expect_idle();
  periodic.admitted.reset();
  expect_idle();

  // A core that goes before its subscriptions releases the reader.
  auto last = subscribe(10, all_slot_measurements(), sink);
  ASSERT_NE(last.admitted, nullptr) << last.detail;
  EXPECT_TRUE(core->slot_source_stats().reads_snapshots);
  core.reset();
  published = control->nof_snapshots();
  run(30);
  EXPECT_EQ(control->nof_snapshots(), published);
  last.admitted.reset();
}

TEST_F(scheduler_kpm_slot_test, e2_and_e3_receive_the_same_octets_of_the_slot_measurements)
{
  static constexpr unsigned period = 25;
  start_e2_agent();
  auto e3 = create_e3_core_function(
      {.ran_function_id = e3sm_kpm_ran_function_id, .ran_function_name = e3sm_kpm_ran_function_name, .core = core});
  ASSERT_NE(e3, nullptr);

  // Both interfaces advertise the measurements, with the bins of the distributions.
  const auto& functions = setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added;
  ASSERT_EQ(functions.size(), 1U);
  EXPECT_EQ(to_octets(functions[0].value().ran_function_item().ran_function_definition), core->definition().encoded);
  EXPECT_EQ(e3->definition().ran_function_data, core->definition().encoded);
  e2sm_kpm_ra_nfunction_description_s description;
  auto                                encoded = byte_buffer::create(core->definition().encoded).value();
  asn1::cbit_ref                      bref(encoded);
  ASSERT_EQ(asn1::unpack(description, bref), asn1::OCUDUASN_SUCCESS);
  unsigned nof_distributions = 0;
  for (const auto& item : description.ric_report_style_list[0].meas_info_action_list) {
    const std::string name = item.meas_name.to_string();
    if (name == "L1M.PHR1" or name == "L1M.ATADist") {
      // The distributions of the scheduler metrics have bins of their own.
      EXPECT_TRUE(item.bin_range_def.is_present()) << name;
      continue;
    }
    if (name != "RRU.PrbTotDlDist" and name != "RRU.PrbTotUlDist") {
      EXPECT_FALSE(item.bin_range_def.is_present()) << name;
      continue;
    }
    ++nof_distributions;
    ASSERT_TRUE(item.bin_range_def.is_present()) << name;
    ASSERT_EQ(item.bin_range_def->bin_range_list_x.size(), nof_bins);
    for (unsigned bin = 0; bin != nof_bins; ++bin) {
      EXPECT_EQ(item.bin_range_def->bin_range_list_x[bin].bin_idx, bin + 1);
      EXPECT_EQ(item.bin_range_def->bin_range_list_x[bin].start_value.value_int(), 10 * bin);
      EXPECT_EQ(item.bin_range_def->bin_range_list_x[bin].end_value.value_int(), 10 * (bin + 1));
    }
  }
  EXPECT_EQ(nof_distributions, 2U);

  run(10);
  const std::vector<uint8_t> trigger = trigger_of(period);
  const std::vector<uint8_t> action  = style1_action(all_slot_measurements());
  const size_t               first   = slots.size();
  ASSERT_TRUE(subscribe_e2(11, trigger, action));
  e3ap_subscription_request request;
  request.ran_function_identifier = e3sm_kpm_ran_function_id;
  request.telemetry_identifiers   = {1};
  ASSERT_TRUE(pack_octet_pair(request.subscription_data, trigger, action));
  e3_subscription_context context;
  auto                    dapp = e3->admit(context, request);
  ASSERT_NE(dapp.subscription, nullptr) << dapp.detail;
  EXPECT_EQ(core->stats().nof_streams, 1U);
  EXPECT_EQ(core->stats().nof_subscriptions, 2U);

  run(3 * period);
  collecting_e3_sink sink;
  dapp.subscription->drain(sink);
  ASSERT_EQ(client.tx_pdus.size(), 3U);
  ASSERT_EQ(sink.payloads.size(), 3U);
  // One collection per report period served both subscribers.
  EXPECT_EQ(core->stats().nof_collections, 3U);
  EXPECT_EQ(core->stats().nof_indications, 6U);
  const std::vector<e2_message> indications = client.tx_pdus;
  run(20);

  for (unsigned i = 0; i != 3; ++i) {
    SCOPED_TRACE(fmt::format("report {}", i));
    const ric_ind_s&     indication = indications[i].pdu.init_msg().value.ric_ind();
    std::vector<uint8_t> header;
    std::vector<uint8_t> message;
    ASSERT_TRUE(unpack_octet_pair(header, message, sink.payloads[i]));
    EXPECT_EQ(header, to_octets(indication->ric_ind_hdr));
    EXPECT_EQ(message, to_octets(indication->ric_ind_msg));
    expect_report(message, sums_of(first + i * period, period));
  }

  // The reader of the snapshots goes with the last of the two subscribers.
  dapp.subscription.reset();
  EXPECT_TRUE(core->slot_source_stats().reads_snapshots);
  unsubscribe_e2(11);
  EXPECT_FALSE(core->slot_source_stats().reads_snapshots);
}

/// The bins of a distribution may be the labels of one measurement information item, as RICs build them (FlexRIC's
/// KPM monitor): the report then holds one record per label, the same values as with one item per bin.
TEST_F(scheduler_kpm_slot_test, the_bins_of_a_distribution_in_one_item_are_reported_one_record_per_bin)
{
  static constexpr unsigned period = 20;
  run(10);

  message_sink per_item_sink;
  message_sink one_item_sink;
  const size_t first    = slots.size();
  auto         per_item = subscribe(period, all_slot_measurements(), per_item_sink);
  ASSERT_NE(per_item.admitted, nullptr) << per_item.detail;

  // The same measurements, each distribution as one item whose labels are its bins in order.
  std::vector<meas_request>    requests = {{"RRU.PrbTotDl"},
                                           {"RRU.PrbTotUl"},
                                           {"RRU.PrbTotDlDist", 1},
                                           {"RRU.PrbTotUlDist", 1},
                                           {"TB.TotNbrDlInitial"},
                                           {"TB.TotNbrDl"},
                                           {"TB.TotNbrUlInit"},
                                           {"TB.TotNbrUl"}};
  e2sm_kpm_action_definition_s grouped  = style1_action_of(requests);
  auto&                        format1  = grouped.action_definition_formats.action_definition_format1();
  for (unsigned item : {2U, 3U}) {
    for (unsigned bin = 2; bin <= nof_bins; ++bin) {
      label_info_item_s label{};
      label.meas_label.dist_bin_x_present = true;
      label.meas_label.dist_bin_x         = bin;
      format1.meas_info_list[item].label_info_list.push_back(label);
    }
  }
  const std::vector<uint8_t> trigger = trigger_of(period);
  const std::vector<uint8_t> action  = pack_e2sm(grouped);
  subscription_request       request;
  request.event_trigger     = trigger;
  request.action_definition = action;
  auto one_item             = core->subscribe(request, one_item_sink);
  ASSERT_NE(one_item.admitted, nullptr) << one_item.detail;

  run(5 * period);
  ASSERT_EQ(per_item_sink.messages.size(), 5U);
  ASSERT_EQ(one_item_sink.messages.size(), 5U);
  run(20);
  for (unsigned i = 0; i != 5; ++i) {
    SCOPED_TRACE(fmt::format("report {}", i));
    EXPECT_EQ(values_of(one_item_sink.messages[i]).size(), 6 + 2 * nof_bins);
    EXPECT_EQ(values_of(one_item_sink.messages[i]), values_of(per_item_sink.messages[i]));
    expect_report(one_item_sink.messages[i], sums_of(first + i * period, period));
  }
}

/// The mean PRBs used for data traffic per slice: the labels sliceID and plmnID select the RRM policy members of the
/// cell, whose RBs the scheduler states in the snapshots of the grants level, which a stream with such a label asks
/// for. The UEs of the bench are in slice (1, 2), slice (1, 1) has none.
TEST_F(scheduler_kpm_slot_test, the_prbs_used_per_slice_are_those_of_the_ues_of_the_slice)
{
  static constexpr unsigned period = 40;
  run(20);
  // Without a labelled stream the snapshots are of the summary level.
  message_sink plain_sink;
  auto         plain = subscribe(period, {{"RRU.PrbTotDl"}}, plain_sink);
  ASSERT_NE(plain.admitted, nullptr) << plain.detail;
  run(5);
  auto snapshot = std::make_unique<slot_snapshot>();
  ASSERT_TRUE(control->read_snapshot(*snapshot));
  EXPECT_EQ(snapshot->detail, slot_snapshot_detail::summary);

  // One item per direction, whose labels are slice (1, 2), slice (1, 1) and the PLMN of the cell.
  e2sm_kpm_action_definition_s action  = style1_action_of({{"RRU.PrbUsedDl"}, {"RRU.PrbUsedUl"}});
  auto&                        format1 = action.action_definition_formats.action_definition_format1();
  for (auto& item : format1.meas_info_list) {
    item.label_info_list.resize(3);
    item.label_info_list[0].meas_label = slice_label(1, 2);
    item.label_info_list[1].meas_label = slice_label(1, 1);
    item.label_info_list[2].meas_label = plmn_label();
  }
  const std::vector<uint8_t> trigger = trigger_of(period);
  const std::vector<uint8_t> encoded = pack_e2sm(action);
  subscription_request       request;
  request.event_trigger     = trigger;
  request.action_definition = encoded;
  message_sink sink;
  const size_t first      = slots.size();
  auto         subscribed = core->subscribe(request, sink);
  ASSERT_NE(subscribed.admitted, nullptr) << subscribed.detail;
  run(3 * period);
  ASSERT_EQ(sink.messages.size(), 3U);
  ASSERT_TRUE(control->read_snapshot(*snapshot));
  EXPECT_EQ(snapshot->detail, slot_snapshot_detail::grants);
  run(20);

  for (unsigned i = 0; i != 3; ++i) {
    SCOPED_TRACE(fmt::format("report {}", i));
    const window_sums                         sums   = sums_of(first + i * period, period);
    const std::vector<std::optional<int64_t>> values = values_of(sink.messages[i]);
    ASSERT_EQ(values.size(), 6U);
    ASSERT_GT(sums.dl_rbs_used, 0U);
    ASSERT_GT(sums.ul_rbs_used, 0U);
    EXPECT_EQ(values[0], static_cast<int64_t>(sums.dl_rbs_used / sums.nof_dl_slots));
    EXPECT_EQ(values[1], 0);
    EXPECT_EQ(values[2], values[0]);
    EXPECT_EQ(values[3], static_cast<int64_t>(sums.ul_rbs_used / sums.nof_ul_slots));
    EXPECT_EQ(values[4], 0);
    EXPECT_EQ(values[5], values[3]);
  }

  // The grants level goes with the labelled stream.
  subscribed.admitted.reset();
  run(5);
  ASSERT_TRUE(control->read_snapshot(*snapshot));
  EXPECT_EQ(snapshot->detail, slot_snapshot_detail::summary);

  // The RBs of a slice are those of the cell: a UE-level style and a 5QI label are refused.
  e2sm_kpm_action_definition_s five_qi = style1_action_of({{"RRU.PrbUsedDl"}});
  auto&                        five_qi_label =
      five_qi.action_definition_formats.action_definition_format1().meas_info_list[0].label_info_list[0];
  five_qi_label.meas_label                  = meas_label_s{};
  five_qi_label.meas_label.five_qi_present  = true;
  five_qi_label.meas_label.five_qi          = 9;
  const std::vector<uint8_t> five_qi_action = pack_e2sm(five_qi);
  request.action_definition                 = five_qi_action;
  EXPECT_EQ(core->subscribe(request, sink).admitted, nullptr);
  e2sm_kpm_action_definition_s per_ue;
  per_ue.ric_style_type                              = 2;
  auto& format2                                      = per_ue.action_definition_formats.set_action_definition_format2();
  format2.ue_id.set_gnb_du_ue_id().gnb_cu_ue_f1ap_id = 0;
  format2.subscript_info                             = format1;
  format2.subscript_info.meas_info_list.resize(1);
  const std::vector<uint8_t> per_ue_action = pack_e2sm(per_ue);
  request.action_definition                = per_ue_action;
  EXPECT_EQ(core->subscribe(request, sink).admitted, nullptr);
}

/// A node advertises and admits a measurement only with its source, and a distribution only by its own bins.
/// Values of the measurement record of an indication message of format 1, integer or real. A record without a value
/// is empty.
static std::vector<std::optional<double>> numbers_of(const std::vector<uint8_t>& message)
{
  std::vector<std::optional<double>> values;
  e2sm_kpm_ind_msg_s                 decoded;
  auto                               buffer = byte_buffer::create(message).value();
  asn1::cbit_ref                     bref(buffer);
  EXPECT_EQ(asn1::unpack(decoded, bref), asn1::OCUDUASN_SUCCESS);
  for (const meas_record_item_c& item : decoded.ind_msg_formats.ind_msg_format1().meas_data[0].meas_record) {
    if (item.type().value == meas_record_item_c::types_opts::integer) {
      values.emplace_back(static_cast<double>(item.integer()));
    } else if (item.type().value == meas_record_item_c::types_opts::real) {
      values.emplace_back(item.real().value);
    } else {
      values.emplace_back(std::nullopt);
    }
  }
  return values;
}

// TS 28.552, Sections 5.1.1.2.9, 5.1.1.2.10 and 5.1.1.30.3 to 5.1.1.30.6, from the summary of the slot snapshots: the
// peak RBs of UE data in a slot of the period, the layers per RB of the PDSCHs and PUSCHs, and the mean over the slots
// with a grant of their largest number of layers. Each report holds exactly what the scheduler decided in its slots.
TEST_F(scheduler_kpm_slot_test, the_peak_rbs_and_the_layers_of_a_report_are_those_of_the_slots_of_its_period)
{
  static constexpr unsigned period      = 40;
  static constexpr unsigned nof_reports = 3;
  run(20);

  message_sink sink;
  const size_t first      = slots.size();
  auto         subscribed = subscribe(period,
                                      {{"RRU.MaxPrbUsedDl"},
                                       {"RRU.MaxPrbUsedUl"},
                                       {"CARR.AverageLayersDl"},
                                       {"CARR.AverageLayersUl"},
                                       {"RRU.MaxLayerDlMimo"},
                                       {"RRU.MaxLayerUlMimo"}},
                              sink);
  ASSERT_NE(subscribed.admitted, nullptr) << subscribed.detail;
  run(period * nof_reports);
  ASSERT_EQ(sink.messages.size(), nof_reports);

  for (unsigned i = 0; i != nof_reports; ++i) {
    SCOPED_TRACE(fmt::format("report {}", i));
    unsigned peak_dl = 0, peak_ul = 0;
    uint64_t dl_layer_rbs = 0, ul_layer_rbs = 0, dl_rbs = 0, ul_rbs = 0;
    uint64_t dl_max_sum = 0, ul_max_sum = 0, dl_grant_slots = 0, ul_grant_slots = 0;
    for (size_t j = first + i * period; j != first + (i + 1) * period; ++j) {
      const slot_record& slot = slots.at(j);
      if (slot.has_dl) {
        peak_dl = std::max(peak_dl, slot.dl_rbs);
      }
      if (slot.has_ul) {
        peak_ul = std::max(peak_ul, slot.ul_rbs);
      }
      dl_layer_rbs += slot.dl_layer_rbs;
      ul_layer_rbs += slot.ul_layer_rbs;
      dl_rbs += slot.dl_rbs;
      ul_rbs += slot.ul_rbs;
      if (slot.dl_max_layers != 0) {
        ++dl_grant_slots;
        dl_max_sum += slot.dl_max_layers;
      }
      if (slot.ul_max_layers != 0) {
        ++ul_grant_slots;
        ul_max_sum += slot.ul_max_layers;
      }
    }
    ASSERT_GT(dl_rbs, 0U);
    ASSERT_GT(ul_rbs, 0U);
    const std::vector<std::optional<double>> values = numbers_of(sink.messages[i]);
    ASSERT_EQ(values.size(), 6U);
    EXPECT_EQ(values[0], static_cast<double>(peak_dl));
    EXPECT_EQ(values[1], static_cast<double>(peak_ul));
    EXPECT_EQ(values[2], static_cast<double>(dl_layer_rbs) / static_cast<double>(dl_rbs));
    EXPECT_EQ(values[3], static_cast<double>(ul_layer_rbs) / static_cast<double>(ul_rbs));
    EXPECT_EQ(values[4], static_cast<double>(dl_max_sum) / static_cast<double>(dl_grant_slots));
    EXPECT_EQ(values[5], static_cast<double>(ul_max_sum) / static_cast<double>(ul_grant_slots));
    // The bench has one layer per grant.
    EXPECT_EQ(values[2], 1.0);
    EXPECT_GT(values[0].value_or(0), 0.0);
  }
}

TEST_F(scheduler_kpm_slot_test, a_measurement_is_advertised_and_admitted_only_with_its_source)
{
  static const char* const prb_names[] = {"RRU.PrbTotDlDist",
                                          "RRU.PrbTotUlDist",
                                          "RRU.MaxPrbUsedDl",
                                          "RRU.MaxPrbUsedUl",
                                          "CARR.AverageLayersDl",
                                          "CARR.AverageLayersUl",
                                          "RRU.MaxLayerDlMimo",
                                          "RRU.MaxLayerUlMimo"};
  static const char* const tb_names[]  = {"TB.TotNbrDlInitial", "TB.TotNbrDl", "TB.TotNbrUlInit", "TB.TotNbrUl"};
  message_sink             sink;

  const std::vector<std::string> with_plane = node_level_names(core->definition().encoded);
  for (const char* name : prb_names) {
    EXPECT_TRUE(holds(with_plane, name)) << name;
  }
  for (const char* name : tb_names) {
    EXPECT_TRUE(holds(with_plane, name)) << name;
  }

  // Without a slot control plane: no distribution and no transport block count, and the usage total is that of the
  // periodic metrics of the scheduler, which reads no snapshot.
  core                                    = make_core(false);
  const std::vector<std::string> no_plane = node_level_names(core->definition().encoded);
  for (const char* name : prb_names) {
    EXPECT_FALSE(holds(no_plane, name)) << name;
    EXPECT_EQ(subscribe(10, {{name, 1}}, sink).admitted, nullptr) << name;
    EXPECT_EQ(subscribe(10, {{name}}, sink).admitted, nullptr) << name;
  }
  for (const char* name : tb_names) {
    EXPECT_FALSE(holds(no_plane, name)) << name;
    EXPECT_EQ(subscribe(10, {{name}}, sink).admitted, nullptr) << name;
  }
  EXPECT_TRUE(holds(no_plane, "RRU.PrbTotDl"));
  auto periodic = subscribe(10, {{"RRU.PrbTotDl"}}, sink);
  ASSERT_NE(periodic.admitted, nullptr) << periodic.detail;
  EXPECT_FALSE(core->slot_source_stats().reads_snapshots);
  periodic.admitted.reset();

  core = make_core();
  // A distribution is served by bin, at the E2 node level: no label, a bin that the node does not count and a UE-level
  // style are refused; two bins in one item are served, one record per bin.
  EXPECT_EQ(subscribe(10, {{"RRU.PrbTotDlDist"}}, sink).admitted, nullptr);
  EXPECT_EQ(subscribe(10, {{"RRU.PrbTotDlDist", nof_bins + 1}}, sink).admitted, nullptr);
  EXPECT_NE(subscribe(10, {{"RRU.PrbTotDlDist", nof_bins}}, sink).admitted, nullptr);
  e2sm_kpm_action_definition_s two_bins = style1_action_of({{"RRU.PrbTotDlDist", 1}});
  auto&                        format1  = two_bins.action_definition_formats.action_definition_format1();
  label_info_item_s            second{};
  second.meas_label.dist_bin_x_present = true;
  second.meas_label.dist_bin_x         = 2;
  format1.meas_info_list[0].label_info_list.push_back(second);
  const std::vector<uint8_t> trigger = trigger_of(10);
  std::vector<uint8_t>       action  = pack_e2sm(two_bins);
  subscription_request       request;
  request.event_trigger     = trigger;
  request.action_definition = action;
  EXPECT_NE(core->subscribe(request, sink).admitted, nullptr);
  // A bin and a label that is not a bin in one item are refused.
  e2sm_kpm_action_definition_s bin_and_no_label = style1_action_of({{"RRU.PrbTotDlDist", 1}});
  label_info_item_s            no_label{};
  no_label.meas_label.no_label_present = true;
  no_label.meas_label.no_label         = meas_label_s::no_label_opts::true_value;
  bin_and_no_label.action_definition_formats.action_definition_format1().meas_info_list[0].label_info_list.push_back(
      no_label);
  action                    = pack_e2sm(bin_and_no_label);
  request.action_definition = action;
  EXPECT_EQ(core->subscribe(request, sink).admitted, nullptr);
  // A transport block count has no bin.
  EXPECT_EQ(subscribe(10, {{"TB.TotNbrDl", 1}}, sink).admitted, nullptr);

  // Bin ranges in the action definition are admitted when they are those of the node.
  e2sm_kpm_action_definition_s with_ranges = style1_action_of({{"RRU.PrbTotDlDist", 3}});
  auto&                        ranges      = with_ranges.action_definition_formats.action_definition_format1();
  ranges.dist_meas_bin_range_info          = asn1::copy_ptr<dist_meas_bin_range_list_l>(new dist_meas_bin_range_list_l);
  dist_meas_bin_range_item_s item;
  item.meas_type.set_meas_name().from_string("RRU.PrbTotDlDist");
  for (unsigned bin = 0; bin != nof_bins; ++bin) {
    bin_range_item_s range;
    range.bin_idx                     = bin + 1;
    range.start_value.set_value_int() = 10 * bin;
    range.end_value.set_value_int()   = 10 * (bin + 1);
    item.bin_range_def.bin_range_list_x.push_back(range);
  }
  ranges.dist_meas_bin_range_info->push_back(item);
  action                    = pack_e2sm(with_ranges);
  request.action_definition = action;
  EXPECT_NE(core->subscribe(request, sink).admitted, nullptr);
  (*ranges.dist_meas_bin_range_info)[0].bin_range_def.bin_range_list_x[4].end_value.set_value_int() = 55;
  action                    = pack_e2sm(with_ranges);
  request.action_definition = action;
  EXPECT_EQ(core->subscribe(request, sink).admitted, nullptr);

  EXPECT_EQ(core->stats().nof_streams, 0U);
  EXPECT_FALSE(core->slot_source_stats().reads_snapshots);
  EXPECT_EQ(harq_seam_subscribers(), 0U);
}
