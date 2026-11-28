// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "isac_function.h"

namespace ocudu::dapp::e3 {

/// Name of the POSIX shared memory object that holds the sensing ring of the Spectrum service model.
constexpr const char* spectrum_sensing_ring_name = "/e3_l2_sensing";

/// \brief Creates RAN function 1: the Spectrum service model of the OpenAirInterface dApp framework.
///
/// A compatibility function over what E3SM-ISAC is served from. The sensing indication and the sensing ring carry
/// the parts of an uplink slot in which the scheduler planned nothing, taken from the plan that travels with the
/// uplink grid. The PRB block control becomes a quiet window and the sensing policy control a sensing-slot schedule,
/// through the task executor of E3SM-ISAC and under its budget.
std::shared_ptr<e3_ran_function> create_spectrum_function(std::shared_ptr<portable_data_store> store,
                                                          isac_function_config                 config);

} // namespace ocudu::dapp::e3
