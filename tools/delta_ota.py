#!/usr/bin/env python3
"""Delta OTA tooling for the LorawanSensor delta-OTA prototype.

Generates and verifies the patch block stream defined in
include/delta_ota_layout.h (format mirror), used by the stage-1
bootloader (env:bootloader) and the app-side staging commands 0x08/0x09.

Block stream (LEB128 varints, sequential forward output):
    END  0                    terminal marker
    COPY 1 old_offset len     copy `len` bytes from app_base+old_offset
    LOG  2 len <bytes>        literal bytes

Encoder constraints (required by the bootloader's backward page-by-page
application - see src/bootloader/main.c):
    - one COPY's output never crosses a 2K page boundary
    - page(old_offset) <= page(output pos) and
      page(old_offset + len - 1) <= page(output pos)
    - len >= MIN_COPY

Subcommands:
    make     --old a.bin --new b.bin --out patch.bin [--staging staging.bin]
    apply    --old a.bin --patch patch.bin --out reconstructed.bin
    selftest [--old firmware.bin]
"""
import argparse
import os
import struct
import sys
import zlib

PAGE = 2048
MIN_COPY = 16
TAG_END, TAG_COPY, TAG_LOG = 0, 1, 2
HDR_MAGIC = 0x41544F4C
HDR_SIZE = 64
STAGING_SIZE = 24576
PAYLOAD_MAX = STAGING_SIZE - PAGE
APP_BASE = 0x08002000
STAGING_BASE = 0x08019800


def vint(n: int) -> bytes:
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def rd_vint(buf: bytes, pos: int):
    v = shift = 0
    while True:
        if pos >= len(buf):
            raise ValueError("truncated varint")
        b = buf[pos]
        pos += 1
        v |= (b & 0x7F) << shift
        if not b & 0x80:
            return v, pos
        shift += 7
        if shift > 28:
            raise ValueError("varint too long")


def page(a: int) -> int:
    # both images live at the same app base, so absolute = relative
    return a // PAGE


def encode(old: bytes, new: bytes) -> bytes:
    # index all 4-byte windows of old (last occurrences win, capped)
    index = {}
    for i in range(0, max(0, len(old) - 3)):
        index.setdefault(old[i:i + 4], [])
        if len(index[old[i:i + 4]]) < 64:
            index[old[i:i + 4]].append(i)

    out = bytearray()
    literals = bytearray()

    def flush_literals():
        if literals:
            out.extend(vint(TAG_LOG))
            out.extend(vint(len(literals)))
            out.extend(literals)
            del literals[:]

    i = 0
    n = len(new)
    while i < n:
        best_len, best_q = 0, -1
        if i + 4 <= n:
            for q in index.get(new[i:i + 4], ()):
                # backward-apply safety: source pages must stay at or below
                # the output page
                if page(q) > page(i):
                    continue
                max_len = min(n - i, (page(i) + 1) * PAGE - i)      # out within page
                max_len = min(max_len, (page(i) + 1) * PAGE - q)    # src end page <= out page
                l = 4
                while l < max_len and old[q + l] == new[i + l]:
                    l += 1
                if l > best_len:
                    best_len, best_q = l, q
        if best_len >= MIN_COPY:
            flush_literals()
            out.extend(vint(TAG_COPY))
            out.extend(vint(best_q))
            out.extend(vint(best_len))
            i += best_len
        else:
            literals.append(new[i])
            i += 1
    flush_literals()
    out.extend(vint(TAG_END))
    return bytes(out)


def check_constraints(patch: bytes):
    """Validate the backward-application safety rules on every COPY."""
    pos, out = 0, 0
    while pos < len(patch):
        tag, pos = rd_vint(patch, pos)
        if tag == TAG_END:
            return out
        if tag == TAG_LOG:
            ln, pos = rd_vint(patch, pos)
            pos += ln
            out += ln
        elif tag == TAG_COPY:
            src, pos = rd_vint(patch, pos)
            ln, pos = rd_vint(patch, pos)
            assert page(src) <= page(out), f"COPY source page above output at {out}"
            assert page(src + ln - 1) <= page(out), f"COPY src spills above at {out}"
            assert (out // PAGE) == ((out + ln - 1) // PAGE), f"COPY crosses page at {out}"
            assert ln >= MIN_COPY, "COPY below MIN_COPY"
            out += ln
        else:
            raise AssertionError(f"bad tag {tag}")
    return out


def decode(old: bytes, patch: bytes) -> bytes:
    out = bytearray()
    pos = 0
    while pos < len(patch):
        tag, pos = rd_vint(patch, pos)
        if tag == TAG_END:
            break
        if tag == TAG_LOG:
            ln, pos = rd_vint(patch, pos)
            out.extend(patch[pos:pos + ln])
            pos += ln
        elif tag == TAG_COPY:
            src, pos = rd_vint(patch, pos)
            ln, pos = rd_vint(patch, pos)
            out.extend(old[src:src + ln])
        else:
            raise ValueError(f"bad tag {tag}")
    return bytes(out)


def crc32(b: bytes) -> int:
    return zlib.crc32(b) & 0xFFFFFFFF


def build_header(patch_len, patch_crc, new_size, new_crc) -> bytes:
    hdr = struct.pack("<IHHIIII40x", HDR_MAGIC, 1, 0, patch_len,
                      patch_crc, new_size, new_crc)
    assert len(hdr) == HDR_SIZE
    return hdr


def cmd_make(args):
    old = open(args.old, "rb").read()
    new = open(args.new, "rb").read()
    patch = encode(old, new)
    total = check_constraints(patch)
    rebuilt = decode(old, patch)
    if rebuilt != new:
        sys.exit("FATAL: encoder round-trip mismatch")
    if total != len(new):
        sys.exit(f"FATAL: stream covers {total} != new size {len(new)}")
    if len(patch) > PAYLOAD_MAX:
        sys.exit(f"FATAL: patch {len(patch)} exceeds staging payload {PAYLOAD_MAX}")
    open(args.out, "wb").write(patch)
    print(f"old            : {len(old)} B")
    print(f"new            : {len(new)} B")
    print(f"patch          : {len(patch)} B ({len(patch) * 100 // max(1, len(new))}% of new)")
    print(f"new_crc        : 0x{crc32(new):08x}")
    print(f"patch_crc      : 0x{crc32(patch):08x}")
    print(f"commit 0x09    : patch_len={len(patch)} patch_crc=0x{crc32(patch):08x} "
          f"new_size={len(new)} new_crc=0x{crc32(new):08x}")
    if args.staging:
        img = build_header(len(patch), crc32(patch), len(new), crc32(new))
        img += b"\xFF" * (PAGE - HDR_SIZE)            # header owns page 0
        img += patch
        img = img + b"\xFF" * (STAGING_SIZE - len(img))
        open(args.staging, "wb").write(img)
        print(f"staging image  : {args.staging} (write at 0x{STAGING_BASE:08x})")


def cmd_apply(args):
    old = open(args.old, "rb").read()
    patch = open(args.patch, "rb").read()
    check_constraints(patch)
    new = decode(old, patch)
    open(args.out, "wb").write(new)
    print(f"rebuilt {len(new)} B, crc32=0x{crc32(new):08x}")


def cmd_selftest(args):
    path = args.old or ".pio/build/distance_v1/firmware.bin"
    if not os.path.isfile(path):
        sys.exit(f"baseline firmware not found: {path}")
    old = open(path, "rb").read()

    # synthesize a realistic successor: a few changed bytes plus a 512-byte
    # insertion that shifts everything after it (like added code)
    new = bytearray(old)
    new[0x100:0x104] = b"\x01\x02\x03\x04"
    new[0x8000:0x8010] = bytes(range(16))
    ins_at = 0x5000
    new[ins_at:ins_at] = b"\xA5" * 512
    new = bytes(new)

    patch = encode(old, new)
    total = check_constraints(patch)
    assert total == len(new), "coverage"
    rebuilt = decode(old, patch)
    assert rebuilt == new, "round-trip"
    assert len(patch) <= PAYLOAD_MAX, "fits staging"

    # simulate the bootloader: backward page reconstruction against a SINGLE
    # flash array - old content must still be readable at read time (reads
    # happen before that page is erased/programmed; the encoder's page rule
    # guarantees no read touches an already-rewritten page)
    flash = bytearray(old) + bytearray(b"\xFF" * max(0, len(new) - len(old)))
    pages = (len(new) + PAGE - 1) // PAGE
    for p in range(pages - 1, -1, -1):
        ws, we = p * PAGE, min((p + 1) * PAGE, len(new))
        buf = bytearray(b"\xFF" * (we - ws))
        pos, out = 0, 0
        while pos < len(patch):
            tag, pos = rd_vint(patch, pos)
            if tag == TAG_END:
                break
            if tag == TAG_LOG:
                ln, pos = rd_vint(patch, pos)
                a, b = max(out, ws), min(out + ln, we)
                if b > a:
                    buf[a - ws:b - ws] = patch[pos + (a - out):pos + (b - out)]
                out += ln
                pos += ln
            else:
                src, pos = rd_vint(patch, pos)
                ln, pos = rd_vint(patch, pos)
                a, b = max(out, ws), min(out + ln, we)
                if b > a:
                    # read the live flash state - fails if a rule broke
                    so = src + (a - out)
                    assert so + (b - a) <= len(old), "source beyond old image"
                    chunk = flash[so:so + (b - a)]
                    assert chunk == old[so:so + (b - a)], \
                        f"read-after-overwrite at 0x{so:x} (page rule broken)"
                    buf[a - ws:b - ws] = chunk
                out += ln
        flash[ws:ws + len(buf)] = buf
    assert bytes(flash[:len(new)]) == new, "backward page-apply simulation"

    print(f"selftest OK: old={len(old)} new={len(new)} patch={len(patch)} "
          f"({len(patch) * 100 // len(new)}% of new), backward-apply simulation matches")
    print(f"staging payload budget: {len(patch)}/{PAYLOAD_MAX} B "
          f"({PAYLOAD_MAX - len(patch)} B free)")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    m = sub.add_parser("make", help="old.bin + new.bin -> patch.bin")
    m.add_argument("--old", required=True)
    m.add_argument("--new", required=True)
    m.add_argument("--out", required=True)
    m.add_argument("--staging", help="also emit a full 24K staging image")
    m.set_defaults(func=cmd_make)

    a = sub.add_parser("apply", help="reference decoder (host-side)")
    a.add_argument("--old", required=True)
    a.add_argument("--patch", required=True)
    a.add_argument("--out", required=True)
    a.set_defaults(func=cmd_apply)

    s = sub.add_parser("selftest", help="round trip + backward-apply simulation")
    s.add_argument("--old", help="baseline .bin (default .pio/build/distance_v1/firmware.bin)")
    s.set_defaults(func=cmd_selftest)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
