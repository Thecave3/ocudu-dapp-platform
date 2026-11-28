// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_control_service_impl.h"
#include "e2sm_ccc_control_action_du_executor.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace asn1::e2sm_ccc;
using namespace ocudu;

e2sm_ccc_control_service::e2sm_ccc_control_service(uint32_t style_id_) :
  logger(ocudulog::fetch_basic_logger("E2SM-CCC")), style_id(style_id_)
{
  if (!get_e2sm_ccc_control_style_def(style_id_, control_service_def)) {
    logger.error("Control Service Style %i does not exist\n", style_id_);
  }
}

ran_function_definition_ctrl_item_s e2sm_ccc_control_service::get_control_style_definition()
{
  // TODO: ran_function_definition_ctrl_item_s is from RC, need to remove it from the control_service interface.
  return {};
}

uint32_t e2sm_ccc_control_service::get_style_type()
{
  return style_id;
}

bool e2sm_ccc_control_service::add_e2sm_rc_control_action_executor(
    std::unique_ptr<e2sm_control_action_executor> config_req_executor)
{
  config_req_executors.emplace(config_req_executor->get_action_name(), std::move(config_req_executor));
  return true;
}

e2sm_ccc_control_service_style_2::e2sm_ccc_control_service_style_2() : e2sm_ccc_control_service(2) {}

bool e2sm_ccc_control_service_style_2::control_request_supported(const e2sm_ric_control_request& req)
{
  // The request carries the header and the message of whichever service model unpacked it, so one that another model
  // filled in is not one this service reads.
  const auto* ctrl_hdr = std::get_if<ric_ctrl_hdr_s>(&req.request_ctrl_hdr);
  const auto* ctrl_msg = std::get_if<ric_ctrl_msg_s>(&req.request_ctrl_msg);
  if (ctrl_hdr == nullptr or ctrl_msg == nullptr) {
    return false;
  }

  int64_t ric_style_type = ctrl_hdr->ctrl_hdr_format.ctrl_hdr_format1().ric_style_type;
  if (ric_style_type != 2) {
    return false;
  }

  if (ctrl_msg->ctrl_msg_format.type() != ctrl_msg_format_c::types::ctrl_msg_format2) {
    return false;
  }

  const auto& cell_ctrl_list = ctrl_msg->ctrl_msg_format.ctrl_msg_format2().list_of_cells_ctrl;
  // The decoder refuses empty lists (O-RAN E2SM-CCC clause 9.2.1.7.2), but execute_control_request reads the first
  // cell and its first structure, so a request that reaches here without either is rejected.
  if (cell_ctrl_list.size() == 0 or cell_ctrl_list[0].list_of_cfg_structures.size() == 0) {
    return false;
  }
  for (auto const& cell_ctrl : cell_ctrl_list) {
    // Check if requested cells are present.
    if (cell_ctrl.cell_global_id.type() != cell_global_id_c::types::nr_cgi) {
      return false;
    }

    // TODO: we need to have cell_ids here.
    const auto& nr_cgi = cell_ctrl.cell_global_id.nr_cgi();
    if (nr_cgi.nr_cell_id.to_number() == 0) {
      return false;
    }

    // Check if requested RAN control structures are present.
    for (auto const& cfg_struct : cell_ctrl.list_of_cfg_structures) {
      std::string ran_cfg_struct_name = cfg_struct.ran_cfg_structure_name.to_string();
      auto        it                  = config_req_executors.find(ran_cfg_struct_name);
      // A structure that no executor writes is refused in the outcome, with the cause NotSupported.
      if (it == config_req_executors.end()) {
        continue;
      }
      e2sm_control_action_executor* executor = it->second.get();
      if (not executor->ric_control_action_supported(req)) {
        return false;
      }
    }
  }

  return true;
}

namespace {

/// Structures of a request that one executor applies.
struct executor_part {
  e2sm_control_action_executor* executor = nullptr;
  /// Request that holds the structures of the executor alone.
  e2sm_ric_control_request request;
  /// Index in the request of each cell of the part.
  std::vector<unsigned> cells;
};

/// Builds the part of the request that each executor applies, in the order in which the request names them first.
std::vector<executor_part>
split_request(const e2sm_ric_control_request&                                             req,
              const std::map<std::string, std::unique_ptr<e2sm_control_action_executor>>& executors)
{
  std::vector<executor_part> parts;
  const auto&                cells = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg).ctrl_msg_format.ctrl_msg_format2();
  for (unsigned i = 0, e = cells.list_of_cells_ctrl.size(); i != e; ++i) {
    for (const cfg_structure_write_s& structure : cells.list_of_cells_ctrl[i].list_of_cfg_structures) {
      const auto it = executors.find(structure.ran_cfg_structure_name.to_string());
      if (it == executors.end()) {
        continue;
      }
      auto part = std::find_if(
          parts.begin(), parts.end(), [&it](const executor_part& p) { return p.executor == it->second.get(); });
      if (part == parts.end()) {
        part           = parts.emplace(parts.end());
        part->executor = it->second.get();
        part->request  = req;
        std::get<ric_ctrl_msg_s>(part->request.request_ctrl_msg)
            .ctrl_msg_format.ctrl_msg_format2()
            .list_of_cells_ctrl.clear();
      }
      auto& part_cells = std::get<ric_ctrl_msg_s>(part->request.request_ctrl_msg)
                             .ctrl_msg_format.ctrl_msg_format2()
                             .list_of_cells_ctrl;
      if (part->cells.empty() or part->cells.back() != i) {
        part->cells.push_back(i);
        cell_ctrl_s cell;
        cell.cell_global_id = cells.list_of_cells_ctrl[i].cell_global_id;
        part_cells.push_back(cell);
      }
      part_cells.back().list_of_cfg_structures.push_back(structure);
    }
  }
  return parts;
}

/// Returns whether every structure of a request has an executor.
bool all_structures_served(const e2sm_ric_control_request&                                             req,
                           const std::map<std::string, std::unique_ptr<e2sm_control_action_executor>>& executors)
{
  const auto& cells = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg).ctrl_msg_format.ctrl_msg_format2();
  for (const cell_ctrl_s& cell : cells.list_of_cells_ctrl) {
    for (const cfg_structure_write_s& structure : cell.list_of_cfg_structures) {
      if (executors.count(structure.ran_cfg_structure_name.to_string()) == 0) {
        return false;
      }
    }
  }
  return true;
}

} // namespace

async_task<e2sm_ric_control_response>
e2sm_ccc_control_service_style_2::execute_control_request(const e2sm_ric_control_request& req)
{
  if (not control_request_supported(req)) {
    return launch_async([](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
      CORO_BEGIN(ctx);
      e2sm_ric_control_response ctrl_response;
      ctrl_response.success = false;
      // The procedure asks whether the request is supported before it runs this, and fails it with ctrl_msg_invalid,
      // so a request that gets here and is not supported fails for the same reason.
      ctrl_response.cause.set_ric_request() = cause_ric_request_e::options::ctrl_msg_invalid;
      CORO_RETURN(ctrl_response);
    });
  }

  std::vector<executor_part> parts = split_request(req, config_req_executors);
  // A request whose structures one executor applies alone gets the outcome of that executor as it is.
  if (parts.size() == 1 and all_structures_served(req, config_req_executors)) {
    return parts.front().executor->execute_ric_control_action(parts.front().request);
  }

  // The executors apply their structures one after the other, in the order in which the request names them first, and
  // the structures that no executor writes are refused: E2SM-CCC writes them with CONTROL in no cell of the DU.
  return launch_async([req,
                       parts    = std::move(parts),
                       next     = size_t{0},
                       response = e2sm_ric_control_response{},
                       merged   = e2sm_ric_control_response{}](
                          coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
    CORO_BEGIN(ctx);
    {
      const auto& cells    = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg).ctrl_msg_format.ctrl_msg_format2();
      merged.service_model = e2sm_service_model_t::CCC;
      merged.success       = true;
      merged.ric_ctrl_outcome_present = true;
      auto& outcome = merged.ric_ctrl_outcome.emplace<ctrl_outcome_format_c>().set_ctrl_outcome_format2();
      outcome.list_of_cells_for_ctrl_outcome.resize(cells.list_of_cells_ctrl.size());
      for (unsigned i = 0, e = cells.list_of_cells_ctrl.size(); i != e; ++i) {
        outcome.list_of_cells_for_ctrl_outcome[i].cell_global_id = cells.list_of_cells_ctrl[i].cell_global_id;
      }
    }
    for (; next != parts.size(); ++next) {
      CORO_AWAIT_VALUE(response, parts[next].executor->execute_ric_control_action(parts[next].request));
      {
        auto& outcome = std::get<ctrl_outcome_format_c>(merged.ric_ctrl_outcome)
                            .ctrl_outcome_format2()
                            .list_of_cells_for_ctrl_outcome;
        const auto* part_outcome = std::get_if<ctrl_outcome_format_c>(&response.ric_ctrl_outcome);
        const bool  has_outcome  = response.ric_ctrl_outcome_present and part_outcome != nullptr and
                                 part_outcome->type() == ctrl_outcome_format_c::types::ctrl_outcome_format2;
        const auto& part_cells = std::get<ric_ctrl_msg_s>(parts[next].request.request_ctrl_msg)
                                     .ctrl_msg_format.ctrl_msg_format2()
                                     .list_of_cells_ctrl;
        for (unsigned j = 0, e = parts[next].cells.size(); j != e; ++j) {
          cell_ctrl_outcome_s& cell = outcome[parts[next].cells[j]];
          if (has_outcome and j < part_outcome->ctrl_outcome_format2().list_of_cells_for_ctrl_outcome.size()) {
            const cell_ctrl_outcome_s& from = part_outcome->ctrl_outcome_format2().list_of_cells_for_ctrl_outcome[j];
            for (const auto& item : from.ran_cfg_structures_accepted_list) {
              cell.ran_cfg_structures_accepted_list.push_back(item);
            }
            for (const auto& item : from.ran_cfg_structures_failed_list) {
              cell.ran_cfg_structures_failed_list.push_back(item);
            }
            continue;
          }
          // An executor that gives no outcome failed every structure of the cell.
          for (const auto& structure : part_cells[j].list_of_cfg_structures) {
            cfg_structure_failed_s failed;
            failed.ran_cfg_structure_name         = structure.ran_cfg_structure_name;
            failed.old_values_of_attributes       = structure.old_values_of_attributes;
            failed.requested_values_of_attributes = structure.new_values_of_attributes;
            failed.cause.value                    = cause_opts::unspecified;
            cell.ran_cfg_structures_failed_list.push_back(failed);
          }
        }
        if (not response.success and merged.success) {
          merged.success = false;
          merged.cause   = response.cause;
        }
        if (response.success and response.applied_slot.has_value() and not merged.applied_slot.has_value()) {
          merged.applied_slot = response.applied_slot;
        }
      }
    }
    {
      // The structures that no executor writes.
      const auto& cells   = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg).ctrl_msg_format.ctrl_msg_format2();
      auto&       outcome = std::get<ctrl_outcome_format_c>(merged.ric_ctrl_outcome)
                          .ctrl_outcome_format2()
                          .list_of_cells_for_ctrl_outcome;
      bool refused = false;
      for (unsigned i = 0, e = cells.list_of_cells_ctrl.size(); i != e; ++i) {
        for (const auto& structure : cells.list_of_cells_ctrl[i].list_of_cfg_structures) {
          if (std::none_of(parts.begin(), parts.end(), [&structure](const executor_part& part) {
                return part.executor->get_action_name() == structure.ran_cfg_structure_name.to_string();
              })) {
            cfg_structure_failed_s failed;
            failed.ran_cfg_structure_name         = structure.ran_cfg_structure_name;
            failed.old_values_of_attributes       = structure.old_values_of_attributes;
            failed.requested_values_of_attributes = structure.new_values_of_attributes;
            failed.cause.value                    = cause_opts::not_supported;
            outcome[i].ran_cfg_structures_failed_list.push_back(failed);
            refused = true;
          }
        }
      }
      if (refused and merged.success) {
        merged.success = false;
        merged.cause.set_ric_request().value =
            parts.empty() ? cause_ric_request_e::action_not_supported : cause_ric_request_e::ctrl_failed_to_execute;
      }
    }
    CORO_RETURN(merged);
  });
}
