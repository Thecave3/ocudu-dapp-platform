// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Transport-neutral core of the slice-level PRB quota.
///
/// The quota is the RRM policy ratio of TS 28.541 (attribute \c rRMPolicyRatio of \c RRMPolicy_). E2SM-RC CONTROL
/// style 2 action 6, the \c O-RRMPolicyRatio structure of E2SM-CCC, control 1 of the E3 function E3SM-RC and the
/// operator command of the DU state it in their own encodings and hand it to this core, which is the one place that
/// validates it, submits it to the slot mailbox of the cell and keeps the stored configuration of the DU consistent
/// with the scheduler.

#pragma once

#include "ocudu/ran/nr_cgi.h"
#include "ocudu/ran/rrm.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

class slot_control_plane;

namespace ran_functions {

/// RB limits of one RRM policy member of a cell.
using slice_policy_limits = du_cell_slice_reconfig_request::rrm_policy_config;

/// \brief Stored slice configuration of the DU.
///
/// The DU manager implements it. The core rewrites the stored limits of a cell after the scheduler applied a control
/// that has no validity, thus a cell that restarts resumes with the limits that its scheduler last had.
class slice_policy_store
{
public:
  virtual ~slice_policy_store() = default;

  /// \brief Rewrites the stored RB limits of members of a cell. A member that the cell is not configured with is
  /// ignored.
  ///
  /// The call does not wait for the DU manager.
  virtual void commit(du_cell_index_t cell_index, const std::vector<slice_policy_limits>& limits) = 0;

  /// \brief Reads the stored RB limits of the members that a cell is configured with.
  ///
  /// The call waits for the DU manager: it is for threads that may block.
  virtual std::vector<slice_policy_limits> read(du_cell_index_t cell_index) = 0;
};

/// Cell whose slices the core controls.
struct slice_policy_cell {
  du_cell_index_t     cell_index = to_du_cell_index(0);
  nr_cell_global_id_t nr_cgi;
  /// RBs of the downlink bandwidth, to which the ratios apply.
  uint16_t nof_prbs = 0;
  /// \brief Limits of the RRM policy members that the cell is configured with, before any request.
  ///
  /// The change events state the limits in force against them. Empty: the core knows the limits of a member from the
  /// first request that names it, and reports the members of every request.
  std::vector<slice_policy_limits> configured;
};

/// Parameters of the core.
struct slice_policy_config {
  /// Slot control plane of the scheduler of the DU.
  std::shared_ptr<slot_control_plane> slot_control;
  std::vector<slice_policy_cell>      cells;
  /// Smallest distance in slots between the slot in which a control with a target arrives and its target. The core
  /// raises the minimum lead of the mailbox of every cell to it and never lowers it.
  unsigned minimum_lead_slots = 1;
  /// Interfaces whose controls the core executes.
  bool e2_authorised    = true;
  bool e3_authorised    = true;
  bool local_authorised = true;
  /// [Implementation-defined] Time that the scheduler has to report an outcome after the target slot.
  std::chrono::milliseconds outcome_grace{2000};
};

/// Request to set the RB limits of slices.
struct slice_policy_request {
  control_origin origin;
  /// Cell of the request, by index or by identity. Without either, every cell of the DU.
  std::optional<du_cell_index_t>     cell;
  std::optional<nr_cell_global_id_t> nr_cgi;
  /// RRM policy ratio groups. The ratios are percentages of the downlink RBs of the cell, with
  /// <tt>dedicated <= minimum <= maximum</tt>. The minimum and the maximum are mandatory; an absent dedicated ratio is
  /// zero.
  std::vector<rrm_policy_ratio_group> groups;
  /// Slot at which the scheduler applies the limits. Absent: the next slot that it decides.
  std::optional<slot_target> target;
  /// Number of slots after which the scheduler returns to the limits that preceded the request. Zero keeps the limits
  /// and rewrites the stored configuration.
  uint32_t validity_slots = 0;
};

/// \brief Limits of a member that a request replaced while another origin had set them.
///
/// The core applies the requests of every origin in the order of their slots: the last one applied to a member holds.
/// The outcome of a request names the origins whose limits it replaced.
struct slice_policy_override {
  rrm_policy_member member;
  /// Origin of the request whose limits were in force.
  control_origin overridden;
  /// Slot at which those limits were applied.
  slot_time slot;
};

/// Returns a text that names an origin of a control: "E2 RIC <index>", "E3 dApp <identifier>" or "local".
std::string describe_origin(const control_origin& origin);

/// Returns a text that lists the overrides of an outcome, or an empty text when there is none.
std::string describe_overrides(const std::vector<slice_policy_override>& overrides);

/// Outcome of a request.
struct slice_policy_outcome {
  control_status status = control_status::failed;
  std::string    detail;
  /// First cell of the request.
  du_cell_index_t cell = to_du_cell_index(0);
  /// Slot at which the scheduler of \c cell applied the limits, or the slot seen when the target was missed.
  slot_time slot;
  /// Number of slots that the scheduler of \c cell had run or skipped before \c slot.
  uint64_t slot_count = 0;
  /// UTC of the start of the decision of \c slot in nanoseconds since the Unix epoch, or zero.
  uint64_t utc_ns = 0;
  /// Limits of other origins that the request replaced, in the cell of \c slot.
  std::vector<slice_policy_override> overrides;
};

using slice_policy_completion = std::function<void(const slice_policy_outcome&)>;

/// What the core knows of the slices of a cell.
struct slice_policy_state {
  /// Limits of the stored configuration, as the store states them. Empty when the core has no store.
  std::vector<slice_policy_limits> stored;
  /// Limits that the scheduler applied last without a validity, for each member that a request named.
  std::vector<slice_policy_limits> applied;
  /// Limits of the request with a validity that is in force. While it is not empty the scheduler differs from the
  /// stored configuration on purpose, for the members that it names.
  std::vector<slice_policy_limits> override_limits;
  /// Slot of the last application.
  slot_time last_applied_slot;
  uint64_t  last_applied_slot_count = 0;
};

/// Ratios of a request, in percent of the RBs of the cell.
struct slice_policy_ratios {
  uint8_t dedicated = 0;
  uint8_t minimum   = 0;
  uint8_t maximum   = 100;
};

/// Limits of one RRM policy member before and after a change.
struct slice_policy_member_change {
  rrm_policy_member member;
  /// Limits in force before the change. Absent when the core did not know them: the member is not configured and
  /// no earlier request named it.
  std::optional<rrm_policy_ratio_rb_limits> before;
  rrm_policy_ratio_rb_limits                after;
  /// Ratios of the request that set the limits before and after. Absent for configured limits.
  std::optional<slice_policy_ratios> before_ratios;
  std::optional<slice_policy_ratios> after_ratios;
};

/// \brief Change of the limits that the scheduler of a cell has in force.
///
/// The limits in force are those of the request with a validity while one is in force, otherwise those of the last
/// request without validity, otherwise the configured ones. A change is reported once the scheduler applied it: a
/// request, the start of a request with a validity, its expiry. A request that leaves every limit as it was makes no
/// change.
struct slice_policy_change {
  du_cell_index_t     cell_index = to_du_cell_index(0);
  nr_cell_global_id_t nr_cgi;
  /// RBs of the downlink bandwidth, to which the ratios apply.
  uint16_t nof_prbs = 0;
  /// Members whose limits changed, and only those.
  std::vector<slice_policy_member_change> members;
  /// True while a request with a validity is in force after the change.
  bool override_in_force = false;
  /// Origin of the last request that the change includes. Absent when the change is the end of a validity.
  std::optional<control_origin> origin;
  /// Slot of the last outcome of the scheduler that the change includes.
  slot_time slot;
  uint64_t  slot_count = 0;
  /// UTC of the start of the decision of \c slot in nanoseconds since the Unix epoch, or zero.
  uint64_t utc_ns = 0;
};

/// \brief Receiver of the changes of the core.
///
/// The core calls it from the thread that calls \c slice_policy_service::poll(), without holding a lock of its own.
/// It does not call the core back.
using slice_policy_change_listener = std::function<void(const slice_policy_change&)>;

/// Counters of the core.
struct slice_policy_stats {
  uint64_t nof_executed = 0;
  uint64_t nof_refused  = 0;
  uint64_t nof_missed   = 0;
  uint64_t nof_commits  = 0;
};

/// \brief Core of the slice-level PRB quota.
///
/// Every method is safe to call from any thread that is not a radio thread.
class slice_policy_service
{
public:
  virtual ~slice_policy_service() = default;

  virtual const std::vector<slice_policy_cell>& cells() const noexcept = 0;

  /// Returns the minimum lead that the core advertises for the given cell, in slots.
  virtual unsigned minimum_lead_slots(du_cell_index_t cell_index) const noexcept = 0;

  /// Returns true if controls that arrive over the given interface are executed.
  virtual bool authorises(const control_origin& origin) const noexcept = 0;

  /// \brief Executes a request.
  ///
  /// The core answers through \c on_outcome exactly once: during the call when it refuses the request, otherwise
  /// from the thread that calls \c poll() once the scheduler acted.
  virtual void execute(const slice_policy_request& request, slice_policy_completion on_outcome) = 0;

  /// \brief Collects the outcomes of the scheduler and completes the requests that are due.
  ///
  /// Whoever waits for an outcome calls it, at the interval at which it wants its answer. It never blocks on the
  /// scheduler.
  virtual void poll() noexcept = 0;

  /// Returns true while a request waits for the scheduler.
  virtual bool has_pending() const noexcept = 0;

  /// \brief Sets the stored configuration that the core keeps consistent. The store outlives the core, or is reset
  /// before it goes.
  virtual void set_store(slice_policy_store* store) noexcept = 0;

  /// \brief Reads back the slices of a cell. It waits for the DU manager when the core has a store.
  /// \return False if the core does not control the cell.
  virtual bool read(du_cell_index_t cell_index, slice_policy_state& state) = 0;

  virtual slice_policy_stats stats() const noexcept = 0;

  /// Returns true if the core reports the changes of the limits in force to listeners.
  virtual bool reports_changes() const noexcept { return false; }

  /// \brief Adds a receiver of the changes of the limits in force.
  ///
  /// The core finds the changes when it collects the outcomes of the scheduler, in \c poll(). A listener that needs
  /// the expiry of a validity when no request waits calls \c poll() itself while it listens.
  /// \return Identifier of the listener, or zero when the core reports no change.
  virtual uint64_t add_change_listener(slice_policy_change_listener listener)
  {
    static_cast<void>(listener);
    return 0;
  }
  /// \brief Removes a receiver of changes. It is not called once the method returns.
  virtual void remove_change_listener(uint64_t listener_id) { static_cast<void>(listener_id); }
};

/// \brief Creates the core of the slice-level PRB quota.
/// \return The core, or nullptr with the reason in \c detail when the configuration is not valid.
std::shared_ptr<slice_policy_service> create_slice_policy_service(slice_policy_config config,
                                                                  std::string*        detail = nullptr);

} // namespace ran_functions
} // namespace ocudu
