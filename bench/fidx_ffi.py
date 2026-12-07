"""Arrow binary buffers in, row IDs out. Only the benchmark uses Python."""

import ctypes as c
import os

import pyarrow as pa

MIN_ROWS = 1024
OK, UNAVAILABLE = 0, 1
EQ, PREFIX = 1, 2
HASHES = {"fnv-mix": 1, "xxh64": 2, "xxh3": 3}
P, U, Z = c.c_void_p, c.c_uint32, c.c_size_t


class Rows(c.Structure):
    _fields_ = [("rows", c.POINTER(U)), ("count", U)]


class Term(c.Structure):
    _fields_ = [("index", P), ("predicate", c.c_int), ("key", c.c_char_p), ("key_size", Z)]


class GroupStats(c.Structure):
    _fields_ = [(name, U) for name in
                ("occupied_slots", "omitted_slots", "omitted_rows", "largest_slot")]


class ReaderStats(c.Structure):
    _fields_ = [("bytes_read", c.c_uint64), ("group_reads", c.c_uint64)]


class BinaryBatch(c.Structure):
    _fields_ = [("count", U), ("offsets", P), ("offsets_size", Z), ("width", c.c_uint),
                ("data", P), ("data_size", Z), ("validity", P), ("validity_size", Z),
                ("start", U)]


def binary_batch(array):
    if pa.types.is_string(array.type) or pa.types.is_binary(array.type):
        width = 4
    elif pa.types.is_large_string(array.type) or pa.types.is_large_binary(array.type):
        width = 8
    else:
        raise ValueError(f"not a flat Arrow string/binary array: {array.type}")
    validity, offsets, data = array.buffers()
    return BinaryBatch(len(array), offsets.address, offsets.size, width,
                       data.address if data else None, data.size if data else 0,
                       validity.address if validity else None,
                       validity.size if validity else 0, array.offset)


class Fidx:
    def __init__(self, path):
        lib = c.CDLL(os.fspath(path))
        signature = {
            "writer_open_hash": (c.c_int, [c.POINTER(P), c.c_char_p, c.c_char_p, c.c_char_p,
                                         c.c_char_p, c.c_int, c.c_uint64, U, c.POINTER(U)]),
            "writer_begin": (c.c_int, [P]),
            "writer_skip": (c.c_int, [P]),
            "writer_batch": (c.c_int, [P, U, P, Z, c.c_uint, P, Z, P, Z, U]),
            "writer_end": (c.c_int, [P]),
            "writer_group_stats": (GroupStats, [P]),
            "writer_commit": (c.c_int, [P]),
            "writer_close": (None, [P]),
            "reader_open": (c.c_int, [c.POINTER(P), c.c_char_p, c.c_char_p, c.c_char_p]),
            "reader_close": (None, [P]),
            "reader_set_cache_bytes": (None, [P, Z]),
            "reader_io_stats": (ReaderStats, [P]),
            "and": (c.c_int, [U, U, c.POINTER(Term), Z, c.POINTER(Rows)]),
            "rows_free": (None, [c.POINTER(Rows)]),
            "status_string": (c.c_char_p, [c.c_int]),
        }
        for name, (returns, arguments) in signature.items():
            function = getattr(lib, f"fidx_{name}")
            function.argtypes = arguments
            function.restype = returns
            setattr(self, name if name != "and" else "intersect", function)
        self.writer_use_v3 = getattr(lib, "fidx_writer_use_v3", None)
        if self.writer_use_v3:
            self.writer_use_v3.argtypes = [P]
            self.writer_use_v3.restype = c.c_int
        optional = {
            "block_open": (c.c_int, [c.POINTER(P), c.c_char_p, c.c_char_p]),
            "block_column": (c.c_int, [P, c.c_char_p, c.POINTER(P)]),
            "block_close": (None, [P]),
            "scratch_open": (c.c_int, [c.POINTER(P)]),
            "scratch_reserve": (c.c_int, [P, U, Z]),
            "scratch_close": (None, [P]),
            "and_into": (c.c_int, [U, U, c.POINTER(Term), Z, P, c.POINTER(Rows)]),
            "build_group": (c.c_int, [P, U, c.POINTER(BinaryBatch), Z, c.POINTER(P)]),
            "writer_append_group": (c.c_int, [P, P]),
            "built_group_free": (None, [P]),
            "block_commit": (c.c_int, [c.c_char_p, c.POINTER(P), Z]),
        }
        for name, (returns, arguments) in optional.items():
            function = getattr(lib, f"fidx_{name}", None)
            if function:
                function.argtypes = arguments
                function.restype = returns
            setattr(self, name, function)

    def check(self, status, operation):
        if status != OK:
            raise RuntimeError(f"{operation}: {self.status_string(status).decode()}")

    def writer(self, path, source, column, pipeline, seed, counts, hash_name, layout="v2"):
        handle = P()
        self.check(self.writer_open_hash(c.byref(handle), os.fsencode(path), source, column.encode(),
                                         pipeline.encode(), HASHES[hash_name], seed,
                                         len(counts), (U * len(counts))(*counts)),
                   f"open writer for {column}")
        if layout == "v3":
            try:
                if not self.writer_use_v3:
                    raise ValueError("this library cannot write v3")
                self.check(self.writer_use_v3(handle), "select v3")
            except Exception:
                self.writer_close(handle)
                raise
        return handle

    def reader(self, path, source, column):
        handle = P()
        self.check(self.reader_open(c.byref(handle), os.fsencode(path), source, column.encode()),
                   f"open reader for {column}")
        return handle

    def block(self, path, source):
        handle = P()
        self.check(self.block_open(c.byref(handle), os.fsencode(path), source), "open block")
        return handle

    def member(self, block, column):
        handle = P()
        self.check(self.block_column(block, column.encode(), c.byref(handle)), f"open {column}")
        return handle

    def scratch(self, stack, rows, terms):
        handle = P()
        self.check(self.scratch_open(c.byref(handle)), "create query scratch")
        stack.callback(self.scratch_close, handle)
        self.check(self.scratch_reserve(handle, rows, terms), "reserve query scratch")
        return handle

    def add_array(self, writer, array):
        b = binary_batch(array)
        self.check(self.writer_batch(writer, b.count, b.offsets, b.offsets_size, b.width,
                                     b.data, b.data_size, b.validity, b.validity_size, b.start),
                   "ingest Arrow binary array")

    def encode_group(self, writer, group, arrays):
        batches = (BinaryBatch * len(arrays))(*(binary_batch(array) for array in arrays))
        out = P()
        self.check(self.build_group(writer, group, batches, len(arrays), c.byref(out)),
                   f"build group {group}")
        return out

    def publish_block(self, path, writers):
        self.check(self.block_commit(os.fsencode(path), (P * len(writers))(*writers), len(writers)),
                   "publish block")

    def candidates(self, group, row_count, terms, scratch=None):
        if not isinstance(terms, c.Array):
            terms = (Term * len(terms))(*terms)
        out = Rows()
        status = (self.and_into(group, row_count, terms, len(terms), scratch, c.byref(out)) if scratch
                  else self.intersect(group, row_count, terms, len(terms), c.byref(out)))
        try:
            if status == UNAVAILABLE:
                return None
            self.check(status, "intersect")
            return out.rows[:out.count] if out.count else []
        finally:
            if not scratch:
                self.rows_free(c.byref(out))
