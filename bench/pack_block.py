#!/usr/bin/env python3
"""Publish one block-bound FIDX file from existing column indexes."""

import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import secrets
import shutil
import struct
import zlib

MEMBER_PREFIX = 72
MAX_COLUMNS = 1024
MAX_GROUPS = 1048576


def member_header(file):
    prefix = file.read(MEMBER_PREFIX)
    if (len(prefix) != MEMBER_PREFIX or prefix[:8] not in
            (b"FIDX\x01\0\0\0", b"FIDX\x02\0\0\0", b"FIDX\x03\0\0\0") or
            prefix[25] != prefix[4] or prefix[26:28] != b"\0\0"):
        raise ValueError("expected a supported FIDX column file")
    header_size, file_size, groups = struct.unpack_from("<IQI", prefix, 8)
    name_size, = struct.unpack_from("<I", prefix, 68)
    tiered = prefix[4] == 3

    def size_for(pipeline_size):
        base = 80 + name_size + pipeline_size
        return (base + 16 * groups + 63) & ~63 if tiered else base + 9 * groups

    if not (0 < name_size <= 4096 and groups <= MAX_GROUPS and
            size_for(1) <= header_size <= size_for(64) and
            header_size <= file_size == os.fstat(file.fileno()).st_size):
        raise ValueError("invalid column header sizing")
    header = prefix + file.read(header_size - MEMBER_PREFIX)
    if len(header) != header_size or zlib.crc32(header[:-4]) != struct.unpack_from("<I", header, header_size-4)[0]:
        raise ValueError("invalid column header CRC")
    name = header[72:72 + name_size]
    pipeline_size, = struct.unpack_from("<I", header, 72 + name_size)
    if b"\0" in name or not (0 < pipeline_size <= 64 and header_size == size_for(pipeline_size)):
        raise ValueError("invalid column name or pipeline")
    counts_at = 76 + name_size + pipeline_size
    file.seek(0)
    if tiered:
        counts = b"".join(header[at:at + 4] for at in range(counts_at, counts_at + groups * 16, 16))
    else:
        counts = header[counts_at:counts_at + groups * 4]
    return name, prefix[36:68], counts, file_size


def file_stamp(fd):
    st = os.fstat(fd)
    return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns


def pack(output: Path, inputs: list[Path], source: bytes):
    if len(source) != 32 or not 1 <= len(inputs) <= MAX_COLUMNS:
        raise ValueError("require one source SHA-256 and 1–1024 column members")
    if output.resolve() in {p.resolve() for p in inputs}:
        raise ValueError("output cannot replace an input column")
    with ExitStack() as stack:
        members = {}
        row_counts = None
        for path in inputs:
            file = stack.enter_context(path.open("rb"))
            stamp = file_stamp(file.fileno())
            name, identity, counts, size = member_header(file)
            if identity != source or (row_counts is not None and counts != row_counts):
                raise ValueError("all members must bind the same source and row-group counts")
            if name in members:
                raise ValueError("duplicate column")
            row_counts = counts
            members[name] = file, size, stamp
        header_size = 52 + sum(20 + len(name) for name in members)
        header = bytearray(struct.pack("<4sIII32s", b"FIDB", 2, header_size, len(members), source))
        offset = header_size
        for name, (_, size, _) in sorted(members.items()):
            offset = (offset + 63) & ~63
            header += struct.pack("<QQI", offset, size, len(name)) + name
            offset += size
        header += struct.pack("<I", zlib.crc32(header))
        fd = os.open(output.parent, os.O_RDONLY | os.O_DIRECTORY)
        stack.callback(os.close, fd)
        temp_name = ".fidb-" + secrets.token_hex(16)
        temp_fd = os.open(temp_name, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600, dir_fd=fd)
        with os.fdopen(temp_fd, "wb") as temp:
            renamed = False
            try:
                temp.write(header)
                for _, (file, size, stamp) in sorted(members.items()):
                    temp.write(bytes((-temp.tell()) % 64))
                    before = temp.tell()
                    shutil.copyfileobj(file, temp, 1024 * 1024)
                    if temp.tell() - before != size or file_stamp(file.fileno()) != stamp:
                        raise ValueError("column changed during packaging")
                temp.flush()
                os.fsync(temp.fileno())
                os.replace(temp_name, output.name, src_dir_fd=fd, dst_dir_fd=fd)
                renamed = True
                os.fsync(fd)
            finally:
                if not renamed:
                    os.unlink(temp_name, dir_fd=fd)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-sha256", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("columns", type=Path, nargs="+")
    args = parser.parse_args()
    try:
        pack(args.output, args.columns, bytes.fromhex(args.source_sha256))
    except (OSError, ValueError) as exc:
        parser.exit(2, f"pack failed: {exc}\n")
