// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2sm_dapp_impl.h"

namespace ocudu {

/// Report service of one subscribed E2SM-DAPP action. Its indications follow E3 events and have no period.
class e2sm_dapp_report_service final : public e2sm_report_service
{
public:
  e2sm_dapp_report_service(e2sm_dapp_impl& parent_, e2sm_dapp_report_style style_) : parent(parent_), style(style_) {}
  ~e2sm_dapp_report_service() override
  {
    if (sender != nullptr) {
      parent.remove_subscriber(*sender);
    }
  }

  // See interface for documentation.
  bool start_event_driven_reports(std::unique_ptr<e2sm_indication_sender> sender_) override
  {
    if (sender != nullptr) {
      parent.remove_subscriber(*sender);
    }
    sender = std::move(sender_);
    parent.add_subscriber(style, *sender);
    return true;
  }

  // The service has nothing to report at the period of a subscription.
  bool        collect_measurements() override { return false; }
  bool        is_ind_msg_ready() override { return false; }
  byte_buffer get_indication_message() override { return {}; }
  byte_buffer get_indication_header() override { return {}; }

private:
  e2sm_dapp_impl&                         parent;
  e2sm_dapp_report_style                  style;
  std::unique_ptr<e2sm_indication_sender> sender;
};

} // namespace ocudu
