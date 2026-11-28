// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the slice policy core on the scheduler test bench: the same quota through E2SM-RC, E2SM-CCC and
/// the E3 function E3SM-RC, and the consistency of the stored configuration with the scheduler.

#include "lib/dapp/e3/ran_functions/rc_function.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_action_du_executor.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_report_service.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_control_action_du_executor.h"
#include "lib/e2/e2sm/e2sm_slice_policy.h"
#include "scheduler_slot_control_test_bench.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/dapp/e3/e3sm_rc.h"
#include "ocudu/e2/e2ap_configuration_helpers.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/support/async/async_test_utils.h"

using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

/// Stored slice configuration that a test reads, as the DU manager keeps it.
class recording_store final : public slice_policy_store
{
public:
  void commit(du_cell_index_t cell_index, const std::vector<slice_policy_limits>& limits) override
  {
    commits.push_back(limits);
    for (const auto& item : limits) {
      for (auto& kept : stored) {
        if (kept.rrc_member == item.rrc_member) {
          kept.rbs = item.rbs;
        }
      }
    }
  }

  std::vector<slice_policy_limits> read(du_cell_index_t cell_index) override { return stored; }

  std::vector<slice_policy_limits>              stored;
  std::vector<std::vector<slice_policy_limits>> commits;
};

class collecting_completer final : public dapp::e3::e3_control_completer
{
public:
  void complete(uint64_t token, dapp::e3::e3_control_outcome outcome) noexcept override
  {
    done.emplace_back(token, std::move(outcome));
  }

  std::vector<std::pair<uint64_t, dapp::e3::e3_control_outcome>> done;
};

/// Limits of the slices of one slot, as the snapshot of the slot states them.
struct slot_view {
  uint64_t            slot_count = 0;
  slot_time           slot;
  slot_snapshot_slice srb{};
  slot_snapshot_slice default_drb{};
  slot_snapshot_slice slice1{};
  slot_snapshot_slice slice2{};
};

/// What a control over one interface gave: the slot that the interface reports, and the slot of the first snapshot
/// that shows the limits.
struct control_result {
  bool      positive = false;
  slot_time applied_slot;
  uint64_t  applied_utc_ns = 0;
  /// Text of the outcome for the audit log.
  std::string detail;
};

/// \brief Scheduler of the test bench with the slice policy core, its three adapters and a stored configuration.
///
/// The cell has the slices {1, 1}, configured with 10 to 20 RBs, and {1, 2}, without a limit.
class slice_bench : public scheduler_slot_control_test_bench
{
public:
  // Every bench starts at the same slot, so that the slots of two benches can be compared.
  slice_bench() : scheduler_slot_control_test_bench(slot_point{1, 500, 0})
  {
    nof_prbs = static_cast<uint16_t>(cell_cfg().nof_dl_prbs);
    nr_cgi   = {plmn_identity::test_value(), nr_cell_identity::create(6733824).value()};

    store.stored = {{get_rrm_policy(1, 1), {slice1_min_rbs, slice1_max_rbs}}, {get_rrm_policy(1, 2), {0, nof_prbs}}};

    slice_policy_config config;
    config.slot_control = plane;
    config.cells        = {{to_du_cell_index(0), nr_cgi, nof_prbs, store.stored}};
    service             = create_slice_policy_service(config);
    service->set_store(&store);

    dapp::e3::e3ap_rc_control_config rc_config;
    rc_config.enabled      = true;
    rc_config.slice_policy = service;
    e3_function            = dapp::e3::create_rc_function(plane, rc_config);

    rc_executor = std::make_unique<e2sm_rc_control_action_2_6_du_executor>(
        du_configurator, ue_ids, service, timer_factory{timers, worker});
    ccc_executor = std::make_unique<e2sm_ccc_control_o_rrm_policy_ratio_executor>(
        du_configurator, worker, service, timer_factory{timers, worker});

    control->subscribe_snapshot();
    rnti = add_slice_ue(get_nssai(1, 1));
    step();
  }

  ~slice_bench()
  {
    control->unsubscribe_snapshot();
    service->set_store(nullptr);
  }

  /// Runs one slot of the scheduler, then the timers and the executor of the E2 agent, and returns the slot.
  slot_view step()
  {
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 100000});
    run_slot();
    timers.tick();
    worker.run_pending_tasks();
    e3_function->poll(e3_completer);

    auto snapshot = std::make_unique<slot_snapshot>();
    EXPECT_TRUE(control->read_snapshot(*snapshot));
    slot_view view;
    view.slot_count  = snapshot->clock.slot_count;
    view.slot        = snapshot->clock.slot;
    view.srb         = snapshot->slices[0];
    view.default_drb = snapshot->slices[1];
    view.slice1      = snapshot->slices[2];
    view.slice2      = snapshot->slices[3];
    last             = view;
    return view;
  }

  unsigned rbs_of(unsigned ratio) const { return static_cast<int>((1.0 * ratio / 100) * nof_prbs); }

  /// Slot that lies the given number of slots after the last one that the scheduler decided.
  slot_time slot_after(unsigned nof_slots) const
  {
    slot_point_extended slot = to_slot_point_extended(last.slot);
    slot += nof_slots;
    return to_slot_time(slot);
  }

  static rrm_policy_ratio_group group(unsigned sd, unsigned minimum, unsigned maximum, unsigned dedicated = 0)
  {
    rrm_policy_ratio_group result;
    result.policy_members_list = {get_rrm_policy(1, sd)};
    result.dedicated_ratio     = dedicated;
    result.minimum_ratio       = minimum;
    result.maximum_ratio       = maximum;
    return result;
  }

  /// Sends the quota of slice {1, sd} through the core itself and returns the outcome once the scheduler acted.
  slice_policy_outcome
  apply(rrm_policy_ratio_group quota, std::optional<slot_target> target = std::nullopt, uint32_t validity = 0)
  {
    std::optional<slice_policy_outcome> outcome;
    slice_policy_request                request;
    request.origin.interface = control_interface::local;
    request.groups           = {std::move(quota)};
    request.target           = target;
    request.validity_slots   = validity;
    service->execute(request, [&outcome](const slice_policy_outcome& result) { outcome = result; });
    for (unsigned i = 0; i != 64 and not outcome.has_value(); ++i) {
      step();
      service->poll();
    }
    EXPECT_TRUE(outcome.has_value());
    return outcome.value_or(slice_policy_outcome{});
  }

  /// Sends the quota of slice {1, 1} as E2SM-RC CONTROL style 2 action 6 and returns the answer.
  control_result
  control_over_e2_rc(unsigned minimum, unsigned maximum, std::optional<slot_time> target, unsigned ric_index = 0)
  {
    e2_message message = generate_ric_control_request_style2_action6(logger, {group(1, minimum, maximum)});
    e2sm_ric_control_request request =
        rc_packer.handle_packed_ric_control_request(message.pdu.init_msg().value.ric_ctrl_request());
    request.ric_index = ric_index;
    if (target.has_value()) {
      auto& list = std::get<asn1::e2sm::e2sm_rc_ctrl_msg_s>(request.request_ctrl_msg)
                       .ric_ctrl_msg_formats.ctrl_msg_format1()
                       .ran_p_list;
      const auto append = [&list](e2sm_rc_slot_param id, int64_t value) {
        asn1::e2sm::e2sm_rc_ctrl_msg_format1_item_s item;
        item.ran_param_id                                                                   = static_cast<uint64_t>(id);
        item.ran_param_value_type.set_ran_p_choice_elem_false().ran_param_value_present     = true;
        item.ran_param_value_type.ran_p_choice_elem_false().ran_param_value.set_value_int() = value;
        list.push_back(item);
      };
      append(e2sm_rc_slot_param::target_hyper_sfn, target->hyper_sfn);
      append(e2sm_rc_slot_param::target_sfn, target->sfn);
      append(e2sm_rc_slot_param::target_slot, target->slot);
    }
    EXPECT_TRUE(rc_executor->ric_control_action_supported(request));
    auto                                          task = rc_executor->execute_ric_control_action(request);
    lazy_task_launcher<e2sm_ric_control_response> launcher(task);
    for (unsigned i = 0; i != 64 and not task.ready(); ++i) {
      step();
    }
    control_result result;
    if (not task.ready()) {
      ADD_FAILURE() << "the RIC Control procedure did not complete";
      return result;
    }
    const e2sm_ric_control_response response = task.get();
    result.positive                          = response.success;
    result.detail                            = response.detail;
    // The outcome is read from the octets that the RIC receives.
    const e2_ric_control_response packed = rc_packer.pack_ric_control_response(response);
    const auto& octets = response.success ? packed.ack->ric_ctrl_outcome : packed.failure->ric_ctrl_outcome;
    EXPECT_TRUE(response.success ? packed.ack->ric_ctrl_outcome_present : packed.failure->ric_ctrl_outcome_present);
    asn1::e2sm::e2sm_rc_ctrl_outcome_s outcome;
    asn1::cbit_ref                     bref(octets);
    EXPECT_EQ(asn1::unpack(outcome, bref), asn1::OCUDUASN_SUCCESS);
    result.applied_slot.numerology = last.slot.numerology;
    for (const auto& item : outcome.ric_ctrl_outcome_formats.ctrl_outcome_format1().ran_p_list) {
      const int64_t value = item.ran_param_value.value_int();
      switch (static_cast<e2sm_rc_slot_param>(item.ran_param_id)) {
        case e2sm_rc_slot_param::applied_hyper_sfn:
          result.applied_slot.hyper_sfn = static_cast<uint16_t>(value);
          break;
        case e2sm_rc_slot_param::applied_sfn:
          result.applied_slot.sfn = static_cast<uint16_t>(value);
          break;
        case e2sm_rc_slot_param::applied_slot:
          result.applied_slot.slot = static_cast<uint16_t>(value);
          break;
        case e2sm_rc_slot_param::applied_slot_utc_ns:
          result.applied_utc_ns = static_cast<uint64_t>(value);
          break;
        default:
          ADD_FAILURE() << "unexpected outcome parameter " << item.ran_param_id;
          break;
      }
    }
    return result;
  }

  /// Sends the quota of slice {1, 1} as the O-RRMPolicyRatio structure of E2SM-CCC and returns the answer.
  control_result control_over_e2_ccc(unsigned minimum, unsigned maximum)
  {
    using namespace asn1::e2sm_ccc;
    ric_ctrl_hdr_s hdr;
    hdr.ctrl_hdr_format.ctrl_hdr_format1().ric_style_type = 2;
    ric_ctrl_msg_s msg;
    auto&          format2 = msg.ctrl_msg_format.set_ctrl_msg_format2();
    format2.list_of_cells_ctrl.resize(1);
    auto& cell = format2.list_of_cells_ctrl.back();
    auto& cgi  = cell.cell_global_id.set_nr_cgi();
    cgi.nr_cell_id.from_number(nr_cgi.nci.value());
    cgi.plmn_id.mcc_present = true;
    cgi.plmn_id.mcc.from_string("001");
    cgi.plmn_id.mnc_present = true;
    cgi.plmn_id.mnc.from_string("01");
    cell.list_of_cfg_structures.resize(1);
    auto& structure = cell.list_of_cfg_structures[0];
    structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
    auto& policy                        = structure.new_values_of_attributes.ran_cfg_structure.set_o_rrm_policy_ratio();
    policy.res_type_present             = true;
    policy.res_type                     = res_type_opts::prb_dl;
    policy.rrm_policy_min_ratio_present = true;
    policy.rrm_policy_min_ratio         = minimum;
    policy.rrm_policy_max_ratio_present = true;
    policy.rrm_policy_max_ratio         = maximum;
    policy.rrm_policy_ded_ratio_present = true;
    policy.rrm_policy_ded_ratio         = 0;
    policy.rrm_policy_member_list.resize(1);
    auto& member               = policy.rrm_policy_member_list.back();
    member.plmn_id_present     = true;
    member.plmn_id.mcc_present = true;
    member.plmn_id.mcc.from_string("001");
    member.plmn_id.mnc_present = true;
    member.plmn_id.mnc.from_string("01");
    member.snssai_present     = true;
    member.snssai.sst_present = true;
    member.snssai.sst         = 1;
    member.snssai.sd_present  = true;
    member.snssai.sd.from_number(1);

    e2sm_ric_control_request request = {};
    request.service_model            = e2sm_service_model_t::CCC;
    request.request_ctrl_hdr         = hdr;
    request.request_ctrl_msg         = msg;
    EXPECT_TRUE(ccc_executor->ric_control_action_supported(request));
    auto                                          task = ccc_executor->execute_ric_control_action(request);
    lazy_task_launcher<e2sm_ric_control_response> launcher(task);
    for (unsigned i = 0; i != 64 and not task.ready(); ++i) {
      step();
    }
    control_result result;
    if (not task.ready()) {
      ADD_FAILURE() << "the RIC Control procedure did not complete";
      return result;
    }
    const e2sm_ric_control_response response = task.get();
    result.positive                          = response.success;
    const auto& outcome = std::get<ctrl_outcome_format_c>(response.ric_ctrl_outcome).ctrl_outcome_format2();
    if (response.success) {
      const auto& accepted = outcome.list_of_cells_for_ctrl_outcome[0].ran_cfg_structures_accepted_list;
      EXPECT_EQ(accepted.size(), 1U);
      // E2SM-CCC states the application as a time stamp: it is turned back into nanoseconds of the same instant.
      if (accepted.size() != 0 and accepted[0].applied_timestamp_present) {
        const auto&    stamp = accepted[0].applied_timestamp;
        const uint64_t seconds =
            (uint64_t{stamp[0]} << 24U) | (uint64_t{stamp[1]} << 16U) | (uint64_t{stamp[2]} << 8U) | stamp[3];
        const uint64_t fraction =
            (uint64_t{stamp[4]} << 24U) | (uint64_t{stamp[5]} << 16U) | (uint64_t{stamp[6]} << 8U) | stamp[7];
        result.applied_utc_ns = (seconds - 2208988800ULL) * 1'000'000'000ULL + ((fraction * 1'000'000'000ULL) >> 32U);
      }
    }
    return result;
  }

  /// Sends the quota of slice {1, 1} as control 1 of the E3 function E3SM-RC and returns the answer.
  control_result control_over_e3(unsigned                                  minimum,
                                 unsigned                                  maximum,
                                 std::optional<dapp::e3::e3ap_time_target> target,
                                 std::optional<uint32_t>                   validity = std::nullopt,
                                 uint32_t                                  sd       = 1)
  {
    using namespace dapp::e3;
    e3rc_policy_member member;
    member.plmn_identity = plmn_identity::test_value().to_bytes();
    member.sst           = 1;
    member.sd            = sd;
    e3rc_control_message message;
    message.rrm_policy_ratio_list.push_back(
        {{member}, static_cast<uint8_t>(minimum), static_cast<uint8_t>(maximum), 0});
    auto encoded = e3rc_codec::encode(message);
    EXPECT_TRUE(encoded) << encoded.detail;
    e3_control_request request;
    request.peer.dapp_id                      = 1;
    request.token                             = ++e3_token;
    request.control_id                        = e3rc_control_slice_prb_quota;
    request.data                              = *encoded.value;
    request.target_time                       = target;
    request.validity_slots                    = validity;
    std::optional<e3_control_outcome> outcome = e3_function->execute(request);
    for (unsigned i = 0; i != 64 and not outcome.has_value(); ++i) {
      step();
      for (auto& item : e3_completer.done) {
        if (item.first == e3_token) {
          outcome = item.second;
        }
      }
    }
    control_result result;
    if (not outcome.has_value()) {
      ADD_FAILURE() << "the E3 control was not answered";
      return result;
    }
    result.positive = outcome->positive;
    if (outcome->applied_time.has_value()) {
      result.applied_slot.hyper_sfn  = outcome->applied_time->hyper_frame.value_or(0);
      result.applied_slot.sfn        = outcome->applied_time->frame;
      result.applied_slot.slot       = outcome->applied_time->slot;
      result.applied_slot.numerology = last.slot.numerology;
      result.applied_utc_ns          = outcome->applied_time->utc_ns.value_or(0);
    }
    return result;
  }

  /// Checks that the scheduler has the limits of the stored configuration for the two configured slices.
  void expect_scheduler_equals_stored(const slot_view& view) const
  {
    EXPECT_EQ(view.slice1.ded_rbs, store.stored[0].rbs.dedicated());
    EXPECT_EQ(view.slice1.min_rbs, store.stored[0].rbs.min());
    EXPECT_EQ(view.slice1.max_rbs, store.stored[0].rbs.max());
    EXPECT_EQ(view.slice2.ded_rbs, store.stored[1].rbs.dedicated());
    EXPECT_EQ(view.slice2.min_rbs, store.stored[1].rbs.min());
    EXPECT_EQ(view.slice2.max_rbs, store.stored[1].rbs.max());
  }

  ocudulog::basic_logger& logger   = ocudulog::fetch_basic_logger("TEST");
  uint16_t                nof_prbs = 0;
  nr_cell_global_id_t     nr_cgi;
  rnti_t                  rnti = rnti_t::INVALID_RNTI;
  recording_store         store;
  slot_view               last;

  std::shared_ptr<slice_policy_service>      service;
  std::shared_ptr<dapp::e3::e3_ran_function> e3_function;
  collecting_completer                       e3_completer;
  uint64_t                                   e3_token = 100;

  timer_manager                                                 timers;
  manual_task_worker                                            worker{64};
  dummy_du_configurator                                         du_configurator;
  dummy_f1ap_ue_id_translator                                   ue_ids;
  e2sm_rc_asn1_packer                                           rc_packer;
  std::unique_ptr<e2sm_rc_control_action_2_6_du_executor>       rc_executor;
  std::unique_ptr<e2sm_ccc_control_o_rrm_policy_ratio_executor> ccc_executor;
};

/// What one interface left behind after a control at the next slot.
struct parity_record {
  control_result                                answer;
  uint64_t                                      first_slot_with_limits = 0;
  slot_time                                     first_slot;
  slot_view                                     before;
  slot_view                                     after;
  std::vector<std::vector<slice_policy_limits>> commits;
  slice_policy_state                            state;
};

enum class interface { e2_rc, e2_ccc, e3 };

/// Runs a fresh bench to a fixed slot, sends the quota over the given interface and records the slots around it.
parity_record run_parity(interface via, unsigned minimum, unsigned maximum, std::optional<unsigned> target_after)
{
  slice_bench bench;
  for (unsigned i = 0; i != 5; ++i) {
    bench.step();
  }
  parity_record record;
  record.before = bench.last;
  // The first snapshot with the limits is found among the slots that the control ran.
  const uint64_t                 start = bench.last.slot_count;
  const std::optional<slot_time> target =
      target_after.has_value() ? std::optional<slot_time>(bench.slot_after(*target_after)) : std::nullopt;

  switch (via) {
    case interface::e2_rc:
      record.answer = bench.control_over_e2_rc(minimum, maximum, target);
      break;
    case interface::e2_ccc:
      record.answer = bench.control_over_e2_ccc(minimum, maximum);
      break;
    case interface::e3: {
      std::optional<dapp::e3::e3ap_time_target> e3_target;
      if (target.has_value()) {
        dapp::e3::e3ap_radio_time time;
        time.frame           = target->sfn;
        time.slot            = target->slot;
        time.slots_per_frame = static_cast<uint16_t>(10U << target->numerology);
        time.hyper_frame     = target->hyper_sfn;
        e3_target            = time;
      }
      record.answer = bench.control_over_e3(minimum, maximum, e3_target);
      break;
    }
  }
  record.after = bench.last;
  // The slot of the application is the one that the core recorded.
  EXPECT_TRUE(bench.service->read(to_du_cell_index(0), record.state));
  record.first_slot_with_limits = record.state.last_applied_slot_count - start;
  record.first_slot             = record.state.last_applied_slot;
  record.commits                = bench.store.commits;
  // Whatever the interface, the scheduler and the stored configuration agree afterwards.
  bench.expect_scheduler_equals_stored(bench.step());
  return record;
}

void expect_same(const parity_record& left, const parity_record& right, bool with_slot_in_answer)
{
  EXPECT_EQ(left.answer.positive, right.answer.positive);
  EXPECT_EQ(left.first_slot_with_limits, right.first_slot_with_limits);
  EXPECT_EQ(left.first_slot, right.first_slot);
  if (with_slot_in_answer) {
    EXPECT_EQ(left.answer.applied_slot, right.answer.applied_slot);
  }
  EXPECT_EQ(left.after.slice1.ded_rbs, right.after.slice1.ded_rbs);
  EXPECT_EQ(left.after.slice1.min_rbs, right.after.slice1.min_rbs);
  EXPECT_EQ(left.after.slice1.max_rbs, right.after.slice1.max_rbs);
  EXPECT_EQ(left.after.slice2.max_rbs, right.after.slice2.max_rbs);
  ASSERT_EQ(left.commits.size(), right.commits.size());
  ASSERT_EQ(left.state.stored.size(), right.state.stored.size());
  for (size_t i = 0; i != left.state.stored.size(); ++i) {
    EXPECT_TRUE(left.state.stored[i].rrc_member == right.state.stored[i].rrc_member);
    EXPECT_EQ(left.state.stored[i].rbs.dedicated(), right.state.stored[i].rbs.dedicated());
    EXPECT_EQ(left.state.stored[i].rbs.min(), right.state.stored[i].rbs.min());
    EXPECT_EQ(left.state.stored[i].rbs.max(), right.state.stored[i].rbs.max());
  }
  ASSERT_EQ(left.state.applied.size(), right.state.applied.size());
  for (size_t i = 0; i != left.state.applied.size(); ++i) {
    EXPECT_EQ(left.state.applied[i].rbs.min(), right.state.applied[i].rbs.min());
    EXPECT_EQ(left.state.applied[i].rbs.max(), right.state.applied[i].rbs.max());
  }
}

} // namespace

/// The parity of the three interfaces: the same quota, sent at the same slot without a target, is applied by the
/// scheduler at the same slot, leaves the same limits, the same stored configuration and the same read-back.
TEST(slice_policy_parity_test, the_same_quota_over_e2_rc_e2_ccc_and_e3_gives_the_same_state_at_the_same_slot)
{
  const parity_record rc  = run_parity(interface::e2_rc, 8, 30, std::nullopt);
  const parity_record ccc = run_parity(interface::e2_ccc, 8, 30, std::nullopt);
  const parity_record e3  = run_parity(interface::e3, 8, 30, std::nullopt);

  slice_bench reference;
  ASSERT_TRUE(rc.answer.positive);
  // The control was sent after the last observed slot and is applied at the very next one.
  EXPECT_EQ(rc.first_slot_with_limits, 1U);
  EXPECT_EQ(rc.before.slice1.max_rbs, slice_bench::slice1_max_rbs);
  EXPECT_EQ(rc.after.slice1.min_rbs, reference.rbs_of(8));
  EXPECT_EQ(rc.after.slice1.max_rbs, reference.rbs_of(30));
  ASSERT_EQ(rc.commits.size(), 1U);
  ASSERT_EQ(rc.commits[0].size(), 1U);
  EXPECT_EQ(rc.commits[0][0].rbs.max(), reference.rbs_of(30));

  expect_same(rc, ccc, false);
  expect_same(rc, e3, true);

  // Each interface reports the slot of the application in its own form, and all three name the slot that the
  // scheduler applied the quota at.
  EXPECT_EQ(rc.answer.applied_slot, rc.first_slot);
  EXPECT_EQ(e3.answer.applied_slot, e3.first_slot);
  EXPECT_NE(rc.answer.applied_utc_ns, 0U);
  EXPECT_NE(ccc.answer.applied_utc_ns, 0U);
  EXPECT_NE(e3.answer.applied_utc_ns, 0U);
}

/// E2SM-RC and the E3 function state a target slot. E2SM-CCC has no element for one.
TEST(slice_policy_parity_test, a_target_slot_over_e2_rc_and_over_e3_is_the_slot_of_the_application)
{
  const parity_record rc = run_parity(interface::e2_rc, 6, 24, 7);
  const parity_record e3 = run_parity(interface::e3, 6, 24, 7);
  ASSERT_TRUE(rc.answer.positive);
  EXPECT_EQ(rc.first_slot_with_limits, 7U);
  expect_same(rc, e3, true);
  EXPECT_EQ(rc.answer.applied_slot, rc.first_slot);
}

class slice_policy_test : public slice_bench, public ::testing::Test
{};

TEST_F(slice_policy_test, the_stored_configuration_follows_the_scheduler_and_not_the_request)
{
  // A control whose target lies behind is refused: neither the scheduler nor the stored configuration changes.
  slot_point_extended behind = to_slot_point_extended(last.slot);
  behind -= 3;
  const slice_policy_outcome missed =
      apply(group(1, 5, 50), slot_target::at(behind.hyper_sfn(), behind.sfn(), behind.slot_index()));
  EXPECT_EQ(missed.status, control_status::target_slot_missed);
  EXPECT_TRUE(missed.slot.valid());
  EXPECT_TRUE(store.commits.empty());
  expect_scheduler_equals_stored(step());
  EXPECT_EQ(last.slice1.max_rbs, slice1_max_rbs);

  // A control with a target some slots ahead: the stored configuration is rewritten when the scheduler applied it,
  // not when the request arrived.
  const uint64_t                      start  = last.slot_count;
  const slot_time                     target = slot_after(6);
  std::optional<slice_policy_outcome> outcome;
  slice_policy_request                request;
  request.groups = {group(1, 5, 50)};
  request.target = slot_target::at(target.hyper_sfn, target.sfn, target.slot);
  service->execute(request, [&outcome](const slice_policy_outcome& result) { outcome = result; });
  for (unsigned i = 1; i != 6; ++i) {
    const slot_view view = step();
    service->poll();
    EXPECT_EQ(view.slice1.max_rbs, slice1_max_rbs) << "slot " << i;
    EXPECT_TRUE(store.commits.empty()) << "slot " << i;
    EXPECT_FALSE(outcome.has_value());
  }
  const slot_view applied = step();
  service->poll();
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(outcome->status, control_status::applied);
  EXPECT_EQ(outcome->slot, target);
  EXPECT_EQ(outcome->slot_count, start + 6);
  EXPECT_NE(outcome->utc_ns, 0U);
  EXPECT_EQ(applied.slice1.max_rbs, rbs_of(50));
  ASSERT_EQ(store.commits.size(), 1U);
  expect_scheduler_equals_stored(applied);

  // A member that the cell has no slice for is reported, and the rest is applied and stored.
  rrm_policy_ratio_group mixed = group(1, 5, 40);
  mixed.policy_members_list.push_back(get_rrm_policy(1, 99));
  const slice_policy_outcome partial = apply(mixed);
  EXPECT_EQ(partial.status, control_status::applied_partially);
  EXPECT_EQ(last.slice1.max_rbs, rbs_of(40));
  expect_scheduler_equals_stored(step());

  const slice_policy_stats stats = service->stats();
  EXPECT_EQ(stats.nof_executed, 2U);
  EXPECT_EQ(stats.nof_missed, 1U);
  EXPECT_EQ(stats.nof_commits, 2U);
}

TEST_F(slice_policy_test, a_timed_override_changes_the_scheduler_only_and_ends_at_the_stored_configuration)
{
  const uint64_t             start    = last.slot_count;
  const slice_policy_outcome override = apply(group(1, 2, 12), std::nullopt, 10);
  ASSERT_EQ(override.status, control_status::applied);
  EXPECT_EQ(override.slot_count, start + 1);
  EXPECT_EQ(last.slice1.max_rbs, rbs_of(12));
  // The stored configuration is not rewritten, and the read-back states the override.
  EXPECT_TRUE(store.commits.empty());
  EXPECT_EQ(store.stored[0].rbs.max(), slice1_max_rbs);
  slice_policy_state state;
  ASSERT_TRUE(service->read(to_du_cell_index(0), state));
  ASSERT_EQ(state.override_limits.size(), 1U);
  EXPECT_EQ(state.override_limits[0].rbs.max(), rbs_of(12));
  EXPECT_EQ(state.stored[0].rbs.max(), slice1_max_rbs);

  // The override holds for its validity, then the scheduler is back at the stored configuration.
  while (last.slot_count < start + 10) {
    EXPECT_EQ(step().slice1.max_rbs, rbs_of(12));
  }
  const slot_view after = step();
  service->poll();
  EXPECT_EQ(after.slot_count, start + 11);
  expect_scheduler_equals_stored(after);
  ASSERT_TRUE(service->read(to_du_cell_index(0), state));
  EXPECT_TRUE(state.override_limits.empty());
  EXPECT_TRUE(store.commits.empty());
}

TEST_F(slice_policy_test, a_control_without_validity_ends_an_override_and_leaves_scheduler_and_store_in_agreement)
{
  // An E3 dApp overrides slice {1, 1} for a long time.
  ASSERT_TRUE(control_over_e3(2, 12, std::nullopt, 1000).positive);
  EXPECT_EQ(last.slice1.max_rbs, rbs_of(12));

  // A RIC sets the quota of the other slice. The override of the first slice ends at that slot: the limits that it
  // replaced return, and the new quota is stored.
  const slice_policy_outcome other = apply(group(2, 10, 60));
  ASSERT_EQ(other.status, control_status::applied);
  EXPECT_EQ(last.slice1.max_rbs, slice1_max_rbs);
  EXPECT_EQ(last.slice1.min_rbs, slice1_min_rbs);
  EXPECT_EQ(last.slice2.max_rbs, rbs_of(60));
  expect_scheduler_equals_stored(last);
  slice_policy_state state;
  ASSERT_TRUE(service->read(to_du_cell_index(0), state));
  EXPECT_TRUE(state.override_limits.empty());

  // An override again, and an E2 control that repeats the stored values of the overridden slice: the later control
  // wins, although it changes nothing in the stored configuration.
  ASSERT_TRUE(control_over_e3(2, 12, std::nullopt, 1000).positive);
  EXPECT_EQ(last.slice1.max_rbs, rbs_of(12));
  const unsigned stored_min_ratio = 100 * slice1_min_rbs / nof_prbs + 1;
  const unsigned stored_max_ratio = 100 * slice1_max_rbs / nof_prbs + 1;
  ASSERT_EQ(rbs_of(stored_min_ratio), slice1_min_rbs);
  ASSERT_EQ(rbs_of(stored_max_ratio), slice1_max_rbs);
  ASSERT_TRUE(control_over_e2_rc(stored_min_ratio, stored_max_ratio, std::nullopt).positive);
  EXPECT_EQ(last.slice1.max_rbs, slice1_max_rbs);
  expect_scheduler_equals_stored(last);
  // Long after the validity of the override would have ended, nothing returns.
  for (unsigned i = 0; i != 30; ++i) {
    expect_scheduler_equals_stored(step());
  }
}

TEST_F(slice_policy_test, requests_that_the_core_refuses_change_nothing)
{
  const auto status_of = [this](slice_policy_request request) {
    std::optional<slice_policy_outcome> outcome;
    service->execute(request, [&outcome](const slice_policy_outcome& result) { outcome = result; });
    EXPECT_TRUE(outcome.has_value()) << "a refusal is answered during the call";
    return outcome.value_or(slice_policy_outcome{}).status;
  };
  slice_policy_request request;
  EXPECT_EQ(status_of(request), control_status::invalid_request);
  request.groups = {group(1, 30, 20)};
  EXPECT_EQ(status_of(request), control_status::invalid_request);
  request.groups = {group(1, 10, 20, 15)};
  EXPECT_EQ(status_of(request), control_status::invalid_request);
  request.groups = {group(1, 10, 101)};
  EXPECT_EQ(status_of(request), control_status::invalid_request);
  request.groups = {group(1, 10, 20)};
  request.groups[0].maximum_ratio.reset();
  EXPECT_EQ(status_of(request), control_status::invalid_request);
  request.groups = {group(1, 10, 20)};
  request.groups[0].policy_members_list.clear();
  EXPECT_EQ(status_of(request), control_status::invalid_request);
  request.groups = {group(1, 10, 20)};
  request.cell   = to_du_cell_index(3);
  EXPECT_EQ(status_of(request), control_status::invalid_request);
  request.cell.reset();
  request.nr_cgi = nr_cell_global_id_t{plmn_identity::test_value(), nr_cell_identity::create(1).value()};
  EXPECT_EQ(status_of(request), control_status::invalid_request);

  for (unsigned i = 0; i != 3; ++i) {
    expect_scheduler_equals_stored(step());
  }
  EXPECT_EQ(last.slice1.max_rbs, slice1_max_rbs);
  EXPECT_TRUE(store.commits.empty());
  EXPECT_FALSE(service->has_pending());
}

TEST(slice_policy_authority_test, an_interface_that_is_not_authorised_is_refused)
{
  slice_bench         bench;
  slice_policy_config config;
  config.slot_control  = bench.plane;
  config.cells         = {{to_du_cell_index(0), bench.nr_cgi, bench.nof_prbs}};
  config.e3_authorised = false;
  auto service         = create_slice_policy_service(config);
  ASSERT_NE(service, nullptr);
  slice_policy_request request;
  request.groups           = {slice_bench::group(1, 10, 20)};
  request.origin.interface = control_interface::e3;
  std::optional<slice_policy_outcome> outcome;
  service->execute(request, [&outcome](const slice_policy_outcome& result) { outcome = result; });
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(outcome->status, control_status::not_authorised);
  EXPECT_FALSE(service->authorises(request.origin));
  request.origin.interface = control_interface::e2;
  EXPECT_TRUE(service->authorises(request.origin));
}

/// A quota on the default RRM policy member, which is what a dApp names on a cell without configured slices, is
/// reverted at the end of its validity, and never reaches the slice of the signalling bearers.
TEST_F(slice_policy_test, a_timed_quota_on_the_default_slice_is_reverted_and_spares_the_signalling_slice)
{
  const slot_view before = last;
  ASSERT_EQ(before.default_drb.sst, 0U);
  ASSERT_EQ(before.default_drb.max_rbs, nof_prbs);
  ASSERT_EQ(before.srb.min_rbs, nof_prbs);

  rrm_policy_ratio_group quota;
  quota.policy_members_list          = {rrm_policy_member{plmn_identity::test_value(), s_nssai_t{}}};
  quota.minimum_ratio                = 0;
  quota.maximum_ratio                = 25;
  const uint64_t             start   = last.slot_count;
  const slice_policy_outcome outcome = apply(quota, std::nullopt, 8);
  ASSERT_EQ(outcome.status, control_status::applied);
  EXPECT_EQ(last.default_drb.max_rbs, rbs_of(25));
  EXPECT_EQ(last.srb.min_rbs, nof_prbs) << "the slice of the signalling bearers keeps the cell";
  EXPECT_EQ(last.srb.max_rbs, nof_prbs);
  while (last.slot_count < start + 8) {
    EXPECT_EQ(step().default_drb.max_rbs, rbs_of(25));
  }
  const slot_view after = step();
  EXPECT_EQ(after.default_drb.max_rbs, nof_prbs) << "the default slice returns to its limits";
  EXPECT_EQ(after.default_drb.min_rbs, before.default_drb.min_rbs);
  EXPECT_EQ(after.srb.min_rbs, nof_prbs);
  expect_scheduler_equals_stored(after);
}

/// The PUSCH RBs of a slice in a slot are those of the PUSCHs of the slot, which were granted some slots before.
TEST_F(slice_policy_test, the_snapshot_states_the_pusch_rbs_that_a_slice_holds_in_the_slot)
{
  unsigned nof_slots_with_pusch = 0;
  unsigned reported_rbs         = 0;
  unsigned granted_rbs          = 0;
  // RBs of the PUSCHs of the UE by the slot that they are granted for.
  std::map<uint64_t, unsigned> pusch_rbs_by_slot;
  for (unsigned i = 0; i != 200; ++i) {
    push_bsr(ul_bsr_indication_message{to_du_cell_index(0),
                                       to_du_ue_index(0),
                                       rnti,
                                       bsr_format::SHORT_BSR,
                                       {ul_bsr_lcg_report{uint_to_lcg_id(2), 50000}}});
    const slot_view view   = step();
    const auto*     result = last_sched_result();
    ASSERT_NE(result, nullptr);
    for (const auto& pusch : result->ul.puschs) {
      if (pusch.pusch_cfg.rnti == rnti) {
        pusch_rbs_by_slot[view.slot_count] += pusch.pusch_cfg.rbs.type1().length();
      }
    }
    if (view.slice1.pusch_rbs != 0) {
      ++nof_slots_with_pusch;
      reported_rbs += view.slice1.pusch_rbs;
    }
    const auto     found   = pusch_rbs_by_slot.find(view.slot_count);
    const unsigned in_slot = found != pusch_rbs_by_slot.end() ? found->second : 0;
    granted_rbs += in_slot;
    EXPECT_EQ(view.slice1.pusch_rbs, in_slot) << "slot " << view.slot_count;
  }
  EXPECT_GT(nof_slots_with_pusch, 10U);
  EXPECT_EQ(reported_rbs, granted_rbs);
}

/// Measurement, not a check: the time that a slice control takes on its interface before the scheduler has it, which
/// is the decoding, the validation and the submission to the slot mailbox. Run with
/// --gtest_also_run_disabled_tests --gtest_filter=*cost_of_a_slice_control*.
TEST_F(slice_policy_test, DISABLED_cost_of_a_slice_control_on_each_path)
{
  static constexpr unsigned nof_controls = 300;
  using clock                            = std::chrono::steady_clock;
  double core_ns = 0, e3_ns = 0, rc_ns = 0, ccc_ns = 0;
  ocudulog::fetch_basic_logger("E2SM-RC").set_level(ocudulog::basic_levels::warning);
  ocudulog::fetch_basic_logger("E2SM-CCC").set_level(ocudulog::basic_levels::warning);

  for (unsigned i = 0; i != nof_controls; ++i) {
    const unsigned maximum = 20 + i % 50;
    {
      slice_policy_request request;
      request.groups   = {group(1, 5, maximum)};
      bool       done  = false;
      const auto start = clock::now();
      service->execute(request, [&done](const slice_policy_outcome&) { done = true; });
      core_ns += std::chrono::duration<double, std::nano>(clock::now() - start).count();
      while (not done) {
        step();
        service->poll();
      }
    }
    {
      dapp::e3::e3rc_policy_member member;
      member.plmn_identity = plmn_identity::test_value().to_bytes();
      member.sst           = 1;
      member.sd            = 1;
      dapp::e3::e3rc_control_message message;
      message.rrm_policy_ratio_list.push_back({{member}, 5, static_cast<uint8_t>(maximum), 0});
      const auto                   encoded = dapp::e3::e3rc_codec::encode(message);
      dapp::e3::e3_control_request request;
      request.token      = ++e3_token;
      request.control_id = dapp::e3::e3rc_control_slice_prb_quota;
      request.data       = *encoded.value;
      const auto start   = clock::now();
      auto       outcome = e3_function->execute(request);
      e3_ns += std::chrono::duration<double, std::nano>(clock::now() - start).count();
      step();
    }
    {
      const e2_message         message = generate_ric_control_request_style2_action6(logger, {group(1, 5, maximum)});
      const auto               start   = clock::now();
      e2sm_ric_control_request request =
          rc_packer.handle_packed_ric_control_request(message.pdu.init_msg().value.ric_ctrl_request());
      auto                                          task = rc_executor->execute_ric_control_action(request);
      lazy_task_launcher<e2sm_ric_control_response> launcher(task);
      rc_ns += std::chrono::duration<double, std::nano>(clock::now() - start).count();
      while (not task.ready()) {
        step();
      }
    }
    {
      const auto start = clock::now();
      // The request is built inside the helper: its time is part of the figure and is small beside the conversion.
      const control_result result = control_over_e2_ccc(5, maximum);
      static_cast<void>(result);
      ccc_ns += std::chrono::duration<double, std::nano>(clock::now() - start).count();
    }
  }
  fmt::print("SLICE_COST ns_per_control core={:.0f} e3={:.0f} e2_rc={:.0f} e2_ccc_with_one_slot={:.0f}\n",
             core_ns / nof_controls,
             e3_ns / nof_controls,
             rc_ns / nof_controls,
             ccc_ns / nof_controls);
}

// ---------------------------------------------------------------------------
// Changes of the limits in force, and the E2SM-CCC REPORT built on them
// ---------------------------------------------------------------------------

TEST_F(slice_policy_test, a_change_is_reported_once_the_scheduler_applied_it_and_only_when_a_limit_changes)
{
  std::vector<slice_policy_change> changes;
  const uint64_t                   id =
      service->add_change_listener([&changes](const slice_policy_change& item) { changes.push_back(item); });
  ASSERT_NE(id, 0U);

  const slice_policy_outcome first = apply(group(1, 10, 40, 5));
  ASSERT_EQ(first.status, control_status::applied);
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(changes[0].cell_index, to_du_cell_index(0));
  EXPECT_EQ(changes[0].nr_cgi, nr_cgi);
  EXPECT_EQ(changes[0].nof_prbs, nof_prbs);
  EXPECT_EQ(changes[0].slot, first.slot);
  EXPECT_EQ(changes[0].slot_count, first.slot_count);
  EXPECT_FALSE(changes[0].override_in_force);
  ASSERT_EQ(changes[0].members.size(), 1U) << "the member that the request did not name did not change";
  EXPECT_EQ(changes[0].members[0].member, get_rrm_policy(1, 1));
  ASSERT_TRUE(changes[0].members[0].before.has_value()) << "the configured limits are known";
  EXPECT_EQ(changes[0].members[0].before->min(), slice1_min_rbs);
  EXPECT_EQ(changes[0].members[0].before->max(), slice1_max_rbs);
  EXPECT_EQ(changes[0].members[0].after.min(), rbs_of(10));
  EXPECT_EQ(changes[0].members[0].after.max(), rbs_of(40));
  EXPECT_EQ(changes[0].members[0].after.dedicated(), rbs_of(5));

  // The same limits again change nothing.
  ASSERT_EQ(apply(group(1, 10, 40, 5)).status, control_status::applied);
  EXPECT_EQ(changes.size(), 1U);

  // An override is a change, and so is its expiry, when only the listener collects the outcomes.
  const uint64_t start = last.slot_count;
  ASSERT_EQ(apply(group(1, 2, 12), std::nullopt, 10).status, control_status::applied);
  ASSERT_EQ(changes.size(), 2U);
  EXPECT_TRUE(changes[1].override_in_force);
  EXPECT_EQ(changes[1].members[0].before->max(), rbs_of(40));
  EXPECT_EQ(changes[1].members[0].after.max(), rbs_of(12));
  while (last.slot_count < start + 12) {
    step();
  }
  service->poll();
  ASSERT_EQ(changes.size(), 3U);
  EXPECT_FALSE(changes[2].override_in_force);
  EXPECT_EQ(changes[2].members[0].before->max(), rbs_of(12));
  EXPECT_EQ(changes[2].members[0].after.max(), rbs_of(40));
  EXPECT_EQ(changes[2].members[0].after.min(), rbs_of(10));

  service->remove_change_listener(id);
  ASSERT_EQ(apply(group(1, 20, 50)).status, control_status::applied);
  EXPECT_EQ(changes.size(), 3U) << "a removed listener is not called";
}

// The last request applied to a slice holds it, whichever RIC, dApp or operator sent it. The outcome of a
// request names the origins whose limits it replaced; the change names the origin that made it.
TEST_F(slice_policy_test, the_last_request_applied_holds_the_slice_and_its_outcome_names_what_it_overrode)
{
  std::vector<slice_policy_change> changes;
  const uint64_t                   id =
      service->add_change_listener([&changes](const slice_policy_change& item) { changes.push_back(item); });
  const auto apply_from = [this](control_origin origin, rrm_policy_ratio_group quota) {
    std::optional<slice_policy_outcome> outcome;
    slice_policy_request                request;
    request.origin = origin;
    request.groups = {std::move(quota)};
    service->execute(request, [&outcome](const slice_policy_outcome& result) { outcome = result; });
    for (unsigned i = 0; i != 64 and not outcome.has_value(); ++i) {
      step();
      service->poll();
    }
    EXPECT_TRUE(outcome.has_value());
    return outcome.value_or(slice_policy_outcome{});
  };
  const control_origin ric_0{control_interface::e2, 0};
  const control_origin ric_1{control_interface::e2, 1};

  // RIC 0 sets the slice: nothing is overridden.
  slice_policy_outcome first = apply_from(ric_0, group(1, 10, 40));
  ASSERT_EQ(first.status, control_status::applied);
  EXPECT_TRUE(first.overrides.empty());
  ASSERT_EQ(changes.size(), 1U);
  ASSERT_TRUE(changes[0].origin.has_value());
  EXPECT_EQ(changes[0].origin->peer, 0U);

  // RIC 0 again: its own limits are not an override.
  EXPECT_TRUE(apply_from(ric_0, group(1, 10, 45)).overrides.empty());

  // RIC 1 replaces them: the outcome names RIC 0 and the slot of its limits; the scheduler has those of RIC 1.
  slice_policy_outcome second = apply_from(ric_1, group(1, 20, 60));
  ASSERT_EQ(second.status, control_status::applied);
  ASSERT_EQ(second.overrides.size(), 1U);
  EXPECT_EQ(second.overrides[0].member, get_rrm_policy(1, 1));
  EXPECT_EQ(second.overrides[0].overridden.interface, control_interface::e2);
  EXPECT_EQ(second.overrides[0].overridden.peer, 0U);
  EXPECT_TRUE(second.overrides[0].slot.valid());
  EXPECT_EQ(last.slice1.max_rbs, rbs_of(60));
  ASSERT_FALSE(changes.empty());
  ASSERT_TRUE(changes.back().origin.has_value());
  EXPECT_EQ(changes.back().origin->peer, 1U);
  const std::string text = describe_overrides(second.overrides);
  EXPECT_NE(text.find("E2 RIC 0"), std::string::npos) << text;
  EXPECT_NE(text.find("SST 1"), std::string::npos) << text;

  // The operator replaces RIC 1.
  slice_policy_outcome third = apply_from(control_origin{control_interface::local, 0}, group(1, 5, 50));
  ASSERT_EQ(third.overrides.size(), 1U);
  EXPECT_EQ(describe_origin(third.overrides[0].overridden), "E2 RIC 1");
  service->remove_change_listener(id);
}

// Over E2SM-RC, the control of RIC 1 that replaces the slice limits of RIC 0 says so in its outcome text, which
// the RIC Control procedure writes to the audit log.
TEST_F(slice_policy_test, an_e2sm_rc_control_that_overrides_another_ric_names_it_for_the_audit)
{
  const control_result first = control_over_e2_rc(10, 40, std::nullopt, 0);
  ASSERT_TRUE(first.positive);
  EXPECT_TRUE(first.detail.empty()) << first.detail;
  const control_result second = control_over_e2_rc(20, 60, std::nullopt, 1);
  ASSERT_TRUE(second.positive);
  EXPECT_NE(second.detail.find("overrides the limits of SST 1 SD 1 that E2 RIC 0 set at"), std::string::npos)
      << second.detail;
  EXPECT_EQ(last.slice1.max_rbs, rbs_of(60));
}

namespace {

/// Sender that keeps the indications of one action.
class capturing_sender final : public e2sm_indication_sender
{
public:
  explicit capturing_sender(std::vector<std::pair<std::string, std::string>>& sent_) : sent(sent_) {}
  void send_report(const byte_buffer& hdr, const byte_buffer& msg) override
  {
    sent.emplace_back(std::string(hdr.begin(), hdr.end()), std::string(msg.begin(), msg.end()));
  }

private:
  std::vector<std::pair<std::string, std::string>>& sent;
};

byte_buffer octets_of(const nlohmann::ordered_json& json)
{
  const std::string    text = json.dump();
  std::vector<uint8_t> bytes(text.begin(), text.end());
  return byte_buffer::create(bytes.begin(), bytes.end()).value();
}

/// Event trigger format 2 for O-RRMPolicyRatio of every cell, naming the given attributes.
byte_buffer ccc_trigger(std::vector<std::string> attributes)
{
  nlohmann::ordered_json structure = {{"ranConfigurationStructureName", "O-RRMPolicyRatio"},
                                      {"listOfAttributes", attributes}};
  // The format is the alternative whose keys the object holds, as per the JSON schema of the specification.
  nlohmann::ordered_json json = {{"eventTriggerDefinitionFormat",
                                  {{"listOfCellLevelConfigurationStructuresForEventTrigger",
                                    {{{"listOfRANConfigurationStructuresForEventTrigger", {structure}}}}}}}};
  return octets_of(json);
}

/// Action definition format 2 of REPORT style 2 for O-RRMPolicyRatio of every cell.
byte_buffer ccc_action(const std::string& report_type)
{
  nlohmann::ordered_json structure = {{"reportType", report_type},
                                      {"ranConfigurationStructureName", "O-RRMPolicyRatio"},
                                      {"listOfAttributes",
                                       {{{"attributeName", "rRMPolicyMemberList"}},
                                        {{"attributeName", "rRMPolicyMaxRatio"}},
                                        {{"attributeName", "rRMPolicyMinRatio"}},
                                        {{"attributeName", "rRMPolicyDedicatedRatio"}}}}};
  nlohmann::ordered_json json      = {{"ricStyleType", 2},
                                      {"actionDefinitionFormat",
                                       {{"listOfCellConfigurationsToBeReportedForADF",
                                         {{{"listOfCellLevelRANConfigurationStructuresForADF", {structure}}}}}}}};
  return octets_of(json);
}

} // namespace

TEST_F(slice_policy_test, e2sm_ccc_reports_a_change_of_o_rrm_policy_ratio_made_over_any_interface)
{
  e2sm_ccc_asn1_packer packer;
  packer.set_report_cells(service->cells());
  e2sm_ccc_impl module(logger, packer);
  module.set_report_source(e2sm_ccc_report_source{service, &worker, timer_factory{timers, worker}});

  // The definition advertises the report on the ratios, for the cell of the DU.
  {
    auto                                      description = packer.pack_ran_function_description();
    asn1::e2sm_ccc::ran_function_definition_s definition;
    ASSERT_TRUE(asn1::openapi::from_json(
        nlohmann::ordered_json::parse(std::string(description.begin(), description.end())), definition));
    ASSERT_EQ(definition.list_of_cells_for_ran_function_definition.size(), 1U);
    const auto& cell = definition.list_of_cells_for_ran_function_definition[0];
    EXPECT_EQ(cell.cell_global_id.nr_cgi().nr_cell_id.to_number(), nr_cgi.nci.value());
    unsigned reported = 0;
    for (const auto& attribute : cell.list_of_supported_cell_level_ran_cfg_structures[0].list_of_supported_attributes) {
      if (attribute.supported_services.report_service_present) {
        ++reported;
        const auto& style = attribute.supported_services.report_service.list_of_supported_report_styles[0];
        EXPECT_EQ(style.report_service_style_type, 2);
        EXPECT_EQ(style.report_service_action_definition_format_type, 2);
        EXPECT_EQ(style.report_service_ind_hdr_format_type, 1);
        EXPECT_EQ(style.report_service_ind_msg_format_type, 2);
        EXPECT_TRUE(attribute.supported_services.event_trigger_present);
      }
    }
    EXPECT_EQ(reported, 3U) << "the three ratios, not the member list or the resource type";
  }

  // The trigger and the action read, and what the DU does not serve is refused.
  {
    std::string detail;
    EXPECT_TRUE(e2sm_ccc_read_event_trigger(ccc_trigger({"rRMPolicyMaxRatio"}), service->cells(), detail)) << detail;
    EXPECT_TRUE(e2sm_ccc_read_action_definition(ccc_action("change"), service->cells(), detail)) << detail;
    EXPECT_FALSE(e2sm_ccc_read_event_trigger(ccc_trigger({"rRMPolicyMemberList"}), service->cells(), detail));
  }
  EXPECT_EQ(packer.handle_packed_event_trigger_definition(ccc_trigger({"rRMPolicyMemberList"})).ric_service_type,
            e2sm_event_trigger_definition::UNKNOWN);
  EXPECT_EQ(packer.handle_packed_event_trigger_definition(ccc_trigger({"rRMPolicyMaxRatio"})).ric_service_type,
            e2sm_event_trigger_definition::REPORT);
  EXPECT_TRUE(packer.handle_packed_event_trigger_definition(ccc_trigger({"rRMPolicyMaxRatio"})).event_driven);

  // A change of the maximum makes an indication for a trigger on the maximum, none for one on the dedicated ratio.
  {
    std::string             detail;
    e2sm_ccc_report_request request;
    request.triggers = *e2sm_ccc_read_event_trigger(ccc_trigger({"rRMPolicyMaxRatio"}), service->cells(), detail);
    request.actions  = *e2sm_ccc_read_action_definition(ccc_action("change"), service->cells(), detail);
    slice_policy_change change;
    change.nr_cgi   = nr_cgi;
    change.nof_prbs = nof_prbs;
    change.members.push_back(
        {get_rrm_policy(1, 1), rrm_policy_ratio_rb_limits{10, 20}, rrm_policy_ratio_rb_limits{10, 30}});
    EXPECT_TRUE(e2sm_ccc_make_change_indication(request, change).has_value());
    request.triggers = *e2sm_ccc_read_event_trigger(ccc_trigger({"rRMPolicyDedicatedRatio"}), service->cells(), detail);
    EXPECT_FALSE(e2sm_ccc_make_change_indication(request, change).has_value());
  }

  // Subscriptions: the maximum ratio, reporting the changed attributes; the dedicated ratio only.
  std::vector<std::pair<std::string, std::string>> on_max;
  std::vector<std::pair<std::string, std::string>> on_ded;
  auto max_service = module.get_e2sm_report_service(ccc_action("change"), ccc_trigger({"rRMPolicyMaxRatio"}));
  auto ded_service = module.get_e2sm_report_service(ccc_action("change"), ccc_trigger({"rRMPolicyDedicatedRatio"}));
  ASSERT_NE(max_service, nullptr);
  ASSERT_NE(ded_service, nullptr);
  ASSERT_TRUE(max_service->start_event_driven_reports(std::make_unique<capturing_sender>(on_max)));
  ASSERT_TRUE(ded_service->start_event_driven_reports(std::make_unique<capturing_sender>(on_ded)));

  // Over E2SM-CCC itself.
  ASSERT_TRUE(control_over_e2_ccc(10, 60).positive);
  step();
  ASSERT_EQ(on_max.size(), 1U);
  EXPECT_TRUE(on_ded.empty()) << "the dedicated ratio did not change";
  {
    const auto                    header  = nlohmann::ordered_json::parse(on_max[0].first);
    const auto                    message = nlohmann::ordered_json::parse(on_max[0].second);
    asn1::e2sm_ccc::ric_ind_hdr_s hdr;
    asn1::e2sm_ccc::ric_ind_msg_s msg;
    ASSERT_TRUE(asn1::openapi::from_json(header, hdr)) << header.dump();
    ASSERT_TRUE(asn1::openapi::from_json(message, msg)) << message.dump();
    EXPECT_EQ(hdr.ind_hdr_format.ind_hdr_format1().ind_reason.value,
              asn1::e2sm_ccc::e2sm_ccc_ind_hdr_format1_s::ind_reason_opts::upon_change);
    ASSERT_EQ(msg.ind_msg_format.type().value, asn1::e2sm_ccc::ind_msg_format_c::types::ind_msg_format2);
    const auto& cells = msg.ind_msg_format.ind_msg_format2().list_of_cells_reported;
    ASSERT_EQ(cells.size(), 1U);
    EXPECT_EQ(cells[0].cell_global_id.nr_cgi().nr_cell_id.to_number(), nr_cgi.nci.value());
    ASSERT_EQ(cells[0].list_of_cfg_structures_reported.size(), 1U);
    const auto& structure = cells[0].list_of_cfg_structures_reported[0];
    EXPECT_EQ(structure.change_type.value, asn1::e2sm_ccc::cfg_structure_s::change_type_opts::mod);
    const auto& now = structure.values_of_attributes.ran_cfg_structure.o_rrm_policy_ratio();
    ASSERT_EQ(now.rrm_policy_member_list.size(), 1U);
    EXPECT_EQ(now.rrm_policy_member_list[0].snssai.sst, 1U);
    EXPECT_EQ(now.rrm_policy_member_list[0].snssai.sd.to_number(), 1U);
    // The minimum and the maximum changed; the dedicated ratio did not and is not reported.
    EXPECT_TRUE(now.rrm_policy_max_ratio_present);
    EXPECT_EQ(now.rrm_policy_max_ratio, 60);
    EXPECT_TRUE(now.rrm_policy_min_ratio_present);
    EXPECT_EQ(now.rrm_policy_min_ratio, 10);
    EXPECT_FALSE(now.rrm_policy_ded_ratio_present);
    ASSERT_TRUE(structure.old_values_of_attributes_present);
    const auto& old = structure.old_values_of_attributes.ran_cfg_structure.o_rrm_policy_ratio();
    EXPECT_EQ(old.rrm_policy_max_ratio, static_cast<int64_t>(e2sm_ccc_ratio_of(slice1_max_rbs, nof_prbs)));
  }

  // Over the E3 function E3SM-RC: the E2 subscription sees it too. The dedicated ratio still did not change.
  ASSERT_TRUE(control_over_e3(10, 50, std::nullopt).positive);
  step();
  EXPECT_EQ(on_max.size(), 2U);
  EXPECT_TRUE(on_ded.empty());

  // The expiry of an override is reported without anyone else collecting the outcomes: the service polls the core.
  ASSERT_TRUE(control_over_e3(10, 20, std::nullopt, 5).positive);
  for (unsigned i = 0; i != 40; ++i) {
    step();
  }
  ASSERT_EQ(on_max.size(), 4U) << "the override and its expiry";
  const auto                    expired = nlohmann::ordered_json::parse(on_max[3].second);
  asn1::e2sm_ccc::ric_ind_msg_s msg;
  ASSERT_TRUE(asn1::openapi::from_json(expired, msg));
  EXPECT_EQ(msg.ind_msg_format.ind_msg_format2()
                .list_of_cells_reported[0]
                .list_of_cfg_structures_reported[0]
                .values_of_attributes.ran_cfg_structure.o_rrm_policy_ratio()
                .rrm_policy_max_ratio,
            50);

  // The services go before the module, and the core calls no listener of theirs after.
  max_service.reset();
  ded_service.reset();
  ASSERT_TRUE(control_over_e3(10, 60, std::nullopt).positive);
  step();
  EXPECT_EQ(on_max.size(), 4U);
}

namespace {

/// Action definition format 2 of REPORT style 2 for every attribute of O-RRMPolicyRatio of every cell.
byte_buffer ccc_periodic_action()
{
  nlohmann::ordered_json structure = {{"reportType", "all"}, {"ranConfigurationStructureName", "O-RRMPolicyRatio"}};
  nlohmann::ordered_json json      = {{"ricStyleType", 2},
                                      {"actionDefinitionFormat",
                                       {{"listOfCellConfigurationsToBeReportedForADF",
                                         {{{"listOfCellLevelRANConfigurationStructuresForADF", {structure}}}}}}}};
  return octets_of(json);
}

/// Event trigger format 3, periodic, of Event Trigger Style 2.
byte_buffer ccc_periodic_trigger()
{
  return octets_of(nlohmann::ordered_json{{"eventTriggerDefinitionFormat", {{"period", 100}}}});
}

/// Returns the O-RRMPolicyRatio of slice {1, 1} that a periodic report states.
std::optional<asn1::e2sm_ccc::o_rrm_policy_ratio_s> periodic_ratio_of_slice1(e2sm_report_service& report)
{
  if (not report.collect_measurements() or not report.is_ind_msg_ready()) {
    ADD_FAILURE() << "the periodic report has nothing to report";
    return std::nullopt;
  }
  const byte_buffer             octets = report.get_indication_message();
  asn1::e2sm_ccc::ric_ind_msg_s msg;
  EXPECT_TRUE(asn1::openapi::from_json(nlohmann::ordered_json::parse(std::string(octets.begin(), octets.end())), msg));
  for (const auto& cell : msg.ind_msg_format.ind_msg_format2().list_of_cells_reported) {
    for (const auto& structure : cell.list_of_cfg_structures_reported) {
      const auto& value = structure.values_of_attributes.ran_cfg_structure;
      if (value.type() != asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c::types::o_rrm_policy_ratio) {
        continue;
      }
      const auto& policy = value.o_rrm_policy_ratio();
      if (policy.rrm_policy_member_list.size() == 1 and policy.rrm_policy_member_list[0].snssai.sst == 1 and
          policy.rrm_policy_member_list[0].snssai.sd_present and
          policy.rrm_policy_member_list[0].snssai.sd.to_number() == 1) {
        return policy;
      }
    }
  }
  ADD_FAILURE() << "the periodic report states no O-RRMPolicyRatio of slice {1, 1}";
  return std::nullopt;
}

} // namespace

// One source of truth for O-RRMPolicyRatio: the periodic E2SM-CCC REPORT states the limits that the scheduler has in
// force, whichever interface set them, and a RIC that writes the reported structure back over E2SM-CCC CONTROL sets the
// same limits. Related upstream merge request: ocudu!2153.
TEST_F(slice_policy_test, e2sm_ccc_periodic_report_states_the_limits_in_force_and_writes_back_unchanged)
{
  std::unique_ptr<e2sm_ccc_du_cfg_provider> provider =
      create_e2sm_ccc_du_cfg_provider(config_helpers::make_default_e2ap_config(), worker, service);
  // The DU notifies its stored configuration, which an override with a validity does not change.
  odu::du_param_report       report;
  odu::du_cell_param_report& cell = report.cells.emplace_back();
  cell.nr_cgi                     = nr_cgi;
  cell.state                      = odu::du_cell_param_report::state_t::active;
  cell.nof_rrm_policy_prbs        = nof_prbs;
  for (const auto& stored : store.stored) {
    cell.rrm_policies.push_back(stored);
  }
  provider->on_new_param_report(report);
  worker.run_pending_tasks();

  e2sm_ccc_asn1_packer packer(provider.get());
  packer.set_report_cells(service->cells());
  e2sm_ccc_impl module(logger, packer, provider.get());
  module.set_report_source(e2sm_ccc_report_source{service, &worker, timer_factory{timers, worker}});

  asn1::e2ap::ric_action_to_be_setup_item_s action;
  action.ric_action_id         = 1;
  action.ric_action_type       = asn1::e2ap::ric_action_type_e::report;
  const byte_buffer definition = ccc_periodic_action();
  ASSERT_TRUE(action.ric_action_definition.resize(definition.length()));
  std::copy(definition.begin(), definition.end(), action.ric_action_definition.begin());
  ASSERT_EQ(packer.handle_packed_event_trigger_definition(ccc_periodic_trigger()).report_period, 100U);
  ASSERT_TRUE(module.action_supported(action, ccc_periodic_trigger()));
  std::unique_ptr<e2sm_report_service> periodic = module.get_e2sm_report_service(definition, ccc_periodic_trigger());
  ASSERT_NE(periodic, nullptr);

  // The configured limits.
  auto ratio = periodic_ratio_of_slice1(*periodic);
  ASSERT_TRUE(ratio.has_value());
  EXPECT_EQ(ratio->res_type.value, asn1::e2sm_ccc::res_type_opts::prb_dl);
  EXPECT_EQ(ratio->rrm_policy_max_ratio, static_cast<int64_t>(e2sm_ccc_ratio_of(slice1_max_rbs, nof_prbs)));
  EXPECT_EQ(ratio->rrm_policy_min_ratio, static_cast<int64_t>(e2sm_ccc_ratio_of(slice1_min_rbs, nof_prbs)));

  // An override over E3 with a validity: the scheduler has it in force, the stored configuration of the DU does not.
  ASSERT_TRUE(control_over_e3(10, 50, std::nullopt, 20).positive);
  step();
  ratio = periodic_ratio_of_slice1(*periodic);
  ASSERT_TRUE(ratio.has_value());
  EXPECT_EQ(ratio->rrm_policy_max_ratio, 50);
  EXPECT_EQ(ratio->rrm_policy_min_ratio, 10);

  // Its expiry, which the report finds without anyone else collecting the outcomes of the scheduler.
  for (unsigned i = 0; i != 40; ++i) {
    step();
  }
  ratio = periodic_ratio_of_slice1(*periodic);
  ASSERT_TRUE(ratio.has_value());
  EXPECT_EQ(ratio->rrm_policy_max_ratio, static_cast<int64_t>(e2sm_ccc_ratio_of(slice1_max_rbs, nof_prbs)));

  // Ratios that are not a whole number of RBs over E2SM-CCC: the report states them as the RIC wrote them.
  ASSERT_TRUE(control_over_e2_ccc(33, 67).positive);
  step();
  ratio = periodic_ratio_of_slice1(*periodic);
  ASSERT_TRUE(ratio.has_value());
  EXPECT_EQ(ratio->rrm_policy_min_ratio, 33);
  EXPECT_EQ(ratio->rrm_policy_max_ratio, 67);
  const slot_view before_write_back = last;

  // The RIC writes the reported structure back: the limits do not change.
  ASSERT_TRUE(control_over_e2_ccc(static_cast<unsigned>(ratio->rrm_policy_min_ratio),
                                  static_cast<unsigned>(ratio->rrm_policy_max_ratio))
                  .positive);
  step();
  EXPECT_EQ(last.slice1.min_rbs, before_write_back.slice1.min_rbs);
  EXPECT_EQ(last.slice1.max_rbs, before_write_back.slice1.max_rbs);
  auto again = periodic_ratio_of_slice1(*periodic);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again->rrm_policy_min_ratio, ratio->rrm_policy_min_ratio);
  EXPECT_EQ(again->rrm_policy_max_ratio, ratio->rrm_policy_max_ratio);
  EXPECT_EQ(again->rrm_policy_ded_ratio, ratio->rrm_policy_ded_ratio);

  // Limits of RBs that a ratio gives, stated as the ratio nearest to their RBs, give the same RBs when written back.
  // Over 100 RBs not every number of RBs is the limit of a ratio, and such a limit has no ratio that gives it back.
  for (unsigned r = 0; r <= 100; ++r) {
    const auto     rbs          = static_cast<unsigned>((1.0 * r / 100) * nof_prbs);
    const unsigned ratio_of_rbs = e2sm_ccc_ratio_of(rbs, nof_prbs);
    EXPECT_EQ(static_cast<unsigned>((1.0 * ratio_of_rbs / 100) * nof_prbs), rbs)
        << rbs << " RBs of " << nof_prbs << " read back as " << ratio_of_rbs << "%";
  }
  periodic.reset();
}
