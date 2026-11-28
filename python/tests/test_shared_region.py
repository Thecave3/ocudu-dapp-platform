# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Adversarial descriptor/layout tests; no radio required."""
import dataclasses
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ocudu_e3.shared_region import (REGION_HEADER, REGION_MAGIC, ROW_HEADER,
    PosixSharedLocation, SharedRegion, SharedRegionError, SharedRegionReader, TensorDescriptor)


class SharedRegionTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / "region"
        self.region = SharedRegion("sharedFd", "region", 320, 64, 128, 2, 1)
        self.data = bytearray(320)
        REGION_HEADER.pack_into(self.data, 0, REGION_MAGIC, 1, 64, 64, 2, 128, 0, 2)
        ROW_HEADER.pack_into(self.data, 64, 2, 1, 4, 1, 0, 0, 0, 1)
        self.data[128:132] = b"data"
        self.path.write_bytes(self.data)
        self.desc = TensorDescriptor("sharedFd", PosixSharedLocation("region", 0, 128), 4, 2)

    def reader(self, region=None, **kwargs):
        # The reader takes the descriptor as it arrives on the data channel, and owns it.
        return SharedRegionReader(region or self.region, os.open(self.path, os.O_RDONLY | os.O_CLOEXEC), **kwargs)

    def test_valid_copy_and_generation_recheck(self):
        with self.reader() as reader:
            self.assertEqual(reader.read(self.desc), b"data")
            with patch.object(reader, "_row_generation", side_effect=[2, 4]):
                self.assertIsNone(reader.read(self.desc))
            self.assertIsNone(reader.read(dataclasses.replace(self.desc, generation=4)))

    def test_every_read_is_counted_by_what_became_of_it(self):
        import time
        from ocudu_e3.shared_region import READ_COPIED, READ_OVERWRITTEN, READ_TORN, READ_UNMAPPED, ReadCounters

        with self.reader() as reader:
            self.assertEqual(reader.counters, ReadCounters())
            self.assertEqual(reader.read_checked(self.desc), (b"data", READ_COPIED))
            # The writer took the row during the copy.
            with patch.object(reader, "_row_generation", side_effect=[2, 4]):
                self.assertEqual(reader.read_checked(self.desc), (None, READ_TORN))
            # The writer published a later object in the row, 5 ms ago: the descriptor of the first one comes too
            # late, the descriptor of the new one is good and states the age of its row.
            with open(self.path, "r+b") as backing:
                header = bytearray(ROW_HEADER.size)
                ROW_HEADER.pack_into(header, 0, 4, 2, 4, 1, 0, 0, time.time_ns() - 5_000_000, 1)
                backing.seek(64)
                backing.write(header)
                backing.seek(128)
                backing.write(b"next")
            self.assertEqual(reader.read_checked(self.desc), (None, READ_OVERWRITTEN))
            self.assertIsNone(reader.read(self.desc))
            self.assertEqual(reader.read_checked(dataclasses.replace(self.desc, generation=4)), (b"next", READ_COPIED))
            counters = reader.counters
            self.assertEqual((counters.copied, counters.overwritten, counters.torn, counters.unmapped), (2, 2, 1, 0))
            self.assertEqual(counters.lost, 3)
            self.assertGreaterEqual(counters.oldest_copied_ns, 5_000_000)
            self.assertLess(counters.oldest_copied_ns, 5_000_000_000)
            self.assertEqual(reader.last_read_age_ns, counters.oldest_copied_ns)
        # A reader whose region is gone counts what it is still asked to read.
        self.assertEqual(reader.read_checked(self.desc), (None, READ_UNMAPPED))
        self.assertEqual((reader.counters.unmapped, reader.counters.lost), (1, 4))

    def test_rejects_odd_zero_and_overflow_generation(self):
        with self.reader() as reader:
            for generation in (0, 1, 3, -2, 2**64):
                with self.subTest(generation=generation), self.assertRaises(SharedRegionError):
                    reader.read(dataclasses.replace(self.desc, generation=generation))

    def test_row_and_extent_are_one_contract(self):
        with self.reader() as reader:
            for row, offset, length in ((-1, 128, 4), (2, 384, 4), (0, 256, 4),
                                        (0, 64, 4), (0, 128, 65), (0, 128, 0), (0, -1, 4)):
                bad = dataclasses.replace(self.desc, location=PosixSharedLocation("region", row, offset), byte_length=length)
                with self.subTest(row=row, offset=offset, length=length), self.assertRaises(SharedRegionError):
                    reader.read(bad)
            self.assertIsNone(reader.read(dataclasses.replace(self.desc, byte_length=5)))

    def test_domain_region_and_shape_validation(self):
        with self.reader() as reader:
            for changes in ({"memory_domain": "host"}, {"dimensions": [-1]},
                            {"dimensions": [2], "byte_strides": [4, 8]},
                            {"location": PosixSharedLocation("other", 0, 128)}, {"memory_domain": "posixShared"}):
                with self.subTest(changes=changes), self.assertRaises(SharedRegionError):
                    reader.view(dataclasses.replace(self.desc, **changes))

    def test_shape_and_strides_fit_the_declared_payload(self):
        with self.reader() as reader:
            for changes in ({"element_type": "fp32", "dimensions": [2]},
                            {"element_type": "uint8", "dimensions": [2], "byte_strides": [4]},
                            {"element_type": "unknown", "dimensions": [1]},
                            {"dimensions": [1]}):
                with self.subTest(changes=changes), self.assertRaises(SharedRegionError):
                    reader.read(dataclasses.replace(self.desc, **changes))
            good = dataclasses.replace(self.desc, element_type="uint8", dimensions=[2, 2], byte_strides=[2, 1])
            self.assertEqual(reader.read(good), b"data")
            with self.assertRaises(SharedRegionError):
                reader.view(dataclasses.replace(self.desc, byte_length=5))

    def test_rejects_names_and_bad_geometry_before_mapping(self):
        for name in ("/region", "../region", "nested/region", "", "bad\0name", "x" * 64):
            with self.subTest(name=name), self.assertRaises(SharedRegionError):
                self.reader(dataclasses.replace(self.region, region_name=name))
        for changes in ({"row_bytes": 64}, {"nof_rows": 0}, {"header_bytes": 0},
                        {"region_bytes": 319}, {"layout_version": 2}, {"memory_domain": "host"},
                        {"memory_domain": "posixShared"}):
            with self.subTest(changes=changes), self.assertRaises(SharedRegionError):
                self.reader(dataclasses.replace(self.region, **changes))
        with self.assertRaises(SharedRegionError):
            self.reader(maximum_bytes=319)

    def test_rejects_truncated_backing_and_corrupt_row_header_size(self):
        self.path.write_bytes(self.data[:64])
        with self.assertRaises(SharedRegionError):
            self.reader()
        REGION_HEADER.pack_into(self.data, 0, REGION_MAGIC, 1, 64, 0, 2, 128, 0, 2)
        self.path.write_bytes(self.data)
        with self.assertRaises(SharedRegionError):
            self.reader()

    def test_a_closed_region_fails_every_read_and_leaves_no_descriptor(self):
        before = len(os.listdir("/proc/self/fd"))
        reader = self.reader()
        # The received descriptor is closed as soon as it is mapped; Python's mmap holds one of its own.
        self.assertEqual(len(os.listdir("/proc/self/fd")), before + 1)
        view = reader.view(self.desc)
        self.assertEqual(bytes(view), b"data")
        # A revocation may arrive while a view is borrowed: closing does not raise.
        reader.close()
        view.release()
        del view
        self.assertTrue(reader.closed)
        self.assertIsNone(reader.read(self.desc))
        with self.assertRaises(SharedRegionError):
            reader.view(self.desc)
        # A descriptor that cannot be mapped is closed as well.
        for _ in range(8):
            with self.assertRaises(SharedRegionError):
                self.reader(dataclasses.replace(self.region, region_bytes=319))
        self.assertEqual(len(os.listdir("/proc/self/fd")), before)

    @unittest.skipUnless(hasattr(os, "memfd_create"), "needs memfd_create")
    def test_a_sealed_memory_file_is_mapped_read_only(self):
        import fcntl
        import mmap
        fd = os.memfd_create("ocudu-e3:test", os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING)
        os.write(fd, bytes(self.data))
        fcntl.fcntl(fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_GROW | 0x0010 | fcntl.F_SEAL_SEAL)
        consumer = os.open(f"/proc/self/fd/{fd}", os.O_RDONLY | os.O_CLOEXEC)
        with self.assertRaises(OSError):
            mmap.mmap(consumer, 320, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
        with self.assertRaises(OSError):
            os.ftruncate(consumer, 0)
        with SharedRegionReader(self.region, consumer) as reader:
            self.assertEqual(reader.read(self.desc), b"data")
            with self.assertRaises(TypeError):
                reader._map[0] = 1
        os.close(fd)


if __name__ == "__main__":
    unittest.main()
