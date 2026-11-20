// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/asn1/asn1_ap_codec.h"
#include "ocudu/asn1/e2sm/e2sm_common_ies.h"

using namespace asn1;
using namespace asn1::e2sm;

template const asn1::detail::dyn_array_ops asn1::dyn_array<asn1::e2sm::supported_sul_band_list_l::value_type>::ops;
template const asn1::detail::dyn_array_ops asn1::dyn_array<asn1::e2sm::nr_freq_band_list_l::value_type>::ops;
template const asn1::detail::dyn_array_ops asn1::dyn_array<asn1::e2sm::ue_id_gnb_cu_f1ap_id_list_l::value_type>::ops;
template const asn1::detail::dyn_array_ops asn1::dyn_array<asn1::e2sm::ue_id_gnb_cu_cp_e1ap_id_list_l::value_type>::ops;
