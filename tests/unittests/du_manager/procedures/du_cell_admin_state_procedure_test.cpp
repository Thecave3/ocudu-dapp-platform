// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Administrative state of a DU cell, as a request from outside the DU (E2SM-CCC CONTROL of O-NRCellDU) sets it:
/// LOCKED, SHUTTING DOWN and UNLOCKED, the service state that the gNB-CU is told, and the time that each takes.

#include "../du_manager_test_helpers.h"
#include "du_manager_procedure_test_helpers.h"
#include "ocudu/du/du_cell_config_helpers.h"
#include "ocudu/du/du_high/du_manager/du_manager_factory.h"
#include "ocudu/support/async/async_test_utils.h"
#include "ocudu/support/executors/task_worker.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <numeric>

using namespace ocudu;
using namespace odu;

namespace {

class du_cell_admin_state_test : public ::testing::Test
{
protected:
  du_cell_admin_state_test() :
    cell_cfgs({config_helpers::make_default_du_cell_config()}),
    dependencies(cell_cfgs),
    du_mng(create_du_manager(dependencies.params))
  {
    dependencies.f1ap.wait_f1_setup.result.value().cells_to_activate.resize(cell_cfgs.size());
    for (unsigned i = 0; i != cell_cfgs.size(); ++i) {
      dependencies.f1ap.wait_f1_setup.result.value().cells_to_activate[i].cgi = cell_cfgs[i].nr_cgi;
    }
    dependencies.f1ap.wait_f1_setup.ready_ev.set();
    dependencies.f1ap.wait_f1_removal.ready_ev.set();
    dependencies.mac.mac_cell.wait_start.ready_ev.set();
    dependencies.mac.mac_cell.wait_stop.ready_ev.set();
    du_mng->get_controller().start();
    dependencies.f1ap.last_du_cfg_req.reset();
  }

  ~du_cell_admin_state_test() override
  {
    std::atomic<bool> done{false};
    worker.push_task_blocking([this, &done]() {
      du_mng->get_controller().stop();
      done = true;
    });
    while (not done) {
      dependencies.worker.run_pending_tasks();
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    worker.wait_pending_tasks();
  }

  void pump(unsigned nof_ticks)
  {
    for (unsigned i = 0; i != nof_ticks; ++i) {
      dependencies.timers.tick();
      dependencies.worker.run_pending_tasks();
    }
  }

  /// Requests an administrative state, and returns the response and the number of ticks of 1 ms it took.
  std::pair<du_cell_admin_state_response, unsigned> request(du_cell_admin_state                state,
                                                            std::optional<nr_cell_global_id_t> nr_cgi = std::nullopt)
  {
    du_cell_admin_state_request              req{nr_cgi.value_or(cell_cfgs[0].nr_cgi), state};
    async_task<du_cell_admin_state_response> task =
        du_mng->get_operation_configurator().handle_cell_admin_state_request(req, dependencies.worker);
    lazy_task_launcher<du_cell_admin_state_response> launcher(task);
    unsigned                                         ticks = 0;
    dependencies.worker.run_pending_tasks();
    for (; ticks != 2000 and not launcher.ready(); ++ticks) {
      dependencies.timers.tick();
      dependencies.worker.run_pending_tasks();
    }
    EXPECT_TRUE(launcher.ready());
    return {launcher.ready() ? launcher.result.value() : du_cell_admin_state_response{}, ticks};
  }

  /// Creates a UE in the cell, as the MAC does on a Msg3.
  void create_ue(du_ue_index_t ue_index)
  {
    auto& f1ap = dependencies.f1ap;
    f1ap.f1ap_ues.emplace(ue_index);
    f1ap.f1ap_ues[ue_index].f1c_bearers.emplace(srb_id_t::srb0);
    f1ap.f1ap_ues[ue_index].f1c_bearers.emplace(srb_id_t::srb1);
    f1ap.next_ue_create_response.result = true;
    f1ap.next_ue_create_response.f1c_bearers_added.resize(2);
    f1ap.next_ue_create_response.f1c_bearers_added[0] = &f1ap.f1ap_ues[ue_index].f1c_bearers[srb_id_t::srb0];
    f1ap.next_ue_create_response.f1c_bearers_added[1] = &f1ap.f1ap_ues[ue_index].f1c_bearers[srb_id_t::srb1];
    ul_ccch_indication_message msg = create_test_ul_ccch_message(to_rnti(0x4601 + (unsigned)ue_index));
    dependencies.mac.wait_ue_create.result.allocated_crnti = msg.tc_rnti;
    dependencies.mac.wait_ue_create.result.ue_index        = ue_index;
    dependencies.mac.wait_ue_create.result.cell_index      = msg.cell_index;
    dependencies.mac.wait_ue_create.ready_ev.set();
    du_mng->get_mac_event_handler().handle_ul_ccch_indication(msg);
    pump(10);
  }

  /// Administrative state of the cell in the last parameter report.
  std::optional<du_cell_admin_state> reported_admin_state() const
  {
    const auto& report = dependencies.param_report_notif.last_report;
    return report.has_value() and not report->cells.empty() ? report->cells[0].admin_state : std::nullopt;
  }

  du_cell_param_report::state_t reported_state() const
  {
    return dependencies.param_report_notif.last_report->cells[0].state;
  }

  /// Service state of the cell in the last gNB-DU Configuration Update.
  const f1ap_cell_status& last_cell_status() const
  {
    return dependencies.f1ap.last_du_cfg_req.value().cells_status.at(0);
  }

  task_worker                 worker{"worker", 16};
  std::vector<du_cell_config> cell_cfgs;
  du_manager_test_bench       dependencies;
  std::unique_ptr<du_manager> du_mng;
};

} // namespace

TEST_F(du_cell_admin_state_test, a_lock_stops_the_cell_and_tells_the_cu_it_is_out_of_service)
{
  const auto [resp, ticks] = request(du_cell_admin_state::locked);
  ASSERT_EQ(resp.result, du_cell_admin_state_response::result_t::applied);
  EXPECT_EQ(resp.state, du_cell_admin_state::locked);
  EXPECT_FALSE(resp.active);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
  // The cell was barred before it stopped, so that idle UEs reselect away.
  EXPECT_TRUE(dependencies.mac.mac_cell.current_cell_barred.value_or(false));
  ASSERT_TRUE(dependencies.f1ap.last_du_cfg_req.has_value());
  EXPECT_EQ(last_cell_status().nr_cgi, cell_cfgs[0].nr_cgi);
  EXPECT_FALSE(last_cell_status().in_service);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::locked);
  EXPECT_EQ(reported_state(), du_cell_param_report::state_t::inactive);

  // A second lock changes nothing.
  dependencies.f1ap.last_du_cfg_req.reset();
  const auto [again, again_ticks] = request(du_cell_admin_state::locked);
  EXPECT_EQ(again.result, du_cell_admin_state_response::result_t::applied);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
  EXPECT_FALSE(dependencies.f1ap.last_du_cfg_req.has_value());
}

TEST_F(du_cell_admin_state_test, an_unlock_starts_a_locked_cell_unbarred_and_tells_the_cu_it_is_in_service)
{
  request(du_cell_admin_state::locked);
  const unsigned starts    = dependencies.mac.mac_cell.start_count;
  const auto [resp, ticks] = request(du_cell_admin_state::unlocked);
  ASSERT_EQ(resp.result, du_cell_admin_state_response::result_t::applied);
  EXPECT_TRUE(resp.active);
  EXPECT_EQ(resp.state, du_cell_admin_state::unlocked);
  EXPECT_EQ(dependencies.mac.mac_cell.start_count, starts + 1);
  EXPECT_FALSE(dependencies.mac.mac_cell.cell_barred_at_last_start.value_or(true));
  EXPECT_TRUE(last_cell_status().in_service);
  EXPECT_FALSE(last_cell_status().switching_off_ongoing);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::unlocked);
  EXPECT_EQ(reported_state(), du_cell_param_report::state_t::active);
}

/// No parameter report of an unlock states an active cell that is still locked: the first report upon change after
/// an unlock is consistent.
TEST_F(du_cell_admin_state_test, an_unlock_never_reports_an_active_cell_as_locked)
{
  request(du_cell_admin_state::locked);
  dependencies.param_report_notif.reports.clear();
  request(du_cell_admin_state::unlocked);

  const auto& reports = dependencies.param_report_notif.reports;
  ASSERT_FALSE(reports.empty());
  for (const du_param_report& report : reports) {
    ASSERT_FALSE(report.cells.empty());
    if (report.cells[0].state != du_cell_param_report::state_t::inactive) {
      EXPECT_EQ(report.cells[0].admin_state, du_cell_admin_state::unlocked);
    }
  }
  EXPECT_EQ(reports.front().cells[0].admin_state, du_cell_admin_state::unlocked);
  EXPECT_EQ(reports.back().cells[0].state, du_cell_param_report::state_t::active);
}

/// A gNB-CU that does not acknowledge the new service state fails the request. The cell keeps the state that it took,
/// and the response and the parameter reports state it.
TEST_F(du_cell_admin_state_test, a_lock_that_the_cu_does_not_acknowledge_fails_and_states_the_locked_cell)
{
  dependencies.f1ap.du_cfg_update_acknowledged = false;
  const auto [resp, ticks]                     = request(du_cell_admin_state::locked);
  EXPECT_EQ(resp.result, du_cell_admin_state_response::result_t::not_confirmed_by_cu);
  EXPECT_EQ(resp.state, du_cell_admin_state::locked);
  EXPECT_FALSE(resp.active);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
  ASSERT_TRUE(dependencies.f1ap.last_du_cfg_req.has_value());
  EXPECT_FALSE(last_cell_status().in_service);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::locked);
  EXPECT_EQ(reported_state(), du_cell_param_report::state_t::inactive);

  // The next request is served: the unanswered update does not hold up the procedures of the cell.
  dependencies.f1ap.du_cfg_update_acknowledged = false;
  const auto [unlock, unlock_ticks]            = request(du_cell_admin_state::unlocked);
  EXPECT_EQ(unlock.result, du_cell_admin_state_response::result_t::not_confirmed_by_cu);
  EXPECT_EQ(unlock.state, du_cell_admin_state::unlocked);
  EXPECT_TRUE(unlock.active);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::unlocked);
  EXPECT_EQ(reported_state(), du_cell_param_report::state_t::active);

  dependencies.f1ap.du_cfg_update_acknowledged = true;
  const auto [lock, lock_ticks]                = request(du_cell_admin_state::locked);
  EXPECT_EQ(lock.result, du_cell_admin_state_response::result_t::applied);
}

TEST_F(du_cell_admin_state_test, shutting_down_a_locked_cell_is_an_incompatible_state)
{
  request(du_cell_admin_state::locked);
  const auto [resp, ticks] = request(du_cell_admin_state::shutting_down);
  EXPECT_EQ(resp.result, du_cell_admin_state_response::result_t::incompatible_state);
  EXPECT_EQ(resp.state, du_cell_admin_state::locked);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::locked);
}

TEST_F(du_cell_admin_state_test, a_cell_that_the_du_does_not_have_is_refused)
{
  nr_cell_global_id_t other = cell_cfgs[0].nr_cgi;
  other.nci                 = nr_cell_identity::create(other.nci.value() + 1).value();
  const auto [resp, ticks]  = request(du_cell_admin_state::locked, other);
  EXPECT_EQ(resp.result, du_cell_admin_state_response::result_t::no_such_cell);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 0U);
}

TEST_F(du_cell_admin_state_test, a_cell_without_ues_that_shuts_down_becomes_locked)
{
  const auto [resp, ticks] = request(du_cell_admin_state::shutting_down);
  ASSERT_EQ(resp.result, du_cell_admin_state_response::result_t::applied);
  EXPECT_EQ(resp.state, du_cell_admin_state::shutting_down);
  // The cell still runs, barred, and admits no UE.
  EXPECT_TRUE(resp.active);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 0U);
  EXPECT_TRUE(dependencies.mac.mac_cell.current_cell_barred.value_or(false));
  EXPECT_EQ(reported_state(), du_cell_param_report::state_t::deactivating);
  EXPECT_TRUE(last_cell_status().in_service);
  EXPECT_TRUE(last_cell_status().switching_off_ongoing);

  // With no UE left, the DU manager locks the cell once it checks.
  pump(500);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::locked);
  EXPECT_EQ(reported_state(), du_cell_param_report::state_t::inactive);
  EXPECT_FALSE(last_cell_status().in_service);
}

TEST_F(du_cell_admin_state_test, a_cell_that_shuts_down_serves_its_ues_and_locks_once_the_last_one_is_gone)
{
  create_ue(to_du_ue_index(0));
  ASSERT_TRUE(dependencies.f1ap.last_ue_create.has_value());

  const auto [resp, ticks] = request(du_cell_admin_state::shutting_down);
  ASSERT_EQ(resp.result, du_cell_admin_state_response::result_t::applied);
  // The DU does not release the UE: it stays in the running cell for as long as the gNB-CU keeps it.
  pump(1000);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 0U);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::shutting_down);

  // The gNB-CU releases the UE, and the cell becomes locked.
  dependencies.mac.wait_ue_delete.result.result = true;
  dependencies.mac.wait_ue_delete.ready_ev.set();
  async_task<void> deletion =
      du_mng->get_f1ap_event_handler().handle_ue_delete_request(f1ap_ue_delete_request{to_du_ue_index(0)});
  lazy_task_launcher<void> launcher(deletion);
  for (unsigned i = 0; i != 500 and not launcher.ready(); ++i) {
    pump(1);
  }
  ASSERT_TRUE(launcher.ready());
  pump(500);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::locked);
}

TEST_F(du_cell_admin_state_test, a_lock_releases_the_ues_of_the_cell_before_it_stops)
{
  create_ue(to_du_ue_index(0));
  ASSERT_TRUE(dependencies.f1ap.last_ue_create.has_value());
  dependencies.mac.wait_ue_delete.result.result = true;
  dependencies.mac.wait_ue_delete.ready_ev.set();
  const auto [resp, ticks] = request(du_cell_admin_state::locked);
  ASSERT_EQ(resp.result, du_cell_admin_state_response::result_t::applied);
  // The gNB-CU did not answer the UE Context Release Request: the DU removed the UE after its timeout, then stopped.
  EXPECT_GE(ticks, 500U);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
}

TEST_F(du_cell_admin_state_test, an_unlock_while_shutting_down_admits_ues_again_without_a_restart)
{
  request(du_cell_admin_state::shutting_down);
  const auto [resp, ticks] = request(du_cell_admin_state::unlocked);
  ASSERT_EQ(resp.result, du_cell_admin_state_response::result_t::applied);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 0U);
  EXPECT_FALSE(dependencies.mac.mac_cell.current_cell_barred.value_or(true));
  EXPECT_EQ(reported_state(), du_cell_param_report::state_t::active);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::unlocked);
  // The watch of the shutdown finds the cell unlocked and does not lock it.
  pump(500);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 0U);
}

TEST_F(du_cell_admin_state_test, a_lock_while_shutting_down_stops_the_cell_at_once)
{
  request(du_cell_admin_state::shutting_down);
  const auto [resp, ticks] = request(du_cell_admin_state::locked);
  ASSERT_EQ(resp.result, du_cell_admin_state_response::result_t::applied);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
  EXPECT_EQ(reported_admin_state(), du_cell_admin_state::locked);
  pump(500);
  EXPECT_EQ(dependencies.mac.mac_cell.stop_count, 1U);
}

// Unit-level bench of the deactivation and activation of a cell by the DU manager, with test doubles of the MAC and
// the F1AP: the CPU time that the DU manager spends, and the time its timers hold the procedure (the bar settling
// window of two SSB periods and the grant flush of the cell stop procedure), in ticks of 1 ms.
TEST_F(du_cell_admin_state_test, bench_lock_and_unlock_of_a_cell)
{
  constexpr unsigned    nof_cycles = 20;
  std::vector<unsigned> lock_ticks, unlock_ticks;
  std::vector<double>   lock_us, unlock_us;
  for (unsigned i = 0; i != nof_cycles; ++i) {
    auto t0                = std::chrono::steady_clock::now();
    auto [lock, l_ticks]   = request(du_cell_admin_state::locked);
    auto t1                = std::chrono::steady_clock::now();
    auto [unlock, u_ticks] = request(du_cell_admin_state::unlocked);
    auto t2                = std::chrono::steady_clock::now();
    ASSERT_EQ(lock.result, du_cell_admin_state_response::result_t::applied);
    ASSERT_EQ(unlock.result, du_cell_admin_state_response::result_t::applied);
    lock_ticks.push_back(l_ticks);
    unlock_ticks.push_back(u_ticks);
    lock_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
    unlock_us.push_back(std::chrono::duration<double, std::micro>(t2 - t1).count());
  }
  auto median = [](std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
  };
  fmt::print("CELL_ADMIN_BENCH cycles={} lock_ms={} unlock_ms={} lock_cpu_us_median={:.1f} unlock_cpu_us_median={:.1f} "
             "lock_cpu_us_max={:.1f} unlock_cpu_us_max={:.1f}\n",
             nof_cycles,
             lock_ticks.front(),
             unlock_ticks.front(),
             median(lock_us),
             median(unlock_us),
             *std::max_element(lock_us.begin(), lock_us.end()),
             *std::max_element(unlock_us.begin(), unlock_us.end()));
  // The lock is held by the bar settling window (two SSB periods) and the grant flush (50 ms), the unlock by nothing.
  const unsigned settling_ms = 2 * to_underlying(cell_cfgs[0].ran.ssb_cfg.ssb_period);
  EXPECT_GE(lock_ticks.front(), 50U);
  EXPECT_LE(lock_ticks.front(), settling_ms + 50U + 5U);
  EXPECT_LE(unlock_ticks.front(), 2U);
}
