from pathlib import Path
import struct
import tempfile
import unittest

import pyarrow as pa
import pyarrow.parquet as pq

from bloom import Bloom, build_row_group_blooms, hash64, load_row_group_blooms
from fixture import generate_fixture


class BloomTest(unittest.TestCase):
    def test_xxh64_and_parquet_block_vectors(self):
        self.assertEqual(hash64(b""), 0xEF46DB3751D8E999)
        self.assertEqual(hash64(b"hello"), 0x26C7827D889F6DA3)
        bloom = Bloom(1)
        bloom.add(b"hello")
        self.assertEqual(
            bloom.to_bytes(),
            struct.pack(
                "<8I", 0x100000, 0x200, 0x400, 0x80, 0x200, 0x80000000, 0x10000000, 0x8000000
            ),
        )
        self.assertTrue(bloom.may_contain_hash(0x26C7827D889F6DA3))
        self.assertFalse(bloom.may_contain(b"never seen"))

    def test_roundtrip_no_false_negatives_and_fpr(self):
        bloom = Bloom(20_000, fpr=0.01)
        self.assertEqual(bloom.num_bytes, 27_520)
        keys = [b"\xff\x00" + i.to_bytes(4, "little") for i in range(20_000)]
        keys[0] = b""
        for key in keys:
            bloom.add(key)
        restored = Bloom.from_bytes(bloom.to_bytes())
        self.assertEqual(restored.to_bytes(), bloom.to_bytes())
        self.assertTrue(all(restored.may_contain(key) for key in keys))
        self.assertLess(
            sum(restored.may_contain(b"absent\x00" + i.to_bytes(4, "little"))
                for i in range(100_000)),
            1_000,
        )
        self.assertFalse(Bloom(0).may_contain(b""))
        self.assertGreater(Bloom(20_000, 0.001).num_bytes, bloom.num_bytes)

    def test_invalid_configuration_and_payload(self):
        for count, rate in [(-1, 0.01), (1, 0), (1, 1), (1, float("nan"))]:
            with self.subTest(count=count, rate=rate), self.assertRaises(ValueError):
                Bloom(count, rate)
        for raw in [b"", bytes(31), bytes(33)]:
            with self.assertRaises(ValueError):
                Bloom.from_bytes(raw)


class PersistedBloomTest(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory(
            prefix=".test-bloom-", dir=Path(__file__).resolve().parent
        )
        self.addCleanup(self.scratch.cleanup)
        self.parquet = Path(self.scratch.name) / "input.parquet"
        self.sidecar = Path(self.scratch.name) / "baseline.bloom"

    def test_independent_filters_cover_fixture(self):
        generate_fixture(
            self.parquet, self.parquet.with_suffix(".json"), groups=3, rows=2048, seed=23
        )
        build_row_group_blooms(self.parquet, self.sidecar, fpr=0.01)
        baseline = self.sidecar.read_bytes()
        group_blooms = load_row_group_blooms(self.sidecar)
        self.assertEqual(len(group_blooms), 3)
        with pq.ParquetFile(self.parquet) as source:
            for group_idx, blooms in enumerate(group_blooms):
                self.assertEqual(set(blooms), {"domain", "url_uri"})
                table = source.read_row_group(group_idx, columns=list(blooms))
                for column_name, bloom in blooms.items():
                    self.assertTrue(all(
                        bloom.may_contain(raw)
                        for raw in table[column_name].cast(pa.binary()).to_pylist()
                        if raw is not None
                    ))
        build_row_group_blooms(self.parquet, self.sidecar, fpr=0.01)
        self.assertEqual(self.sidecar.read_bytes(), baseline)
        for invalid in [baseline[:-1], baseline + b"\x00", b"garbage!"]:
            self.sidecar.write_bytes(invalid)
            with self.assertRaises(ValueError):
                load_row_group_blooms(self.sidecar)

    def test_binary_values_and_nulls_are_not_conflated(self):
        table = pa.table({
            "domain": pa.array([b"a\x00b", None], type=pa.binary()),
            "url_uri": pa.array([None, None], type=pa.binary()),
        })
        pq.write_table(table, self.parquet)
        build_row_group_blooms(self.parquet, self.sidecar)
        bloom, = load_row_group_blooms(self.sidecar)
        self.assertTrue(bloom["domain"].may_contain(b"a\x00b"))
        self.assertFalse(bloom["url_uri"].may_contain(b""))


if __name__ == "__main__":
    unittest.main()
