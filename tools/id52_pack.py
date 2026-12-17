#!/usr/bin/env python3
"""id52_pack.py - repack ICOM ID-52 firmware images into a valid 52Exxx.dat container.

Implements the exact inverse of the radio's RX600 updater:
  1. Okumura LZSS compression (4096-byte zeroed ring, cursor 0xFEE, LSB-first flags,
     match length 3..18, overlap allowed).
  2. Autokey XOR encryption (RX600 @ 0xFFE9F349):
       counter_init = 0x43
       prev_init    = sum(header_version_bytes) & 0xFF
       stored[k]    = plain[k] ^ ((prev + counter) & 0xFF)
       prev         = plain[k]
       counter      = (counter + 1) & 0xFF
  3. 16-byte raw MD5 appended immediately after each obfuscated image.
  4. 92-byte (0x5C) big-endian header updated with new (stored, decoded) lengths.
  5. 2-byte model trailer 38 67 appended at EOF.

Tip: Pass --base 52E127.dat to reuse unchanged compressed blocks (such as the
16 MiB image4.bin) verbatim for fast iteration when modifying only image1.bin.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys
import time

# Reuse verified constants & unpack helpers from sibling module
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from id52_unpack import (  # noqa: E402
    COUNTER_INIT,
    HDR_LEN,
    IMAGE_SPECS,
    MAGIC,
    MODEL_TRAILER,
    RING_CURSOR,
    RING_SIZE,
    autokey_decrypt,
    lzss_decompress,
    parse_header,
)


def autokey_encrypt(data: bytes, fb: int, counter_init: int = COUNTER_INIT) -> bytes:
    out = bytearray(len(data))
    prev = fb & 0xFF
    cnt = counter_init & 0xFF
    for k, p in enumerate(data):
        out[k] = p ^ ((prev + cnt) & 0xFF)
        prev = p
        cnt = (cnt + 1) & 0xFF
    return bytes(out)


def lzss_compress(data: bytes, max_chain: int = 16) -> bytes:
    """Fast hash-chain Okumura LZSS compressor matching RX600 @ 0xFFEB6C13.

    Maintains the exact 4096-byte ring state so every emitted back-reference
    (including overlapping RLE matches) is guaranteed 100% lossless.
    """
    n = len(data)
    out = bytearray()
    # Map 3-byte key -> list of recent input positions (trimmed to max_chain)
    heads: dict[bytes, list[int]] = {}
    pos = 0
    cur = RING_CURSOR
    mv = memoryview(data)

    # Ring position of input byte `p` is `(RING_CURSOR + p) & 0xFFF`.
    # A match at distance `d` (1 <= d <= 4095) starts at ring index `(cur - d) & 0xFFF`.
    # Note: we do not emit matches into uninitialized ring slots (pos < d),
    # which keeps encoding simple and 100% independent of ring init bytes.
    while pos < n:
        flag_pos = len(out)
        out.append(0)
        flags = 0

        for bit in range(8):
            if pos >= n:
                break

            best_len = 0
            best_dist = 0
            max_len = min(18, n - pos)

            if max_len >= 3:
                # Fast-path for long RLE runs (e.g., 0xFF flash padding or 0x00)
                if pos > 0 and data[pos] == data[pos - 1]:
                    b = data[pos]
                    rlen = 1
                    while rlen < max_len and data[pos + rlen] == b:
                        rlen += 1
                    if rlen >= 3:
                        best_len = rlen
                        best_dist = 1

                # Hash-chain search if we didn't already hit max length 18
                if best_len < max_len:
                    key = data[pos:pos + 3]
                    chain = heads.get(key)
                    if chain:
                        min_cand = pos - (RING_SIZE - 1)
                        # Search newest candidates first
                        for cand in reversed(chain):
                            if cand < min_cand:
                                break
                            # Quick rejection on byte at current best_len
                            if best_len >= 3 and data[cand + best_len] != data[pos + best_len]:
                                continue
                            # Measure exact match (allowing overlap: cand + l can reach pos)
                            l = 3
                            while l < max_len and data[cand + l] == data[pos + l]:
                                l += 1
                            if l > best_len:
                                best_len = l
                                best_dist = pos - cand
                                if best_len == max_len:
                                    break

            if best_len >= 3:
                # Emit 2-byte match token (flag bit = 0)
                ring_off = (cur - best_dist) & 0xFFF
                lo = ring_off & 0xFF
                hi = ((ring_off >> 4) & 0xF0) | ((best_len - 3) & 0x0F)
                out.append(lo)
                out.append(hi)
                # Update hash chains for skipped positions (skip redundant updates on RLE=18)
                if best_dist == 1 and best_len == 18:
                    # Just index the start and end of RLE run to stay super fast
                    for step in (0, 15):
                        p = pos + step
                        if p + 3 <= n:
                            k = data[p:p + 3]
                            c = heads.get(k)
                            if c is None:
                                heads[k] = [p]
                            else:
                                c.append(p)
                                if len(c) > max_chain:
                                    del c[:-max_chain]
                else:
                    for p in range(pos, min(pos + best_len, n - 2)):
                        k = data[p:p + 3]
                        c = heads.get(k)
                        if c is None:
                            heads[k] = [p]
                        else:
                            c.append(p)
                            if len(c) > max_chain:
                                del c[:-max_chain]
                pos += best_len
                cur = (cur + best_len) & 0xFFF
            else:
                # Emit literal byte (flag bit = 1)
                flags |= (1 << bit)
                out.append(data[pos])
                if pos + 3 <= n:
                    k = data[pos:pos + 3]
                    c = heads.get(k)
                    if c is None:
                        heads[k] = [pos]
                    else:
                        c.append(pos)
                        if len(c) > max_chain:
                            del c[:-max_chain]
                pos += 1
                cur = (cur + 1) & 0xFFF

        out[flag_pos] = flags

    return bytes(out)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Pack ICOM ID-52 firmware images into a .dat container")
    ap.add_argument("indir", help="Directory containing header.bin and image1.bin..image4.bin")
    ap.add_argument("outdat", help="Output .dat firmware file")
    ap.add_argument("--base", help="Original .dat file to reuse unchanged compressed blocks (much faster)")
    ap.add_argument("--no-verify", action="store_true", help="Skip round-trip decompression self-check")
    args = ap.parse_args(argv)

    hdr_path = os.path.join(args.indir, "header.bin")
    if not os.path.exists(hdr_path):
        sys.exit(f"ERROR: missing {hdr_path}; run id52_unpack.py first")
    header = bytearray(open(hdr_path, "rb").read())
    if len(header) != HDR_LEN or header[:4] != MAGIC:
        sys.exit(f"ERROR: invalid header.bin (len={len(header)}, magic={header[:4].hex(' ')})")

    base_bytes = None
    base_hdr = None
    if args.base:
        base_bytes = open(args.base, "rb").read()
        base_hdr = parse_header(base_bytes)

    blocks: list[tuple[bytes, bytes, int]] = []  # (raw_obf, md5, decoded_len)

    for idx, (name, role, (vs, ve)) in enumerate(IMAGE_SPECS):
        img_path = os.path.join(args.indir, name + ".bin")
        if not os.path.exists(img_path):
            sys.exit(f"ERROR: missing {img_path}")
        payload = open(img_path, "rb").read()
        fb = sum(header[vs:ve]) & 0xFF

        reused = False
        raw_obf = b""
        t0 = time.time()

        # Check if we can reuse the original compressed+obfuscated block from --base
        if base_bytes is not None and base_hdr is not None:
            bimg = base_hdr["images"][idx]
            if bimg["seed_fb"] == fb and bimg["decoded"] == len(payload):
                cand_raw = base_bytes[bimg["file_offset"]:bimg["file_offset"] + bimg["stored"]]
                cand_plain = autokey_decrypt(cand_raw, fb, COUNTER_INIT)
                cand_dec, _ = lzss_decompress(cand_plain)
                if cand_dec == payload:
                    raw_obf = cand_raw
                    reused = True

        if not reused:
            lz = lzss_compress(payload)
            raw_obf = autokey_encrypt(lz, fb, COUNTER_INIT)

        md5_digest = hashlib.md5(raw_obf).digest()

        if not args.no_verify:
            check_body = autokey_decrypt(raw_obf, fb, COUNTER_INIT)
            check_dec, used = lzss_decompress(check_body)
            if used != len(raw_obf) or check_dec != payload:
                sys.exit(f"INTERNAL ERROR: round-trip verification failed for {name}!")

        struct.pack_into(">II", header, 0x3C + idx * 8, len(raw_obf), len(payload))
        blocks.append((raw_obf, md5_digest, len(payload)))
        dt = time.time() - t0
        mode = "reused from --base" if reused else f"compressed ({len(raw_obf)/len(payload):.3f}x)"
        print(f"[{name}] {mode}  stored={len(raw_obf)}  decoded={len(payload)}  "
              f"fb=0x{fb:02x}  MD5={md5_digest.hex()}  ({dt:.2f}s)")

    out_dir = os.path.dirname(os.path.abspath(args.outdat))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    with open(args.outdat, "wb") as f:
        f.write(header)
        for raw_obf, md5_digest, _ in blocks:
            f.write(raw_obf)
            f.write(md5_digest)
        f.write(MODEL_TRAILER)

    total = os.path.getsize(args.outdat)
    print(f"\nwrote {args.outdat} ({total} bytes), SHA-256={hashlib.sha256(open(args.outdat, 'rb').read()).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
