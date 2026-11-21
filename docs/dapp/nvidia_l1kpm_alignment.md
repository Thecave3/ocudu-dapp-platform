<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# NVIDIA L1-KPM / cuSense on the shared E3 model: the complete mapping

OCUDU does not serve NVIDIA's L1-KPM service model (E3 RAN function 2) as a compatibility function. The proposal
to NVIDIA is the opposite: align L1-KPM and cuSense with the shared E3 model, so that one dApp runs on Aerial, OAI
and OCUDU. This page is the evidence: every telemetry identifier of L1-KPM, where its value comes from on OCUDU,
and what is still missing. It replaces the first, sensing-only table of [e3sm_isac.md](e3sm_isac.md).

Functions named below: **F1** Spectrum, **F10** `E3SM-OCUDU-PHY-DATA` (`schemas/e3/e3sm-ocudu-telemetry-v1.asn1`),
**F11** `E3SM-DAPP-MGMT`, **F12** `E3SM-ISAC` (`e3sm-isac-v1.asn1`), **F13** `E3SM-LLC`, **F17**
`E3SM-OCUDU-RAN-EVENTS` (`e3sm-ocudu-ran-events-v1.asn1`, the FAPI seams of [seams.md](seams.md)). See
[e3_ran_functions.md](e3_ran_functions.md). `E3-…` types are those of the shared grammar
(`schemas/e3/e3ap-shared-1.0.0.asn1`).

## Sources, and what each one supports

| Tag | Source | What it is | What it supports |
|---|---|---|---|
| **N** | `aerial-cuda-accelerated-ran`, local checkout at commit `3bf76a43` (5 December 2025, `aerial-sdk-version` 25-3-cubb): `cuPHY-CP/data_lake/e3_agent.hpp`, `e3_agent.cpp`, `data_lake.hpp`, `data_lake.cpp` | NVIDIA's own agent, release 25.3 | Stream names, data types, descriptions, the shared-memory region, the origin of each value in cuPHY. **This release has no numeric telemetry identifiers**: a dApp subscribes by stream name, the agent knows 27 names (`StreamType`) and advertises 25 streams, PUSCH only, first UE only. Its messages (`e3_setup_response`, `available_data_streams`, `indication_payload`) are not those of the later examples |
| **X** | `tests/fixtures/aerial/e3_message_examples.json` in libe3 (branch `fix/109-asn1c-runtime`): NVIDIA's example file, version 1.1.0, which libe3 states it copied unchanged from `aerial-sample-apps` `99b10eb` | NVIDIA's published examples of the 26.x agent | The agent advertises identifiers 1..78. The examples name 18 of them by number in their notes (1, 4, 5, 6, 9, 23, 33, 55, 58, 76 one by one; 44 to 51 as a range, "SHM + decode") and show the JSON keys of about 55 fields. "X(note)" marks a field that the file only names in a note |
| **L** | libe3, `docs/e3sm/l1-kpm/` (draft `E3SM-L1-KPM`, same branch), with `docs/interop.md` and `tests/test_interop_aerial.cpp` | A specification drafted by the libe3 authors (Northeastern University) from Aerial's and OAI's code. Not an NVIDIA document | The only complete numbered list: identifiers 1..79 and 1000, with type and meaning. libe3 itself records that "the numbers have no owner in this repository" and lists open items (annex C) |

The agent source of the 26.x release (libe3 cites `aerial-cuda-accelerated-ran` `4f65f97`) and
`e3_message_schemas.json`, which the example file refers to for the full field list, were **not available**
locally. Consequences, stated once:

- The **number** of an identifier is verified against NVIDIA material only for the 18 that the examples name. The
  other numbers are libe3's reading. The **names** of 27 streams are verified against NVIDIA's 25.3 source, and the
  JSON keys of the fields in the examples against NVIDIA's example file.
- **N** is given when the 25.3 agent or its data-lake row names the stream. A row without **N** may still exist in
  that release under another name: the tag records what was checked, not what is absent.
- A row marked **L** alone (13 SRS configuration and quality rows, then 79 and 1000) rests on libe3's draft.
- Identifier 1000 (`valid_symbol_mask`) is libe3's addition for OAI; no NVIDIA material shows it.
- `ocudu-aerial` (the OCUDU / Aerial FAPI connector, local) contains no E3 or L1-KPM code.

## Status values

| Status | Meaning |
|---|---|
| COVERED | The same quantity is available from OCUDU today; unit or shape conversions are noted |
| COVERED-DERIVABLE | A dApp computes it from the named fields with the given formula |
| GAP-CHEAP | The value exists in OCUDU at a point that an existing stream or seam taps; it is not in the record |
| GAP-NEW-HOOK | Needs a new tap or a new computation |
| NOT-APPLICABLE | Bookkeeping of Aerial's own container or estimator (list lengths, offsets into a shared row) |

"Delivery" is how the 26.x examples carry the value. Scalars travel as JSON text in every indication; arrays are
rows of one POSIX shared-memory object (`/e3_ran_buffers`, 256 MiB) that the JSON refers to by index.

## Shared identifiers (PUSCH and SRS paths)

| ID | Stream | Src | As NVIDIA defines it | Delivery | OCUDU source | Units, shape, conversion | Status |
|---|---|---|---|---|---|---|---|
| 4 | `timestamp` | X L | uint64, ns, `CLOCK_MONOTONIC` of the agent host when the data of the slot became readable | JSON, root of `protocolData` | F10 `Telemetry-IndicationData.monotonicNs`; F12 `ISAC-ProductHeader.monotonicNs`; F17 record header | 8-octet unsigned, ns, same clock kind | COVERED |
| 5 | `sfn` | N X L | uint16, 0..1023 | JSON, root of `protocolData` | `E3-IndicationMessage.radioTime.frame`; F10 `RadioSlot.sfn` | same | COVERED |
| 6 | `slot` | N X L | uint16, slot in the frame | JSON, root of `protocolData` | `E3-IndicationMessage.radioTime.slot` (+ `slotsPerFrame`); F10 `RadioSlot.slot`, `numerology` | same; the numerology is stated, L1-KPM does not state it | COVERED |
| 7 | `cell_id` | N X L | uint16, physical cell identity (libe3 notes that agents send 0) | JSON, root of `protocolData` | `E3-IndicationMessage.radioTime.cell` (cell index) with F12 `ISAC-CellContext.physicalCellId`, F17 `RanEvents-UeIdentity.nrPci`, F11 cell information `pci` | the indication carries the cell index; the PCI is read once per cell | COVERED |
| 9 | `n_rx_ant_srs` | N X L | uint16, receive antennas of the SRS data | JSON, root of `protocolData` | F10 `SrsChannelRecord.nofRxPorts` | same | COVERED |
| 10 | `n_cells` | N L | uint16, entries of the cell list of the indication | JSON, root of `protocolData` | — | list length of the L1-KPM container; an OCUDU indication is of one cell (`radioTime.cell`) | NOT-APPLICABLE |
| 33 | `rnti` | X L | uint16, C-RNTI | JSON, `ue_metrics[]` | `rnti` of every F10 record and of the F17 FAPI records; F12 `ISAC-Sounding.ue` | same; F17 `ue.identity` adds the stable identities that L1-KPM lacks (libe3 open item C.6) | COVERED |
| 78 | `timestamp_tai` | N X L | uint64, ns since 1970 TAI; start of the slot on the air, computed from SFN and slot and the host clock (`sfn_to_tai`, GPS-aligned frames assumed: `gps_alpha` = `gps_beta` = 0) | JSON, root of `protocolData` | `E3-IndicationMessage.radioTime.utc`, `frame`, `slot`, `slotsPerFrame`, `hyperFrame` | `utc` is the wall-clock time at which the scheduler starts to decide the slot, not the air time. The dApp applies Aerial's own formula: with T = 10 ms·(1024 frames), slot time = round-to-nearest over n of (n·T + frame·10 ms + slot·10 ms/slotsPerFrame) around (`utc` − 315 964 800 s + 18 s), then + 315 964 819 s for TAI. Valid when the frames of the RAN are GPS aligned, which is the assumption of Aerial's code. OCUDU has no TAI or leap-second source in the tree (`gps_time_constants.h` states the epoch offset only), so the constant 37 s (TAI − UTC) is the dApp's | COVERED-DERIVABLE |

## PUSCH path

| ID | Stream | Src | As NVIDIA defines it | Delivery | OCUDU source | Units, shape, conversion | Status |
|---|---|---|---|---|---|---|---|
| 1 | `iq_samples` | N X L | array(int16), I/Q pairs; post-FFT frequency-domain samples of the slot before equalization, 273 PRB × 14 symbols × up to 4 antennas per row; scale factor not carried (libe3 C.13). libe3's draft calls the element binary16; NVIDIA's descriptor says int16 | shared-memory row; JSON reference at the root | F12 product 1 `iqGrid`: `ISAC-GridProduct.tensor` (+ `nofReceivePorts`, `header.resource`); per grant: F10 stream 8 `pusch.grid`, `PuschGridRecord.resourceElements` | receivePort × symbol × subcarrier, complex bfloat16 (`ISAC-Tensor.elementType`, `scale`), all ports, the carrier bandwidth; by reference through `E3-TensorDescriptor`. Element type and row layout differ; the quantity is the same. It is not time-domain IQ: the earlier mapping in e3sm_isac.md was wrong on this point | COVERED |
| 2 | `pdu_data` | N L | array(uint8), the decoded PUSCH PDUs of the cell | shared-memory row; JSON reference at the root | F17 stream 10 `fapi.rx_data`: `RanEvents-FapiRxData.pduLength` only | the seam record carries no payload by design (docs/dapp/seams.md). Serving the octets needs a by-reference payload path from the Rx_Data seam and an access rule for user-plane data; see Gaps | GAP-NEW-HOOK |
| 3 | `h_estimates` | N X L | array(complex64); PUSCH DM-RS channel estimates before equalization, (antennas, layers, subcarriers, DM-RS symbols) per UE group, groups concatenated in one row (25-3 source: first UE group only, 4 antennas at most) | shared-memory row; JSON reference at the root | F10 stream 4 `pusch.dmrs_channel`: `PuschDmrsChannelRecord.estimates` | complex float32, one record per (`rxPortIndex`, `txLayerIndex`, `dmrsSymbolIndex`) and UE instead of one blob with offsets | COVERED |
| 8 | `n_rx_ant` | N L | uint16, antennas in the IQ row | JSON, root of `protocolData` | F12 `ISAC-GridProduct.nofReceivePorts`; F10 `PuschGrantParameters.nofRxPorts` | same | COVERED |
| 11 | `n_bs_ants` | N X L | uint8, antennas in the channel estimates | JSON, root of `protocolData` | F10 `PuschDmrsChannelRecord.nofRxPorts` | same | COVERED |
| 12 | `n_layers` | N X L | uint8, PUSCH layers of the UE | JSON, `ue_metrics[]` | F10 `PuschSymbolsRecord.nofLayers`, `PuschDmrsChannelRecord.nofTxLayers`; F17 `RanEvents-FapiUlTtiPdu.nrOfLayers` | same | COVERED |
| 13 | `n_subcarriers` | N X L | uint16, 12 × PRBs of the allocation | JSON, `ue_metrics[]` | F10 `PuschDmrsChannelRecord.nofSubcarriers`; 12 × `PuschSymbolsRecord.nofPrb` | same | COVERED |
| 14 | `n_dmrs_estimates` | N X L | uint8, DM-RS symbols with an estimate | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.dmrsSymbolMask` | popcount(`dmrsSymbolMask`); equally the number of `pusch.dmrs_channel` records of the grant per port pair | COVERED-DERIVABLE |
| 15 | `dmrs_symb_pos` | N X L | uint16 bit map, bit s = symbol s carries DM-RS | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.dmrsSymbolMask` | same bit map | COVERED |
| 16 | `tb_crc_fail` | N X L | uint8, 0 pass, 1 fail | JSON, `ue_metrics[]` | F10 `PuschCrcRecord.crcOk`, `PuschSymbolsRecord.crcOk`; F17 `RanEvents-FapiCrc.tbCrcStatus` | BOOLEAN, inverted sense | COVERED |
| 17 | `cb_errors` | N X L | uint32 (uint8 in the data lake), code blocks whose CRC failed | JSON, `ue_metrics[]` | — | the decoder checks each code block but reports only the total and the TB result (`pusch_decoder_result`). Known today: 0 when `crcOk`, at least 1 otherwise. See Gaps | GAP-NEW-HOOK |
| 18 | `rsrp` | N X L | float32, dB | JSON, `ue_metrics[]` | F10 `PuschSymbolsRecord.rsrpDb`; F17 `RanEvents-FapiCrc.rsrp` | REAL, dB; reference level of each receiver (not calibrated on either side) | COVERED |
| 19 | `noise_var` | X L | float32, dB, noise plus interference; before or after equalization not stated | JSON, `ue_metrics[]` | F10 `PuschDmrsChannelRecord.noiseVariance` | linear; 10·log10(noiseVariance). Also `epreDb` − `sinrDb` of `PuschSymbolsRecord` | COVERED |
| 20 | `cb_count` | N X L | uint16, code blocks of the transport block | JSON, `ue_metrics[]` | F10 `PuschCrcRecord.nofCodeblocks` (**added on this branch**) | INTEGER (1..65535) OPTIONAL: present when the decoder reports it (CPU and hardware-accelerated decoders) | COVERED |
| 21 | `rssi` | N X L | float32, dB, of the UE group | JSON, `ue_metrics[]` | F17 stream 6 `fapi.crc`: `RanEvents-FapiCrc.rssi`; F10 `PuschSymbolsRecord.epreDb` | REAL, dBFS-referred as the PHY reports it; present when the PHY measures it. Per grant, not per UE group | COVERED |
| 22 | `qam_mod_order` | N X L | uint8, Qm | JSON, `ue_metrics[]` | F10 `PuschSymbolsRecord.modulationBits`; F17 `RanEvents-FapiUlTtiPdu.qamModOrder` | same | COVERED |
| 23 | `mcs_index` | N X L | uint8, 0..31 | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.mcsIndex`; F17 `RanEvents-FapiUlTtiPdu.mcsIndex` | same; OPTIONAL in F10 (absent when the FAPI producer does not supply it) | COVERED |
| 24 | `mcs_table_index` | N X L | uint8, 0..4 (3 and 4: with transform precoding) | JSON, `ue_metrics[]` | F17 `RanEvents-FapiUlTtiPdu.mcsTable`; F10 `PuschGrantParameters.mcsTable` + `transformPrecoding` | F17 carries the FAPI value; F10 states 0..2 and the transform precoding flag separately | COVERED |
| 25 | `rb_start` | N X L | uint16, first PRB in the BWP | JSON, `ue_metrics[]` | F17 `RanEvents-FapiUlTtiPdu.rbStart`; F10 `PuschGrantParameters.prbMask`, `bwpStartRb` | same; from the mask: lowest set bit − `bwpStartRb` | COVERED |
| 26 | `rb_size` | N X L | uint16, PRBs | JSON, `ue_metrics[]` | F17 `RanEvents-FapiUlTtiPdu.rbSize`; F10 `PuschSymbolsRecord.nofPrb` | same | COVERED |
| 27 | `start_symbol_index` | N X L | uint8, 0..13 | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.startSymbol`; F17 `RanEvents-FapiUlTtiPdu.startSymbolIndex` | same | COVERED |
| 28 | `nr_of_symbols` | N X L | uint8, 1..14 | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.nofSymbols`; F17 `RanEvents-FapiUlTtiPdu.nrOfSymbols` | same | COVERED |
| 29 | `tb_size` | X L | uint32, bytes | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.tbsBytes`; F17 `RanEvents-FapiUlTtiPdu.tbSize` | same | COVERED |
| 30 | `pdu_len` | X L | uint32, bytes delivered (TB size on CRC pass, else 0) | JSON, `ue_metrics[]` | F17 `RanEvents-FapiRxData.pduLength` | same | COVERED |
| 31 | `target_code_rate` | X L | uint16, R × 1024 × 10 | JSON, `ue_metrics[]` | F10 `PuschSymbolsRecord.targetCodeRate` | REAL, R in 0..1; multiply by 10240 | COVERED |
| 32 | `new_data_indicator` | X L | uint8, 1 new, 0 retransmission | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.newData`; F17 `RanEvents-FapiUlTtiPdu.newData` | BOOLEAN | COVERED |
| 34 | `n_ue` | X L | uint16, entries of the UE list (uint8 in the 25-3 source) | JSON, root of `protocolData` | — | list length; OCUDU sends one record per UE and grant | NOT-APPLICABLE |
| 35 | `layer_offset` | X L | uint16, first layer of the UE in the layer axis of the blob of its UE group | JSON, `ue_metrics[]` | — | locator into Aerial's concatenated blob. The layer of an OCUDU record is `PuschDmrsChannelRecord.txLayerIndex` | NOT-APPLICABLE |
| 36 | `ue_grp_idx` | X L | uint16, index of the cuPHY UE group in the slot | JSON, `ue_metrics[]` | — | Aerial-internal grouping; co-scheduled UEs are found in OCUDU by equal slot and overlapping `prbMask` | NOT-APPLICABLE |
| 37 | `h_offset` | X L | uint32, offset of the blob in the row, in complex64 elements | JSON, `ue_metrics[]` | — | locator; replaced by `E3-TensorDescriptor` (offset, length, generation) per record | NOT-APPLICABLE |
| 38 | `h_size` | X L | uint32, size of the blob, in complex64 elements | JSON, `ue_metrics[]` | — | as 37; the size is the length of `estimates` | NOT-APPLICABLE |
| 39 | `sinr` | N X L | float32, dB. 25-3 source: stream `cqi`, "SINR post-equalization per UE in dB", pre-equalization when so configured | JSON, `ue_metrics[]` | F10 `PuschSymbolsRecord.sinrDb`, `PuschDmrsChannelRecord.sinrDb`; F17 `RanEvents-FapiCrc.ulSinrMetric` | REAL, dB | COVERED |
| 40 | `timing_advance` | N X L | float32, µs (data-lake column in the 25-3 source) | JSON, `ue_metrics[]` | F10 `PuschSymbolsRecord.timeAlignmentUs`; F17 `RanEvents-FapiCrc.timingAdvanceOffsetNs` | µs; ns in F17 | COVERED |
| 41 | `harq_process_id` | N X L | uint8 | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.harqId`; F17 `RanEvents-FapiUlTtiPdu.harqProcessId`, `RanEvents-FapiCrc.harqId` | same | COVERED |
| 42 | `rv_index` | N X L | uint8, 0..3 | JSON, `ue_metrics[]` | F10 `PuschGrantParameters.rvIndex`; F17 `RanEvents-FapiUlTtiPdu.rvIndex` | same | COVERED |
| 43 | `cfo_hz` | X L | float32, Hz | JSON, `ue_metrics[]` | F10 `PuschSymbolsRecord.cfoHz` | REAL, Hz | COVERED |
| 79 | `pdu_offset` | L | uint32, offset of the PDU of the UE in the PDU row, bytes | JSON, `ue_metrics[]` | — | locator of stream 2; not in NVIDIA's examples (they advertise 1..78) | NOT-APPLICABLE |

## SRS path

| ID | Stream | Src | As NVIDIA defines it | Delivery | OCUDU source | Units, shape, conversion | Status |
|---|---|---|---|---|---|---|---|
| 44 | `srs_iq_samples` | X L | array(int16) I/Q pairs, post-FFT samples of the SRS symbols of the cell (up to 6 symbols per row) | shared-memory row; JSON reference at the root | F12 product 1 `iqGrid` (`ISAC-GridProduct.tensor`) with F10 `SrsChannelRecord.startSymbol`, `nofSymbols`; the SRS resource elements alone: `SrsChannelRecord.receivedPilots` | take symbols `startSymbol`..`startSymbol`+`nofSymbols`−1 of the grid of the slot. Needs the grid of the SRS slots in the sensing schedule of F12 | COVERED-DERIVABLE |
| 45 | `srs_hest` | X L | array(int16) pairs; SRS channel estimates of a UE: PRB groups × receive antennas × SRS ports | shared-memory row; JSON reference at the root | F10 stream 3 `srs.channel`: `SrsChannelRecord.coefficients`; F12 product 3 `channelFrequencyResponse` | complex float32 per sounded subcarrier, one record per (`rxPortIndex`, `txPortIndex`); a PRB-group value is the mean over the tones of the group (dApp side) | COVERED |
| 46 | `srs_hest_n_prb_grps` | X L | uint16, PRB groups of the estimate | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.nofSubcarriers`, `combSize` | ceil(`nofSubcarriers` × `combSize` / (12 × PRG size)); the PRG size is the dApp's choice | COVERED-DERIVABLE |
| 47 | `srs_hest_offset` | X L | uint32, bytes | JSON, `ue_metrics[]` | — | locator; `E3-TensorDescriptor` per record | NOT-APPLICABLE |
| 48 | `srs_hest_size` | X L | uint32, bytes | JSON, `ue_metrics[]` | — | locator | NOT-APPLICABLE |
| 49 | `srs_rb_snr` | X L | array(float32), SNR of each PRB group of a UE | shared-memory row; JSON reference at the root | F10 `SrsChannelRecord.coefficients`, `receivedPilots`, `referenceSymbols`, `noiseVariance` | per group g: SNR_g = mean over k in g of abs(H_k)² / σ²_g, with σ²_g = mean over k in g of abs(y_k − H_k·x_k)² (or the wideband `noiseVariance`). Not NVIDIA's estimator: compare on shared captures before use. A tensor computed by the RAN is in Gaps | COVERED-DERIVABLE |
| 50 | `srs_rb_snr_offset` | X L | uint32, bytes | JSON, `ue_metrics[]` | — | locator | NOT-APPLICABLE |
| 51 | `srs_rb_snr_size` | X L | uint32, bytes | JSON, `ue_metrics[]` | — | locator | NOT-APPLICABLE |
| 52 | `srs_cell_start_sym` | X L | uint8, first symbol with SRS in the slot, cell | JSON, root of `protocolData` | F10 `SrsChannelRecord.startSymbol`; F17 `RanEvents-FapiUlTtiPdu.startSymbolIndex` (PDU type `srs`) | minimum over the SRS records (or SRS PDUs) of the slot | COVERED-DERIVABLE |
| 53 | `srs_cell_n_srs_sym` | X L | uint8, symbols with SRS in the slot, cell | JSON, root of `protocolData` | F10 `SrsChannelRecord.startSymbol`, `nofSymbols`; F17 `RanEvents-FapiUlTtiPdu.nrOfSymbols` | size of the union of the symbol ranges of the slot | COVERED-DERIVABLE |
| 54 | `n_srs_ue` | X L | uint8, entries of the UE list | JSON, root of `protocolData` | — | list length | NOT-APPLICABLE |
| 55 | `srs_wideband_snr` | X L | float32, dB | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.epreDb`, `noiseVariance` | `epreDb` − 10·log10(`noiseVariance`) | COVERED-DERIVABLE |
| 56 | `srs_signal_energy` | X(note) L | float32, linear, receiver scale | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.epreDb` (`rsrpDb`) | 10^(`epreDb`/10); scales of two receivers are not comparable | COVERED-DERIVABLE |
| 57 | `srs_noise_energy` | X(note) L | float32, linear, receiver scale | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.noiseVariance`; F12 `ISAC-Sounding.noiseVariance` | linear | COVERED |
| 58 | `srs_toa` | X L | float32, µs | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.timeAlignmentNs`; F12 `ISAC-Sounding.measuredDelayNs`; F17 `RanEvents-FapiSrs.timingAdvanceOffsetNs` | ns; divide by 1000 | COVERED |
| 59 | `srs_hd_ant_flag` | L | uint8, 1 when the UE uses a high density of antenna ports and Aerial's SNR is not reliable | JSON, `ue_metrics[]` | — | qualifies Aerial's own SNR estimator; no meaning for another receiver. The inputs are `nofTxPorts`, `combSize`, `cyclicShiftMaximum` should NVIDIA define the condition | NOT-APPLICABLE |
| 60 | `srs_sc_corr` | X(note) L | array(float32), one complex value: wideband correlation of adjacent subcarriers | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.receivedPilots`, `referenceSymbols` | z_k = y_k·conj(x_k); Σ_k z_k+1·conj(z_k) over the sounded tones and ports. NVIDIA's normalisation is not published | COVERED-DERIVABLE |
| 61 | `srs_cs_corr_ratio_db` | L | float32, dB, energy on the used cyclic shifts over the unused ones | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.receivedPilots`, `referenceSymbols`, `cyclicShiftIndex`, `cyclicShiftMaximum`, `nofTxPorts` | inverse DFT of z_k; energy in the delay windows of the used shifts over the rest, in dB. Window definition is NVIDIA's | COVERED-DERIVABLE |
| 62 | `srs_ant_ports` | X L | uint8, nrofSRS-Ports | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.nofTxPorts`; F17 `RanEvents-FapiSrs.numUeSrsPorts` | same | COVERED |
| 63 | `srs_n_syms` | L | uint8, nrofSymbols | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.nofSymbols` | same | COVERED |
| 64 | `srs_n_repetitions` | L | uint8, repetitionFactor | JSON, `ue_metrics[]` | F17 stream 3 `fapi.ul_tti`: `RanEvents-FapiUlTtiPdu.srsRepetitions` (**added on this branch**) | 1, 2 or 4; present for the PDU type `srs` | COVERED |
| 65 | `srs_comb_size` | X(note) L | uint8, K_TC | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.combSize`; F12 `ISAC-Resource.subcarrierStep` | same | COVERED |
| 66 | `srs_comb_offset` | L | uint8 | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.combOffset` | same | COVERED |
| 67 | `srs_start_sym` | L | uint8, first symbol of the SRS of the UE | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.startSymbol` | same | COVERED |
| 68 | `srs_cyclic_shift` | L | uint8 | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.cyclicShift` | same | COVERED |
| 69 | `srs_freq_position` | X(note) L | uint8, freqDomainPosition | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.frequencyPosition` | same | COVERED |
| 70 | `srs_freq_shift` | L | uint16, freqDomainShift | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.frequencyShift` | same | COVERED |
| 71 | `srs_freq_hopping` | L | uint8, b_hop | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.frequencyHopping` | same | COVERED |
| 72 | `srs_resource_type` | L | uint8, 0 aperiodic, 1 semi-persistent, 2 periodic | JSON, `ue_metrics[]` | F17 `RanEvents-FapiUlTtiPdu.srsResourceType` (**added on this branch**) | same values | COVERED |
| 73 | `srs_t_srs` | L | uint16, periodicity in slots | JSON, `ue_metrics[]` | F17 `RanEvents-FapiUlTtiPdu.srsPeriodicitySlots` (**added on this branch**) | slots; meaningful for a resource that is not aperiodic | COVERED |
| 74 | `srs_t_offset` | L | uint16, slot offset | JSON, `ue_metrics[]` | F17 `RanEvents-FapiUlTtiPdu.srsSlotOffset` (**added on this branch**) | slots | COVERED |
| 75 | `srs_usage` | L | uint32 bit map: beam management, codebook, non-codebook, antenna switching | JSON, `ue_metrics[]` | — | a property of the SRS resource set in the RRC configuration; neither the FAPI SRS PDU of this tree nor the PHY sees it. See Gaps | GAP-NEW-HOOK |
| 76 | `srs_n_valid_prg` | X L | uint16, valid PRB groups in the SNR blob | JSON, `ue_metrics[]` | F10 `SrsChannelRecord.nofSubcarriers`, `combSize` | as 46: every sounded group is valid | COVERED-DERIVABLE |
| 77 | `srs_prg_size` | X L | uint16, PRBs in one PRB group | JSON, `ue_metrics[]` | — | granularity of Aerial's estimator; OCUDU reports per tone and the dApp chooses its grouping | NOT-APPLICABLE |

## Additional identifier

| ID | Stream | Src | As NVIDIA defines it | Delivery | OCUDU source | Units, shape, conversion | Status |
|---|---|---|---|---|---|---|---|
| 1000 | `valid_symbol_mask` | L | uint16 bit map of the uplink symbols of the slot. Defined by libe3 for OAI; not in NVIDIA's source or examples | JSON, root of `protocolData` | F11 cell information `CellTddPattern`; F1 cell configuration indication (TDD pattern); `radioTime.slot` | mask of the slot from the pattern: all symbols for an uplink slot, the uplink symbols of the special slot, none for a downlink slot | COVERED-DERIVABLE |

## Mechanisms that are not telemetry identifiers

| Item | Src | Delivery in L1-KPM | Shared model | Note | Status |
|---|---|---|---|---|---|
| Stream descriptor: `stream_id`, `data_type`, `description`, `status` | N X L | JSON, `ranFunctionData` of the setup response (25-3: `available_data_streams`) | `E3-RanFunctionDefinition` (`ranFunctionName`, `ranFunctionVersion`) and the descriptors of each model: `Telemetry-StreamDescriptor.name`, `description`; `ISAC-ProductDescriptor.name`, `kind`, `elementType`; `RanEvents-StreamDescriptor` | binary, in the grammar of each model; a stream that is not served is not listed | COVERED |
| `delivery_method.transport_type` (`shared_memory`, `protocolData`; 25-3: `indication_payload`, `encoding: json`) | N X L | JSON, per stream | `E3-SubscriptionRequest.deliveryMode`, capability `byReference`; `ISAC-ProductDescriptor.byReference` | negotiated per subscription instead of fixed per stream | COVERED |
| `shared_memory_info`: `memory_key` (`/e3_ran_buffers`), `memory_size_bytes`, `num_rows` (25-3: `access_pattern: double_buffer`, `max_elements`); the 64-octet region header | N X L | JSON; POSIX shared memory opened by name, mode 0666 in the 25-3 source | `E3-SharedRegion` announced on the E3 data channel (docs/dapp/e3_data_channel.md) | sealed memory file, descriptor passed over a Unix socket, mapped read-only; no name in the file system | COVERED |
| Reference in an indication: `shm_name`, `*_buffer_index`, `*_write_index`, `*_row_byte_offset` | N X L | JSON object per stream | `E3-IndicationMessage.byReference` (`E3-TensorDescriptor`: region, offset, length, element type, shape, `generation`, `leaseExpiryNs`) | the generation lets a reader detect an overwritten row, which L1-KPM rows cannot (libe3 C.14) | COVERED |
| Control 1, Set Subscription Data: cell and UE filter | L | JSON, `actionData` | F10 `Telemetry-SubscriptionConfig.cellId`, `rntiFilter`, `sampleEveryN`; F17 `RanEvents-SubscriptionData.cell`, `rntiFilter`; F12 subscription data | part of the subscription, so no unfiltered data flows first (libe3 C.1) | COVERED |

Also seen in the 25.3 source and not part of L1-KPM: the ClickHouse columns of the data lake (`puschInfo_t`:
BWP, scrambling identities, DM-RS configuration, and so on), which the agent does not send over E3. Most of them
are in `PuschGrantParameters` of F10 all the same. The 25.3 stream `cqi` is identifier 39 `sinr` of the later
releases.

## Totals

| Status | Identifiers | IDs |
|---|---|---|
| COVERED | 50 | 1, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 15, 16, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 39, 40, 41, 42, 43, 45, 57, 58, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74 |
| COVERED-DERIVABLE | 13 | 14, 44, 46, 49, 52, 53, 55, 56, 60, 61, 76, 78, 1000 |
| GAP-CHEAP | 0 |  |
| GAP-NEW-HOOK | 3 | 2, 17, 75 |
| NOT-APPLICABLE | 14 | 10, 34, 35, 36, 37, 38, 47, 48, 50, 51, 54, 59, 77, 79 |
| **Total** | **80** | 1..79 and 1000 |

Of the 80 identifiers, 63 are available to a dApp on OCUDU today (50 directly, 13
by a stated formula), 14 are bookkeeping that the shared model does not need, and 3 are
gaps, all three of the kind that needs a new hook. No GAP-CHEAP row is left: the five that the first pass found
were closed on this branch (below). The five mechanism rows are all COVERED. Of the 66 identifiers that carry a
measurement or a parameter (80 less the 14 bookkeeping ones), 63 are available: 95 %.

## Gaps

### Closed on this branch

| ID | Field added | Where | Cost on the radio thread |
|---|---|---|---|
| 20 `cb_count` | `PuschCrcRecord.nofCodeblocks` (F10, stream 2 `pusch.crc`), an extension addition | `pusch_processor_notifier_adaptor.h`, the tap that publishes the CRC: copies `pusch_decoder_result::nof_codeblocks_total`, which the decoder has already computed. It travels in two octets of the store record that were reserved, so the record keeps its 26 octets | one 16-bit copy, only when a subscriber armed the stream |
| 64 `srs_n_repetitions`, 72 `srs_resource_type`, 73 `srs_t_srs`, 74 `srs_t_offset` | `RanEvents-FapiUlTtiPdu.srsRepetitions`, `srsResourceType`, `srsPeriodicitySlots`, `srsSlotOffset` (F17, stream 3 `fapi.ul_tti`), extension additions present for the PDU type `srs` | `emit_ul_tti_seam` (`lib/fapi_adaptor/mac/p7/mac_to_fapi_seams.cpp`): copies four members of `fapi::ul_srs_pdu`. The seam record `fapi_ul_tti_record` grows by four octets (two were reserved) | four integer copies per SRS PDU, only when the seam is armed; nothing when it is not |

Measured for the seam change with `fapi_translator_benchmark -R 2000` (seam not armed, one pinned core, the
binary of the commit before and of the commit after run alternately, three pairs; nanoseconds per slot):

| Case | Before | After |
|---|---|---|
| `mac_few_pdus` | 323, 316, 310 | 318, 309, 315 |
| `mac_all_pdu_types` | 5985, 5938, 6159 | 5912, 6168, 5949 |
| `phy_results` | 184, 182, 188 | 182, 188, 182 |

No difference beyond the spread of the runs. **Not measured:** the armed seam (the four extra octets are copied
with every record of `fapi.ul_tti`), and the PUSCH processor for the code block count, which is one 16-bit
copy inside the block that publishes the CRC for an armed stream. Run `seam_hook_benchmark` and the PUSCH
processor benchmark as `impl/PERF.md` describes before the branch is merged.

### Open, cheap (GAP-CHEAP)

None.

### Open, new hook (GAP-NEW-HOOK): not started

| ID | What is missing | Where the tap would go | What to measure or decide first |
|---|---|---|---|
| 17 `cb_errors` | The count of code blocks whose CRC failed | `pusch_decoder_result` gets a second count next to `nof_codeblocks_total`; the three decoders fill it where they join the code blocks (`pusch_decoder_impl.cpp`, `pusch_decoder_hw_impl.cpp`, the CUDA decoder); then a field next to `nofCodeblocks` | Decide with NVIDIA what the count means for a code block that was not decoded to the end. Check which decoders report `nof_codeblocks_total` at all (the software and the hardware-accelerated ones set it; the CUDA path was not checked). Re-run the PUSCH decoder benchmark before and after |
| 2 `pdu_data` | The decoded PUSCH octets | A by-reference stream from the Rx_Data seam (`fapi.rx_data`, `phy_to_fapi_results_event_fastpath_translator`): the seam records are small fixed records, so the payload needs a region of the E3 data channel and a copy per transport block off the radio thread | An access rule first: these are user-plane octets (ciphered above PDCP, but MAC and RLC headers are clear). Then the copy cost at the largest transport block, and the retention of the rows |
| 75 `srs_usage` | The usage of the SRS resource set | The DU knows it from the RRC configuration (usage of the SRS resource set); of this tree and the PHY do not. Either a field of `fapi.ul_tti` filled by the MAC-to-FAPI translator from the cell configuration, or the UE configuration through F11 | Static configuration, no radio-thread cost. Decide which function owns UE configuration |

### Not gaps, but stated so that nobody is surprised

- **Time-domain fronthaul IQ** is *not* an L1-KPM stream. Identifier 1 is the post-FFT grid ("L1-KPM: post-FFT
  IQ" and rows of 366 912 values = 273 PRB × 12 × 14 symbols × 4 antennas × 2, L annex C.25; `int16` fronthaul rows `fhInfo_t`, N), which `iqGrid`
  covers. The earlier table in e3sm_isac.md listed time-domain IQ as an unmapped item in error. Should NVIDIA
  want time-domain samples, that is a new product: a tap at the lower PHY before the FFT (or at the Open
  Fronthaul receiver for a split 7.2 radio, where no time-domain samples exist), sized first: 4 antennas at
  122.88 MS/s are about 3.9 GB/s of complex float32.
- **Per-resource-block SRS SNR computed by the RAN** (identifier 49 as a tensor from the estimator, not from the
  dApp). The SRS estimator of OCUDU computes one noise variance for the resource. A per-block value needs a
  second pass over the residual in the SRS estimator; measure the estimator benchmark with and
  without before adding a ninth ISAC product. The derivation in the table needs none of this.
- **TAI.** OCUDU has no TAI, GPS-time or leap-second source in the tree. Identifier 78 is derivable with the
  formula that Aerial itself uses, under the same assumption (GPS-aligned frames). A `tai` field would need a
  PTP or GNSS time source first; `E3-RadioTime.utc` is a statement about the host clock.
- **Levels are not calibrated** on either side: `rsrp`, `rssi`, the energies and the IQ scale are relative to
  each receiver's full scale. libe3 open item C.13 records that Aerial's scale factor is not carried at all;
  F12 states `ISAC-Tensor.scale` and `ISAC-Calibration`.

## What an Aerial / cuSense dApp changes to run on the shared model

| Topic | L1-KPM today | Shared model | Why |
|---|---|---|---|
| Encoding on the real-time path | JSON text over ZeroMQ for every indication, scalars included (N, X) | ASN.1 aligned PER or Protobuf, negotiated at setup; no JSON | Parsing text for each message is not acceptable for a low-latency E2 / E3 path. The single-UE indication of NVIDIA's examples is about 0.9 kB of JSON text for some thirty numbers |
| Bulk data | Rows of a named POSIX shared-memory object, world readable and writable in the 25.3 source (`shm_open(..., 0666)`), no marker in a row, fixed 273 PRB × 4 antennas | `E3-TensorDescriptor` in the indication and a region of the E3 data channel: a sealed memory file passed as a read-only descriptor, with a generation per row and a lease. For data that lives on a GPU: the accelerator IPC handle of the descriptor (`E3-MemoryDomain`), which was put in the grammar for Aerial | A dApp cannot corrupt the RAN's buffer, detects an overwritten row, and the shape follows the carrier |
| Identity of the function | The number 2, and a version string compared for equality | `ranFunctionName`, `ranFunctionVersion` and `ranFunctionOid` of `E3-RanFunctionDefinition`; the number is data of the agent | The same dApp finds F10, F12 and F17 on any RAN, whatever their numbers |
| Time | `sfn`, `slot`, a monotonic `timestamp` of the agent host, `timestamp_tai` | `E3-RadioTime` on every indication (frame, slot, slots per frame, hyper frame, UTC, cell); slot-aligned subscriptions (`timeAlignment`) | One definition for telemetry and for timed controls |
| Subscription | A list of telemetry identifiers; the filter of cells and UEs arrives later as a control (L, C.1); the fastest dApp sets the rate of all (L, C.17) | Telemetry identifiers per function, with subscription data in the request (cell, RNTI filter, sampling, drop policy, minimum interval), per subscription | No unfiltered data before the filter; each dApp gets its own rate |
| One UE per record | `ue_metrics[]` and offsets into shared rows | One record per UE and grant; loss counted per stream (`sequence`, `droppedObjects`) | No locator fields; 14 identifiers disappear |
| Sensing output | Private to cuSense | `E3-DAppReport`, and the products `delayDopplerMap` and `detections` of E3SM-ISAC | Results reach an xApp through E2SM-DAPP |

Field by field, the dApp replaces each JSON key by the field in the "OCUDU source" column, and applies the
conversion of the next column.

## What we ask of NVIDIA

1. **Publish the telemetry identifiers and own them.** A table of number, name, type, unit, scope and the point
   of measurement (for `sinr` and `noise_var`: before or after equalization; for the IQ: the element type and the
   scale), for 1..78 and any later ones. Today the only complete list is libe3's reconstruction, which says the
   numbers have no owner.
2. **Adopt the generic mechanisms of the shared grammar** in place of the model-private ones: PER or Protobuf on
   the indication path, `E3-TensorDescriptor` with the E3 data channel or accelerator IPC handles for the arrays,
   functions found by name and version, `E3-RadioTime`, subscription data in the subscription request.
3. **Co-author E3SM-ISAC for the sensing rows**: the uplink grid (1, 44), the channel estimates (3, 45), the
   sounding measurements (55 to 61) and the per-block SNR (49) as products, with the array, the calibration and
   the scale stated. Say what cuSense needs that the eight products do not carry.
4. **Take the link KPIs from the models that already carry them**: per-grant PUSCH quantities from the PHY-data
   model (F10), FAPI-level quantities from the RAN-events model (F17), scheduler-level reports from E2SM-LLC
   (F13); or propose additions to them. Additions are append-only extension fields, as the five made here.
5. **Review this table** against the 26.x agent source and `e3_message_schemas.json`, and correct what the
   examples led us to read wrongly.

## What OCUDU adds on its side

- Done on this branch: `PuschCrcRecord.nofCodeblocks` (identifier 20) and the four SRS resource parameters on
  `fapi.ul_tti` (64, 72, 73, 74).
- On agreement of the definitions with NVIDIA: the failed code block count (17), the SRS usage (75), a per-block
  SNR product in E3SM-ISAC (49) if the dApp-side derivation is not enough, an SRS-symbols-only grid product (44),
  a PRB-group granularity on the channel products (45, 77), and a TAI statement in `E3-RadioTime` once a time
  source exists (78; a grammar addition, made in libe3 and here together).
- PUSCH payload (2) only with an access rule agreed by the operator.
- A reference dApp in the SDK that reads the cuSense inputs from F10 and F12, as the acceptance test of this
  table.

## Tests of what this page claims

| Claim | Test |
|---|---|
| `nofCodeblocks` on the wire, absent and present | `dapp_e3ap_codec.telemetry_indications_round_trip_every_record_kind` |
| The publisher copies the count into the store record | `dapp_telemetry_publisher.publishes_crc_srs_dmrs_and_json_records` |
| Python decodes it from ASN.1 and from the store record | `python/tests/test_e3ap_client.py::test_pusch_crc_record_carries_the_code_block_count_when_the_decoder_reports_it`, `python/tests/test_offline_units.py::test_pusch_crc_round_trip` |
| The SRS resource parameters on the wire, for an SRS PDU only | `dapp_e3_ran_events_codec.every_seam_record_survives_the_wire` |
| The seam copies them from the FAPI SRS PDU, and leaves them zero for the other PDU types | `mac_to_fapi_translator_fixture.ul_tti_seam_emits_one_record_per_pdu_of_the_request` |
| Python decodes them | `python/tests/test_ran_events.py::test_an_srs_pdu_of_ul_tti_states_its_resource_parameters` |

The other COVERED rows rest on the fields named, which the tests listed in [e3_ran_functions.md](e3_ran_functions.md),
[e3sm_isac.md](e3sm_isac.md) and [seams.md](seams.md) exercise. The COVERED-DERIVABLE formulas are not tested
against Aerial data: that needs captures from both stacks.
