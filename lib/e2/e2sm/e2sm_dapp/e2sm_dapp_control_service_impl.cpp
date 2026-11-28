// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_dapp_control_service_impl.h"
#include "e2sm_dapp_asn1_packer.h"
#include "ocudu/support/async/async_event_source.h"

using namespace asn1::e2ap;
using namespace asn1::e2sm_dapp;
using namespace ocudu;

/// Largest dApp and RAN function identifier that E3AP carries.
static constexpr uint64_t max_e3_id = 65535;
/// Largest sequence identifier that E3AP carries.
static constexpr int64_t max_e3_sequence_id = 4294967295;

namespace {

/// Wait of one control for its outcome. The source outlives the observer, as it requires.
struct pending_control {
  explicit pending_control(timer_factory timers) : source(timers) {}

  async_event_source<e2sm_dapp_e3_control_outcome>          source;
  async_single_event_observer<e2sm_dapp_e3_control_outcome> observer;
};

} // namespace

e2sm_dapp_control_service::e2sm_dapp_control_service(std::shared_ptr<e2sm_dapp_e3_bridge> bridge_,
                                                     const e2sm_dapp_config&              config_,
                                                     timer_factory                        timers_,
                                                     task_executor&                       e2_exec_) :
  logger(ocudulog::fetch_basic_logger("E2SM-DAPP")),
  bridge(std::move(bridge_)),
  config(config_),
  timers(timers_),
  e2_exec(e2_exec_)
{
}

bool e2sm_dapp_control_service::control_request_supported(const e2sm_ric_control_request& req)
{
  const auto* ctrl_hdr = std::get_if<e2sm_dapp_ctrl_hdr_s>(&req.request_ctrl_hdr);
  const auto* ctrl_msg = std::get_if<e2sm_dapp_ctrl_msg_s>(&req.request_ctrl_msg);
  if (ctrl_hdr == nullptr or ctrl_msg == nullptr) {
    // The header or the message did not decode.
    return false;
  }
  const e2sm_dapp_ctrl_hdr_format1_s& hdr = ctrl_hdr->ric_ctrl_hdr_formats.ctrl_hdr_format1();
  const e2sm_dapp_ctrl_msg_format1_s& msg = ctrl_msg->ric_ctrl_msg_formats.ctrl_msg_format1();

  // data-size repeats the octet count. A message in which they differ reads as two sizes, so it is refused.
  if (msg.data_size != msg.data.size()) {
    logger.warning("E2SM-DAPP control message with data-size {} for {} octets refused", msg.data_size, msg.data.size());
    return false;
  }
  // E3AP identifies dApps and RAN functions in 1..65535 and sequences in 1..4294967295.
  if (hdr.dapp_id == 0 or hdr.dapp_id > max_e3_id or hdr.ran_function_id == 0 or hdr.ran_function_id > max_e3_id) {
    logger.warning("E2SM-DAPP control for dApp {} and E3 RAN function {} refused: E3 identifiers are in 1..{}",
                   hdr.dapp_id,
                   hdr.ran_function_id,
                   max_e3_id);
    return false;
  }
  if (hdr.sequence_id_present and (hdr.sequence_id < 0 or hdr.sequence_id > max_e3_sequence_id)) {
    logger.warning("E2SM-DAPP control with sequence-id {} refused: E3 sequences are in 1..{}",
                   hdr.sequence_id,
                   max_e3_sequence_id);
    return false;
  }
  return true;
}

e2sm_ric_control_response e2sm_dapp_control_service::make_response(const e2sm_dapp_e3_control_outcome& outcome,
                                                                   std::optional<uint32_t>             sequence_id,
                                                                   int64_t                             timestamp_ns)
{
  e2sm_ric_control_response response   = {};
  response.service_model               = e2sm_service_model_t::DAPP;
  response.ric_call_process_id_present = false;

  // The outcome is stamped when it is built, on the realtime clock of the node. It goes with a failure too.
  e2sm_dapp_ctrl_outcome_s          ctrl_outcome;
  e2sm_dapp_ctrl_outcome_format1_s& f1 = ctrl_outcome.ric_ctrl_outcome_formats.ctrl_outcome_format1();
  f1.timestamp_present                 = true;
  f1.timestamp                         = timestamp_ns;
  if (sequence_id.has_value()) {
    f1.sequence_id_present = true;
    f1.sequence_id         = sequence_id.value();
  }
  if (not outcome.outcome_data.empty()) {
    f1.e3_ctrl_outcome_present = true;
    f1.e3_ctrl_outcome.from_bytes(outcome.outcome_data);
  }
  response.ric_ctrl_outcome_present = true;
  response.ric_ctrl_outcome         = std::move(ctrl_outcome);

  switch (outcome.result) {
    case e2sm_dapp_e3_control_result::relayed:
    case e2sm_dapp_e3_control_result::applied:
      response.success = true;
      break;
    case e2sm_dapp_e3_control_result::rejected:
      response.success                 = false;
      response.cause.set_ric_request() = cause_ric_request_e::ctrl_failed_to_execute;
      break;
    case e2sm_dapp_e3_control_result::dapp_not_connected:
      response.success                 = false;
      response.cause.set_ric_request() = cause_ric_request_e::sys_not_ready;
      break;
    case e2sm_dapp_e3_control_result::overloaded:
      response.success                 = false;
      response.cause.set_ric_request() = cause_ric_request_e::function_res_limit;
      break;
    case e2sm_dapp_e3_control_result::timeout:
      response.success                 = false;
      response.cause.set_ric_request() = cause_ric_request_e::ctrl_timer_expired;
      break;
  }
  return response;
}

async_task<e2sm_ric_control_response>
e2sm_dapp_control_service::execute_control_request(const e2sm_ric_control_request& req)
{
  const e2sm_dapp_ctrl_hdr_format1_s& hdr =
      std::get<e2sm_dapp_ctrl_hdr_s>(req.request_ctrl_hdr).ric_ctrl_hdr_formats.ctrl_hdr_format1();
  const e2sm_dapp_ctrl_msg_format1_s& msg =
      std::get<e2sm_dapp_ctrl_msg_s>(req.request_ctrl_msg).ric_ctrl_msg_formats.ctrl_msg_format1();

  e2sm_dapp_e3_control control;
  control.dapp_id         = static_cast<uint16_t>(hdr.dapp_id);
  control.ran_function_id = static_cast<uint16_t>(hdr.ran_function_id);
  control.data.assign(msg.data.begin(), msg.data.end());
  // A sequence identifier of zero is the absent one of E3AP.
  if (hdr.sequence_id_present and hdr.sequence_id != 0) {
    control.sequence_id = static_cast<uint32_t>(hdr.sequence_id);
  }
  // Only "NoAck" suppresses the acknowledge, and with it the answer of the dApp.
  // See O-RAN.WG3.TS.E2AP-R005-v09.00, Section 8.2.4.2.
  control.ack_requested = not req.ric_ctrl_ack_request_present or req.ric_ctrl_ack_request;
  control.answer_wait   = config.control_timeout;

  return launch_async(
      [this,
       control     = std::move(control),
       sequence_id = std::optional<uint32_t>{},
       pending     = std::shared_ptr<pending_control>{},
       outcome     = e2sm_dapp_e3_control_outcome{}](coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
        CORO_BEGIN(ctx);

        sequence_id = control.sequence_id;
        pending     = std::make_shared<pending_control>(timers);
        pending->observer.subscribe_to(pending->source,
                                       config.control_timeout,
                                       e2sm_dapp_e3_control_outcome{e2sm_dapp_e3_control_result::timeout, {}});

        // The completion may come from another thread, or after the wait ended. It reaches the wait through the E2
        // executor, and only while the wait is still there: the first of outcome and timer answers the control, and
        // whatever comes after it finds no wait.
        bridge->send_xapp_control(std::move(control),
                                  [&exec = e2_exec, &log = logger, weak = std::weak_ptr<pending_control>(pending)](
                                      e2sm_dapp_e3_control_outcome result) {
                                    bool dispatched = exec.execute([&log, weak, result = std::move(result)]() mutable {
                                      if (std::shared_ptr<pending_control> wait = weak.lock()) {
                                        wait->source.set(std::move(result));
                                      } else {
                                        log.debug("Outcome of an xApp control that is already answered dropped");
                                      }
                                    });
                                    (void)dispatched;
                                  });

        CORO_AWAIT_VALUE(outcome, pending->observer);
        if (outcome.result == e2sm_dapp_e3_control_result::timeout) {
          logger.warning("No outcome of the xApp control within {} ms", config.control_timeout.count());
        } else if (outcome.result == e2sm_dapp_e3_control_result::rejected) {
          logger.info("xApp control refused by its dApp: {}", outcome.detail);
        }

        CORO_RETURN(make_response(outcome, sequence_id, e2sm_dapp_realtime_ns()));
      });
}
