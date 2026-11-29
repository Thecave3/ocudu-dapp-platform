<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# Synced schema copies

The `.asn1` modules in this directory are **synced copies of `schemas/e3`** at the repository root, checked in so that
pip wheels of `ocudu-e3` ship the schemas as `ocudu_e3/schema/*.asn1`. Do not edit them here; edit `schemas/e3/` and
re-copy. A source checkout still wins: the schema search order in `ocudu_e3/schema.py` tries this directory last.

`e3sm-llc-v1.asn1` is such a copy too. The two modules under `o-ran/` are unchanged copies of
`schemas/e2/e2sm-llc/o-ran-wg3-e2sm-llc.asn` and `schemas/e2/e2sm/o-ran-wg3-e2sm.asn`, which come from the public
artifact repository of the O-RAN ALLIANCE (<https://gitlab.o-ran.org/wg3>). They are distributed under the Standards
Collaboration Copyright License 1.0, `o-ran/LICENSE`, which must stay with them. `ocudu_e3.llc` reads E3SM-LLC with
them.

`e3sm-kpm-v1.asn1` holds the containers of E3SM-KPM. The ASN.1 module of E2SM-KPM itself (`E2SM-KPM-IEs`) is not here:
it is not published under a licence that allows shipping it. `ocudu_e3.kpm` reads the E2SM-KPM octets when
`OCUDU_E2SM_KPM_ASN1` names a copy of that module.
