// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/ran_functions/authority.h"
#include "ocudu/ran_functions/function_counters.h"
#include <memory>
#include <optional>
#include <string>

namespace ocudu {

/// Authority of the Near-RT RIC of an E2 agent over the RAN functions of the node.
struct e2_ric_authority {
  /// What the RIC may control and subscribe to.
  ran_functions::authority_grant grant = ran_functions::authority_grant::unrestricted();
  /// Identity of the RIC and its role, as the audit log states them.
  std::string peer;
  /// Counters of the RIC in the management inventory. Null: the records are not counted.
  std::shared_ptr<ran_functions::peer_counter> counters;
  /// Index of the RIC among the Near-RT RICs of the node.
  unsigned ric_index = 0;

  /// Returns the authority of a RIC of an agent that is given no policy.
  static const e2_ric_authority& unrestricted()
  {
    static const e2_ric_authority value{ran_functions::authority_grant::unrestricted(), "ric"};
    return value;
  }

  /// Records a refusal of the RIC in the audit log and in its counters.
  void refuse(ran_functions::audit_event   event,
              ran_functions::audit_refusal refusal,
              uint16_t                     ran_function,
              uint16_t                     item,
              const std::string&           detail) const noexcept
  {
    audit(event, ran_function, item, false, detail, std::nullopt, refusal);
  }

  /// Records an event of the RIC in the audit log and in its counters.
  void audit(ran_functions::audit_event      event,
             uint16_t                        ran_function,
             uint16_t                        item,
             bool                            positive,
             const std::string&              detail,
             const std::optional<slot_time>& applied = std::nullopt,
             ran_functions::audit_refusal    refusal = ran_functions::audit_refusal::other) const noexcept
  {
    try {
      ran_functions::audit_record record;
      record.event        = event;
      record.interface    = ran_functions::control_interface::e2;
      record.ran_function = ran_function;
      record.item         = item;
      record.positive     = positive;
      record.refusal      = refusal;
      if (applied.has_value()) {
        record.applied_slot = *applied;
      }
      ran_functions::audit_record::set_text(record.peer, peer);
      ran_functions::audit_record::set_text(record.detail, detail);
      ran_functions::audit_log::instance().record_for(counters.get(), record);
    } catch (...) {
      // The procedure goes on whether or not it is recorded.
    }
  }
};

} // namespace ocudu
