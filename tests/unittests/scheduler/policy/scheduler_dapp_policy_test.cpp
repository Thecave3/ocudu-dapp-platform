// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#include "lib/scheduler/policy/scheduler_policy.h"
#include "lib/scheduler/slot_control/slot_cell_control_impl.h"
#include "tests/test_doubles/scheduler/cell_config_builder_profiles.h"
#include "tests/test_doubles/scheduler/scheduler_config_helper.h"
#include "tests/unittests/scheduler/test_utils/scheduler_test_simulator.h"
#include "ocudu/scheduler/dapp/scheduler_dapp_policy.h"
#include "ocudu/scheduler/result/sched_result.h"
#include "ocudu/scheduler/result/sched_result_grid.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <vector>

using namespace ocudu;

namespace {

class test_target final : public scheduler_dapp_target
{
public:
  enum class behavior : uint8_t {
    priority,
    forbid,
    late_forbid,
    invalid,
    replace_storage,
    avoid,
    late_avoid,
    invalid_avoid,
    prb_pref_overlap,
    prb_pref_legal,
    prb_pref_malformed
  };

  bool     active() const noexcept override { return enabled.load(std::memory_order_relaxed); }
  uint32_t lane_count() const noexcept override { return 8; }
  uint32_t worker_id(uint32_t lane) const noexcept override { return 1000 + lane; }

  dapp::native_invocation_result invoke(uint32_t                             lane,
                                        const ocudu_dapp_scheduler_input_v1& input,
                                        ocudu_dapp_scheduler_output_v1&      output) noexcept override
  {
    if (input.direction == OCUDU_DAPP_SCHEDULER_DL_V1) {
      dl_calls.fetch_add(1, std::memory_order_relaxed);
    } else {
      ul_calls.fetch_add(1, std::memory_order_relaxed);
    }
    if (input.interference_context_present != 0) {
      interference_sequence.store(input.interference_context.source_sequence, std::memory_order_relaxed);
      const auto* mask = reinterpret_cast<const uint8_t*>(input.optional_interference_mask.native_handle);
      interference_first_prb.store(mask != nullptr ? mask[0] : 0, std::memory_order_relaxed);
    }
    allowed_output_flags.store(input.allowed_output_flags, std::memory_order_relaxed);
    last_lane.store(lane, std::memory_order_relaxed);
    last_worker.store(input.invocation.worker_id, std::memory_order_relaxed);
    last_cell.store(input.invocation.cell_id, std::memory_order_relaxed);
    last_slice.store(input.slice_id, std::memory_order_relaxed);
    last_candidates.store(input.nof_candidates, std::memory_order_relaxed);
    last_direction.store(input.direction, std::memory_order_relaxed);
    if (input.nof_candidates != 0) {
      const auto& candidate = input.candidates[0];
      last_candidate_flags.store(candidate.flags, std::memory_order_relaxed);
      last_hol_delay_us.store(candidate.hol_delay_us, std::memory_order_relaxed);
      last_average_rate_bps.store(candidate.average_rate_bps, std::memory_order_relaxed);
      last_bler.store(candidate.bler, std::memory_order_relaxed);
      last_bler_nof_observations.store(candidate.bler_nof_observations, std::memory_order_relaxed);
    }
    const behavior selected = mode.load(std::memory_order_relaxed);
    if (selected == behavior::replace_storage) {
      ++output.intent_capacity;
      output.nof_intents         = input.nof_candidates;
      output.decision_generation = input.candidate_generation;
      return {OCUDU_DAPP_OK_V1, false};
    }
    for (uint32_t index = 0; index != input.nof_candidates; ++index) {
      auto& intent        = output.intents[index];
      intent              = {};
      intent.struct_size  = sizeof(intent);
      intent.candidate_id = input.candidates[index].candidate_id;
      if (selected == behavior::forbid || selected == behavior::late_forbid) {
        intent.flags = OCUDU_DAPP_SCHEDULER_INTENT_FORBID_V1;
      } else {
        intent.flags    = OCUDU_DAPP_SCHEDULER_INTENT_PRIORITY_V1;
        intent.priority = static_cast<double>(input.candidates[index].pending_bytes);
      }
    }
    if (selected == behavior::invalid) {
      output.intents[0].flags |= OCUDU_DAPP_SCHEDULER_INTENT_MCS_V1;
    }
    if (selected == behavior::prb_pref_overlap || selected == behavior::prb_pref_legal ||
        selected == behavior::prb_pref_malformed) {
      last_cell_nof_prbs.store(input.cell_nof_prbs, std::memory_order_relaxed);
      if (input.nof_candidates != 0) {
        last_first_ue.store(input.candidates[0].ue_index, std::memory_order_relaxed);
      }
      const uint16_t win = 16;
      for (uint32_t index = 0; index != input.nof_candidates; ++index) {
        auto& intent = output.intents[index];
        if (selected == behavior::prb_pref_malformed) {
          intent.flags |= OCUDU_DAPP_SCHEDULER_INTENT_PRB_PREFERENCE_V1;
          intent.preferred_start_prb = 0;
          intent.preferred_nof_prbs  = static_cast<uint16_t>(input.cell_nof_prbs + 1);
          continue;
        }
        const auto& cand = input.candidates[index];
        uint8_t     hi   = 28;
        if ((cand.flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_EXPERT_MCS_VALID_V1) != 0) {
          hi = cand.expert_mcs_max;
        }
        uint8_t want = static_cast<uint8_t>(cand.recommended_mcs);
        if ((input.allowed_output_flags & OCUDU_DAPP_SCHEDULER_ALLOW_MCS_V1) != 0) {
          if (want < hi) {
            want = static_cast<uint8_t>(std::min<int>(hi, static_cast<int>(want) + 2));
          }
          intent.flags |= OCUDU_DAPP_SCHEDULER_INTENT_MCS_V1;
          intent.recommended_mcs = want;
          intent.maximum_mcs     = hi;
        }
        last_emitted_mcs.store(want, std::memory_order_relaxed);
        intent.flags |= OCUDU_DAPP_SCHEDULER_INTENT_PRB_PREFERENCE_V1;
        if (selected == behavior::prb_pref_overlap) {
          intent.preferred_start_prb = 0;
          intent.preferred_nof_prbs  = static_cast<uint16_t>(std::min<uint32_t>(win, input.cell_nof_prbs));
        } else {
          const uint16_t slot        = static_cast<uint16_t>(cand.ue_index % 4);
          intent.preferred_start_prb = static_cast<uint16_t>(slot * 8);
          intent.preferred_nof_prbs  = 8;
        }
      }
    }
    if (selected == behavior::avoid || selected == behavior::late_avoid || selected == behavior::invalid_avoid) {
      auto* mask = reinterpret_cast<uint8_t*>(output.avoid_prb_mask.native_handle);
      if (mask != nullptr && output.avoid_prb_mask.dimensions[0] == input.cell_nof_prbs) {
        std::fill_n(mask, input.cell_nof_prbs, uint8_t{0});
        const uint32_t count = selected != behavior::invalid_avoid ? 8 : 9;
        std::fill_n(mask, std::min(count, input.cell_nof_prbs), uint8_t{1});
        output.flags |= OCUDU_DAPP_SCHEDULER_OUTPUT_AVOID_PRB_MASK_V1;
      }
    }
    output.nof_intents         = input.nof_candidates;
    output.decision_generation = input.candidate_generation;
    if (selected == behavior::late_forbid || selected == behavior::late_avoid) {
      while (static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count()) <= input.invocation.deadline_monotonic_ns) {
      }
    }
    return {OCUDU_DAPP_OK_V1, false};
  }

  void report_invalid_output(uint32_t, const ocudu_dapp_invocation_v1&) noexcept override
  {
    invalid_reports.fetch_add(1, std::memory_order_relaxed);
  }

  void record_measurement(uint32_t, const dapp::class_b_policy_measurement& measurement) noexcept override
  {
    measurement_calls.fetch_add(1, std::memory_order_relaxed);
    conventional_time_ns.fetch_add(measurement.conventional_time_ns, std::memory_order_relaxed);
    feature_time_ns.fetch_add(measurement.feature_time_ns, std::memory_order_relaxed);
    dapp_time_ns.fetch_add(measurement.dapp_time_ns, std::memory_order_relaxed);
    validation_time_ns.fetch_add(measurement.validation_time_ns, std::memory_order_relaxed);
    commit_time_ns.fetch_add(measurement.commit_time_ns, std::memory_order_relaxed);
    total_time_ns.fetch_add(measurement.total_time_ns, std::memory_order_relaxed);
    deadline_misses.fetch_add(measurement.deadline_miss, std::memory_order_relaxed);
    switch (measurement.outcome) {
      case dapp::class_b_policy_outcome::accepted:
        accepted.fetch_add(1, std::memory_order_relaxed);
        break;
      case dapp::class_b_policy_outcome::evaluation_accepted:
        evaluation_accepted.fetch_add(1, std::memory_order_relaxed);
        break;
      case dapp::class_b_policy_outcome::fallback:
        fallbacks.fetch_add(1, std::memory_order_relaxed);
        break;
      case dapp::class_b_policy_outcome::validation_rejection:
        validation_rejections.fetch_add(1, std::memory_order_relaxed);
        break;
    }
  }

  std::atomic<bool>     enabled{true};
  std::atomic<behavior> mode{behavior::priority};
  std::atomic<uint32_t> dl_calls{};
  std::atomic<uint32_t> ul_calls{};
  std::atomic<uint32_t> invalid_reports{};
  std::atomic<uint32_t> last_lane{};
  std::atomic<uint32_t> last_worker{};
  std::atomic<uint32_t> last_cell{};
  std::atomic<uint32_t> last_slice{};
  std::atomic<uint32_t> last_candidates{};
  std::atomic<uint32_t> last_direction{};
  std::atomic<uint32_t> last_candidate_flags{};
  std::atomic<uint64_t> last_hol_delay_us{};
  std::atomic<uint64_t> last_average_rate_bps{};
  std::atomic<float>    last_bler{};
  std::atomic<uint32_t> last_bler_nof_observations{};
  std::atomic<uint64_t> interference_sequence{};
  std::atomic<uint32_t> interference_first_prb{};
  std::atomic<uint32_t> allowed_output_flags{};
  std::atomic<uint64_t> measurement_calls{};
  std::atomic<uint64_t> conventional_time_ns{};
  std::atomic<uint64_t> feature_time_ns{};
  std::atomic<uint64_t> dapp_time_ns{};
  std::atomic<uint64_t> validation_time_ns{};
  std::atomic<uint64_t> commit_time_ns{};
  std::atomic<uint64_t> total_time_ns{};
  std::atomic<uint64_t> accepted{};
  std::atomic<uint64_t> evaluation_accepted{};
  std::atomic<uint64_t> fallbacks{};
  std::atomic<uint64_t> validation_rejections{};
  std::atomic<uint64_t> deadline_misses{};
  std::atomic<uint32_t> last_cell_nof_prbs{};
  std::atomic<uint32_t> last_first_ue{};
  std::atomic<uint8_t>  last_emitted_mcs{};
};

class no_op_policy final : public scheduler_policy
{
public:
  void add_ue(du_ue_index_t) override {}
  void rem_ue(du_ue_index_t) override {}
  void compute_ue_dl_priorities(slot_point, slot_point, span<ue_newtx_candidate>) override {}
  void compute_ue_ul_priorities(slot_point, slot_point, span<ue_newtx_candidate>) override {}
  void save_dl_newtx_grants(pdu_span<dl_msg_alloc>) override {}
  void save_ul_newtx_grants(pdu_span<ul_sched_info>) override {}
};

class plan_sink_spy final : public scheduler_dapp_ul_plan_sink
{
public:
  void publish(uint32_t cell_id, slot_point slot, const sched_slot_ul_result_reader& result) noexcept override
  {
    ++calls;
    last_cell   = cell_id;
    last_slot   = slot;
    last_nof_ul_symbols = result.nof_ul_symbols();
  }

  uint32_t               calls{};
  uint32_t               last_cell{};
  slot_point             last_slot;
  unsigned last_nof_ul_symbols = 0;
};

struct scheduler_fixture {
  std::shared_ptr<test_target>                       target = std::make_shared<test_target>();
  std::shared_ptr<scheduler_dapp_interference_cache> interference =
      create_scheduler_dapp_interference_cache(std::chrono::seconds(1));
  scheduler_dapp_policy_mode        policy_mode;
  std::chrono::nanoseconds          deadline;
  scheduler_dapp_guardrails         guardrails;
  /// Parameters of the cell. The default is the FDD cell of the scheduler test bench. Declared before the simulator,
  /// which is built from them.
  cell_config_builder_params        cell_params;
  scheduler_test_sim_config         config;
  scheduler_test_simulator          simulator;
  sched_ue_creation_request_message ue_request;
  sched_ue_creation_request_message ue2_request{};

  explicit scheduler_fixture(scheduler_dapp_policy_mode                mode         = scheduler_dapp_policy_mode::authoritative,
                             std::chrono::nanoseconds                  deadline_    = std::chrono::seconds(1),
                             scheduler_dapp_guardrails                 guardrails_  = scheduler_dapp_guardrails{8},
                             bool                                      auto_crc     = false,
                             std::optional<cell_config_builder_params> cell_params_ = std::nullopt) :
    policy_mode(mode),
    deadline(deadline_),
    guardrails(guardrails_),
    config{.auto_crc = auto_crc},
    simulator(make_config(cell_params_)),
    ue_request(add_cell_and_ue())
  {
  }

private:
  scheduler_test_sim_config make_config(const std::optional<cell_config_builder_params>& cell_params_)
  {
    config.dapp_hooks =
        create_scheduler_dapp_hook_provider(target, interference, guardrails, deadline, {}, {}, policy_mode);
    config.slot_control = guardrails.slot_control;
    if (cell_params_) {
      cell_params    = *cell_params_;
      config.max_scs = cell_params.scs_common;
    }
    return config;
  }

  sched_ue_creation_request_message add_cell_and_ue()
  {
    auto cell = sched_config_helper::make_default_sched_cell_configuration_request(cell_params);
    simulator.add_cell(cell);
    auto ue =
        sched_config_helper::create_default_sched_ue_creation_request(simulator.cell_cfg().params, {LCID_MIN_DRB});
    simulator.add_ue(ue, true);
    return ue;
  }

public:
  void push_dl_data(unsigned bytes = 10000)
  {
    simulator.push_dl_buffer_state(
        dl_buffer_state_indication_message{ue_request.ue_index, LCID_MIN_DRB, bytes, simulator.next_slot_rx()});
  }

  bool run_until_next_dl_call()
  {
    const uint32_t before = target->dl_calls.load(std::memory_order_relaxed);
    return simulator.run_slot_until([&] { return target->dl_calls.load(std::memory_order_relaxed) != before; }, 100);
  }

  /// Run slots until the UE actually gets a DL PDCCH.
  ///
  /// Distinct from run_until_next_dl_call(), which only waits for the policy to
  /// be *invoked*. A policy call does not guarantee a grant: the scheduler can
  /// still drop the PDSCH for reasons that have nothing to do with the policy --
  /// most commonly "UCI allocation failed" when no dedicated PUCCH resource
  /// indicator is free in that slot. Asserting a grant on the first invoked slot
  /// therefore fails whenever PUCCH resources happen to be exhausted there,
  /// which measured at roughly one run in eight.
  bool run_until_dl_pdcch()
  {
    return simulator.run_slot_until([&] { return simulator.find_ue_dl_pdcch(ue_request.crnti) != nullptr; }, 100);
  }

  void add_second_ue()
  {
    ue2_request =
        sched_config_helper::create_default_sched_ue_creation_request(simulator.cell_cfg().params, {LCID_MIN_DRB});
    ue2_request.ue_index = to_du_ue_index(1);
    ue2_request.crnti    = to_rnti(0x4602);
    simulator.add_ue(ue2_request, true);
  }

  void push_ul_data_for(const sched_ue_creation_request_message& ue, unsigned bytes = 10000)
  {
    simulator.push_bsr(ul_bsr_indication_message{to_du_cell_index(0),
                                                 ue.ue_index,
                                                 ue.crnti,
                                                 bsr_format::SHORT_BSR,
                                                 {ul_bsr_lcg_report{uint_to_lcg_id(2), bytes}}});
  }

  void push_ul_data(unsigned bytes = 10000) { push_ul_data_for(ue_request, bytes); }

  bool run_until_next_ul_call()
  {
    const uint32_t before = target->ul_calls.load(std::memory_order_relaxed);
    return simulator.run_slot_until([&] { return target->ul_calls.load(std::memory_order_relaxed) != before; }, 100);
  }

  const ul_sched_info* run_until_pusch()
  {
    const ul_sched_info* result = nullptr;
    simulator.run_slot_until(
        [&] {
          for (const auto& pusch : simulator.last_sched_result()->ul.puschs) {
            if (pusch.pusch_cfg.rnti == ue_request.crnti) {
              result = &pusch;
              return true;
            }
          }
          return false;
        },
        100);
    return result;
  }
};

ocudu_dapp_radio_time_v1 to_radio_time(slot_point slot) noexcept
{
  return {static_cast<uint16_t>(slot.sfn()),
          static_cast<uint16_t>(slot.slot_index()),
          static_cast<uint16_t>(slot.numerology()),
          0};
}

uint64_t monotonic_now_ns() noexcept
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

void publish_interference(scheduler_fixture& test, span<const uint8_t> mask)
{
  const slot_point                   next = test.simulator.next_slot.without_hyper_sfn();
  scheduler_dapp_interference_update update{};
  update.context.struct_size             = sizeof(update.context);
  update.context.schema_id               = OCUDU_DAPP_SCHEDULER_CONTEXT_INTERFERENCE_MAP_V1;
  update.context.schema_version          = 1;
  update.context.producer_instance_id[0] = 91;
  update.context.producer_generation     = 2;
  update.context.source_sequence         = 77;
  update.context.cell_id                 = 0;
  update.context.confidence_q16          = 1U << 15U;
  update.context.created                 = to_radio_time(next - 1);
  update.context.valid_from              = to_radio_time(next);
  update.context.valid_until             = to_radio_time(next + 100);
  update.prb_confidence                  = mask;
  update.publish_monotonic_ns            = monotonic_now_ns();
  ASSERT_EQ(test.interference->publish(update), scheduler_dapp_context_result::accepted);
}

} // namespace

TEST(scheduler_dapp_policy, publishes_stable_features_and_applies_valid_priority_intent)
{
  scheduler_fixture test;
  test.push_dl_data();
  ASSERT_TRUE(test.run_until_dl_pdcch());
  EXPECT_EQ(test.target->last_cell.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(test.target->last_slice.load(std::memory_order_relaxed), DEFAULT_DRB_RAN_SLICE_ID.value());
  EXPECT_EQ(test.target->last_candidates.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(test.target->last_worker.load(std::memory_order_relaxed),
            1000U + test.target->last_lane.load(std::memory_order_relaxed));
  EXPECT_GE(test.target->total_time_ns.load(std::memory_order_relaxed),
            test.target->feature_time_ns.load(std::memory_order_relaxed) +
                test.target->dapp_time_ns.load(std::memory_order_relaxed) +
                test.target->validation_time_ns.load(std::memory_order_relaxed) +
                test.target->commit_time_ns.load(std::memory_order_relaxed));
}

TEST(scheduler_dapp_policy, publishes_dl_hol_served_rate_and_first_tx_bler_with_explicit_validity)
{
  scheduler_fixture test;
  test.simulator.auto_uci = true;
  test.simulator.register_uci_handler([](uci_indication& indication) {
    for (auto& pdu : indication.ucis) {
      std::visit(
          [](auto& payload) {
            std::fill(payload.harqs.begin(), payload.harqs.end(), mac_harq_ack_report_status::nack);
          },
          pdu.pdu);
    }
  });
  test.push_dl_data(100000);
  ASSERT_TRUE(test.run_until_next_dl_call());

  uint32_t flags = test.target->last_candidate_flags.load(std::memory_order_relaxed);
  EXPECT_NE(flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_HOL_DELAY_VALID_V1, 0U);
  EXPECT_NE(flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_AVERAGE_RATE_VALID_V1, 0U);
  EXPECT_EQ(flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_BLER_VALID_V1, 0U);
  EXPECT_EQ(test.target->last_average_rate_bps.load(std::memory_order_relaxed), 0U);

  // The simulator supplies NACK first-transmission HARQ feedback. Wait until at
  // least one grant has advanced rate history and its NACK has reached
  // ue_cell, then verify that both values cross the Class-B boundary.
  ASSERT_TRUE(test.simulator.run_slot_until(
      [&] {
        const uint32_t current_flags = test.target->last_candidate_flags.load(std::memory_order_relaxed);
        return (current_flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_BLER_VALID_V1) != 0 &&
               test.target->last_average_rate_bps.load(std::memory_order_relaxed) != 0;
      },
      100));
  EXPECT_EQ(test.target->last_direction.load(std::memory_order_relaxed), OCUDU_DAPP_SCHEDULER_DL_V1);
  EXPECT_FLOAT_EQ(test.target->last_bler.load(std::memory_order_relaxed), 1.0f);
  EXPECT_GE(test.target->last_bler_nof_observations.load(std::memory_order_relaxed), 1U);
  EXPECT_LE(test.target->last_bler_nof_observations.load(std::memory_order_relaxed),
            OCUDU_DAPP_SCHEDULER_BLER_WINDOW_SIZE_V1);
}

TEST(scheduler_dapp_policy, publishes_ul_served_rate_and_first_tx_bler_but_not_synthetic_hol)
{
  scheduler_fixture test;
  test.simulator.auto_crc = true;
  test.push_ul_data(100000);
  ASSERT_TRUE(test.run_until_next_ul_call());

  uint32_t flags = test.target->last_candidate_flags.load(std::memory_order_relaxed);
  EXPECT_EQ(flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_HOL_DELAY_VALID_V1, 0U);
  EXPECT_NE(flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_AVERAGE_RATE_VALID_V1, 0U);
  EXPECT_EQ(flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_BLER_VALID_V1, 0U);
  EXPECT_EQ(test.target->last_average_rate_bps.load(std::memory_order_relaxed), 0U);

  ASSERT_TRUE(test.simulator.run_slot_until(
      [&] {
        const uint32_t current_flags = test.target->last_candidate_flags.load(std::memory_order_relaxed);
        return (current_flags & OCUDU_DAPP_SCHEDULER_CANDIDATE_BLER_VALID_V1) != 0 &&
               test.target->last_average_rate_bps.load(std::memory_order_relaxed) != 0;
      },
      100));
  EXPECT_EQ(test.target->last_direction.load(std::memory_order_relaxed), OCUDU_DAPP_SCHEDULER_UL_V1);
  EXPECT_FLOAT_EQ(test.target->last_bler.load(std::memory_order_relaxed), 0.0f);
  EXPECT_GE(test.target->last_bler_nof_observations.load(std::memory_order_relaxed), 1U);
  EXPECT_LE(test.target->last_bler_nof_observations.load(std::memory_order_relaxed),
            OCUDU_DAPP_SCHEDULER_BLER_WINDOW_SIZE_V1);
}

TEST(scheduler_dapp_policy, forbid_is_authoritative_but_invalid_output_selects_complete_fallback)
{
  scheduler_fixture test;
  test.target->mode.store(test_target::behavior::forbid, std::memory_order_relaxed);
  test.push_dl_data();
  ASSERT_TRUE(test.run_until_next_dl_call());
  EXPECT_EQ(test.simulator.find_ue_dl_pdcch(test.ue_request.crnti), nullptr);

  const uint32_t invalid_before = test.target->invalid_reports.load(std::memory_order_relaxed);
  test.target->mode.store(test_target::behavior::invalid, std::memory_order_relaxed);
  // Wait for the grant itself rather than for the policy call, so an unrelated
  // UCI allocation failure in one slot does not read as a fallback failure.
  ASSERT_TRUE(test.run_until_dl_pdcch());
  EXPECT_GT(test.target->invalid_reports.load(std::memory_order_relaxed), invalid_before);
}

TEST(scheduler_dapp_policy, evaluation_only_validates_outputs_but_preserves_complete_conventional_policy)
{
  scheduler_fixture test(scheduler_dapp_policy_mode::evaluation_only);
  test.target->mode.store(test_target::behavior::forbid, std::memory_order_relaxed);
  test.push_dl_data();
  // Evaluation-only never lets the dApp block a grant, so wait for the grant
  // rather than for the policy call: how many slots that takes depends on PUCCH
  // resource availability, which is not what this test is about.
  ASSERT_TRUE(test.run_until_dl_pdcch());
  EXPECT_EQ(test.target->accepted.load(std::memory_order_relaxed), 0U);
  EXPECT_GE(test.target->evaluation_accepted.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(test.target->fallbacks.load(std::memory_order_relaxed), 0U);

  const uint32_t invalid_before      = test.target->invalid_reports.load(std::memory_order_relaxed);
  const uint32_t rejections_before   = test.target->validation_rejections.load(std::memory_order_relaxed);
  const uint32_t measurements_before = test.target->measurement_calls.load(std::memory_order_relaxed);
  test.target->mode.store(test_target::behavior::invalid, std::memory_order_relaxed);
  ASSERT_TRUE(test.run_until_dl_pdcch());
  // Deltas, not absolutes. Each of these counts one policy call, and the number
  // of policy calls is exactly the quantity that varies when a slot fails UCI
  // allocation -- so asserting absolute totals here is asserting the scheduler's
  // slot timing, which was the source of a one-in-four flake.
  EXPECT_GT(test.target->invalid_reports.load(std::memory_order_relaxed), invalid_before);
  EXPECT_GT(test.target->validation_rejections.load(std::memory_order_relaxed), rejections_before);
  EXPECT_GT(test.target->measurement_calls.load(std::memory_order_relaxed), measurements_before);
}

TEST(scheduler_dapp_policy, valid_output_after_the_complete_class_b_deadline_retains_conventional_policy)
{
  scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::microseconds(100));
  test.target->mode.store(test_target::behavior::late_forbid, std::memory_order_relaxed);
  test.push_dl_data();
  ASSERT_TRUE(test.run_until_dl_pdcch());
  EXPECT_EQ(test.target->accepted.load(std::memory_order_relaxed), 0U);
  EXPECT_GT(test.target->fallbacks.load(std::memory_order_relaxed), 0U);
  EXPECT_GT(test.target->deadline_misses.load(std::memory_order_relaxed), 0U);
}

TEST(scheduler_dapp_policy, rejects_an_unavailable_lane_without_replacing_the_conventional_policy)
{
  auto  target   = std::make_shared<test_target>();
  auto  fallback = std::make_unique<no_op_policy>();
  auto* original = fallback.get();
  auto  result   = create_scheduler_dapp_policy(std::move(fallback), target, target->lane_count(), {0, 1, 52, 32});
  EXPECT_EQ(result.get(), original);

  EXPECT_FALSE(create_scheduler_dapp_hook_provider(target, {}, {}, std::chrono::nanoseconds::zero()));
  EXPECT_FALSE(create_scheduler_dapp_hook_provider(target, {}, {}, std::chrono::seconds(2)));
}

TEST(scheduler_dapp_policy, forwards_the_committed_ul_result_to_the_optional_plan_sink)
{
  auto target = std::make_shared<test_target>();
  auto sink   = std::make_shared<plan_sink_spy>();
  auto hooks  = create_scheduler_dapp_hook_provider(target, {}, {}, std::chrono::microseconds(100), {}, sink);
  ASSERT_NE(hooks, nullptr);
  const slot_point      slot{0, 41, 1};
  ul_sched_result result{};
  result.nof_ul_symbols = 12;
  hooks->publish_ul_plan(3, slot, result);
  EXPECT_EQ(sink->calls, 1U);
  EXPECT_EQ(sink->last_cell, 3U);
  EXPECT_EQ(sink->last_slot, slot);
  EXPECT_EQ(sink->last_nof_ul_symbols, 12U);
}

TEST(scheduler_dapp_policy, enforces_host_quiet_reservation_without_invoking_the_dapp)
{
  const slot_point        decision_slot{0, 41, 3};
  const slot_point        transmission_slot = decision_slot + 4;
  std::array<uint16_t, 1> widths{52};
  auto                    reservations = create_quiet_reservation_manager(widths);
  ASSERT_NE(reservations, nullptr);

  quiet_reservation_request request{};
  request.intent.struct_size         = sizeof(request.intent);
  request.intent.abi_major           = OCUDU_DAPP_ABI_MAJOR_V1;
  request.intent.abi_minor           = OCUDU_DAPP_ABI_MINOR_V1;
  request.intent.request_id[0]       = 81;
  request.intent.earliest_start      = to_radio_time(transmission_slot);
  request.intent.latest_start        = to_radio_time(transmission_slot);
  request.intent.duration_slots      = 1;
  request.intent.repeat_count        = 1;
  request.intent.first_prb           = 11;
  request.intent.nof_prbs            = 6;
  request.intent.requested_level     = OCUDU_DAPP_QUIET_NO_NEW_PUSCH_V1;
  request.intent.budget_class        = 1;
  request.intent.confidence_q16      = 1U << 15U;
  request.publish_monotonic_ns       = monotonic_now_ns();
  request.intent.expiry_monotonic_ns = request.publish_monotonic_ns + 500'000'000;
  request.source_instance_id         = {91, 92};
  request.source_generation          = 3;
  request.source_sequence            = 4;
  request.observed_slot              = decision_slot;
  ASSERT_EQ(reservations->submit(request).result, quiet_reservation_result::accepted);

  auto target = std::make_shared<test_target>();
  target->enabled.store(false, std::memory_order_relaxed);
  auto policy = create_scheduler_dapp_policy(std::make_unique<no_op_policy>(),
                                             target,
                                             0,
                                             {0, 1, 52, 32},
                                             {},
                                             {},
                                             std::chrono::microseconds(100),
                                             reservations);
  ASSERT_NE(policy, nullptr);
  policy->compute_ue_ul_priorities(decision_slot, transmission_slot, {});
  const auto mask = policy->get_ul_newtx_avoid_prbs(transmission_slot);
  ASSERT_EQ(mask.size(), widths[0]);
  EXPECT_TRUE(std::all_of(mask.begin() + 11, mask.begin() + 17, [](uint8_t value) { return value == 1; }));
  EXPECT_EQ(target->ul_calls.load(std::memory_order_relaxed), 0U);
  EXPECT_TRUE(policy->get_ul_newtx_avoid_prbs(transmission_slot + 1).empty());
}

TEST(scheduler_dapp_policy, sensing_slots_avoid_every_prb_for_new_pusch_without_invoking_the_dapp)
{
  // Slot 9 of every 20 at 30 kHz: the slot whose index in the hyperframe is 9 modulo 20, in every frame.
  scheduler_dapp_guardrails guardrails{};
  guardrails.quiet_slots = {20, 9, 1};
  auto target            = std::make_shared<test_target>();
  target->enabled.store(false, std::memory_order_relaxed);
  auto policy = create_scheduler_dapp_policy(std::make_unique<no_op_policy>(),
                                             target,
                                             0,
                                             {0, 1, 52, 32},
                                             {},
                                             guardrails,
                                             std::chrono::microseconds(100));
  ASSERT_NE(policy, nullptr);

  const slot_point sensing{1, 41, 9};
  policy->compute_ue_ul_priorities(sensing - 4, sensing, {});
  const auto mask = policy->get_ul_newtx_avoid_prbs(sensing);
  ASSERT_EQ(mask.size(), 52U);
  EXPECT_TRUE(std::all_of(mask.begin(), mask.end(), [](uint8_t value) { return value == 1; }));
  EXPECT_EQ(target->ul_calls.load(std::memory_order_relaxed), 0U);

  // The next uplink slot of the pattern's frame is not a sensing slot; the same position a frame later is.
  const slot_point other = sensing + 5;
  policy->compute_ue_ul_priorities(other - 4, other, {});
  EXPECT_TRUE(policy->get_ul_newtx_avoid_prbs(other).empty());
  const slot_point next_frame = sensing + 20;
  policy->compute_ue_ul_priorities(next_frame - 4, next_frame, {});
  EXPECT_EQ(policy->get_ul_newtx_avoid_prbs(next_frame).size(), 52U);
}

TEST(scheduler_dapp_policy, quiet_window_actuation_keeps_its_prbs_free_of_new_pusch_exactly_in_its_air_slots)
{
  // The scheduler and its dApp policy share the slot control plane; a submitter hands the mailbox a quiet window.
  auto                      plane = create_slot_control_plane();
  scheduler_dapp_guardrails guardrails{8};
  guardrails.slot_control = plane;
  // Every PUSCH is acknowledged, so that the UE is granted new data in every uplink slot.
  scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::seconds(1), guardrails, true);
  test.target->enabled.store(false, std::memory_order_relaxed);
  slot_cell_control* cell = plane->cell(to_du_cell_index(0));
  ASSERT_NE(cell, nullptr);
  const slot_mailbox_client_id client = cell->open_mailbox_client();
  test.push_ul_data(100000);
  ASSERT_NE(test.run_until_pusch(), nullptr);
  slot_clock_reading now;
  ASSERT_TRUE(cell->read_clock(now));

  // RBs 0..19 for 40 slots on the air. The scheduler takes the record up eight slots before the first of them.
  constexpr unsigned air_lead = 8;
  constexpr unsigned validity = 40;
  slot_actuation     actuation;
  actuation.request_id                    = 77;
  actuation.kind                          = slot_actuation_kind::quiet_window;
  actuation.quiet_window                  = {};
  actuation.quiet_window.nof_ranges       = 1;
  actuation.quiet_window.ranges[0]        = {0, 20};
  actuation.quiet_window.air_offset_slots = air_lead;
  actuation.target                        = slot_target::after(4);
  actuation.validity_slots                = validity + air_lead;
  const slot_submit_result submitted      = cell->submit(client, actuation);
  ASSERT_EQ(submitted.status, slot_submit_status::queued);
  const uint64_t first_air = submitted.target_slot_count + air_lead;

  unsigned inside = 0, overlapping_before = 0, overlapping_after = 0;
  for (unsigned i = 0; i != 120; ++i) {
    test.push_ul_data(100000);
    test.simulator.run_slot();
    ASSERT_TRUE(cell->read_clock(now));
    // The result of a slot lists the PUSCHs that are on the air in that slot.
    for (const auto& pusch : test.simulator.last_sched_result()->ul.puschs) {
      if (!pusch.pusch_cfg.new_data || !pusch.pusch_cfg.rbs.is_type1()) {
        continue;
      }
      const bool overlaps = pusch.pusch_cfg.rbs.type1().overlaps(vrb_interval{0, 20});
      if (now.slot_count >= first_air && now.slot_count < first_air + validity) {
        ++inside;
        EXPECT_FALSE(overlaps) << "new PUSCH on a quiet RB " << now.slot_count - first_air << " slots into the window";
      } else if (now.slot_count < first_air) {
        overlapping_before += overlaps ? 1 : 0;
      } else {
        overlapping_after += overlaps ? 1 : 0;
      }
    }
  }
  // The UE is granted in the window, on the other RBs, and on the quiet RBs right before and after it.
  EXPECT_GT(inside, 5U);
  EXPECT_GT(overlapping_before, 0U);
  EXPECT_GT(overlapping_after, 5U);
  slot_actuation_outcome outcomes[4];
  ASSERT_EQ(cell->poll_outcomes(client, outcomes), 2U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
  EXPECT_EQ(outcomes[0].slot_count, submitted.target_slot_count);
  EXPECT_EQ(outcomes[1].result, slot_actuation_result::reverted);
}

/// Duplex configurations of the quiet window test: the k2 values of their uplink grants differ.
struct quiet_window_duplex {
  const char*                                                               name;
  std::optional<cell_config_builder_profiles::tdd_pattern_profile_fr1_30khz> tdd_pattern;
};

class scheduler_dapp_quiet_window : public ::testing::TestWithParam<quiet_window_duplex>
{};

TEST_P(scheduler_dapp_quiet_window, no_new_pusch_is_on_the_air_on_a_quiet_rb_in_any_slot_of_a_window_whatever_its_k2)
{
  std::optional<cell_config_builder_params> params;
  if (GetParam().tdd_pattern) {
    params                       = cell_config_builder_profiles::create(duplex_mode::TDD);
    params->tdd_ul_dl_cfg_common = cell_config_builder_profiles::create_tdd_pattern(*GetParam().tdd_pattern);
  }
  auto                      plane = create_slot_control_plane();
  scheduler_dapp_guardrails guardrails{8};
  guardrails.slot_control = plane;
  scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::seconds(1), guardrails, true, params);
  test.target->enabled.store(false, std::memory_order_relaxed);
  slot_cell_control* cell = plane->cell(to_du_cell_index(0));
  ASSERT_NE(cell, nullptr);
  const slot_mailbox_client_id client = cell->open_mailbox_client();

  // The scheduler states how far ahead of the air it decides an uplink grant: the largest k2 of the cell.
  const unsigned grant_lead = cell->ul_grant_lead_slots();
  unsigned       largest_k2 = 0;
  for (const auto& td_res : test.simulator.cell_cfg().params.ul_cfg_common.init_ul_bwp.pusch_cfg_common->pusch_td_alloc_list) {
    largest_k2 = std::max<unsigned>(largest_k2, td_res.k2);
  }
  ASSERT_GT(largest_k2, 0U);
  EXPECT_EQ(grant_lead, largest_k2);

  // What the test bench observed in the slots of the run, by slot count: the PUSCHs with new data that were on the
  // air in the slot, as the result of the slot lists them, and the uplink grants of the snapshot of the slot.
  struct grant {
    unsigned first_rb;
    unsigned nof_rbs;
    unsigned k2;
  };
  std::map<uint64_t, std::vector<grant>> on_air;
  cell->subscribe_snapshot();
  auto               snapshot = std::make_unique<slot_snapshot>();
  slot_clock_reading now;
  const auto         run_slot = [&]() {
    test.push_ul_data(100000);
    test.simulator.run_slot();
    ASSERT_TRUE(cell->read_clock(now));
    ASSERT_TRUE(cell->read_snapshot(*snapshot));
    ASSERT_EQ(snapshot->clock.slot_count, now.slot_count);
    std::vector<grant> listed;
    for (const auto& pusch : test.simulator.last_sched_result()->ul.puschs) {
      if (pusch.pusch_cfg.new_data && pusch.pusch_cfg.rbs.is_type1() && pusch.pusch_cfg.rnti == test.ue_request.crnti) {
        listed.push_back(
            {pusch.pusch_cfg.rbs.type1().start(), pusch.pusch_cfg.rbs.type1().length(), pusch.context.k2});
      }
    }
    // The snapshot of a slot lists the PUSCHs that are on the air in that slot, each with the k2 of its grant: the
    // scheduler decided it k2 slots earlier. The slot of the snapshot is not the slot of the decision of its grants.
    std::vector<grant> in_snapshot;
    for (unsigned i = 0; i != snapshot->nof_ul_grants; ++i) {
      const slot_snapshot_grant& item = snapshot->ul_grants[i];
      if ((item.flags & slot_snapshot_grant::flag_new_data) != 0 && item.rnti == static_cast<uint16_t>(test.ue_request.crnti)) {
        in_snapshot.push_back({item.rb_start, item.nof_rbs, item.k});
      }
    }
    ASSERT_EQ(in_snapshot.size(), listed.size());
    for (size_t i = 0; i != listed.size(); ++i) {
      EXPECT_EQ(in_snapshot[i].first_rb, listed[i].first_rb);
      EXPECT_EQ(in_snapshot[i].nof_rbs, listed[i].nof_rbs);
      EXPECT_EQ(in_snapshot[i].k2, listed[i].k2);
    }
    if (!listed.empty()) {
      on_air[now.slot_count] = std::move(listed);
    }
  };
  test.push_ul_data(100000);
  ASSERT_NE(test.run_until_pusch(), nullptr);
  for (unsigned i = 0; i != 40; ++i) {
    run_slot();
  }
  ASSERT_FALSE(on_air.empty());
  const uint64_t last_uplink = on_air.rbegin()->first;
  // A number of slots after which the TDD pattern is at the same position, for every pattern of the test.
  const unsigned period = GetParam().tdd_pattern ? 20 : 1;

  // A window without an end on RBs 0..9. Then, at the minimum lead of the mailbox and with the air offset that the
  // scheduler states, a window of 40 slots on RBs 20..29 whose first slot follows an uplink slot: a grant that is on
  // the air right before the window was decided up to k2 slots before, inside the lead of the window.
  const auto window = [&](uint64_t request, uint16_t first_rb, slot_target target, uint32_t validity) {
    slot_actuation actuation;
    actuation.request_id                    = request;
    actuation.kind                          = slot_actuation_kind::quiet_window;
    actuation.quiet_window                  = {};
    actuation.quiet_window.nof_ranges       = 1;
    actuation.quiet_window.ranges[0]        = {first_rb, 10};
    actuation.quiet_window.air_offset_slots = static_cast<uint16_t>(grant_lead);
    actuation.target                        = target;
    actuation.validity_slots                = validity != 0 ? validity + grant_lead : 0;
    return cell->submit(client, actuation);
  };
  const slot_submit_result standing = window(1, 0, slot_target::after(cell->minimum_lead_slots()), 0);
  ASSERT_EQ(standing.status, slot_submit_status::queued);
  const uint64_t standing_first = standing.target_slot_count + grant_lead;
  // The slot of the decision of the timed window, so that its first slot on the air is the slot after an uplink slot.
  uint64_t first = last_uplink + 1;
  while (first < now.slot_count + cell->minimum_lead_slots() + grant_lead + 30) {
    first += period;
  }
  constexpr unsigned validity = 40;
  while (now.slot_count + cell->minimum_lead_slots() + grant_lead < first) {
    run_slot();
  }
  ASSERT_EQ(now.slot_count + cell->minimum_lead_slots() + grant_lead, first);
  const slot_submit_result timed = window(2, 20, slot_target::after(cell->minimum_lead_slots()), validity);
  ASSERT_EQ(timed.status, slot_submit_status::queued);
  ASSERT_EQ(timed.target_slot_count + grant_lead, first);
  for (unsigned i = 0; i != validity + grant_lead + 60; ++i) {
    run_slot();
  }
  cell->unsubscribe_snapshot();

  // The quiet RBs of every slot on the air: the standing window, the timed one in its 40 slots, the standing one
  // again from the slot after them.
  const auto quiet_from = [&](uint64_t count) -> int {
    if (count >= first && count < first + validity) {
      return 20;
    }
    return count >= standing_first ? 0 : -1;
  };
  unsigned in_timed = 0, after_timed = 0, before_standing_on_its_rbs = 0, largest_seen_k2 = 0;
  unsigned misread_as_inside = 0;
  for (const auto& [count, grants] : on_air) {
    const int quiet = quiet_from(count);
    for (const grant& item : grants) {
      largest_seen_k2 = std::max(largest_seen_k2, item.k2);
      const bool on_timed_rbs = item.first_rb < 30 && item.first_rb + item.nof_rbs > 20;
      if (quiet >= 0) {
        EXPECT_FALSE(item.first_rb < static_cast<unsigned>(quiet) + 10 &&
                     item.first_rb + item.nof_rbs > static_cast<unsigned>(quiet))
            << "new PUSCH on quiet RBs " << quiet << ".." << quiet + 9 << " in the slot " << static_cast<int64_t>(count - first)
            << " from the first slot of the timed window: RBs " << item.first_rb << "+" << item.nof_rbs << ", k2 "
            << item.k2;
      } else {
        before_standing_on_its_rbs += item.first_rb < 10 ? 1 : 0;
      }
      in_timed += quiet == 20 ? 1 : 0;
      after_timed += count >= first + validity ? 1 : 0;
      // A grant that is on the air before the window appears to be inside it when the slot of a snapshot is taken for
      // the slot of the decision of its grants and k2 is added to it.
      if (count < first && on_timed_rbs) {
        misread_as_inside += count + item.k2 >= first ? 1 : 0;
      }
    }
  }
  EXPECT_GT(before_standing_on_its_rbs, 0U);
  EXPECT_GT(in_timed, 3U);
  EXPECT_GT(after_timed, 3U);
  EXPECT_GT(misread_as_inside, 0U)
      << "the uplink slot right before the window carries a grant on its RBs; it is before the window";
  EXPECT_LE(largest_seen_k2, grant_lead);
  EXPECT_GT(largest_seen_k2, 0U);
  std::printf("QUIET-WINDOW %s: grant lead %u slots, largest k2 of a grant %u, %u PUSCHs in the timed window, %u "
              "after it, %u before the window that adding k2 to the slot of their snapshot places inside it\n",
              GetParam().name,
              grant_lead,
              largest_seen_k2,
              in_timed,
              after_timed,
              misread_as_inside);

  slot_actuation_outcome outcomes[4];
  ASSERT_EQ(cell->poll_outcomes(client, outcomes), 3U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
  EXPECT_EQ(outcomes[1].result, slot_actuation_result::applied);
  EXPECT_EQ(outcomes[1].slot_count + grant_lead, first);
  EXPECT_EQ(outcomes[2].result, slot_actuation_result::reverted);
}

INSTANTIATE_TEST_SUITE_P(
    duplex,
    scheduler_dapp_quiet_window,
    ::testing::Values(quiet_window_duplex{"fdd", std::nullopt},
                      quiet_window_duplex{"tdd_dddsu", cell_config_builder_profiles::tdd_pattern_profile_fr1_30khz::DDDSU},
                      quiet_window_duplex{"tdd_dddddddsuu",
                                          cell_config_builder_profiles::tdd_pattern_profile_fr1_30khz::DDDDDDDSUU},
                      quiet_window_duplex{"tdd_dsuu", cell_config_builder_profiles::tdd_pattern_profile_fr1_30khz::DSUU}),
    [](const ::testing::TestParamInfo<quiet_window_duplex>& duplex) { return std::string(duplex.param.name); });

TEST(scheduler_dapp_policy, a_quiet_window_costs_the_uplink_the_share_of_the_resource_blocks_that_it_mutes)
{
  // Sensing benchmark, cost side: one UE with a full uplink buffer in the scheduler test bench,
  // and a quiet window without an end on a growing share of the carrier. The measured values are printed as lines
  // that start with "ISAC-BENCH".
  struct result {
    unsigned quiet_rbs;
    double   rbs_per_slot;
    double   bytes_per_slot;
  };
  std::vector<result> results;
  unsigned            carrier_rbs = 0;
  for (const unsigned quiet_rbs : {0U, 4U, 8U, 13U, 26U}) {
    auto                      plane = create_slot_control_plane();
    scheduler_dapp_guardrails guardrails{8};
    guardrails.slot_control = plane;
    scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::seconds(1), guardrails, true);
    test.target->enabled.store(false, std::memory_order_relaxed);
    carrier_rbs             = test.simulator.cell_cfg().params.ul_cfg_common.init_ul_bwp.generic_params.crbs.length();
    slot_cell_control* cell = plane->cell(to_du_cell_index(0));
    test.push_ul_data(100000);
    ASSERT_NE(test.run_until_pusch(), nullptr);
    if (quiet_rbs != 0) {
      slot_actuation actuation;
      actuation.kind                    = slot_actuation_kind::quiet_window;
      actuation.quiet_window            = {};
      actuation.quiet_window.nof_ranges = 1;
      actuation.quiet_window.ranges[0]  = {0, static_cast<uint16_t>(quiet_rbs)};
      ASSERT_EQ(cell->submit(no_slot_mailbox_client, actuation).status, slot_submit_status::queued);
    }
    // Let the grants that were out before the window pass, then measure 400 slots.
    for (unsigned i = 0; i != 20; ++i) {
      test.push_ul_data(100000);
      test.simulator.run_slot();
    }
    uint64_t           rbs = 0, bytes = 0;
    constexpr unsigned nof_slots = 400;
    for (unsigned i = 0; i != nof_slots; ++i) {
      test.push_ul_data(100000);
      test.simulator.run_slot();
      for (const auto& pusch : test.simulator.last_sched_result()->ul.puschs) {
        if (pusch.pusch_cfg.rbs.is_type1()) {
          rbs += pusch.pusch_cfg.rbs.type1().length();
          bytes += pusch.pusch_cfg.tb_size_bytes.value();
          if (quiet_rbs != 0 && pusch.pusch_cfg.new_data) {
            EXPECT_FALSE(pusch.pusch_cfg.rbs.type1().overlaps(vrb_interval{0, quiet_rbs}));
          }
        }
      }
    }
    results.push_back({quiet_rbs, static_cast<double>(rbs) / nof_slots, static_cast<double>(bytes) / nof_slots});
  }
  ASSERT_GT(results[0].rbs_per_slot, 0.0);
  for (const auto& item : results) {
    const double muted    = static_cast<double>(item.quiet_rbs) / carrier_rbs;
    const double rb_loss  = 1.0 - item.rbs_per_slot / results[0].rbs_per_slot;
    const double tbs_loss = 1.0 - item.bytes_per_slot / results[0].bytes_per_slot;
    std::printf(
        "ISAC-BENCH quiet window of %u of %u RBs (%.1f %% muted): %.2f RBs and %.0f bytes per slot, loss %.1f %% of "
        "the RBs and %.1f %% of the uplink bytes\n",
        item.quiet_rbs,
        carrier_rbs,
        100.0 * muted,
        item.rbs_per_slot,
        item.bytes_per_slot,
        100.0 * rb_loss,
        100.0 * tbs_loss);
    // A full-buffer UE takes every RB that the scheduler may give it: the RBs lost are the RBs muted, up to the
    // PUCCH and SRS regions that the grant cannot use either way and the granularity of the transport block size.
    EXPECT_NEAR(rb_loss, muted, 0.06) << item.quiet_rbs;
    EXPECT_NEAR(tbs_loss, muted, 0.08) << item.quiet_rbs;
  }
}

TEST(scheduler_dapp_policy, sensing_schedule_actuation_is_enforced_as_the_configured_sensing_slots_are)
{
  auto                      plane = create_slot_control_plane();
  scheduler_dapp_guardrails guardrails{};
  guardrails.quiet_slots  = {20, 9, 1};
  guardrails.slot_control = plane;
  auto* cell              = static_cast<slot_cell_control_impl*>(plane->cell(to_du_cell_index(0)));
  ASSERT_NE(cell, nullptr);
  auto target = std::make_shared<test_target>();
  target->enabled.store(false, std::memory_order_relaxed);
  auto policy = create_scheduler_dapp_policy(
      std::make_unique<no_op_policy>(), target, 0, {0, 1, 52, 32}, {}, guardrails, std::chrono::microseconds(100));
  ASSERT_NE(policy, nullptr);

  struct no_handler final : slot_actuation_handler {
    slot_actuation_result apply(const slot_actuation&) noexcept override { return slot_actuation_result::applied; }
    void                  capture(slot_actuation_kind, slot_actuation&) noexcept override {}
  } handler;
  slot_point_extended decision{slot_point{1, 41, 0}, 0};
  cell->on_slot_start(decision, std::chrono::steady_clock::now(), handler);
  const auto quiet = [&](slot_point transmission) {
    policy->compute_ue_ul_priorities(decision.without_hyper_sfn(), transmission, {});
    return policy->get_ul_newtx_avoid_prbs(transmission).size() == 52;
  };
  // Without an actuation the configured schedule holds.
  EXPECT_TRUE(quiet(slot_point{1, 41, 9}));
  EXPECT_FALSE(quiet(slot_point{1, 41, 4}));

  // Slot 4 of every 10 instead, from four slots after the decision that takes the actuation up.
  slot_actuation actuation;
  actuation.kind             = slot_actuation_kind::sensing_schedule;
  actuation.sensing_schedule = {10, 4, 1, 4, 3};
  ASSERT_EQ(cell->submit(no_slot_mailbox_client, actuation).status, slot_submit_status::queued);
  decision += 1;
  cell->on_slot_start(decision, std::chrono::steady_clock::now(), handler);
  EXPECT_FALSE(quiet(slot_point{1, 41, 4})) << "three slots ahead: granted before the schedule changed";
  EXPECT_FALSE(quiet(slot_point{1, 41, 9}));
  EXPECT_TRUE(quiet(slot_point{1, 41, 14}));
  EXPECT_FALSE(quiet(slot_point{1, 41, 19}));
  EXPECT_EQ(target->ul_calls.load(std::memory_order_relaxed), 0U);
}

TEST(scheduler_dapp_policy, caller_owned_intent_storage_cannot_be_substituted)
{
  scheduler_fixture test;
  test.target->mode.store(test_target::behavior::replace_storage, std::memory_order_relaxed);
  test.push_dl_data();
  ASSERT_TRUE(test.run_until_dl_pdcch());
  EXPECT_GT(test.target->invalid_reports.load(std::memory_order_relaxed), 0U);
}

TEST(scheduler_dapp_policy, supplies_only_valid_future_interference_context_to_ul_policy)
{
  scheduler_fixture test;
  const unsigned    nof_prbs = test.simulator.cell_cfg().params.dl_cfg_common.init_dl_bwp.generic_params.crbs.length();
  std::vector<uint8_t> mask(nof_prbs);
  mask[0] = 213;
  publish_interference(test, mask);

  test.push_ul_data();
  ASSERT_TRUE(test.run_until_next_ul_call());
  EXPECT_EQ(test.target->interference_sequence.load(std::memory_order_relaxed), 77U);
  EXPECT_EQ(test.target->interference_first_prb.load(std::memory_order_relaxed), mask[0]);
  EXPECT_EQ(test.target->allowed_output_flags.load(std::memory_order_relaxed),
            OCUDU_DAPP_SCHEDULER_ALLOW_AVOID_PRB_MASK_V1);
}

TEST(scheduler_dapp_policy, applies_budgeted_interference_derived_mask_only_to_new_ul_transmissions)
{
  scheduler_fixture test;
  const unsigned    nof_prbs = test.simulator.cell_cfg().params.dl_cfg_common.init_dl_bwp.generic_params.crbs.length();
  std::vector<uint8_t> mask(nof_prbs);
  std::fill_n(mask.begin(), 8, uint8_t{255});
  publish_interference(test, mask);
  test.target->mode.store(test_target::behavior::avoid, std::memory_order_relaxed);
  test.push_ul_data(100000);

  const ul_sched_info* pusch = test.run_until_pusch();
  ASSERT_NE(pusch, nullptr);
  ASSERT_TRUE(pusch->pusch_cfg.rbs.is_type1());
  EXPECT_FALSE(pusch->pusch_cfg.rbs.type1().overlaps(vrb_interval{0, 8}));
}

TEST(scheduler_dapp_policy, late_ul_output_retains_conventional_allocation_and_discards_prb_avoidance)
{
  scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::microseconds(100));
  const unsigned    nof_prbs = test.simulator.cell_cfg().params.dl_cfg_common.init_dl_bwp.generic_params.crbs.length();
  std::vector<uint8_t> mask(nof_prbs);
  std::fill_n(mask.begin(), 8, uint8_t{255});
  publish_interference(test, mask);
  test.target->mode.store(test_target::behavior::late_avoid, std::memory_order_relaxed);
  test.push_ul_data(100000);

  const ul_sched_info* pusch = test.run_until_pusch();
  ASSERT_NE(pusch, nullptr);
  ASSERT_TRUE(pusch->pusch_cfg.rbs.is_type1());
  // Conventional first-fit is free to choose any legal run; the invariant is
  // that the late mask was not accepted or committed.
  EXPECT_EQ(test.target->accepted.load(std::memory_order_relaxed), 0U);
  EXPECT_GT(test.target->fallbacks.load(std::memory_order_relaxed), 0U);
  EXPECT_GT(test.target->deadline_misses.load(std::memory_order_relaxed), 0U);
}

TEST(scheduler_dapp_policy, rejects_avoidance_beyond_host_budget_and_keeps_conventional_allocation)
{
  scheduler_fixture test;
  const unsigned    nof_prbs = test.simulator.cell_cfg().params.dl_cfg_common.init_dl_bwp.generic_params.crbs.length();
  std::vector<uint8_t> mask(nof_prbs, uint8_t{255});
  publish_interference(test, mask);
  test.target->mode.store(test_target::behavior::invalid_avoid, std::memory_order_relaxed);
  test.push_ul_data(100000);

  ASSERT_NE(test.run_until_pusch(), nullptr);
  EXPECT_GT(test.target->invalid_reports.load(std::memory_order_relaxed), 0U);
}

static scheduler_dapp_guardrails assignment_guardrails() noexcept
{
  scheduler_dapp_guardrails g{8};
  g.allow_mcs            = true;
  g.allow_prb_preference = true;
  g.allow_prb_assignment = true;
  return g;
}

TEST(scheduler_dapp_policy, overlapping_preference_under_assignment_keeps_mcs_and_does_not_reject)
{
  scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::seconds(1), assignment_guardrails());
  test.add_second_ue();
  test.target->mode.store(test_target::behavior::prb_pref_overlap, std::memory_order_relaxed);
  test.push_ul_data(100000);
  test.push_ul_data_for(test.ue2_request, 100000);

  ASSERT_TRUE(test.simulator.run_slot_until(
      [&] { return test.target->last_candidates.load(std::memory_order_relaxed) >= 2U; }, 100));
  EXPECT_EQ(test.target->validation_rejections.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(test.target->invalid_reports.load(std::memory_order_relaxed), 0U);
  EXPECT_GE(test.target->accepted.load(std::memory_order_relaxed), 1U);

  const ul_sched_info* first_assign = nullptr;
  const uint32_t       first_ue     = test.target->last_first_ue.load(std::memory_order_relaxed);
  const rnti_t         first_rnti =
      first_ue == static_cast<uint32_t>(test.ue2_request.ue_index) ? test.ue2_request.crnti : test.ue_request.crnti;
  test.simulator.run_slot_until(
      [&] {
        for (const auto& pusch : test.simulator.last_sched_result()->ul.puschs) {
          if (pusch.pusch_cfg.rnti == first_rnti) {
            first_assign = &pusch;
            return true;
          }
        }
        return false;
      },
      100);
  ASSERT_NE(first_assign, nullptr);
  ASSERT_TRUE(first_assign->pusch_cfg.rbs.is_type1());
  // This test spans policy and transmission slots. A later invocation may
  // reserve the preferred run before the observed grant is transmitted, so
  // the conventional allocator can legally place the soft-overlap candidate
  // elsewhere. Exact hard-assignment placement is covered by the next test.
  EXPECT_EQ(first_assign->pusch_cfg.mcs_index.value(), test.target->last_emitted_mcs.load(std::memory_order_relaxed));
}

TEST(scheduler_dapp_policy, legal_preferences_under_assignment_are_hard_assigns)
{
  scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::seconds(1), assignment_guardrails());
  test.simulator.auto_crc = true;
  test.add_second_ue();
  test.target->mode.store(test_target::behavior::prb_pref_legal, std::memory_order_relaxed);
  test.push_ul_data(100000);
  test.push_ul_data_for(test.ue2_request, 100000);

  std::optional<vrb_interval> ue0_vrbs;
  std::optional<vrb_interval> ue1_vrbs;
  test.simulator.run_slot_until(
      [&] {
        const auto* res = test.simulator.last_sched_result();
        if (res == nullptr) {
          return false;
        }
        for (const auto& pusch : res->ul.puschs) {
          if (!pusch.pusch_cfg.rbs.is_type1()) {
            continue;
          }
          const vrb_interval vrbs = pusch.pusch_cfg.rbs.type1();
          // Ignore grants already in flight from a one-candidate policy call;
          // capture the first grant that proves each legal hard assignment was
          // committed after both UEs entered the candidate set.
          if (pusch.pusch_cfg.rnti == test.ue_request.crnti && vrbs.start() == 0 && vrbs.length() == 8) {
            ue0_vrbs = vrbs;
          } else if (pusch.pusch_cfg.rnti == test.ue2_request.crnti && vrbs.start() == 8 && vrbs.length() == 8) {
            ue1_vrbs = vrbs;
          }
        }
        return ue0_vrbs.has_value() && ue1_vrbs.has_value();
      },
      100);
  ASSERT_TRUE(ue0_vrbs.has_value());
  ASSERT_TRUE(ue1_vrbs.has_value());
  EXPECT_EQ(ue0_vrbs->start(), 0U);
  EXPECT_EQ(ue0_vrbs->length(), 8U);
  EXPECT_EQ(ue1_vrbs->start(), 8U);
  EXPECT_EQ(ue1_vrbs->length(), 8U);
  EXPECT_EQ(test.target->validation_rejections.load(std::memory_order_relaxed), 0U);
}

TEST(scheduler_dapp_policy, off_cell_preference_is_still_a_validation_rejection)
{
  scheduler_fixture test(scheduler_dapp_policy_mode::authoritative, std::chrono::seconds(1), assignment_guardrails());
  test.target->mode.store(test_target::behavior::prb_pref_malformed, std::memory_order_relaxed);
  test.push_ul_data(100000);

  ASSERT_NE(test.run_until_pusch(), nullptr);
  EXPECT_GT(test.target->validation_rejections.load(std::memory_order_relaxed), 0U);
  EXPECT_GT(test.target->invalid_reports.load(std::memory_order_relaxed), 0U);
}
