// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/ran_functions/llc/llc_service.h"

namespace ocudu {

/// \brief Packer and unpacker of the E2SM-LLC elements that E2AP carries.
///
/// The elements are those of the Lower Layers Control core: the packer hands their octets to the core and takes the
/// description of the RAN function from it.
class e2sm_llc_asn1_packer : public e2sm_handler
{
public:
  static const std::string short_name;
  static const std::string oid;
  static const std::string func_description;
  static const uint32_t    ran_func_id;
  static const uint32_t    revision;

  /// \param[in] control_enabled_ Whether the RAN function accepts controls: its description then lists the CONTROL
  ///                             styles that the core executes.
  explicit e2sm_llc_asn1_packer(std::shared_ptr<llc::llc_service> service_, bool control_enabled_ = false);

  // See interface for documentation.
  e2sm_action_definition   handle_packed_e2sm_action_definition(const byte_buffer& action_definition) override;
  e2sm_ric_control_request handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req) override;
  e2_ric_control_response  pack_ric_control_response(const e2sm_ric_control_response& e2sm_response) override;
  e2sm_event_trigger_definition
  handle_packed_event_trigger_definition(const byte_buffer& event_trigger_definition) override;
  asn1::unbounded_octstring<true> pack_ran_function_description() override;

private:
  std::shared_ptr<llc::llc_service> service;
  const bool                        control_enabled;
  ocudulog::basic_logger&           logger;
};

} // namespace ocudu
