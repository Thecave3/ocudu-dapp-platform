# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Offline unit tests for the ocudu_e3 Python client.

Runs with no server and no network (``python3 test_offline_units.py`` or via
``python3 -m unittest``): fragment reassembly, the packed telemetry store
layouts, the management builders and ``normalize()``, and Class-C FlatBuffers
decoding from envelopes built with the vendored bindings.
"""

from __future__ import annotations

import math
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import ocudu_e3  # noqa: E402
from ocudu_e3 import management as mgmt  # noqa: E402
from ocudu_e3.e3ap import E3ProtocolError, _FragmentAssembly  # noqa: E402
from ocudu_e3.schema import STORE_INTERFACES  # noqa: E402
from ocudu_e3.telemetry import (  # noqa: E402
    _DMRS,
    _GRANT,
    _GRID,
    _HEADER,
    _MAGIC,
    _PUSCH_CRC,
    _PUSCH_SYMBOLS,
    _SRS,
    _SRS_PILOTS,
    _SYMBOLS_V2_TAIL,
    PuschCrcRecord,
    PuschDmrsChannelRecord,
    PuschGridRecord,
    PuschSymbolsRecord,
    SrsChannelRecord,
    decode_store_publication,
)


class FragmentAssemblyTests(unittest.TestCase):
    """_FragmentAssembly reassembles indication/control fragments and rejects abuse."""

    BOUND = 64

    def setUp(self):
        self.assembly = _FragmentAssembly(self.BOUND)

    def test_single_fragment_passthrough(self):
        self.assertEqual(self.assembly.add(("k",), b"abc", 0, 1, 3), b"abc")
        self.assertEqual(self.assembly.add(("k",), b"abc", 0, 1, None), b"abc")
        self.assertEqual(self.assembly.add(("k",), b"abc", 0, 0, None), b"abc")

    def test_single_fragment_length_mismatch_rejected(self):
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(("k",), b"abc", 0, 1, 4)

    def test_in_order_multi_fragment_reassembly(self):
        key = (7, 12)
        self.assertIsNone(self.assembly.add(key, b"aa", 0, 3, 6))
        self.assertIsNone(self.assembly.add(key, b"bb", 1, 3, 6))
        self.assertEqual(self.assembly.add(key, b"cc", 2, 3, 6), b"aabbcc")
        # The state is consumed: replaying a middle fragment has no first fragment.
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(key, b"bb", 1, 3, 6)

    def test_interleaved_keys_do_not_mix(self):
        self.assertIsNone(self.assembly.add((1, 1), b"AA", 0, 2, 4))
        self.assertIsNone(self.assembly.add((2, 9), b"xx", 0, 2, 4))
        self.assertEqual(self.assembly.add((1, 1), b"BB", 1, 2, 4), b"AABB")
        self.assertEqual(self.assembly.add((2, 9), b"yy", 1, 2, 4), b"xxyy")

    def test_out_of_order_fragment_rejected_and_state_dropped(self):
        key = ("ooo",)
        self.assertIsNone(self.assembly.add(key, b"aa", 0, 3, 6))
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(key, b"cc", 2, 3, 6)
        # The partial buffer was discarded, so the correct next index now fails too.
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(key, b"bb", 1, 3, 6)

    def test_fragment_count_change_rejected(self):
        key = ("count",)
        self.assertIsNone(self.assembly.add(key, b"aa", 0, 3, 6))
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(key, b"bb", 1, 4, 6)

    def test_payload_bytes_mismatch_rejected(self):
        key = ("len",)
        self.assertIsNone(self.assembly.add(key, b"aa", 0, 2, 5))
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(key, b"bb", 1, 2, 5)

    def test_oversize_total_rejected_on_first_fragment(self):
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(("big",), b"x", 0, 2, self.BOUND + 1)

    def test_missing_payload_bytes_rejected_on_first_fragment(self):
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(("nolen",), b"x", 0, 2, None)

    def test_lying_total_cannot_smuggle_past_the_bound(self):
        key = ("smuggle",)
        self.assertIsNone(self.assembly.add(key, b"a" * 40, 0, 2, 60))
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(key, b"b" * 40, 1, 2, 60)

    def test_missing_first_fragment_rejected(self):
        with self.assertRaises(E3ProtocolError):
            self.assembly.add(("orphan",), b"aa", 1, 3, 6)


# ---------------------------------------------------------------------------
# Packed telemetry store layouts
# ---------------------------------------------------------------------------

# Static sizes pinned in ocudu/include/ocudu/dapp/e3/telemetry_types.h:254-262.
SIZEOF_HEADER = 16
SIZEOF_PUSCH_SYMBOLS_V1 = 56
SIZEOF_GRANT = 92
SIZEOF_PUSCH_SYMBOLS_V2 = 152
SIZEOF_PUSCH_GRID = 120
SIZEOF_PUSCH_CRC = 26
SIZEOF_SRS = 66
SIZEOF_DMRS = 70

GRANT_PRB_MASK = bytes([0x0F]) + bytes(34)  # CRBs 0..3 allocated

GRANT_VALUES = dict(
    harq_id=5,
    rv=2,
    new_data=1,
    ldpc_base_graph=1,
    n_id=123,
    bwp_start_rb=4,
    bwp_size_rb=51,
    dmrs_symbol_mask=0x2104,
    dmrs_scrambling_id=301,
    dc_position=200,
    nof_harq_ack_bits=2,
    nof_csi_part1_bits=11,
    n_rs_id=17,
    tbs_bytes=3824,
    tbs_lbrm_bytes=25344,
    mcs_index=16,
    mcs_table=1,
    start_symbol=2,
    nof_symbols=12,
    dmrs_type=1,
    nof_cdm_groups_without_data=2,
    nof_rx_ports=4,
    nof_layers=2,
    cyclic_prefix=0,
    alpha_scaling=0.5,
    beta_offset_harq_ack=2.0,
    beta_offset_csi_part1=6.25,
    beta_offset_csi_part2=1.125,
)


def packed_grant(flags: int) -> bytes:
    """Pack a pusch_grant_metadata_v1 block with GRANT_VALUES and the given flags."""
    g = GRANT_VALUES
    return _GRANT.pack(
        g["harq_id"], g["rv"], g["new_data"], g["ldpc_base_graph"],
        g["n_id"], g["bwp_start_rb"], g["bwp_size_rb"], g["dmrs_symbol_mask"], g["dmrs_scrambling_id"],
        g["dc_position"], g["nof_harq_ack_bits"], g["nof_csi_part1_bits"], g["n_rs_id"],
        g["tbs_bytes"], g["tbs_lbrm_bytes"],
        flags, g["mcs_index"], g["mcs_table"], g["start_symbol"], g["nof_symbols"],
        g["dmrs_type"], g["nof_cdm_groups_without_data"], g["nof_rx_ports"], g["nof_layers"], g["cyclic_prefix"],
        g["alpha_scaling"], g["beta_offset_harq_ack"], g["beta_offset_csi_part1"], g["beta_offset_csi_part2"],
        GRANT_PRB_MASK,
    )


def header(kind: int, version: int = 1, monotonic_ns: int = 777) -> bytes:
    return _HEADER.pack(_MAGIC, version, kind, monotonic_ns)


class PackedStoreLayoutTests(unittest.TestCase):
    """The Python struct layouts mirror the packed C++ records byte for byte."""

    def test_struct_sizes_match_the_host_static_asserts(self):
        self.assertEqual(_HEADER.size, SIZEOF_HEADER)
        self.assertEqual(_HEADER.size + _PUSCH_SYMBOLS.size, SIZEOF_PUSCH_SYMBOLS_V1)
        self.assertEqual(_GRANT.size, SIZEOF_GRANT)
        self.assertEqual(
            _HEADER.size + _PUSCH_SYMBOLS.size + _SYMBOLS_V2_TAIL.size + _GRANT.size,
            SIZEOF_PUSCH_SYMBOLS_V2,
        )
        self.assertEqual(_HEADER.size + _GRID.size + _GRANT.size, SIZEOF_PUSCH_GRID)
        self.assertEqual(_HEADER.size + _PUSCH_CRC.size, SIZEOF_PUSCH_CRC)
        self.assertEqual(_HEADER.size + _SRS.size, SIZEOF_SRS)
        self.assertEqual(_HEADER.size + _DMRS.size, SIZEOF_DMRS)

    # -- pusch_symbols v2 + grant ------------------------------------------
    def _symbols_v2(self, symbol_flags: int, grant_flags: int = 0x1F, sinr: float = 21.5) -> bytes:
        v1_body = _PUSCH_SYMBOLS.pack(
            0x4601, 100, 3, 1,  # rnti, sfn, slot, numerology
            52, 12, 1, 4, 0,    # nof_prb, nof_data_symbols, nof_layers, modulation_bits, reserved
            sinr, -10.0, -12.5, 0.25, 0.5, -25.0, 0.625,
        )
        metadata = header(kind=1, version=2) + v1_body + _SYMBOLS_V2_TAIL.pack(symbol_flags) + packed_grant(grant_flags)
        self.assertEqual(len(metadata), SIZEOF_PUSCH_SYMBOLS_V2)
        return metadata

    def test_pusch_symbols_v2_grant_round_trip(self):
        tensor = struct.pack("<8f", 1.0, -1.0, 0.5, 0.25, -0.5, 0.75, 2.0, -2.0)
        record = decode_store_publication(
            STORE_INTERFACES["pusch.symbols"], self._symbols_v2(0x08 | 0x01 | 0x02), tensor
        )
        self.assertIsInstance(record, PuschSymbolsRecord)
        self.assertEqual(record.rnti, 0x4601)
        self.assertEqual((record.radio_slot.sfn, record.radio_slot.slot, record.radio_slot.numerology), (100, 3, 1))
        self.assertEqual(record.nof_prb, 52)
        self.assertEqual(record.nof_data_symbols, 12)
        self.assertEqual(record.nof_layers, 1)
        self.assertEqual(record.modulation_bits, 4)
        self.assertEqual(record.sinr_db, 21.5)
        self.assertEqual(record.epre_db, -10.0)
        self.assertEqual(record.rsrp_db, -12.5)
        self.assertEqual(record.evm, 0.25)
        self.assertEqual(record.time_alignment_us, 0.5)
        self.assertEqual(record.cfo_hz, -25.0)
        self.assertEqual(record.target_code_rate, 0.625)
        self.assertEqual(record.equalized_symbols, tensor)
        self.assertIs(record.crc_ok, True)
        self.assertFalse(record.symbols_truncated)
        grant = record.grant
        self.assertIsNotNone(grant)
        for name, expected in GRANT_VALUES.items():
            self.assertEqual(getattr(grant, name), expected, f"grant field {name}")
        self.assertEqual(grant.prb_mask, GRANT_PRB_MASK)
        self.assertEqual(grant.prbs(), [0, 1, 2, 3])
        # flags = 0x1F: mcs known, transform precoding, n_scid, dc present, csi part 2 expected
        self.assertTrue(grant.transform_precoding)
        self.assertTrue(grant.n_scid)
        self.assertTrue(grant.csi_part2_expected)
        self.assertEqual(grant.mcs_table_name, "qam256")

    def test_pusch_symbols_v2_grant_optional_fields_absent_when_flags_clear(self):
        record = decode_store_publication(
            STORE_INTERFACES["pusch.symbols"], self._symbols_v2(0x08, grant_flags=0x00), b""
        )
        grant = record.grant
        self.assertIsNotNone(grant)
        self.assertIsNone(grant.mcs_index)
        self.assertIsNone(grant.mcs_table)
        self.assertIsNone(grant.mcs_table_name)
        self.assertIsNone(grant.dc_position)
        self.assertIsNone(grant.n_rs_id)
        self.assertFalse(grant.transform_precoding)
        self.assertFalse(grant.n_scid)
        self.assertFalse(grant.csi_part2_expected)

    def test_pusch_symbols_v2_flags_without_grant_or_crc(self):
        # symbol_flags: only bit2 (symbols_truncated); no crc verdict, no grant.
        record = decode_store_publication(STORE_INTERFACES["pusch.symbols"], self._symbols_v2(0x04), b"")
        self.assertIsNone(record.grant)
        self.assertIsNone(record.crc_ok)
        self.assertTrue(record.symbols_truncated)
        # crc known (bit0) but failed (bit1 clear)
        record = decode_store_publication(STORE_INTERFACES["pusch.symbols"], self._symbols_v2(0x01), b"")
        self.assertIs(record.crc_ok, False)

    def test_pusch_symbols_non_finite_measurements_become_none(self):
        record = decode_store_publication(
            STORE_INTERFACES["pusch.symbols"], self._symbols_v2(0x08, sinr=float("nan")), b""
        )
        self.assertIsNone(record.sinr_db)
        self.assertEqual(record.epre_db, -10.0)

    # -- pusch_crc (26 B) ---------------------------------------------------
    def test_pusch_crc_round_trip(self):
        metadata = header(kind=2) + _PUSCH_CRC.pack(0x4602, 512, 7, 2, 1, 0)
        self.assertEqual(len(metadata), SIZEOF_PUSCH_CRC)
        record = decode_store_publication(STORE_INTERFACES["pusch.crc"], metadata, b"\x01")
        self.assertIsInstance(record, PuschCrcRecord)
        self.assertEqual(record.rnti, 0x4602)
        self.assertEqual((record.radio_slot.sfn, record.radio_slot.slot, record.radio_slot.numerology), (512, 7, 2))
        self.assertIs(record.crc_ok, True)
        self.assertIsNone(record.nof_codeblocks)
        metadata = header(kind=2) + _PUSCH_CRC.pack(0x4602, 512, 7, 2, 0, 37)
        record = decode_store_publication(STORE_INTERFACES["pusch.crc"], metadata, b"\x00")
        self.assertIs(record.crc_ok, False)
        self.assertEqual(record.nof_codeblocks, 37)

    # -- srs (66 B) ---------------------------------------------------------
    def test_srs_round_trip(self):
        body = _SRS.pack(
            0x17, 900, 15, 1,          # rnti, sfn, slot, numerology
            816,                        # nof_subcarriers
            4, 4, 2, 3, 1, 12, 2, 2, 5, 1, 7, 1,  # 12 u8 fields
            30, 500, 10, 1, 3, 12, 6,   # 7 u16 fields
            -70.5, -72.0, 0.125, float("nan"),  # rsrp, epre, noise variance, time alignment
        )
        metadata = header(kind=3) + body
        self.assertEqual(len(metadata), SIZEOF_SRS)
        tensor = struct.pack("<4f", 1.0, 0.0, 0.0, -1.0)
        record = decode_store_publication(STORE_INTERFACES["srs.channel"], metadata, tensor)
        self.assertIsInstance(record, SrsChannelRecord)
        self.assertEqual(record.rnti, 0x17)
        self.assertEqual((record.radio_slot.sfn, record.radio_slot.slot, record.radio_slot.numerology), (900, 15, 1))
        self.assertEqual(record.nof_subcarriers, 816)
        self.assertEqual(record.comb_size, 4)
        self.assertEqual(record.nof_rx_ports, 4)
        self.assertEqual(record.nof_tx_ports, 2)
        self.assertEqual(record.rx_port_index, 3)
        self.assertEqual(record.tx_port_index, 1)
        self.assertEqual(record.start_symbol, 12)
        self.assertEqual(record.nof_symbols, 2)
        self.assertEqual(record.comb_offset, 2)
        self.assertEqual(record.cyclic_shift, 5)
        self.assertEqual(record.bandwidth_index, 1)
        self.assertEqual(record.frequency_position, 7)
        self.assertEqual(record.frequency_hopping, 1)
        self.assertEqual(record.mapping_initial_subcarrier, 30)
        self.assertEqual(record.sequence_id, 500)
        self.assertEqual(record.sequence_group, 10)
        self.assertEqual(record.sequence_number, 1)
        self.assertEqual(record.cyclic_shift_index, 3)
        self.assertEqual(record.cyclic_shift_maximum, 12)
        self.assertEqual(record.frequency_shift, 6)
        self.assertEqual(record.rsrp_db, -70.5)
        self.assertEqual(record.epre_db, -72.0)
        self.assertEqual(record.noise_variance, 0.125)
        self.assertIsNone(record.time_alignment_ns)  # NaN sanitized to None
        self.assertEqual(record.coefficients, tensor)
        samples = list(record.samples())
        self.assertEqual(complex(samples[0]), 1.0 + 0.0j)
        self.assertEqual(complex(samples[1]), -1.0j)
        self.assertEqual(record.received_pilots, b"")

    # -- srs v2 (70 B): the dApp input rides after the estimate ---------------
    def test_srs_v2_splits_estimate_pilots_and_reference(self):
        body = _SRS.pack(0x17, 900, 15, 1, 2, 4, 1, 1, 0, 0, 12, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 12, 0,
                         -70.0, -72.0, 0.1, 150.0) + _SRS_PILOTS.pack(2, 2, 0)
        metadata = header(kind=3) + body
        estimate = struct.pack("<4f", 1.0, 0.0, 0.0, 1.0)
        pilots = struct.pack("<8f", 1.0, 0.0, 0.0, 1.0, -1.0, 0.0, 0.0, -1.0)
        reference = struct.pack("<4f", 1.0, 0.0, 0.0, -1.0)
        record = decode_store_publication(STORE_INTERFACES["srs.channel"], metadata, estimate + pilots + reference)
        self.assertEqual(record.coefficients, estimate)
        self.assertEqual(record.received_pilots, pilots)
        self.assertEqual(record.reference_symbols, reference)
        self.assertEqual([complex(value) for value in record.pilots()], [1, 1j, -1, -1j])
        self.assertEqual([complex(value) for value in record.reference()], [1, -1j])
        with self.assertRaises(ValueError):
            decode_store_publication(STORE_INTERFACES["srs.channel"], metadata + b"\x00", estimate)

    # -- dmrs (70 B) --------------------------------------------------------
    def test_dmrs_round_trip(self):
        body = _DMRS.pack(
            0x4603, 33, 4, 0,           # rnti, sfn, slot, numerology
            10, 20, 120,                # start_prb, nof_prb, nof_subcarriers
            2, 0, 14, 4, 2, 1, 0, 1, 2, 1, 1, 0,  # 12 u8 fields (incl. reserved)
            611,                        # scrambling_id
            18.5, -9.0, -11.0, 0.0625, -0.25, 40.0, 0.5,
        )
        metadata = header(kind=4) + body
        self.assertEqual(len(metadata), SIZEOF_DMRS)
        record = decode_store_publication(STORE_INTERFACES["pusch.dmrs_channel"], metadata, b"")
        self.assertIsInstance(record, PuschDmrsChannelRecord)
        self.assertEqual(record.rnti, 0x4603)
        self.assertEqual((record.radio_slot.sfn, record.radio_slot.slot, record.radio_slot.numerology), (33, 4, 0))
        self.assertEqual(record.start_prb, 10)
        self.assertEqual(record.nof_prb, 20)
        self.assertEqual(record.nof_subcarriers, 120)
        self.assertEqual(record.dmrs_symbol_index, 2)
        self.assertEqual(record.start_symbol, 0)
        self.assertEqual(record.nof_symbols, 14)
        self.assertEqual(record.nof_rx_ports, 4)
        self.assertEqual(record.nof_tx_layers, 2)
        self.assertEqual(record.rx_port_index, 1)
        self.assertEqual(record.tx_layer_index, 0)
        self.assertEqual(record.dmrs_type, 1)
        self.assertEqual(record.nof_cdm_groups_without_data, 2)
        self.assertTrue(record.transform_precoding)
        self.assertTrue(record.n_scid)
        self.assertEqual(record.scrambling_id, 611)
        self.assertEqual(record.sinr_db, 18.5)
        self.assertEqual(record.epre_db, -9.0)
        self.assertEqual(record.rsrp_db, -11.0)
        self.assertEqual(record.noise_variance, 0.0625)
        self.assertEqual(record.time_alignment_us, -0.25)
        self.assertEqual(record.cfo_hz, 40.0)
        self.assertEqual(record.target_code_rate, 0.5)

    # -- grid (120 B) -------------------------------------------------------
    def test_pusch_grid_round_trip(self):
        metadata = header(kind=6) + _GRID.pack(0x4601, 33, 4, 1, 52, 4, 0, 14) + packed_grant(0x1F)
        self.assertEqual(len(metadata), SIZEOF_PUSCH_GRID)
        tensor = struct.pack("<4f", 0.5, -0.5, 1.5, -1.5)
        record = decode_store_publication(STORE_INTERFACES["pusch.grid"], metadata, tensor)
        self.assertIsInstance(record, PuschGridRecord)
        self.assertEqual(record.rnti, 0x4601)
        self.assertEqual((record.radio_slot.sfn, record.radio_slot.slot, record.radio_slot.numerology), (33, 4, 1))
        self.assertEqual(record.nof_prb, 52)
        self.assertEqual(record.nof_rx_ports, 4)
        self.assertEqual(record.start_symbol, 0)
        self.assertEqual(record.nof_symbols, 14)
        self.assertEqual(record.resource_elements, tensor)
        for name, expected in GRANT_VALUES.items():
            self.assertEqual(getattr(record.grant, name), expected, f"grid grant field {name}")

    def test_truncated_metadata_and_bad_header_rejected(self):
        good = header(kind=2) + _PUSCH_CRC.pack(1, 2, 3, 0, 1, 0)
        # Truncated header -> ValueError; truncated body -> struct.error.
        with self.assertRaises(ValueError):
            decode_store_publication(STORE_INTERFACES["pusch.crc"], good[: _HEADER.size - 1], b"")
        with self.assertRaises(struct.error):
            decode_store_publication(STORE_INTERFACES["pusch.crc"], good[:-1], b"")
        bad_magic = b"\x00" * 4 + good[4:]
        with self.assertRaises(ValueError):
            decode_store_publication(STORE_INTERFACES["pusch.crc"], bad_magic, b"")
        bad_kind = header(kind=3) + good[_HEADER.size:]
        with self.assertRaises(ValueError):
            decode_store_publication(STORE_INTERFACES["pusch.crc"], bad_kind, b"")


# ---------------------------------------------------------------------------
# Management builders and normalize()
# ---------------------------------------------------------------------------


class ManagementBuilderTests(unittest.TestCase):
    codec = None

    @classmethod
    def setUpClass(cls):
        cls.codec = ocudu_e3.load_codec()

    def _assert_encodes(self, request: dict, expected_operation: str):
        """The request has the builder shape and survives an APER round trip."""
        self.assertEqual(set(request) - {"header", "operation"}, set())
        self.assertIsInstance(request["header"]["transactionId"], bytes)
        self.assertEqual(len(request["header"]["transactionId"]), 16)
        kind, _body = request["operation"]
        self.assertEqual(kind, expected_operation)
        encoded = self.codec.encode("ManagementRequest", request)
        decoded = self.codec.decode("ManagementRequest", encoded)
        self.assertEqual(decoded["operation"][0], expected_operation)
        self.assertEqual(decoded["header"]["transactionId"], request["header"]["transactionId"])
        return decoded

    def test_inventory_request(self):
        request = mgmt.inventory_request(include_packages=False, include_instances=False)
        self.assertEqual(request["operation"][1], {"includePackages": False, "includeInstances": False})
        self._assert_encodes(request, "inventory")
        self.assertEqual(mgmt.inventory_request()["operation"][1], {})

    def test_health_request(self):
        request = mgmt.health_request()
        self.assertIsNone(request["operation"][1])
        self._assert_encodes(request, "health")

    def test_metrics_request(self):
        instance = bytes(range(16))
        request = mgmt.metrics_request(instance, schema=True)
        self.assertEqual(request["header"]["instanceId"], instance)
        self.assertEqual(request["operation"][1], {"kind": "schema"})
        self._assert_encodes(request, "metrics")
        self.assertEqual(mgmt.metrics_request(instance)["operation"][1], {"kind": "snapshot"})

    def test_incidents_request(self):
        request = mgmt.incidents_request(instance_id=b"\x02" * 16, after=5, limit=10)
        body = request["operation"][1]
        self.assertEqual(body["maximumRecords"], 10)
        self.assertEqual(body["afterIncidentId"], (5).to_bytes(8, "big"))
        self.assertEqual(request["header"]["instanceId"], b"\x02" * 16)
        self._assert_encodes(request, "incidents")

    def test_lifecycle_request(self):
        request = mgmt.lifecycle_request("activate", b"\x03" * 16, expected_generation=3, timeout_us=2_000_000)
        body = request["operation"][1]
        self.assertEqual(body["action"], "activate")
        self.assertEqual(body["timeoutUs"], 2_000_000)
        self.assertEqual(request["header"]["expectedInstanceGeneration"], (3).to_bytes(8, "big"))
        self._assert_encodes(request, "lifecycle")

    def test_load_request(self):
        request = mgmt.load_request(b"\x04" * 16, placement="supervisedProcess", backend="cuda")
        body = request["operation"][1]
        self.assertEqual(body["action"], "load")
        self.assertEqual(body["packageId"], b"\x04" * 16)
        self.assertEqual(body["placement"], "supervisedProcess")
        self.assertEqual(body["backend"], "cuda")
        self._assert_encodes(request, "lifecycle")

    def test_jobs_request(self):
        self.assertEqual(mgmt.jobs_request()["operation"][1], {"action": "list"})
        job = b"\x05" * 16
        self.assertEqual(mgmt.jobs_request(job)["operation"][1], {"action": "get", "jobId": job})
        request = mgmt.jobs_request(job, cancel=True)
        self.assertEqual(request["operation"][1], {"action": "cancel", "jobId": job})
        self._assert_encodes(request, "jobs")

    def test_cell_info_request(self):
        request = mgmt.cell_info_request()
        self.assertEqual(request["operation"][1], {})
        self._assert_encodes(request, "cellInfo")

    def test_ran_control_request(self):
        request = mgmt.ran_control_request(
            "handoverUe", serving_pci=1, rnti=0x4601, target_pci=2, dry_run=True
        )
        body = request["operation"][1]
        self.assertEqual(body, {"action": "handoverUe", "servingPci": 1, "rnti": 0x4601, "targetPci": 2})
        self.assertIs(request["header"]["dryRun"], True)
        self._assert_encodes(request, "ranControl")
        gain = mgmt.ran_control_request("setTxGain", port_id=3, gain_db=-6.5)
        self.assertEqual(gain["operation"][1]["portId"], 3)
        self.assertEqual(gain["operation"][1]["gainDb"], -6.5)
        self._assert_encodes(gain, "ranControl")

    def test_config_request(self):
        request = mgmt.config_request(b"\x06" * 16, schema=True)
        self.assertEqual(request["operation"][1], {"kind": "schema"})
        self._assert_encodes(request, "configQuery")
        self.assertEqual(mgmt.config_request(b"\x06" * 16)["operation"][1], {"kind": "effective"})

    def test_parse_and_display_identifier(self):
        text = "00010203-0405-0607-0809-0a0b0c0d0e0f"
        self.assertEqual(mgmt.parse_identifier(text), bytes(range(16)))
        self.assertEqual(mgmt.parse_identifier(text.replace("-", "")), bytes(range(16)))
        self.assertEqual(mgmt.display_identifier(bytes(range(16))), text)
        with self.assertRaises(ValueError):
            mgmt.parse_identifier("abcd")


class NormalizeTests(unittest.TestCase):
    def test_normalize_representative_response(self):
        response = {
            "transactionId": bytes(range(16)),
            "code": "success",
            "payload": (
                "cellInfo",
                {
                    "cells": [
                        {
                            "plmn": b"00101",
                            "pci": 1,
                            "rfCenterFrequencyHz": (3_500_000_000).to_bytes(8, "big"),
                            "cellFrequencyOffsetHz": (-120).to_bytes(8, "big", signed=True),
                            "nrCellIdentity": (0x12345).to_bytes(8, "big"),
                            "vendor": b"OCUDU",
                            "opaque": b"\xde\xad",
                            "flags": (b"\xa0", 3),  # BIT STRING '101'B
                        }
                    ],
                },
            ),
        }
        normalized = mgmt.normalize(response)
        self.assertEqual(normalized["transactionId"], "00010203-0405-0607-0809-0a0b0c0d0e0f")
        self.assertEqual(normalized["code"], "success")
        cell = normalized["payload"]["cellInfo"]["cells"][0]
        self.assertEqual(cell["plmn"], "00101")
        self.assertEqual(cell["pci"], 1)
        self.assertEqual(cell["rfCenterFrequencyHz"], 3_500_000_000)
        self.assertEqual(cell["cellFrequencyOffsetHz"], -120)  # SIGNED_FIELDS decode
        self.assertEqual(cell["nrCellIdentity"], 0x12345)
        self.assertEqual(cell["vendor"], "OCUDU")
        self.assertEqual(cell["opaque"], "hex:dead")
        self.assertEqual(cell["flags"], 0b101)

    def test_normalize_signed_field_in_list_context(self):
        normalized = mgmt.normalize({"signedValue": (-7).to_bytes(8, "big", signed=True)})
        self.assertEqual(normalized["signedValue"], -7)

    def test_unwrap_typed_value(self):
        self.assertEqual(mgmt.unwrap_typed_value(("signedValue", (-5).to_bytes(8, "big", signed=True))), -5)
        self.assertEqual(mgmt.unwrap_typed_value(("unsignedValue", (9).to_bytes(8, "big"))), 9)
        self.assertEqual(mgmt.unwrap_typed_value(("stringValue", b"hi")), "hi")
        self.assertEqual(mgmt.unwrap_typed_value(("bytesValue", b"\x01\x02")), "hex:0102")
        self.assertEqual(mgmt.unwrap_typed_value(42), 42)



if __name__ == "__main__":
    unittest.main(verbosity=2)
