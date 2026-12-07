"""Benchmark-only local Parquet reader for flat, non-repeated BYTE_ARRAY columns.

Compact Thrift locates and validates page ranges; PyArrow decodes the original
page bodies in a minimal, in-memory Parquet file. Values are raw bytes even for
UTF-8 annotated columns. PyArrow 12 can read these streams; a newer PyArrow
with write_page_index is needed only to generate indexed fixtures.
"""

from bisect import bisect_left, bisect_right
from inspect import signature
import operator
import os
import struct
from time import perf_counter
from typing import Dict, List, NamedTuple, Optional

import pyarrow as pa
import pyarrow.parquet as pq

__all__ = ["ParquetPages"]

_MAGIC = b"PAR1"
_TRUE, _FALSE, _BYTE, _I16, _I32, _I64, _DOUBLE, _BINARY, _LIST, _SET, _MAP, _STRUCT, _UUID = (
    range(1, 14)
)
_BYTE_ARRAY = 6  # Parquet physical type
_DATA_V1, _DICTIONARY, _DATA_V2 = 0, 2, 3  # PageType values
_DICTIONARY_ENCODINGS = (2, 8)  # PLAIN_DICTIONARY and RLE_DICTIONARY
_CHECKSUM = ({"page_checksum_verification": True}
             if "page_checksum_verification" in signature(pq.ParquetFile).parameters else {})


class _FormatError(ValueError):
    pass


class _Compact:
    """Read Thrift Compact Protocol structs without generated Thrift bindings."""

    def __init__(self, data, start=0):
        self.data = data
        self.pos = start

    def take(self, size):
        start = self.pos
        self.pos += size
        if self.pos > len(self.data):
            raise _FormatError("truncated compact Thrift")
        return self.data[start:self.pos]

    def byte(self):
        if self.pos >= len(self.data):
            raise _FormatError("truncated compact Thrift")
        value = self.data[self.pos]
        self.pos += 1
        return value

    def varint(self):
        value = 0
        for shift in range(0, 64, 7):
            part = self.byte()
            if shift == 63 and part > 1:
                break
            value |= (part & 127) << shift
            if part < 128:
                return value
        raise _FormatError("oversized compact Thrift varint")

    def integer(self):
        value = self.varint()
        return (value >> 1) ^ -(value & 1)

    def read_struct(self, depth=0):
        if depth > 64:
            raise _FormatError("compact Thrift nesting exceeds limit")
        result = {}
        field = 0
        while True:
            header = self.byte()
            if header == 0:
                return result
            delta, kind = header >> 4, header & 15
            field = field + delta if delta else self.integer()
            if field in result:
                raise _FormatError("duplicate compact Thrift field")
            if kind in (_TRUE, _FALSE):
                result[field] = kind == _TRUE
            else:
                result[field] = self.value(kind, depth + 1)

    def value(self, kind, depth):
        if depth > 64:
            raise _FormatError("compact Thrift nesting exceeds limit")
        if kind in (_I16, _I32, _I64):
            return self.integer()
        if kind == _BINARY:
            return self.take(self.varint())
        if kind == _STRUCT:
            return self.read_struct(depth)
        if kind in (_TRUE, _FALSE):
            value = self.byte()
            if value not in (_TRUE, _FALSE):
                raise _FormatError("invalid compact Thrift bool")
            return value == _TRUE
        if kind == _BYTE:
            value = self.byte()
            return value if value < 128 else value - 256
        if kind in (_DOUBLE, _UUID):
            return self.take(8 if kind == _DOUBLE else 16)
        if kind in (_LIST, _SET):
            header = self.byte()
            size, element = header >> 4, header & 15
            if size == 15:
                size = self.varint()
            if size > len(self.data) - self.pos:
                raise _FormatError("truncated compact Thrift collection")
            return [self.value(element, depth + 1) for _ in range(size)]
        if kind == _MAP:
            size = self.varint()
            if not size:
                return ()
            header = self.byte()
            if size * 2 > len(self.data) - self.pos:
                raise _FormatError("truncated compact Thrift map")
            key, value = header >> 4, header & 15
            return tuple((self.value(key, depth + 1), self.value(value, depth + 1))
                         for _ in range(size))
        raise _FormatError("unknown compact Thrift type: {}".format(kind))


def _field(obj, field, kind):
    if not isinstance(obj, dict) or type(obj.get(field)) is not kind:
        raise _FormatError("missing or invalid Parquet Thrift field {}".format(field))
    return obj[field]


def _flat_columns(schema):
    """Map top-level BYTE_ARRAY names to leaf ordinals and repetition kinds."""
    if not schema:
        raise _FormatError("missing Parquet schema")
    remaining = [_field(schema[0], 5, int)]
    if remaining[0] < 0:
        raise _FormatError("invalid Parquet schema")
    columns = {}
    leaf = 0
    for element in schema[1:]:
        while remaining and not remaining[-1]:
            remaining.pop()
        if not remaining:
            raise _FormatError("invalid Parquet schema tree")
        direct = len(remaining) == 1
        remaining[-1] -= 1
        if 1 not in element:
            children = _field(element, 5, int)
            if children < 0:
                raise _FormatError("invalid Parquet schema group")
            remaining.append(children)
            continue
        if direct and _field(element, 1, int) == _BYTE_ARRAY:
            repetition = _field(element, 3, int)
            if repetition in (0, 1):  # REQUIRED or OPTIONAL
                name = _field(element, 4, bytes)
                if name in columns:
                    raise _FormatError("duplicate flat Parquet column")
                columns[name] = (leaf, repetition)
        leaf += 1
    if any(remaining):
        raise _FormatError("truncated Parquet schema tree")
    return columns


def _uvarint(value):
    result = bytearray()
    while value >= 128:
        result.append((value & 127) | 128)
        value >>= 7
    result.append(value)
    return bytes(result)


def _int(value):
    return _uvarint(value * 2 if value >= 0 else -value * 2 - 1)


def _string(value):
    return _uvarint(len(value)) + value


def _list(kind, *encoded):
    size = len(encoded)
    header = bytes([(min(size, 15) << 4) | kind])
    if size >= 15:
        header += _uvarint(size)
    return b"".join((header, *encoded))


def _struct(*fields):
    """Encode increasing field IDs as (field ID, compact type, encoded value)."""
    result = bytearray()
    previous = 0
    for field, kind, value in fields:
        delta = field - previous
        if 1 <= delta <= 15:
            result.append((delta << 4) | kind)
        else:
            result.append(kind)
            result.extend(_int(field))
        result.extend(value)
        previous = field
    result.append(0)
    return bytes(result)


class _Chunk(NamedTuple):
    start: int
    end: int
    data_offset: int
    dictionary_offset: Optional[int]
    codec: int
    encodings: list
    index_offset: Optional[int]
    index_size: Optional[int]


class _Page(NamedTuple):
    kind: int
    size: int
    raw_size: int
    rows: int
    encoding: Optional[int]


class _Payload(NamedTuple):
    parts: list
    size: int
    raw_size: int
    rows: int
    data_offset: int
    dictionary_offset: Optional[int]
    positions: Optional[list]


def _page(data, start=0):
    parser = _Compact(data, start)
    header = parser.read_struct()
    kind = _field(header, 1, int)
    raw_size = _field(header, 2, int)
    size = _field(header, 3, int)
    if raw_size < 0 or size < 0 or parser.pos + size > len(data):
        raise _FormatError("invalid Parquet page size")
    rows, encoding = 0, None
    if kind == _DATA_V1:
        info = _field(header, 5, dict)
        rows, encoding = _field(info, 1, int), _field(info, 2, int)
    if kind == _DATA_V2:
        info = _field(header, 8, dict)
        rows, encoding = _field(info, 3, int), _field(info, 4, int)
        if _field(info, 1, int) != rows:
            raise _FormatError("non-flat Parquet v2 data page")
    if rows < 0:
        raise _FormatError("negative Parquet page row count")
    header_size = parser.pos - start
    return _Page(kind, size + header_size, raw_size + header_size, rows, encoding)


def _parquet_stream(chunk, repetition, payload):
    # A neutral binary schema preserves raw bytes, including embedded NULs.
    name = _string(b"data")
    root = _struct((4, _BINARY, _string(b"schema")), (5, _I32, _int(1)))
    leaf = _struct((1, _I32, _int(_BYTE_ARRAY)), (3, _I32, _int(repetition)),
                   (4, _BINARY, name))
    meta = [
        (1, _I32, _int(_BYTE_ARRAY)),
        (2, _LIST, _list(_I32, *map(_int, chunk.encodings))),
        (3, _LIST, _list(_BINARY, name)),
        (4, _I32, _int(chunk.codec)),
        (5, _I64, _int(payload.rows)),
        (6, _I64, _int(payload.raw_size)),
        (7, _I64, _int(payload.size)),
        (9, _I64, _int(len(_MAGIC) + payload.data_offset)),
    ]
    if payload.dictionary_offset is not None:
        meta.append((11, _I64, _int(len(_MAGIC) + payload.dictionary_offset)))
    column = _struct((2, _I64, _int(0)), (3, _STRUCT, _struct(*meta)))
    group = _struct((1, _LIST, _list(_STRUCT, column)), (2, _I64, _int(payload.raw_size)),
                    (3, _I64, _int(payload.rows)))
    footer = _struct((1, _I32, _int(1)), (2, _LIST, _list(_STRUCT, root, leaf)),
                     (3, _I64, _int(payload.rows)), (4, _LIST, _list(_STRUCT, group)))
    return b"".join((_MAGIC, *payload.parts, footer, struct.pack("<I", len(footer)), _MAGIC))


class ParquetPages:
    """Read local row IDs from one flat BYTE_ARRAY column in one row group.

    data_pages/data_bytes and dictionary_pages/dictionary_bytes count complete
    pages fetched, including headers and compressed payloads. index_bytes and
    metadata_bytes track OffsetIndex and file footer/header reads separately.
    io_bytes includes all bytes returned by pread; other_bytes is the remainder
    (e.g. legacy index pages or unclassified bytes from a rejected index).
    io_seconds measures those calls, not physical disk I/O; the OS may cache.
    decode_seconds covers in-memory stream assembly, Arrow decode and gather.
    Reset clears counters, retaining the parsed footer. OffsetIndexes and page
    bytes are read anew per request. indexed_reads counts successful sparse
    plans, fallback_reads counts sparse requests routed to the whole chunk, and
    full_reads counts explicit all-row requests. Retried reads are counted again.
    Intended for immutable files and single-threaded bench use, not encrypted
    or external chunks. Page checksums are not verified.
    """

    def __init__(self, path):
        self.reset_counters()
        self._derived_locations = {}
        self._file = open(path, "rb", buffering=0)
        try:
            size = os.fstat(self._file.fileno()).st_size
            if size < 12:
                raise _FormatError("too small to be a Parquet file")
            head = self._read_at(0, 4, "metadata_bytes")
            tail = self._read_at(size - 8, 8, "metadata_bytes")
            if head != _MAGIC or tail[4:] != _MAGIC:
                raise _FormatError("not a plaintext Parquet file")
            length = struct.unpack_from("<I", tail)[0]
            self._footer_offset = size - 8 - length
            if self._footer_offset < 4:
                raise _FormatError("invalid Parquet footer length")
            parser = _Compact(self._read_at(self._footer_offset, length, "metadata_bytes"))
            footer = parser.read_struct()
            if parser.pos != length or 8 in footer:
                raise _FormatError("unsupported Parquet footer (encrypted or trailing bytes)")
            self._groups = _field(footer, 4, list)
            self._columns = _flat_columns(_field(footer, 2, list))
        except BaseException:
            self.close()
            raise

    def close(self) -> None:
        self._file.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def reset_counters(self) -> None:
        self.data_pages = self.data_bytes = 0
        self.dictionary_pages = self.dictionary_bytes = 0
        self.index_bytes = self.metadata_bytes = self.io_bytes = 0
        self.indexed_reads = self.fallback_reads = self.full_reads = 0
        self.io_seconds = self.decode_seconds = 0.0

    @property
    def other_bytes(self):
        return (self.io_bytes - self.data_bytes - self.dictionary_bytes
                - self.index_bytes - self.metadata_bytes)

    def record_locations(self, columns):
        """Derive row boundaries from the original flat data page headers."""
        result = {}
        for group, group_meta in enumerate(self._groups):
            row_count = _field(group_meta, 3, int)
            if row_count == 0:
                continue
            for column in columns:
                name = column.encode("utf-8")
                leaf, _ = self._columns[name]
                chunk = self._chunk(group_meta, leaf, name, row_count)
                data = self._read_at(chunk.data_offset, chunk.end - chunk.data_offset)
                entries, pos, row = [], 0, 0
                while pos < len(data):
                    page = _page(data, pos)
                    if page.kind not in (_DATA_V1, _DATA_V2) or page.rows <= 0:
                        raise _FormatError("cannot derive row boundaries for non-data or empty page")
                    entries.append([chunk.data_offset + pos, page.size, row])
                    pos += page.size
                    row += page.rows
                if row != row_count:
                    raise _FormatError("derived row counts differ from Parquet metadata")
                self._validate_locations(chunk, row_count, entries)
                result[f"{group}:{column}"] = entries
        return result

    def load_locations(self, recorded, columns):
        """Load a trusted directory generated for this exact immutable snapshot."""
        expected = {f"{g}:{c}" for g, meta in enumerate(self._groups)
                    if _field(meta, 3, int) != 0 for c in columns}
        if not isinstance(recorded, dict) or set(recorded) != expected:
            raise _FormatError("derived directory does not cover the replay columns")
        groups = {}
        for group, group_meta in enumerate(self._groups):
            row_count = _field(group_meta, 3, int)
            if row_count == 0:
                continue
            for column in columns:
                name = column.encode("utf-8")
                leaf, _ = self._columns[name]
                chunk = self._chunk(group_meta, leaf, name, row_count)
                entries = recorded[f"{group}:{column}"]
                groups[group, name] = self._validate_locations(chunk, row_count, entries)
        self._derived_locations = groups

    def _read_at(self, offset, size, counter=None):
        fd = self._file.fileno()
        pieces = []
        while size:
            start = perf_counter()
            try:
                block = os.pread(fd, size, offset)
            finally:
                self.io_seconds += perf_counter() - start
            if not block:
                raise _FormatError("truncated Parquet read at offset {}".format(offset))
            actual = len(block)
            self.io_bytes += actual
            if counter == "index_bytes":
                self.index_bytes += actual
            elif counter == "metadata_bytes":
                self.metadata_bytes += actual
            pieces.append(block)
            size -= actual
            offset += actual
        return pieces[0] if len(pieces) == 1 else b"".join(pieces)

    def _chunk(self, group, leaf, name, row_count):
        columns = _field(group, 1, list)
        if leaf >= len(columns):
            raise _FormatError("missing Parquet column chunk")
        column = columns[leaf]
        if not isinstance(column, dict):
            raise _FormatError("invalid Parquet column chunk")
        if column.get(1) or 8 in column or 9 in column:
            raise _FormatError("external or encrypted Parquet columns are unsupported")
        meta = _field(column, 3, dict)
        if (_field(meta, 1, int) != _BYTE_ARRAY or _field(meta, 3, list) != [name]
                or _field(meta, 5, int) != row_count):
            raise _FormatError("column chunk does not match the flat Parquet schema")
        data = _field(meta, 9, int)
        dictionary = _field(meta, 11, int) if 11 in meta else None
        size = _field(meta, 7, int)
        start = min(data, dictionary) if dictionary is not None else data
        # Old files may mark the first page as absent with a zero dictionary offset.
        if dictionary == 0:
            dictionary = None
            start = data
        end = start + size
        if not 4 <= start <= data < end <= self._footer_offset:
            raise _FormatError("column chunk points outside the Parquet data region")
        if dictionary is not None and not start <= dictionary < data:
            raise _FormatError("invalid Parquet dictionary offset")
        encodings = _field(meta, 2, list)
        if not encodings or any(type(encoding) is not int for encoding in encodings):
            raise _FormatError("invalid Parquet column encodings")
        return _Chunk(start, end, data, dictionary, _field(meta, 4, int), encodings,
                      column.get(4), column.get(5))

    def _locations(self, chunk, row_count):
        offset, size = chunk.index_offset, chunk.index_size
        if (type(offset) is not int or type(size) is not int or size <= 0
                or not 4 <= offset < offset + size <= self._footer_offset
                or (offset < chunk.end and offset + size > chunk.start)):
            raise _FormatError("missing or invalid Parquet OffsetIndex range")
        index = _Compact(self._read_at(offset, size, "index_bytes"))
        entries = _field(index.read_struct(), 1, list)
        if not entries or index.pos != size:
            raise _FormatError("empty or invalid Parquet OffsetIndex")
        return self._validate_locations(
            chunk, row_count, [tuple(_field(e, k, int) for k in (1, 2, 3)) for e in entries],
        )

    @staticmethod
    def _validate_locations(chunk, row_count, entries):
        if not entries or not isinstance(entries, list):
            raise _FormatError("page directory is missing locations")
        expected_offset, previous_row = chunk.data_offset, -1
        locations, starts = [], []
        for entry in entries:
            if (not isinstance(entry, (tuple, list)) or len(entry) != 3
                    or any(type(value) is not int for value in entry)):
                raise _FormatError("invalid page directory entry")
            offset, size, row = entry
            if (offset != expected_offset or size <= 0 or offset + size > chunk.end
                    or not previous_row < row < row_count):
                raise _FormatError("inconsistent Parquet page locations")
            locations.append((offset, size))
            starts.append(row)
            expected_offset, previous_row = offset + size, row
        if starts[0] != 0 or expected_offset != chunk.end:
            raise _FormatError("Parquet OffsetIndex does not cover the column chunk")
        starts.append(row_count)
        return locations, starts

    def _count_page(self, page):
        if page.kind in (_DATA_V1, _DATA_V2):
            self.data_pages += 1
            self.data_bytes += page.size
        elif page.kind == _DICTIONARY:
            self.dictionary_pages += 1
            self.dictionary_bytes += page.size

    def _sparse(self, chunk, row_count, rows, derived=None):
        locations, starts = self._locations(chunk, row_count) if derived is None else derived
        parts, positions = [], []
        total_size = raw_size = total_rows = 0
        needs_dictionary = False
        i = 0
        while i < len(rows):
            page_id = bisect_right(starts, rows[i]) - 1
            first, end = starts[page_id], starts[page_id + 1]
            raw = self._read_at(*locations[page_id])
            page = _page(raw)
            self._count_page(page)
            if (page.kind not in (_DATA_V1, _DATA_V2) or page.size != len(raw)
                    or page.rows != end - first):
                raise _FormatError("Parquet OffsetIndex does not match data page header")
            j = bisect_left(rows, end, i + 1)
            positions.extend(total_rows + row - first for row in rows[i:j])
            parts.append(raw)
            total_size += page.size
            raw_size += page.raw_size
            total_rows += page.rows
            needs_dictionary |= page.encoding in _DICTIONARY_ENCODINGS
            i = j

        dictionary_size = 0
        if needs_dictionary:
            if chunk.dictionary_offset is None:
                raise _FormatError("missing dictionary for dictionary-encoded page")
            raw = self._read_at(chunk.dictionary_offset,
                                chunk.data_offset - chunk.dictionary_offset)
            page = _page(raw)
            self._count_page(page)
            if page.kind != _DICTIONARY or page.size != len(raw):
                raise _FormatError("Parquet dictionary is not one independently readable page")
            dictionary_size = page.size
            parts.insert(0, raw)
            total_size += page.size
            raw_size += page.raw_size
        return _Payload(parts, total_size, raw_size, total_rows, dictionary_size,
                        0 if dictionary_size else None, positions)

    def _full(self, chunk, row_count, rows):
        raw = self._read_at(chunk.start, chunk.end - chunk.start)
        pos = raw_size = total_rows = 0
        data_offset = dictionary_offset = None
        while pos < len(raw):
            page = _page(raw, pos)
            self._count_page(page)
            if page.kind in (_DATA_V1, _DATA_V2) and data_offset is None:
                data_offset = pos
            if page.kind == _DICTIONARY:
                if dictionary_offset is not None or data_offset is not None:
                    raise _FormatError("multiple or misplaced Parquet dictionaries")
                dictionary_offset = pos
            raw_size += page.raw_size
            total_rows += page.rows
            pos += page.size
        if data_offset is None or total_rows != row_count:
            raise _FormatError("Parquet page rows do not match row-group metadata")
        return _Payload([raw], len(raw), raw_size, row_count, data_offset,
                        dictionary_offset, rows)

    def _read_array(self, group: int, column: str, rows: Optional[List[int]] = None):
        """Return the decoded Arrow values and their optional sorted local row IDs."""
        if self._file.closed:
            raise ValueError("ParquetPages is closed")
        group = operator.index(group)
        if not 0 <= group < len(self._groups):
            raise IndexError("Parquet row group out of range")
        name = column.encode("utf-8")
        if name not in self._columns:
            raise KeyError("not a flat Parquet BYTE_ARRAY column: {!r}".format(column))
        leaf, repetition = self._columns[name]
        group_meta = self._groups[group]
        row_count = _field(group_meta, 3, int)
        if row_count < 0:
            raise _FormatError("negative Parquet row-group count")
        if rows is not None:
            rows = sorted({operator.index(row) for row in rows})
            if not rows:
                return pa.array([], type=pa.binary()), rows
            if rows[0] < 0 or rows[-1] >= row_count:
                raise IndexError("Parquet row is outside its row group")
        elif not row_count:
            return pa.array([], type=pa.binary()), None

        chunk = self._chunk(group_meta, leaf, name, row_count)
        if rows is not None:
            try:
                payload = self._sparse(chunk, row_count, rows, self._derived_locations.get((group, name)))
                result = self._decode(chunk, repetition, payload, rows)
            except (pa.ArrowInvalid, _FormatError):
                self.fallback_reads += 1
            else:
                self.indexed_reads += 1
                return result
        else:
            self.full_reads += 1
        return self._decode(chunk, repetition, self._full(chunk, row_count, rows), rows)

    def _decode(self, chunk, repetition, payload, rows):
        start = perf_counter()
        try:
            stream = _parquet_stream(chunk, repetition, payload)
            file = pq.ParquetFile(pa.BufferReader(stream), pre_buffer=False, **_CHECKSUM)
            try:
                values = file.read_row_group(0, use_threads=False).column(0)
                if len(values) != payload.rows:
                    raise _FormatError("PyArrow decoded an unexpected number of rows")
                if rows is None:
                    return values, None
                ids = pa.array(payload.positions, type=pa.int64())
                return values.take(ids), rows
            finally:
                file.close()
        finally:
            self.decode_seconds += perf_counter() - start

    def read_array(self, group: int, column: str, rows: Optional[List[int]] = None):
        """Return Arrow binary values in row order, with nulls preserved."""
        return self._read_array(group, column, rows)[0]

    def read(self, group: int, column: str,
             rows: Optional[List[int]] = None) -> Dict[int, Optional[bytes]]:
        """Return {row_group_local_id: bytes or None} for all or distinct requested rows."""
        values, ids = self._read_array(group, column, rows)
        return dict(enumerate(values.to_pylist())) if ids is None else dict(zip(ids, values.to_pylist()))
