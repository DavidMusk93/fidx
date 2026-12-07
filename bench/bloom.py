"""Parquet-compatible split-block Bloom bitsets and offline row-group persistence."""

import argparse
import ctypes
from ctypes.util import find_library
from pathlib import Path
import struct
from typing import BinaryIO, Callable


FILTER_COLUMNS = ("domain", "url_uri")
DEFAULT_FPR = 0.01
_SALT = (
    0x47B6137B, 0x44974D91, 0x8824AD5B, 0xA2B7289D,
    0x705495C7, 0x2DF1424B, 0x9EFC4947, 0x5C6BFB31,
)
_U32 = 0xFFFFFFFF
_BLOCK = struct.Struct("<8I")
_BLOCK_BITS = 8 * _BLOCK.size
_MAX_BYTES = 128 * 1024 * 1024
# Rounded up from parquet-format/BloomFilter.md's empirical sizing table.
_SIZING = ((0.10, 7), (0.01, 11), (0.001, 18), (0.0001, 28), (0.00001, 43))
_MAGIC = b"FIDXBF01"
_HEADER = struct.Struct("<8sI")
_GROUP_LENGTHS = struct.Struct("<II")


def _load_hash() -> Callable[[bytes], int]:
    try:
        from xxhash import xxh64_intdigest

        return xxh64_intdigest
    except ImportError:
        library = find_library("xxhash")
        if library is None:
            raise RuntimeError("Bloom requires libxxhash or the Python xxhash package") from None
        xxh64 = ctypes.CDLL(library).XXH64
        xxh64.argtypes = (ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint64)
        xxh64.restype = ctypes.c_uint64
        return lambda raw: xxh64(raw, len(raw), 0)


_hash = _load_hash()


def hash64(raw: bytes) -> int:
    """Parquet XXH64 with seed 0, over bytes without a length prefix."""
    return _hash(raw)


def _mask(low: int, salt: int) -> int:
    return 1 << (((low * salt) & _U32) >> 27)


def _bits_per_key(fpr: float) -> int:
    if not _SIZING[-1][0] <= fpr < 1:
        raise ValueError(f"fpr must be in [{_SIZING[-1][0]}, 1)")
    return next(bits for target, bits in _SIZING if target <= fpr)


def _validate_size(size: int) -> None:
    if not _BLOCK.size <= size <= _MAX_BYTES or size % _BLOCK.size:
        raise ValueError(f"Bloom payload size must be a multiple of 32 in [32, {_MAX_BYTES}]: {size}")


class Bloom:
    """Split-block membership filter sized for an expected distinct byte-key count."""

    __slots__ = ("_data", "_blocks")

    def __init__(self, expected_count: int, fpr: float = DEFAULT_FPR) -> None:
        if expected_count < 0:
            raise ValueError("expected_count must be nonnegative")
        bits = _bits_per_key(fpr) * expected_count
        self._blocks = max(1, (bits + _BLOCK_BITS - 1) // _BLOCK_BITS)
        size = self._blocks * _BLOCK.size
        _validate_size(size)
        self._data = bytearray(size)

    @property
    def num_bytes(self) -> int:
        return len(self._data)

    def to_bytes(self) -> bytes:
        """Return the little-endian Parquet bitset, without its Thrift header."""
        return bytes(self._data)

    @classmethod
    def from_bytes(cls, payload: bytes) -> "Bloom":
        """Restore a raw split-block bitset written by ``to_bytes``."""
        _validate_size(len(payload))
        bloom = cls.__new__(cls)
        bloom._data = bytearray(payload)
        bloom._blocks = len(payload) // _BLOCK.size
        return bloom

    def _offset(self, digest: int) -> int:
        return (((digest >> 32) * self._blocks) >> 32) * _BLOCK.size

    def add(self, raw: bytes) -> None:
        digest = hash64(raw)
        offset = self._offset(digest)
        low = digest & _U32
        words = _BLOCK.unpack_from(self._data, offset)
        _BLOCK.pack_into(
            self._data, offset, *(word | _mask(low, salt) for word, salt in zip(words, _SALT))
        )

    def may_contain(self, raw: bytes) -> bool:
        return self.may_contain_hash(hash64(raw))

    def may_contain_hash(self, digest: int) -> bool:
        """Probe a ``hash64`` value already computed once for multiple row groups."""
        low = digest & _U32
        words = _BLOCK.unpack_from(self._data, self._offset(digest))
        for word, salt in zip(words, _SALT):
            if not word & _mask(low, salt):
                return False
        return True


def _filter_for(values: set[bytes | None], fpr: float) -> Bloom:
    values.discard(None)
    bloom = Bloom(len(values), fpr)
    for raw in values:
        assert raw is not None
        bloom.add(raw)
    return bloom


def build_row_group_blooms(
    parquet: Path, output: Path, *, fpr: float = DEFAULT_FPR
) -> None:
    """Build an independent two-column sidecar from existing Parquet, offline."""
    import pyarrow as pa
    import pyarrow.parquet as pq

    parquet, output = Path(parquet), Path(output)
    if parquet.resolve() == output.resolve():
        raise ValueError("Bloom output must be different from the Parquet input")
    _bits_per_key(fpr)
    with pq.ParquetFile(parquet) as source:
        for name in FILTER_COLUMNS:
            indices = source.schema_arrow.get_all_field_indices(name)
            if len(indices) != 1 or source.schema_arrow.field(indices[0]).type not in (
                pa.string(), pa.binary(), pa.large_string(), pa.large_binary(),
            ):
                raise ValueError(f"{name}: expected one flat string or binary column")
        with output.open("wb") as out:
            out.write(_HEADER.pack(_MAGIC, source.num_row_groups))
            for group in range(source.num_row_groups):
                table = source.read_row_group(group, columns=list(FILTER_COLUMNS))
                payloads = [
                    _filter_for(set(table[name].cast(pa.binary()).to_pylist()), fpr).to_bytes()
                    for name in FILTER_COLUMNS
                ]
                out.write(_GROUP_LENGTHS.pack(*(len(payload) for payload in payloads)))
                out.writelines(payloads)


def _read_exact(source: BinaryIO, size: int) -> bytes:
    payload = source.read(size)
    if len(payload) != size:
        raise ValueError("truncated row-group Bloom sidecar")
    return payload


def load_row_group_blooms(path: Path) -> list[dict[str, Bloom]]:
    """Read filters indexed by zero-based Parquet row group, then column name."""
    groups = []
    with Path(path).open("rb") as source:
        magic, count = _HEADER.unpack(_read_exact(source, _HEADER.size))
        if magic != _MAGIC:
            raise ValueError("unrecognized row-group Bloom sidecar")
        for _ in range(count):
            domain_size, uri_size = _GROUP_LENGTHS.unpack(_read_exact(source, _GROUP_LENGTHS.size))
            filters = {}
            for name, size in zip(FILTER_COLUMNS, (domain_size, uri_size)):
                _validate_size(size)
                filters[name] = Bloom.from_bytes(_read_exact(source, size))
            groups.append(filters)
        if source.read(1):
            raise ValueError("trailing bytes in row-group Bloom sidecar")
    return groups


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--parquet", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--fpr", type=float, default=DEFAULT_FPR)
    args = parser.parse_args()
    try:
        build_row_group_blooms(args.parquet, args.output, fpr=args.fpr)
    except (ImportError, OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
