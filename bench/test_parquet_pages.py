"""Exercise real OffsetIndex reads with generated Parquet page layouts."""

import os
from pathlib import Path
import hashlib
import json
import tempfile
import unittest
from unittest.mock import patch

import pyarrow as pa
import pyarrow.parquet as pq


ROWS_PER_PAGE = 25
ROWS_PER_GROUP = 225


def generate(path):
    rows = range(2 * ROWS_PER_GROUP)
    text = [
        None if 25 <= i % ROWS_PER_GROUP < 50 or i % 17 == 0
        else ("", "caf\u00e9\x00abc", "\U0001f600", "x" * 100)[i % 4]
        for i in rows
    ]
    binary = [b"\xff\x00" + i.to_bytes(2, "little") * (1 + i % 30) for i in rows]
    schema = pa.schema([
        pa.field("payload", pa.struct([pa.field("bin", pa.binary())])),
        pa.field("text", pa.string()),
        pa.field("payload.bin", pa.binary(), nullable=False),
    ])
    table = pa.Table.from_arrays(
        [pa.array([{"bin": b"not the flat column"}] * len(rows), schema[0].type),
         pa.array(text), pa.array(binary)],
        schema=schema,
    )
    common = dict(row_group_size=ROWS_PER_GROUP, write_batch_size=ROWS_PER_PAGE,
                  max_rows_per_page=ROWS_PER_PAGE, data_page_size=2**20)
    pq.write_table(table, path / "dictionary-v1.parquet", **common,
                   compression="snappy", use_dictionary=True, write_page_index=True)
    pq.write_table(table, path / "binary-v2.parquet", **common,
                   compression="zstd", use_dictionary=False, data_page_version="2.0",
                   write_page_index=True, write_page_checksum=True)
    pq.write_table(table, path / "delta-v2.parquet", **common,
                   compression="gzip", use_dictionary=False, data_page_version="2.0",
                   column_encoding={"text": "DELTA_BYTE_ARRAY",
                                    "payload.bin": "DELTA_LENGTH_BYTE_ARRAY"},
                   write_page_index=True)
    pq.write_table(table, path / "missing-index.parquet", **common,
                   compression="gzip", use_dictionary=True, write_page_index=False)
    pq.write_table(table, path / "mixed.parquet", **common,
                   compression="snappy", use_dictionary=True, dictionary_pagesize_limit=128,
                   write_page_index=True)
    pq.write_table(table, path / "offset-only.parquet", **common,
                   compression="none", use_dictionary=False, write_statistics=False,
                   write_page_index=True)


def baseline(path, group, column):
    file = pq.ParquetFile(path)
    try:
        values = file.read_row_group(group, use_threads=False)[column].to_pylist()
        return [value.encode("utf-8") if isinstance(value, str) else value for value in values]
    finally:
        file.close()


class ParquetPagesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="fidx-pages-")
        cls.addClassCleanup(scratch.cleanup)
        cls.fixtures = Path(scratch.name)
        generate(cls.fixtures)

    def reader(self, path):
        from parquet_pages import ParquetPages

        reader = ParquetPages(path)
        self.addCleanup(reader.close)
        return reader

    def test_sparse_and_full_against_arrow(self):
        for name in ("dictionary-v1", "binary-v2", "delta-v2", "missing-index", "mixed"):
            path = self.fixtures / (name + ".parquet")
            reader = self.reader(path)
            self.assertGreater(reader.metadata_bytes, 0)
            self.assertEqual(reader.io_bytes, reader.metadata_bytes)
            for group in (0, 1):
                for column in ("text", "payload.bin"):
                    with self.subTest(name=name, group=group, column=column):
                        values = baseline(path, group, column)
                        reader.reset_counters()
                        self.assertEqual(reader.read(group, column, None), dict(enumerate(values)))
                        self.assertEqual(reader.data_pages, 9)
                        full_bytes = reader.data_bytes
                        rows = [224, 25, 48, 224]
                        reader.reset_counters()
                        self.assertEqual(reader.read(group, column, rows),
                                         {row: values[row] for row in rows})
                        if name == "missing-index":
                            self.assertEqual(reader.fallback_reads, 1)
                            self.assertEqual(reader.index_bytes, 0)
                            self.assertEqual(reader.data_pages, 9)
                            self.assertEqual(reader.data_bytes, full_bytes)
                            index = 1 if column == "text" else 2
                            chunk = pq.read_metadata(path).row_group(group).column(index)
                            self.assertEqual(reader.io_bytes, chunk.total_compressed_size)
                        else:
                            self.assertEqual(reader.indexed_reads, 1)
                            self.assertEqual(reader.data_pages, 2)
                            self.assertLess(reader.data_bytes, full_bytes)
                            self.assertGreater(reader.index_bytes, 0)
                        self.assertEqual(reader.io_bytes,
                                         reader.data_bytes + reader.dictionary_bytes
                                         + reader.index_bytes + reader.other_bytes)
                        self.assertEqual(reader.other_bytes, 0)

    def test_sparse_read_issues_only_selected_reads(self):
        path = self.fixtures / "dictionary-v1.parquet"
        reader = self.reader(path)
        reader.reset_counters()
        chunk = pq.read_metadata(path).row_group(0).column(2)
        rows = (26, 33)
        values = baseline(path, 0, "payload.bin")
        pread = os.pread
        ranges = []

        def trace(fd, size, offset):
            ranges.append((offset, size))
            return pread(fd, size, offset)

        with patch("os.pread", side_effect=trace):
            self.assertEqual(reader.read(0, "payload.bin", rows),
                             {row: values[row] for row in rows})
        start = chunk.dictionary_page_offset
        end = start + chunk.total_compressed_size
        data_ranges = [(offset, size) for offset, size in ranges
                       if chunk.data_page_offset <= offset < end]
        self.assertEqual(len(ranges), 3)  # OffsetIndex, selected data page, dictionary.
        self.assertEqual(reader.data_pages, 1)
        self.assertEqual(len(data_ranges), 1)
        self.assertEqual(data_ranges[0][1], reader.data_bytes)
        self.assertGreater(data_ranges[0][0], chunk.data_page_offset)
        self.assertIn((start, chunk.data_page_offset - start), ranges)
        self.assertEqual(reader.dictionary_pages, 1)
        self.assertEqual(sum(size for _, size in ranges), reader.io_bytes)
        self.assertGreater(reader.io_seconds, 0)

    def test_mixed_chunk_does_not_read_dictionary_for_plain_page(self):
        path = self.fixtures / "mixed.parquet"
        reader = self.reader(path)
        values = baseline(path, 0, "payload.bin")
        reader.reset_counters()
        self.assertEqual(reader.read(0, "payload.bin", [0]), {0: values[0]})
        self.assertEqual(reader.dictionary_pages, 1)
        reader.reset_counters()
        self.assertEqual(reader.read(0, "payload.bin", [224]), {224: values[224]})
        self.assertEqual(reader.dictionary_pages, 0)
        self.assertEqual(reader.data_pages, 1)

    def test_offset_index_without_column_index(self):
        path = self.fixtures / "offset-only.parquet"
        chunk = pq.read_metadata(path).row_group(1).column(2)
        if hasattr(chunk, "has_column_index"):
            self.assertFalse(chunk.has_column_index)
            self.assertTrue(chunk.has_offset_index)
        reader = self.reader(path)
        reader.reset_counters()
        rows = [0, 24, 25, 48, 123, 210, 214]
        values = baseline(path, 1, "payload.bin")
        self.assertEqual(reader.read(1, "payload.bin", rows), {row: values[row] for row in rows})
        self.assertEqual(reader.indexed_reads, 1)
        self.assertEqual(reader.data_pages, 4)

    def test_invalid_index_falls_back(self):
        path = self.fixtures / "dictionary-v1.parquet"
        reader = self.reader(path)
        values = baseline(path, 0, "payload.bin")
        reader.reset_counters()
        pread = os.pread

        def bad_first_read(fd, size, offset):
            return bytes(size) if reader.io_bytes == 0 else pread(fd, size, offset)

        with patch("os.pread", side_effect=bad_first_read):
            self.assertEqual(reader.read(0, "payload.bin", [0, 224]),
                             {row: values[row] for row in (0, 224)})
        self.assertEqual(reader.fallback_reads, 1)
        self.assertEqual(reader.data_pages, 9)
        self.assertGreater(reader.index_bytes, 0)

    def test_empty_and_invalid_requests(self):
        reader = self.reader(self.fixtures / "binary-v2.parquet")
        reader.reset_counters()
        self.assertEqual(reader.read(0, "text", []), {})
        for group, column, rows, error in (
            (-1, "text", [0], IndexError),
            (2, "text", [0], IndexError),
            (0, "text", [-1], IndexError),
            (0, "text", [ROWS_PER_GROUP], IndexError),
            (0, "text", [1.5], TypeError),
            (0, "payload", [0], KeyError),
        ):
            with self.assertRaises(error):
                reader.read(group, column, rows)
        self.assertEqual(reader.io_bytes, 0)
        reader.close()
        reader.close()
        with self.assertRaises(ValueError):
            reader.read(0, "text", [])

    def test_derived_locations_skip_pages_without_native_index(self):
        path = self.fixtures / "missing-index.parquet"
        reader = self.reader(path)
        positions = [0, 26, 224]
        columns = ("text", "payload.bin")
        directory = reader.record_locations(columns)
        reader.reset_counters()
        expected = reader.read(0, "text", positions)
        self.assertEqual(reader.fallback_reads, 1)
        self.assertEqual(reader.data_pages, 9)
        reader.load_locations(directory, columns)
        reader.reset_counters()
        self.assertEqual(reader.read(0, "text", positions), expected)
        self.assertEqual(reader.indexed_reads, 1)
        self.assertEqual(reader.data_pages, 3)
        self.assertEqual(reader.index_bytes, 0)

    def test_empty_group_needs_no_derived_locations(self):
        path = self.fixtures / "empty.parquet"
        pq.write_table(pa.table({"text": pa.array([], type=pa.binary())}), path)
        reader = self.reader(path)
        self.assertEqual(reader.record_locations(("text",)), {})
        reader.load_locations({}, ("text",))
        self.assertEqual(reader.read(0, "text"), {})

    def test_derived_directory_must_match_trusted_digest_and_snapshot(self):
        from parquet_bench import load_page_directory

        path = self.fixtures / "directory.json"
        contents = {"version": 1, "parquet_sha256": "owned-snapshot", "locations": {"0:text": [[1, 2, 0]]}}
        payload = json.dumps(contents).encode()
        path.write_bytes(payload)
        digest = hashlib.sha256(payload).hexdigest()
        self.assertEqual(load_page_directory(path, digest, "owned-snapshot"),
                         (contents["locations"], len(payload)))
        with self.assertRaisesRegex(ValueError, "another Parquet snapshot"):
            load_page_directory(path, digest, "other-snapshot")
        contents["locations"]["0:text"][0][2] = 1
        path.write_text(json.dumps(contents))
        with self.assertRaisesRegex(ValueError, "trusted build digest"):
            load_page_directory(path, digest, "owned-snapshot")


if __name__ == "__main__":
    unittest.main()
