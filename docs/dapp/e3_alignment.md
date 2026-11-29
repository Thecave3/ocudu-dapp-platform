<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E3 alignment: one grammar shared with libe3

This page records how OCUDU's E3 interface was aligned with the other E3 implementations, who contributed what, and the
rules that keep it aligned. It is the short, in-tree counterpart of the alignment design document; the wire itself is
specified in [e3_wire.md](e3_wire.md).

Every statement about status below falls in one of four classes, and the classes are not mixed:

- **verified**: implemented in this tree and covered by a named test;
- **implemented, not verified end to end**: in this tree, tested in isolation only;
- **in progress**: on a branch that is not merged here;
- **planned**: declared or reserved, nothing implemented.

## Decisions

| Decision                                                      | What it means in this tree                                                                                                                                                                                                                                                                                                            | Status                                                                                                                                               |
| ------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------- |
| One E3AP grammar, shared with libe3 (Northeastern University) | `schemas/e3/e3ap-shared-1.0.0.asn1` is libe3 0.6.0's grammar with further additions appended behind each extension marker, and is the same file proposed to libe3 as `messages/asn1/V1/e3ap-1.0.0.asn1` (`tests/interop/libe3/patches/0001`). There is no OCUDU-specific E3AP module                                                  | verified (`dapp_e3ap_libe3.interop`, `dapp_e3ap_asn1_codec.*`)                                                                                       |
| Adopt libe3's root and its own additions unchanged            | `OCTET STRING` names, versions and text; libe3's bounds; `periodicity` in microseconds; `E3-ControlResponse` as root alternative 11 with `requestAck`; `cause`/`detail`; granted `ranFunctionIdentifier`/`periodicity`; `E3-MessageAck` deprecated                                                                                    | verified (`dapp_e3ap_asn1_codec.writes_what_libe3_writes_for_every_message_of_its_golden_test`)                                                      |
| Capabilities instead of a vendor profile                      | The setup request states `capabilities`; the agent grants `fragmentation`, `subscriptionModification`, and `byReference` together with `dataChannel`. A peer that states none is sent only what libe3's own grammar has                                                                                                               | verified (`dapp_e3ap_sctp_server.grants_the_requested_capabilities_that_the_agent_supports`, `.root_grammar_peer_is_sent_only_what_its_grammar_has`) |
| Standardise on SCTP                                           | One association, one PDU per message, PPID `0x00E3A001`, procedures on stream 0 and indications on stream 1; libe3 0.6.0's POSIX link over SCTP uses the same discipline, so OCUDU carries no libe3 transport patch. libe3's ZMQ link is served for libe3 peers                                                                       | verified (`dapp_e3ap_libe3.e2e_sctp`, `.e2e_zmq`)                                                                                                    |
| A fixed PPID now, an IANA request later                       | `0x00E3A001` is not IANA-assigned; a joint request is proposed                                                                                                                                                                                                                                                                        | planned (no request filed)                                                                                                                           |
| No JSON encoding                                              | The agent serves APER and Protobuf. JSON is not implemented and will not be: text parsing has no place on a low-latency path. The proposed libe3 series leaves libe3's JSON encoder untouched                                                                                                                                         | decision                                                                                                                                             |
| No old behaviour behind flags                                 | Profiles, `ocuduProfile`, the `...Long` fields, the early control acknowledgement and the partitioned identifier pool are removed, not disabled                                                                                                                                                                                       | verified (the codec and server tests above)                                                                                                          |
| Management stays over E3                                      | RAN function 11 keeps carrying the dApp management service model as control actions                                                                                                                                                                                                                                                   | verified (`dapp_e3ap_sctp_server.control_gets_one_response_when_it_asks_for_it_or_fails`)                                                            |
| Advertised = implemented                                      | The agent advertises the functions it serves (10 and 11 always; 15 and 17 according to the configuration, see [e3_ran_functions.md](e3_ran_functions.md)) and grants only the capabilities it implements: `radioTime` when it has a slot control plane; `dataChannel` and `serviceUpdate` are declared in the grammar and not granted | verified for E3 capabilities (test above); the E2 side is in [../conformance.md](../conformance.md)                                                  |

## Credits

The names follow the projects' own.

| Party                                                                                | What OCUDU took from it                                                                                                                                                                                                                                                 | Where                                                                                                                                                                                                                            |
| ------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **Northeastern University** (libe3, OAI dApp, E2SM-DAPP, FlexRIC dApp service model) | The E3AP root grammar and procedures; everything in the "adopt" row above; the one-endpoint POSIX link over SCTP; the asn1c pin `e4ee5e4`; E2SM-DAPP; issue [wineslab/libe3#84](https://github.com/wineslab/libe3/issues/84) and its sub-issues as the alignment agenda | `schemas/e3/e3ap-shared-1.0.0.asn1`, `lib/dapp/e3/`, `third_party/libe3`, [../e2/e2sm_dapp.md](../e2/e2sm_dapp.md)                                                                                                               |
| **NVIDIA** (Aerial E3, cuSense, L1-KPM service model, identifier 2)                  | The need for GPU-resident, zero-copy data shaped the generic tensor descriptor (accelerator IPC handles, `managedCoherent` memory domain)                                                                                                                               | `E3-TensorDescriptor`, `E3-MemoryDomain` in the grammar; the agent publishes `posixShared` only                                                                                                                                  |
| **Microsoft** (Janus / jbpf, jrtc-apps)                                              | The hook catalogue and the slot-synchronous control model (apply a SET only at the matching slot, report what was applied). OCUDU implements them as typed, compiled-in seams, not eBPF codelets                                                                        | [seams.md](seams.md), [slot_timing.md](slot_timing.md)                                                                                                                                                                           |
| **Cohere** (USM, E2SM-LLC over E3)                                                   | The requirements for slot-level control and LLC information elements over E3. Slot targeting, applied-slot reporting and the bulk-data descriptors are its prerequisites                                                                                                | declared in the grammar (`targetTime`, `appliedTime`, `E3-RadioTime`); the REPORT services of the service model are served as function 13, `E3SM-LLC` ([../e2/e2sm_llc.md](../e2/e2sm_llc.md)); its CONTROL services are planned |
| **O-RAN WG3**                                                                        | E2AP and the E2 service models (KPM, RC, CCC, LLC) as the source of information elements ("E2SM IEs over E3"); `RANfunctionOID`, mirrored by `ranFunctionOid`                                                                                                           | `lib/e2/`, `E3-RanFunctionDefinition`                                                                                                                                                                                            |
| **DeepSig / OCUDU**                                                                  | The additions marked "Shared grammar" in the file, the agent, the tests, the series proposed to libe3                                                                                                                                                                   | this tree; `tests/interop/libe3/patches`                                                                                                                                                                                         |

What OCUDU proposes to each party, and why, is in the alignment design document and in the reply prepared for libe3#84;
nothing has been posted or sent from this tree.

## What is and is not done

**Verified.**

- The shared grammar in APER (`e3ap_asn1_codec`) and Protobuf (`e3ap_protobuf_codec`), and in Python
  (`python/ocudu_e3`).
- The agent's procedures on it: see [e3_wire.md](e3_wire.md#procedures).
- Interoperability with the real libe3 0.6.0, unmodified and with the proposed series:
  [tests/interop/libe3/README.md](../../tests/interop/libe3/README.md).

**Declared in the grammar, not implemented (planned).** `radioTime` (slot-aligned subscriptions, slot-stamped
indications, slot-targeted controls over E3; the agent refuses `timeAlignment` and `targetTime` today),
`E3-ServiceUpdate`, `ranFunctionOid` values. `dataChannel` and the memory domain `sharedFd` are implemented: sealed
memory-file regions handed over as descriptors on a local socket, see [e3_data_channel.md](e3_data_channel.md), which
also lists what libe3 would implement and what the grammar should say differently.

**In progress on other branches.** A RAN-function interface for the E3 agent with `radioTime`, a RAN-events function
(17) and an RC mirror function (15).

**Done since.** The sensing service model E3SM-ISAC (12) and the Spectrum compatibility function (1), see
[e3sm_isac.md](e3sm_isac.md).

**Planned, nothing in this tree.** Service models 14 and 16 of the registry below, and security and roles on E3. A
compatibility service model for L1-KPM (2) is no longer planned: [nvidia_l1kpm_alignment.md](nvidia_l1kpm_alignment.md)
maps every identifier of L1-KPM to the shared model and states what is asked of NVIDIA.

**Removed.** The `E3DP` FlatBuffers carrier; its reference client is served by E3AP.

## Two findings behind the design

1. **The APER presence bitmap depends on the declared additions.** APER writes one presence bit for every extension
   addition a type _declares_, not only for those present. Two grammars with the same root and a different number of
   declared additions therefore write different bytes for any PDU that carries an addition, even one both know. PDUs
   without additions are byte-identical. This is why the grammar is one shared file and not two kept "compatible": of
   libe3 0.6.0's twenty golden messages, the shared grammar reproduces seventeen octet for octet and writes three with a
   longer bitmap.
2. **asn1c's APER decoder skips only the first unknown addition** of a SEQUENCE. A decoder generated before the shared
   grammar cannot read a RAN function entry that carries two or three of name, version and object identifier when
   anything follows the entry. The agent therefore sends those fields only to peers that stated capabilities, and
   OCUDU's asn1c build carries the one-line fix
   (`cmake/modules/asn1c-patches/0001-aper-skip-every-unknown-extension-addition.patch`).

## RAN function identifier registry

One table, so that two stacks do not give one number to two service models. The same table is proposed to libe3
(`docs/e3ap/shared-grammar.md` in patch 0004). Proposed ranges: 1 to 9 Northeastern and OAI, with 2 fixed to NVIDIA's
L1-KPM; 10 to 19 OCUDU; 1000 and up private. A dApp should match on `ranFunctionName` and `ranFunctionVersion` where the
RAN sends them and on the number where it does not.

| Id  | Service model                                                                                                                                          | Owner                                                                                                                        | In this tree                                                                                                                                                                                                |
| --- | ------------------------------------------------------------------------------------------------------------------------------------------------------ | ---------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 1   | Spectrum (`spectrum_sm`, E3SM-SPEC version 1)                                                                                                          | OAI, Northeastern                                                                                                            | **served as a compatibility function** over E3SM-ISAC when `spectrum_sm` is set; tested with a libe3 dApp ([e3sm_isac.md](e3sm_isac.md#the-spectrum-service-model-ran-function-1))                          |
| 2   | L1-KPM                                                                                                                                                 | NVIDIA; also served by OAI                                                                                                   | not served and not planned: the proposal is that L1-KPM aligns with the shared model, see [nvidia_l1kpm_alignment.md](nvidia_l1kpm_alignment.md)                                                            |
| 10  | OCUDU-PHY-DATA (`ranFunctionName` `E3SM-OCUDU-PHY-DATA`; ASN.1 module `OCUDU-TELEMETRY-SM`)                                                            | OCUDU                                                                                                                        | **implemented** (`e3ap_ran_function_telemetry`)                                                                                                                                                             |
| 11  | DAPP-MGMT (`ranFunctionName` `E3SM-DAPP-MGMT`; ASN.1 module `E3SM-OCUDU-DAPP-MGMT-V1`)                                                                 | OCUDU                                                                                                                        | **implemented** (`e3ap_ran_function_management`)                                                                                                                                                            |
| 12  | ISAC (`ranFunctionName` `E3SM-ISAC`; ASN.1 module `E3SM-ISAC`)                                                                                         | OCUDU; proposed for co-authorship to Northeastern and NVIDIA                                                                 | **implemented**: sensing products, two of three sensing tasks ([e3sm_isac.md](e3sm_isac.md))                                                                                                                |
| 13  | LLC (`ranFunctionName` `E3SM-LLC`; the information elements of O-RAN E2SM-LLC, module `E2SM-LLC-IEs`, with `ranFunctionOid` 1.3.6.1.4.1.53148.1.1.2.5) | O-RAN WG3 for the information elements; Cohere for the requirement over E3; OCUDU for the E3 containers (`e3sm-llc-v1.asn1`) | **implemented** for the REPORT services (DL RLC buffer status, DL HARQ statistics, slot time stamp, CSI copy); no CONTROL; on unless `e3ap_sctp.llc` is cleared. See [../e2/e2sm_llc.md](../e2/e2sm_llc.md) |
| 14  | KPM (`ranFunctionName` `E3SM-KPM`; the information elements of O-RAN E2SM-KPM, module `E2SM-KPM-IEs`, with `ranFunctionOid` 1.3.6.1.4.1.53148.1.2.2.2) | O-RAN WG3 for the information elements; OCUDU for the E3 containers                                                          | **implemented**: the REPORT styles of E2SM-KPM that the node serves over E2, from the same collection ([e3_ran_functions.md](e3_ran_functions.md#function-14-e3sm-kpm))                                     |
| 15  | RC/CCC mirror (selected information elements of E2SM-RC and E2SM-CCC)                                                                                  | OCUDU                                                                                                                        | **implemented**, one control (`E3SM-RC`: slice PRB quota at a target slot); off unless `rc_control` is set                                                                                                  |
| 16  | DAPP-CONFIG (the E3 side of E2SM-DAPP)                                                                                                                 | OCUDU                                                                                                                        | reserved                                                                                                                                                                                                    |
| 17  | RAN-EVENTS                                                                                                                                             | OCUDU                                                                                                                        | **implemented** (`E3SM-OCUDU-RAN-EVENTS`: seam streams and the slot-aligned snapshot); listed in the table proposed to libe3                                                                                |

The renaming of functions 10 and 11 on the wire has not been done. No object identifier is assigned to any OCUDU service
model yet; the arc is an open decision.

## The append-only rule and the ledger

The rules proposed to libe3, and followed here:

1. **One file.** libe3's `messages/asn1/V1/e3ap-1.0.0.asn1` is the reference; `schemas/e3/e3ap-shared-1.0.0.asn1` is a
   byte-for-byte copy and changes only together with it.
2. **The root does not change within version 1.**
3. **Additions are appended**, after the extension marker, at the end of their message, in the order of the ledger. An
   addition is never inserted before another, moved, renamed or retyped; one that is no longer used stays and is marked
   deprecated. The same holds for alternatives of the PDU choice and for values of an extensible enumeration. The first
   finding above is the reason: the position of an addition is the only thing that identifies it on the wire.
4. **Additions are optional, and absent means what it meant before.**
5. **Capabilities, never vendor profiles.** A sender writes an addition that belongs to a feature only when both sides
   stated the feature.
6. **A RAN function says what it is** (name, version, object identifier) and its number is in the registry.
7. **Protobuf follows**: the shared fields take numbers from 100 upwards in each message, in the order of the ASN.1
   grammar, and keep them.

The ledger is the table of wire changes in libe3's `docs/interop.md`; the proposed series adds the row for the shared
additions. In this tree the order is pinned by `python/tests/test_libe3_interop.py` (`dapp_e3ap_libe3.interop`): it
fails when the root of any type differs from libe3's, when libe3's own additions are not first, or when the additions
that follow differ from the pinned list.

## How to propose an addition

1. Check that it is generic. E3AP carries procedures, identity, capabilities, correlation, timing and delivery; anything
   with RAN semantics belongs in a service model (`ranFunctionData`, `subscriptionData`, `protocolData`, `actionData`),
   not in E3AP. See [proposing_extensions.md](proposing_extensions.md) for service-model and ABI extensions.
2. Append it to the grammar at the end of its message, `OPTIONAL`, and, if it changes a procedure, behind a new
   capability bit. Add the Protobuf field with the next number from 100 in that message.
3. Add a row to the ledger and, for a new RAN function, to the registry above.
4. Regenerate the pins: `scripts/update_asn1_pins.py` in libe3, `scripts/regen_libe3_vectors.py` here, and extend the
   pinned list in `python/tests/test_libe3_interop.py`.
5. Send the grammar change to libe3 first (a pull request against its file), then copy the merged file here. Until the
   shared-grammar series is accepted upstream, a change is made in `tests/interop/libe3/patches` and in
   `schemas/e3/e3ap-shared-1.0.0.asn1` together, and both libe3 variants of the interoperability gate must stay green.
6. Do not advertise or grant the capability before the agent implements it.

## Related

- [e3_wire.md](e3_wire.md): the wire, capabilities, procedures
- [tests/interop/libe3/README.md](../../tests/interop/libe3/README.md): the interoperability gate and report
- [seams.md](seams.md), [slot_timing.md](slot_timing.md): seams and slot timing (Janus parity)
- [../e2/e2sm_dapp.md](../e2/e2sm_dapp.md): E2SM-DAPP, the E2 side of the dApp loop
- [../conformance.md](../conformance.md): the generated E2 and E3 conformance report
