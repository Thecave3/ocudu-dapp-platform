<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# Bulk data by reference to a co-located Near-RT RIC

An E2AP PDU over SCTP carries at most 65535 octets (9100 over DTLS). Some reports are larger: the E2SM-LLC SRS copy of 4
receive ports and 4 symbols of a 273-PRB carrier is about 120 kB, of 8 ports about 245 kB; a large E2SM-KPM report of
many UEs grows the same way. A Near-RT RIC, or an xApp host, on the host of the DU can receive such reports by
reference: the indication message goes to a row of a sealed shared memory region that the RIC maps read-only, and the
RIC Indication carries where it is. The memory and the channel that passes its descriptor are those of the E3 agent
([../dapp/e3_data_channel.md](../dapp/e3_data_channel.md)); this page specifies the E2 side.

It is an OCUDU extension at the level of the service model, to be proposed to O-RAN WG3. A RIC that does not use it sees
nothing of it.

## Wire format

The module is [`schemas/e2/e2sm-ocudu-bulk.asn`](../../schemas/e2/e2sm-ocudu-bulk.asn), aligned PER as E2AP and the
E2SMs. Two wrappers, each starting with the extension bit, its padding and the octets `OCBR` (`00 4F 43 42 52`):

| Wrapper                      | Sent by | In place of                                                     | Holds                                                                                                                          |
| ---------------------------- | ------- | --------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------ |
| `OCUDU-BulkActionDefinition` | RIC     | the RIC Action Definition of a REPORT action                    | `minimumBytes` (smallest indication message to deliver by reference) and the action definition of the service model, unchanged |
| `OCUDU-BulkIndicationHeader` | node    | the RIC Indication Header of every indication of such an action | the delivery (`inBand` or `byReference`) and the indication header of the service model, unchanged                             |

The action definition of a service model cannot be taken for the wrapper: those of E2SM-KPM, -LLC and -RC start with the
RIC Style Type, an unconstrained INTEGER, whose length octet would be 79 (`0x4F`); the node also requires the whole
wrapper to decode with nothing after it. The object identifier of the module is to be assigned under the arc of OCUDU;
until then the magic identifies it.

| Delivery      | RIC Indication Message                                                | Header carries                                                                                                |
| ------------- | --------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------- |
| `inBand`      | the indication message of the service model, as without the extension | `reason`; while the RIC may connect the data channel and has not, `dataChannel {path, token, peerIdentifier}` |
| `byReference` | empty                                                                 | `regionName`, `rowIndex`, `byteOffset`, `byteLength`, `generation`, `leaseExpiryNs`                           |

The row holds the octets of the indication message of the service model, exactly those that the in-band indication would
carry: the RIC decodes them with its usual E2SM decoder.

| `reason` of `inBand`  | When                                                                                             |
| --------------------- | ------------------------------------------------------------------------------------------------ |
| `belowMinimum`        | the message is shorter than `minimumBytes`                                                       |
| `channelNotConnected` | the RIC has not connected the data channel; the header offers it                                 |
| `noDataChannel`       | the node has no bulk plane (`e2.bulk.enabled` false, CU-CP or CU-UP), or the association is down |
| `notAuthorised`       | the role of the RIC does not grant delivery by reference (`by_reference: false`)                 |
| `notServed`           | the service model of the action sends its reports itself, in band (E2SM-RC, -CCC, -DAPP)         |
| `rowUnavailable`      | the next row is within its lease, or the message exceeds a row                                   |

A report that must travel in band and does not fit an E2AP PDU is not sent; it is counted as dropped in the counters of
the subscription (`indications dropped`).

## Procedure

```text
RIC (on the host of the DU)                                   E2 node (DU)
 | RIC SUBSCRIPTION REQUEST                                     |
 |   action: OCUDU-BulkActionDefinition {minimumBytes, def}   ->|  the service model admits def as any action
 |<- RIC SUBSCRIPTION RESPONSE (the action admitted)            |
 |<- RIC INDICATION  hdr: inBand {channelNotConnected,          |  the report is not withheld meanwhile
 |                         dataChannel {path, token, peer}}     |
 |      msg: the indication message of the service model        |
 | connect(path) [AF_UNIX SOCK_SEQPACKET]; HELLO {token, peer} ->|  token: this association; SO_PEERCRED checked
 |<- HELLO_ACK {accepted, resume token}                         |
 |<- REGION {name, geometry} + read-only fd (SCM_RIGHTS)        |  one region per RAN function per RIC
 |<- RIC INDICATION  hdr: byReference {region, row, ...}        |
 |      msg: empty                                              |
 | copy the row, check its generation, decode as the SM message |
 | RIC SUBSCRIPTION DELETE REQUEST                            ->|
 |<- REVOKE {name}   (when no action of the RIC uses the region)|
```

- **Session.** The node opens a session of the bulk plane for each TNL association of a RIC when the association comes
  up, if the role of the RIC grants delivery by reference; it ends with the association (loss, E2 Removal, shutdown),
  and with it the token, the connection and the regions. The token is single use, bound to the association and to the
  peer identifier (the index of the RIC), and lives `token_lifetime_s` (30 s); a RIC that did not connect in time gets a
  new token in the next offer. The HELLO_ACK carries the resume token of the next connection of the same session (data
  channel protocol, unchanged).
- **Credentials.** The channel takes the credentials of the connecting process (`SO_PEERCRED`): `e2.bulk.allowed_uid`
  for every peer, and the `data_channel_uid` of the binding of the RIC's role for that RIC.
- **Regions.** One region per RAN function per RIC, shared by every by-reference action of that RIC on that function:
  `e2.bulk.rows` rows (8) of `e2.bulk.row_kib` (4096 KiB), sealed memfd, read-only descriptor, retired (every row
  invalidated) and revoked when the last such action ends. A RIC is granted only its own regions: a role is per RIC, and
  a region carries the reports of one RIC's subscriptions only. `e2.bulk.budget_mib` (128) bounds all regions; a region
  that would exceed it is not made and the reports travel in band (`rowUnavailable`).
- **Rows.** A row keeps its octets at least `e2.bulk.row_retention_us` (1000); the descriptor states the end as
  `leaseExpiryNs` (realtime clock of the host). After that, the row lasts until the node has written as many later rows
  of the region as it has. A reader copies, then checks the generation again; a different value is a lost object, which
  only the reader can count (as on E3).
- **Threads.** The reports are written to the row on the thread of the core that makes them (the LLC worker, the KPM
  timers), never on a radio thread; the data channel runs on one worker thread of the bulk plane. Nothing is added per
  slot: a node without a by-reference subscription does nothing more than before.

## Which reports

| Service model                                                                    | By reference                                                            |
| -------------------------------------------------------------------------------- | ----------------------------------------------------------------------- |
| E2SM-LLC REPORT style 1 (CSI and SRS copies) and style 2 (measurements)          | yes: the LLC adapter hands each report to the bulk plane                |
| E2SM-KPM, and every RAN function core served through the E2 adapter of the cores | yes                                                                     |
| E2SM-RC, E2SM-CCC, E2SM-DAPP                                                     | in band, `notServed` (the wrapper is accepted; their reports are small) |

The LLC core hands a subscription a report up to the largest of a row and an E2AP PDU, so the SRS copy that does not fit
E2 in band reaches a by-reference subscriber.

## Configuration

| Key (`e2.bulk`)     | Default | Meaning                                                                                                                                                                                           |
| ------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `enabled`           | false   | Offer delivery by reference (DU; needs a build with the dApp library)                                                                                                                             |
| `data_channel_path` | empty   | Address of the data channel. Empty: an abstract name of the process. `@name`: abstract namespace (same network namespace). A path: a socket file that the RIC's container mounts at the same path |
| `data_channel_mode` | `0660`  | File mode of a socket file                                                                                                                                                                        |
| `allowed_uid`       | absent  | User that every process on the channel must run as                                                                                                                                                |
| `rows`              | 8       | Rows of a region                                                                                                                                                                                  |
| `row_kib`           | 4096    | Largest indication message of a row                                                                                                                                                               |
| `row_retention_us`  | 1000    | Lease of a written row                                                                                                                                                                            |
| `budget_mib`        | 128     | Memory of all regions                                                                                                                                                                             |
| `token_lifetime_s`  | 30      | Life of the token of an offer                                                                                                                                                                     |

A role of `e2.security` grants delivery by reference with `by_reference` (true by default) and names the user of the
RIC's process with `data_channel_uid` of its binding.

```yaml
e2:
  enable_du_e2: true
  e2sm_llc_enabled: true
  addrs: [127.0.0.1]
  bulk:
    enabled: true
    data_channel_path: /run/ocudu-e2/data.sock
```

## How a co-located RIC uses it

**Python** (`ocudu_e2ric.bulk` of the SDK suite `e2_compliance`; the reader needs the `ocudu_e3` package of the tree):

```python
from ocudu_e2ric import Action
from ocudu_e2ric.bulk import BulkReader, wrap_action_definition

action = Action(1, wrap_action_definition(llc.info_action("srs"), minimum_bytes=64 * 1024))
sub = node.subscribe(llc_function_id, llc.info_trigger("srs"), [action])
reader = BulkReader()                       # connects with the first offer it sees
for indication in sub.indications(100, timeout=5):
    header, message, wrapper = reader.resolve(indication.header, indication.message)
    _, kind, copy = llc.indication(header, message)  # the octets of the service model, however they travelled
```

`resolve()` returns the header and message of the service model, connects the data channel with the first offer, reads
the row of a by-reference indication (`LookupError` when the row was rewritten: the object is lost and counted in
`reader.counters.lost`), and counts the in-band reasons.

**C++** (header only, no OCUDU library): `include/ocudu/dapp/e3/data_channel_client.h` reads the channel and the rows;
`decode_e2_bulk_indication_header()` and `encode_e2_bulk_action_definition()` of `include/ocudu/e2/e2_bulk.h` are the
codec (or generate one from the module).

**Other RICs.** An O-RAN SC xApp or a FlexRIC xApp on the host compiles the module with its ASN.1 tool, wraps the action
definition, unwraps the header, and reads the rows with either reference reader. The RIC platform relays the octets
unchanged; only the xApp needs to know the extension.

**Containers.** The RIC's container mounts the directory of `data_channel_path` at the same path, or shares the network
namespace of the DU with an abstract name (as for E3).

## Performance

`e2_multi_ric_benchmark` measures, on one thread, the whole node-side path of one report (copy in the adapter, hand-over
to the E2 executor, RIC Indication, encoding of the E2AP PDU as the SCTP gateway encodes it, and by reference the write
of the row and the encoding of the header), and the reader's copy of the row. Figures are in
[the next section](#measured).

## Measured

`e2_multi_ric_benchmark -R 5000`, Release build, one core of the Grace CPU of the build host (pinned), median and 99th
percentile of one report:

| Report                    | In band          | By reference       | E2AP PDU in band / by reference |
| ------------------------- | ---------------- | ------------------ | ------------------------------- |
| 30000 B                   | 3.8 µs (p99 6.0) | 1.5 µs (p99 3.7)   | 30056 B / 86 B                  |
| 60000 B                   | 7.2 µs (p99 9.8) | 1.9 µs (p99 5.1)   | 60056 B / 88 B                  |
| 245000 B (8 × 4 SRS copy) | not sendable     | 5.2 µs (p99 11.8)  | - / 89 B                        |
| 1 MiB                     | not sendable     | 36.9 µs (p99 53.2) | - / 89 B                        |

By reference the node copies the message once, into the row; in band it copies it into the byte buffer of the adapter
and again when the SCTP gateway encodes the PDU, and the kernel copies it a third time into the socket. The SCTP send
and the RIC's receive and decode of the PDU, which by reference shrink to under 100 octets, are not in these figures.
The reader copies a row at 85 GB/s up to 245 kB (2.8 µs for 245 kB) and 38 GB/s for 1 MiB (27.5 µs).

## Tests

| Test                                                                               | What                                                                                                                                                                                                                                                                                                                   |
| ---------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `e2_bulk_codec_test`                                                               | the codec against vectors of an independent encoder (asn1tools); action definitions of service models are not taken for the wrapper; constraints                                                                                                                                                                       |
| `e2_bulk_test`                                                                     | end to end with the bulk plane and the C++ reader: in band with the offer, a report beyond any E2AP PDU dropped and counted while not connected, connection, below minimum in band, by reference read back whole six times, revocation on delete; no plane; a role without `by_reference`; a token admits only its RIC |
| `e2sm_llc_test.an_srs_copy_too_large_for_e2_reaches_a_co_located_ric_by_reference` | the LLC core and a copy of 8 ports and 4 symbols (about 245 kB) decoded from the row as E2SM-LLC                                                                                                                                                                                                                       |
| SDK `tests/test_bulk_offline.py`                                                   | the pure-Python codec against the node's vectors and against asn1tools on 200 random values; the reader without a node                                                                                                                                                                                                 |
| SDK `compliance/test_multi_ric_bulk.py`                                            | a live DU of two RICs: LLC measurements by reference to one, in band to the other                                                                                                                                                                                                                                      |

## To propose to O-RAN WG3

1. **Transport capability negotiation.** E2AP has no place for a node to advertise transport extensions (by reference,
   data channel) or for a subscription response to return parameters of an admitted action. The offer therefore travels
   in the indication header. Proposed: an optional IE in RIC SUBSCRIPTION RESPONSE per admitted action, and a node
   capability in E2 Setup.
2. **A common bulk descriptor.** Each E2SM that carries large data (LLC SRS/I/Q, KPM, a future ISAC model) would need
   its own by-reference IE. Proposed: one E2AP-level optional IE for the RIC Indication (descriptor of a row) and one
   for the action (delivery mode, minimum), so that every E2SM gets it.
3. **Decimation for remote RICs.** By reference serves the host only; a remote RIC needs decimation (PRB-group averaging
   of the SRS) in the action definition of E2SM-LLC.
