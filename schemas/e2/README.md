# E2 service model grammars

| File                               | Module                     | Origin                                                                                                                                                                                                                                                                                                                                             |
| ---------------------------------- | -------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `e2sm_dapp-1.0.0.asn`              | `E2SM-DAPP-IEs`            | Northeastern University. Unchanged copy of `messages/asn1/e2sm_dapp/V1/e2sm_dapp-1.0.0.asn` of libe3 (commit `2d337a4ab2f0`), which is byte-identical to the grammar of flexric's `dapp_sm`. Do not edit it.                                                                                                                                       |
| `e2sm-llc/o-ran-wg3-e2sm-llc.asn`  | `E2SM-LLC-IEs`             | O-RAN ALLIANCE WG3. Unchanged copy of `o-ran-wg3-e2sm-llc.asn` of <https://gitlab.o-ran.org/wg3/e2sm-llc>, tag `r005-v01.01` (commit `049b8cb6f62d`), the grammar of O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05. Licensed under the Standards Collaboration Copyright License 1.0, `e2sm-llc/LICENSE`. Do not edit it.                                   |
| `e2sm-ccc/o-ran-wg3-e2sm-ccc.json` | OpenAPI schema of E2SM-CCC | O-RAN ALLIANCE WG3. Unchanged copy of `o-ran-wg3-e2sm-ccc.json` of <https://gitlab.o-ran.org/wg3/e2sm-ccc>, tag `r005-v08.00` (commit `a151792ece1d`), the schema of O-RAN.WG3.TS.E2SM-CCC-R005-v08.00. `e2sm_ccc_schema_validation_test` validates every E2SM-CCC message of the DU against it. Same licence, `e2sm-ccc/LICENSE`. Do not edit it. |
| `e2sm/o-ran-wg3-e2sm.asn`          | `E2SM-COMMON-IEs`          | O-RAN ALLIANCE WG3. Unchanged copy of `o-ran-wg3-e2sm.asn` of <https://gitlab.o-ran.org/wg3/e2sm>, tag `r005-v08.00`, which `E2SM-LLC-IEs` imports `UEID`, `CGI`, `RANfunction-Name` and the style types from. Same licence, `e2sm/LICENSE`. Do not edit it.                                                                                       |

The codec of `E2SM-DAPP-IEs` is written by hand in `lib/asn1/e2sm/e2sm_dapp.cpp`. See `docs/e2/e2sm_dapp.md`.

The codec of the REPORT part of `E2SM-LLC-IEs` is written by hand in `lib/asn1/e2sm_llc/e2sm_llc.cpp` and checked octet
for octet against asn1c and asn1tools, which both compile the two O-RAN modules above. See `docs/e2/e2sm_llc.md`.

The Standards Collaboration Copyright License allows copying, modifying and distributing the modules in source and
binary form for any purpose other than developing standards, provided the licence and its copyright notice stay with
them. They are therefore checked in with their `LICENSE` files, listed in `REUSE.toml` and `COPYRIGHTS.txt`, and the
Python package `ocudu_e3` ships the same copies with the same licence file.
