// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief APER codec of the containers that carry two E2AP fields in one E3AP field.
///
/// E2AP has two fields where E3AP has one: event trigger and action definition, indication header and message,
/// control header and message. Every E3 service model that carries E2SM octets holds such a pair in
/// <tt>SEQUENCE { first OCTET STRING, second OCTET STRING, ... }</tt>.

#pragma once

#include "ocudu/adt/span.h"
#include <cstdint>
#include <vector>

namespace ocudu {
namespace ran_functions {

/// Encodes a pair of OCTET STRINGs. Returns false when out of memory.
bool pack_octet_pair(std::vector<uint8_t>& out, span<const uint8_t> first, span<const uint8_t> second);

/// Decodes a pair of OCTET STRINGs and skips the extension additions. Returns false if the octets are not a pair.
bool unpack_octet_pair(std::vector<uint8_t>& first, std::vector<uint8_t>& second, span<const uint8_t> in);

} // namespace ran_functions
} // namespace ocudu
