# OCUDU <-> libe3 end-to-end interoperability

This directory proves, with the real upstream library, that a dApp built on [libe3](https://github.com/wineslab/libe3)
(Northeastern University) attaches to the OCUDU E3AP agent and runs complete E3AP sessions, over libe3's own link layers
and in both of its binary encodings.

The upstream dependency is libe3 **0.6.0**, commit `2d337a4ab2f0dc4e0518e003e62019d7953bd48c` (upstream branch
`fix/109-asn1c-runtime`), selected by the `third_party/libe3` submodule. It is built **twice**:

| Variant    | What it is                                                                                                                                        | CTest prefix             |
| ---------- | ------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------ |
| `upstream` | libe3 0.6.0 exactly as it is, no patch: what a third party has today. Its dApp states no capabilities, so the agent serves it libe3's own grammar | `dapp_e3ap_libe3`        |
| `shared`   | the same libe3 with the series in `patches/` applied: the shared grammar proposed to libe3. Its dApp asks for the `fragmentation` capability      | `dapp_e3ap_libe3_shared` |

Both run against the same OCUDU agent, so the gate shows that the agent serves today's libe3 and the proposed one, and
that the proposal breaks neither.

OCUDU carries no transport patch for libe3 any more: libe3 0.6.0's POSIX link has one endpoint per dApp and, on SCTP,
uses one PDU per message, PPID `0x00E3A001` and the stream split the agent uses. Both projects generate their APER
codecs with the same asn1c commit (`e4ee5e4`, the `third_party/asn1c` submodule), which libe3 0.6.0 pins itself.

## What is built

With `-DOCUDU_DAPP_LIBE3_INTEROP=ON` the build:

1. copies the `third_party/libe3` submodule (the grammar in `schemas/e3/interop/libe3` is checked against it at
   configure time) into the build tree once per variant, or copies `-DOCUDU_LIBE3_SOURCE_DIR=<checkout>`, or, without
   the submodule, fetches `OCUDU_LIBE3_GIT_TAG`;
2. applies `patches/*.patch` to the `shared` copy only;
3. builds each copy with `LIBE3_ENABLE_SCTP=ON`, `LIBE3_ENABLE_JSON=OFF`, `LIBE3_ENABLE_ZMQ=ON` when libzmq is found,
   `LIBE3_ENABLE_PROTOBUF=ON` when libprotobuf and protoc are found, and the ASN.1 encoder, against the asn1c built at
   configure time by `cmake/modules/OCUDUAsn1c.cmake`;
4. builds `libe3_interop_dapp` and `libe3_interop_vectors` (and their `_shared` twins), which link libe3 and nothing
   from OCUDU;
5. registers two CTest legs per variant that run `python/tests/test_libe3_e2e.py --variant <variant>`: `.e2e_zmq`
   (libe3's ZMQ link over `ipc://` and `tcp://` against the agent's ZMQ carrier, plus the encoder cross-checks; needs
   only libzmq) and `.e2e_sctp` (libe3's POSIX link over SCTP against the agent's SCTP carrier; exits 77, reported as
   skipped, when the kernel has no SCTP). Each leg runs once per encoding libe3 was built with (APER, Protobuf).

```text
git submodule update --init third_party/asn1c third_party/libe3
cmake -S . -B build -DOCUDU_DAPP_LIBE3_INTEROP=ON
cmake --build build --target libe3_interop_dapp libe3_interop_vectors \
      libe3_interop_dapp_shared libe3_interop_vectors_shared e3ap_test_server
ctest --test-dir build -R 'dapp_e3ap_libe3'
cmake --build build --target libe3_interop_report   # gate + report in build/dapp-interop-report/
```

## What the tests assert

Per link layer and encoding (SCTP, ZMQ `ipc://`, ZMQ `tcp://`; APER, Protobuf), for both variants:

- `test_full_session`: the libe3 dApp reports version 0.6.0; completes setup and sees RAN functions 10 (telemetry
  identifiers 1..8) and 11 (control 1); subscribes and reads the granted function (10) and the granted interval (20000
  µs) from the response; has a subscription to an unknown telemetry refused and reads cause 6 (`unsupportedIdentifier`)
  and the detail text; receives indications of at most 32 KiB; sends a management control with `requestAck` and gets one
  positive `E3-ControlResponse` with the outcome; sends one without `requestAck` and gets no answer; sends an unreadable
  control and gets a refusal with cause 7 (`invalidRequest`); sees no `E3-MessageAck`; sends a report with its sequence
  identifier, which the agent hands on; receives an xApp control with `requestAck` and sequence identifier 3000000000,
  answers it, and the answer reaches the RAN side; re-issues it with the same sequence identifier; has the delete
  confirmed by an `E3-SubscriptionResponse`; releases. The `upstream` dApp reports that it has no capabilities; the
  `shared` dApp that `fragmentation` was granted.
- `test_two_libe3_dapps_in_a_row_get_different_identifiers`: a freed identifier is not handed to the next dApp.
- `test_catalog_admission_extension_over_real_libe3_control_action`: a management extension carried as a libe3 control
  action.
- `test_payloads_above_32_kib_reach_a_libe3_dapp_that_negotiated_fragmentation` (**`shared` only**; skipped by design
  for `upstream`, which has no way to receive them): PUSCH-symbol payloads above 32 KiB arrive in fragments and libe3
  hands each to its handler whole.
- `test_two_concurrent_libe3_dapps_share_the_zmq_sockets` (ZMQ legs): two dApps on the agent's sockets do not see each
  other's traffic as their own.
- `test_a_stopping_ran_releases_the_libe3_dapp` (SCTP, APER): on agent shutdown the dApp reports "released by RAN".

Cross-checks against the linked libe3's encoder, once per variant (in the ZMQ leg when libzmq is present):

- asn1tools reproduces every PDU the linked libe3 encodes, on libe3's grammar (`upstream`) or on the shared grammar
  (`shared`);
- the shared grammar reads everything libe3 writes;
- libe3 reads what the shared grammar writes without additions, and a setup request that states capabilities;
- the pinned Protobuf vectors are what libe3's `ProtobufE3Encoder` encodes.

Measured on the builder image (aarch64, kernel SCTP, libzmq and libprotobuf present, 2026-11-18): `upstream` runs 28
tests (23 end-to-end, 5 cross-checks) and skips the fragmentation test in each of its 6 link-layer/encoding
combinations; `shared` runs 34 (29 end-to-end, 5 cross-checks) with no skip.

libe3's own vectors are also checked in the default build, without this option:
`dapp_e3ap_asn1_codec.writes_what_libe3_writes_for_every_message_of_its_golden_test`,
`dapp_e3ap_protobuf_codec.decodes_and_reproduces_vectors_from_the_libe3_protobuf_encoder` and
`python/tests/test_libe3_interop.py` (`dapp_e3ap_libe3.interop`).

### What is not covered

- libe3 in the RAN role against an OCUDU dApp: the proposed series changes libe3's dApp side only (a libe3 RAN grants no
  capability).
- By-reference delivery, subscription modification, `dAppInstance` and the two new messages with libe3: the series
  declares them and does not act on them.
- libe3's TCP and IPC POSIX links, and its JSON encoding (built off here, and not implemented by OCUDU by decision).
- A decoder generated by an unpatched asn1c reading several unknown additions in one SEQUENCE; see the next section.

## The proposed series (`patches/`)

Four patches against libe3 `2d337a4`, applied in order to the `shared` variant only. They are a proposal to libe3's
maintainers and have not been offered upstream yet; they carry no `Signed-off-by` (libe3's contribution rules ask the
submitter to add their own).

| Patch | Subject                                                                         | What it does                                                                                                                                                                                                     |
| ----- | ------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 0001  | `messages: declare the grammar additions shared with OCUDU`                     | the shared grammar in ASN.1 and Protobuf (`schemas/e3/e3ap-shared-1.0.0.asn1` is byte-identical to the resulting `messages/asn1/V1/e3ap-1.0.0.asn1`), regenerated pins, cause `targetTimeMissed`, the ledger row |
| 0002  | `types, encoder: carry the simple shared additions over ASN.1 and Protobuf`     | the simple additions through libe3's public types and both encoders, absent by default                                                                                                                           |
| 0003  | `dapp: ask for capabilities, and hand fragmented payloads to the handler whole` | capability request and reassembly of fragmented indications and control responses on the dApp side                                                                                                               |
| 0004  | `docs: propose the rules of the shared grammar and a table of RAN function ids` | the append-only rule, the ledger, capabilities instead of vendor profiles, the identifier registry                                                                                                               |

Not in the series: granting and fragmenting on libe3's RAN side, a `dAppInstance` option, the two new messages,
by-reference delivery. libe3's JSON encoder is left untouched and compiling.

Two facts found while building it, both documented in [docs/dapp/e3_alignment.md](../../../docs/dapp/e3_alignment.md):

- APER writes one presence bit per _declared_ extension addition, so a PDU that carries an addition changes bytes when
  the grammar declares more additions. That is why patch 0001 regenerates some of libe3's pins, and why OCUDU's codec
  writes four of libe3 0.6.0's twenty golden messages with a longer bitmap.
- asn1c's APER decoder skips only the first unknown extension addition of a SEQUENCE. OCUDU's asn1c build carries the
  fix (`cmake/modules/asn1c-patches/0001-aper-skip-every-unknown-extension-addition.patch`); libe3's build does not, so
  the agent sends a root-grammar peer no RAN function name or version.

## The report

`scripts/libe3_interop_report.py --build build` (the `libe3_interop_report` target) runs the fail-closed gate
`scripts/check_dapp_interop_gate.py` and renders what it proved into `build/dapp-interop-report/`: the result per libe3
variant, a table per variant, link layer and encoding (passed, or skipped and why), the issue-by-issue comparison,
provenance (OCUDU commit, libe3 and asn1c submodule commits, the proposed series, CMake options, toolchain, binary build
times), the coverage of every libe3 0.6.0 message (pinned vector, codec, asn1tools crossing, exchanged on the wire and
in which variant), the sessions the real libe3 dApp reported, every required test with status and time, and the captured
output of the interoperability tests. Markdown always, PDF when `pdflatex` is on the path. The exit code is nonzero for
a failed gate or incomplete required test evidence, including when rendering saved results with `--no-run`.

The gate requires every listed test to exist, run and not skip. The one skip it accepts is the fragmentation test inside
the two `upstream` legs, for the reason stated above; the same skip in a `shared` leg fails the gate.

- `--profile auto` (default) probes kernel SCTP. With it the `host` profile runs: both variants over SCTP and ZMQ, and
  every test the issue table cites. Without it the `zmq` profile runs and SCTP is recorded as **SKIPPED**, not as a
  failure. An explicit `host` requires SCTP.

### Issue-by-issue compatibility artifact

Every report links [wineslab/libe3#84](https://github.com/wineslab/libe3/issues/84) and each of its 33 sub-issues (#85
to #102, #104 to #116, #119, #121), plus the related CI issue #81. The tracker audited an older OCUDU (`38fc00bb526c`);
its descriptions are not assumed to describe the current checkout.

Markdown and PDF list each issue's disposition, exact test names and their results, and remaining limitations.
`libe3_issue_coverage.json` carries the same evidence and provenance for automated consumers. The mapping is maintained
in `scripts/libe3_issue_coverage.py` and tested by `dapp_e3ap_libe3.report`
(`python/tests/test_libe3_interop_report.py`).

- Disposition: `ALIGNED` (OCUDU behaves as libe3 0.6.0 does, or libe3 took OCUDU's behaviour); `PROPOSED` (aligned on
  what libe3 has, plus an addition or rule OCUDU proposes, never sent to a peer that did not ask for it);
  `REMAINING-DIFFERENCE`; `NOT-APPLICABLE` (between libe3 and another peer only); `DOCUMENTED`. None asserts that an
  upstream issue is closed.
- Independently, `TESTED`, `PARTIAL`, `NOT RUN`, `FAILED`, `DOCUMENTATION` and `NOT APPLICABLE` describe evidence from
  this run. A generic codec pass cannot substitute for a missing named test.
- Known differences **do not fail CI**. Required test failures, missing tests, or unexpected skips within the selected
  profile do.

In the run of 2026-11-18 on the builder image (`host` profile, 149 tests, all passed): 20 items `ALIGNED`, 8 `PROPOSED`,
1 `REMAINING-DIFFERENCE` (#85: no JSON, no TCP/IPC POSIX link), 4 `NOT-APPLICABLE`, 1 `DOCUMENTED`; every item with
named evidence was `TESTED`.

CI can require an exact libe3 revision with `OCUDU_LIBE3_EXPECTED_REVISION`; the report records
`OCUDU_LIBE3_EFFECTIVE_VERSION` and `OCUDU_LIBE3_EFFECTIVE_REVISION` selected at configure time. Source selection is
explicit checkout, then submodule, then fallback Git pin. Changing the fallback pin alone does not override a
checked-out submodule. The external build path changes with the selected revision and with the patch set, so an older
library is not reused after either changes.

## Regenerating the vectors

After bumping `third_party/libe3`, `scripts/regen_libe3_vectors.py` rewrites the pinned files
(`python/tests/fixtures/libe3_vectors.json`, `tests/unittests/dapp/e3ap_libe3_vectors.inc`); a wire change shows up as a
diff. Run it with `--help` for the sources it accepts.
