// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "rc_function.h"
#include "radio_clock.h"
#include "ocudu/dapp/e3/e3sm_rc.h"
#include "ocudu/ran/plmn_identity.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include <mutex>
#include <stdexcept>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;
using namespace ocudu::ran_functions;

namespace {

/// \brief RAN function 15: the E3 adapter of the slice policy core.
///
/// It decodes the control of E3SM-RC into a request of the core and encodes the outcome of the core. The validation,
/// the slot mailbox and the stored configuration of the DU are the business of the core.
class rc_function final : public e3_ran_function
{
public:
  rc_function(std::shared_ptr<slot_control_plane> slot_control,
              const e3ap_rc_control_config&       config,
              uint16_t                            ran_function_id) :
    clock(slot_control),
    service(config.slice_policy),
    control_enabled(config.enabled),
    state(std::make_shared<shared_state>())
  {
    if (!clock.available()) {
      throw std::runtime_error("the E3SM-RC function needs the slot control plane");
    }
    if (service == nullptr) {
      if (config.cells.empty()) {
        throw std::runtime_error("the E3SM-RC function needs the cells that it controls");
      }
      slice_policy_config core_config;
      core_config.slot_control       = slot_control;
      core_config.minimum_lead_slots = config.minimum_lead_slots;
      for (const auto& item : config.cells) {
        if (clock.cell(item.cell) == nullptr) {
          throw std::runtime_error("invalid cell of the E3SM-RC function");
        }
        slice_policy_cell cell;
        cell.cell_index = to_du_cell_index(item.cell);
        cell.nof_prbs   = item.nof_prbs;
        core_config.cells.push_back(cell);
      }
      std::string detail;
      service = create_slice_policy_service(std::move(core_config), &detail);
      if (service == nullptr) {
        throw std::runtime_error(
            detail == "invalid cell of the slice policy core" ? "invalid cell of the E3SM-RC function" : detail);
      }
    }

    e3rc_function_data data;
    data.actions.push_back({e3rc_control_slice_prb_quota,
                            e3rc_style_radio_resource_allocation,
                            e3rc_action_slice_level_prb_quota,
                            "Slice-level PRB quota",
                            true});
    for (const slice_policy_cell& cell : service->cells()) {
      data.cells.push_back({static_cast<uint16_t>(cell.cell_index),
                            cell.nof_prbs,
                            static_cast<uint16_t>(service->minimum_lead_slots(cell.cell_index))});
    }
    if (config.reports != nullptr) {
      // The REPORT services are those of the core, through the E3 adapter of the cores: the octets of E2.
      reports                        = config.reports;
      data.report_definition         = reports->definition().ran_function_data;
      function.telemetry_identifiers = reports->definition().telemetry_identifiers;
    }
    auto encoded = e3rc_codec::encode(data);
    if (!encoded) {
      throw std::runtime_error("cannot encode the E3SM-RC function data: " + encoded.detail);
    }
    function.ran_function_identifier = ran_function_id;
    function.control_identifiers     = {e3rc_control_slice_prb_quota};
    function.ran_function_data       = std::move(*encoded.value);
    function.ran_function_name       = "E3SM-RC";
    function.ran_function_version    = "1.0.0";
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_ran_function_traits traits() const noexcept override
  {
    e3_ran_function_traits result;
    result.timed_controls = true;
    return result;
  }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    if (reports == nullptr) {
      return e3_subscription_admission::refuse(e3ap_cause::unsupported_identifier,
                                               "the function serves no REPORT service of E2SM-RC");
    }
    return reports->admit(context, request);
  }

  std::optional<e3_control_outcome> execute(const e3_control_request& request) override
  {
    const auto refuse = [](e3ap_cause cause, std::string detail) {
      return e3_control_outcome::refuse(cause, std::move(detail));
    };
    if (!control_enabled) {
      return refuse(e3ap_cause::authorization_rejected,
                    "the node does not give dApps the authority over the PRB quota of slices (e3ap_sctp.rc_control)");
    }
    auto decoded = e3rc_codec::decode_control(request.data);
    if (!decoded) {
      return e3_control_outcome::refuse(
          e3ap_cause::invalid_request, "actionData is not an E3RC-ControlMessage: " + decoded.detail, true);
    }
    const e3rc_control_message& message = *decoded.value;
    if (message.ric_style_type != e3rc_style_radio_resource_allocation ||
        message.ric_control_action_id != e3rc_action_slice_level_prb_quota) {
      return refuse(e3ap_cause::unsupported_identifier,
                    "the function serves E2SM-RC control style 2, action 6 (slice-level PRB quota) only");
    }
    const auto& cells = service->cells();
    if (!message.cell && cells.size() != 1) {
      return refuse(e3ap_cause::invalid_request, "the DU has several cells: the control header names one");
    }
    const uint16_t cell_index = message.cell ? *message.cell : static_cast<uint16_t>(cells.front().cell_index);
    bool           controlled = false;
    std::string    list;
    for (const slice_policy_cell& cell : cells) {
      controlled = controlled || cell.cell_index == cell_index;
      list += (list.empty() ? "" : ", ") + std::to_string(cell.cell_index);
    }
    if (!controlled) {
      return refuse(e3ap_cause::invalid_request,
                    "the control header names cell " + std::to_string(cell_index) +
                        ", which the function does not control (cells: " + list + ")");
    }

    slice_policy_request core_request;
    core_request.origin.interface = control_interface::e3;
    core_request.origin.peer      = request.peer.dapp_id;
    core_request.cell             = to_du_cell_index(cell_index);
    core_request.validity_slots   = request.validity_slots.value_or(0);
    for (const auto& group : message.rrm_policy_ratio_list) {
      rrm_policy_ratio_group core_group;
      core_group.dedicated_ratio = group.dedicated_prb_policy_ratio;
      core_group.minimum_ratio   = group.min_prb_policy_ratio;
      core_group.maximum_ratio   = group.max_prb_policy_ratio;
      for (const auto& member : group.members) {
        const auto plmn = plmn_identity::from_bytes(member.plmn_identity);
        if (!plmn.has_value()) {
          return refuse(e3ap_cause::invalid_request, "a PLMN identity of the control is not valid");
        }
        rrm_policy_member core_member;
        core_member.plmn_id     = plmn.value();
        core_member.s_nssai.sst = slice_service_type{member.sst};
        if (member.sd) {
          const auto sd = slice_differentiator::create(*member.sd);
          if (!sd.has_value()) {
            return refuse(e3ap_cause::invalid_request, "a slice differentiator of the control exceeds 24 bits");
          }
          core_member.s_nssai.sd = sd.value();
        }
        core_group.policy_members_list.push_back(core_member);
      }
      core_request.groups.push_back(std::move(core_group));
    }

    // The target of the dApp becomes the target of the mailbox, on the slot grid of the cell.
    if (request.target_time) {
      if (const auto* relative = std::get_if<e3ap_relative_slots>(&*request.target_time)) {
        core_request.target = slot_target::after(relative->slots);
      } else if (const auto* absolute = std::get_if<e3ap_radio_time>(&*request.target_time)) {
        slot_clock_reading now;
        auto*              control = clock.cell(cell_index);
        if (control == nullptr || !control->read_clock(now) || !now.slot.valid()) {
          return refuse(e3ap_cause::unspecified, "the scheduler of the cell has not run a slot yet");
        }
        if (absolute->slots_per_frame != radio_clock::slots_per_frame(now.slot.numerology) ||
            absolute->slot >= absolute->slots_per_frame) {
          return refuse(e3ap_cause::invalid_request, "the target does not lie on the slot grid of the cell");
        }
        if (absolute->cell && *absolute->cell != cell_index) {
          return refuse(e3ap_cause::invalid_request, "the target and the control header name different cells");
        }
        core_request.target = absolute->hyper_frame
                                  ? slot_target::at(*absolute->hyper_frame, absolute->frame, absolute->slot)
                                  : slot_target::at(absolute->frame, absolute->slot);
      }
    }

    const uint64_t token = request.token;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      ++state->nof_waiting;
    }
    // The core answers during the call when it refuses the request, and otherwise from the thread that collects the
    // outcomes of the scheduler, which is this one in poll() or that of another interface.
    service->execute(core_request, [shared = state, token, time = clock](const slice_policy_outcome& outcome) {
      e3_control_outcome          result = to_e3_outcome(outcome, time);
      std::lock_guard<std::mutex> lock(shared->mutex);
      --shared->nof_waiting;
      shared->done.emplace_back(token, std::move(result));
    });
    std::lock_guard<std::mutex> lock(state->mutex);
    for (auto it = state->done.begin(); it != state->done.end(); ++it) {
      if (it->first == token) {
        e3_control_outcome result = std::move(it->second);
        state->done.erase(it);
        return result;
      }
    }
    return std::nullopt;
  }

  void poll(e3_control_completer& completer) noexcept override
  {
    service->poll();
    std::vector<std::pair<uint64_t, e3_control_outcome>> ready;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      ready.swap(state->done);
    }
    for (auto& item : ready) {
      completer.complete(item.first, std::move(item.second));
    }
  }

  bool has_deferred_controls() const noexcept override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->nof_waiting != 0 || !state->done.empty();
  }

private:
  /// Controls in flight. The completions of the core hold it, thus it outlives the function.
  struct shared_state {
    std::mutex mutex;
    unsigned   nof_waiting{0};
    /// Outcomes that wait for the next poll.
    std::vector<std::pair<uint64_t, e3_control_outcome>> done;
  };

  static e3_control_outcome to_e3_outcome(const slice_policy_outcome& outcome, const radio_clock& time)
  {
    e3_control_outcome result;
    try {
      switch (outcome.status) {
        case control_status::applied:
        case control_status::applied_partially: {
          e3rc_control_outcome body;
          body.applied_partially = outcome.status == control_status::applied_partially;
          body.slot_count        = outcome.slot_count;
          auto encoded           = e3rc_codec::encode(body);
          result.positive        = true;
          if (encoded) {
            result.outcome = std::move(*encoded.value);
          }
          break;
        }
        case control_status::invalid_request:
          result = e3_control_outcome::refuse(e3ap_cause::invalid_request, outcome.detail);
          break;
        case control_status::not_authorised:
          result = e3_control_outcome::refuse(e3ap_cause::authorization_rejected, outcome.detail);
          break;
        case control_status::target_slot_missed:
          result = e3_control_outcome::refuse(e3ap_cause::target_time_missed, outcome.detail);
          break;
        case control_status::resources_unavailable:
          result = e3_control_outcome::refuse(e3ap_cause::resource_exhausted, outcome.detail);
          break;
        default:
          result = e3_control_outcome::refuse(e3ap_cause::unspecified, outcome.detail);
          break;
      }
      if (outcome.slot.valid()) {
        e3ap_radio_time applied = time.at(static_cast<unsigned>(outcome.cell), outcome.slot);
        if (outcome.utc_ns != 0) {
          applied.utc_ns = outcome.utc_ns;
        }
        result.applied_time = applied;
      }
    } catch (...) {
      result          = {};
      result.positive = false;
    }
    return result;
  }

  radio_clock                           clock;
  std::shared_ptr<slice_policy_service> service;
  bool                                  control_enabled;
  /// E3 adapter of the core of the REPORT services, or null.
  std::shared_ptr<e3_ran_function> reports;
  e3ap_ran_function_definition     function;
  std::shared_ptr<shared_state>    state;
};

} // namespace

std::shared_ptr<e3_ran_function> ocudu::dapp::e3::create_rc_function(std::shared_ptr<slot_control_plane> slot_control,
                                                                     const e3ap_rc_control_config&       config,
                                                                     uint16_t ran_function_id)
{
  return std::make_shared<rc_function>(std::move(slot_control), config, ran_function_id);
}
