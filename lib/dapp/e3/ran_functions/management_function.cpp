// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "management_function.h"
#include "ocudu/dapp/e3/aper_codec.h"
#include "ocudu/dapp/e3/e3ap_codec.h"
#include "ocudu/dapp/e3/management_service.h"
#include <algorithm>
#include <stdexcept>
#include <variant>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

class management_function final : public e3_ran_function
{
public:
  management_function(management_service& management_, uint16_t ran_function_id) : management(management_)
  {
    auto encoded = e3ap_codec::encode(management_ran_function_data{});
    if (!encoded) {
      throw std::runtime_error("cannot encode the management RAN function data: " + encoded.detail);
    }
    function.ran_function_identifier = ran_function_id;
    function.control_identifiers     = {e3ap_management_control_request};
    function.ran_function_data       = std::move(*encoded.value);
    function.ran_function_name       = "E3SM-DAPP-MGMT";
    function.ran_function_version    = "1.0.0";
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_ran_function_traits traits() const noexcept override
  {
    e3_ran_function_traits result;
    result.maximum_control_bytes = static_cast<uint32_t>(aper_codec::maximum_message_size);
    return result;
  }

  std::optional<e3_control_outcome> execute(const e3_control_request& control) override
  {
    auto request = aper_codec::decode_request(control.data);
    if (!request) {
      return e3_control_outcome::refuse(
          e3ap_cause::invalid_request, "actionData is not an APER ManagementRequest: " + request.detail, true);
    }
    // Remote-facing ceiling: the wire schema permits timeoutUs up to one hour,
    // but the runtime has a single lifecycle job worker: one long remote
    // action would pin it and starve every subsequent management operation,
    // including operator-initiated ones on the local UNIX socket.
    constexpr uint64_t maximum_remote_lifecycle_timeout_us = 30'000'000ULL;
    if (auto* lifecycle = std::get_if<lifecycle_control>(&*request.value)) {
      lifecycle->timeout_us = std::min(lifecycle->timeout_us, maximum_remote_lifecycle_timeout_us);
    }

    // A long operation answers "accepted" with its job in the outcome, and the dApp follows the job. A failed
    // operation is answered negatively and still carries the management response, whose result code says what
    // failed; the E3 cause cannot.
    const auto         response = management.handle(*request.value);
    e3_control_outcome outcome;
    outcome.positive = response.code == management::result_code::ok ||
                       response.code == management::result_code::dry_run_ok ||
                       response.code == management::result_code::accepted;
    if (!outcome.positive) {
      outcome.cause = e3ap_cause::invalid_request;
      outcome.detail =
          response.error_text.empty() ? std::string(management::to_string(response.code)) : response.error_text;
    }
    auto encoded = aper_codec::encode(response);
    if (!encoded) {
      if (outcome.positive) {
        outcome.positive = false;
        outcome.cause    = e3ap_cause::unspecified;
        outcome.detail   = "management response could not be encoded";
      }
      return outcome;
    }
    outcome.outcome = std::move(*encoded.value);
    return outcome;
  }

private:
  management_service&          management;
  e3ap_ran_function_definition function;
};

} // namespace

std::unique_ptr<e3_ran_function> ocudu::dapp::e3::create_management_function(management_service& management,
                                                                             uint16_t            ran_function_id)
{
  return std::make_unique<management_function>(management, ran_function_id);
}
