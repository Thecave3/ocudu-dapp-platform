// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/e3_ran_function.h"

using namespace ocudu::dapp::e3;

e3_subscription_admission e3_ran_function::admit(const e3_subscription_context&   context,
                                                 const e3ap_subscription_request& request)
{
  static_cast<void>(context);
  if (request.time_alignment) {
    return e3_subscription_admission::refuse(e3ap_cause::invalid_request,
                                             "the RAN function has no stream that can be slot aligned");
  }
  if (!request.subscription_data.empty()) {
    return e3_subscription_admission::refuse(e3ap_cause::invalid_request,
                                             "the RAN function defines no subscription data");
  }
  return {std::make_unique<e3_subscription>(), e3ap_cause::unspecified, {}};
}
