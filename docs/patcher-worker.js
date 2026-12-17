/*
 * ICOM ID-52 Browser Firmware Patcher Engine (Web Worker + Node.js testable)
 *
 * 100% client-side, zero external dependencies, zero ICOM firmware bytes hosted.
 * Implements the exact inverse of the ID-52 RX600 updater:
 *   - ZIP extraction (52E127.zip -> 52E127.dat) via native DecompressionStream
 *   - Container verification (magic 33 88 66 77, trailer 38 67, per-block MD5, SHA-256)
 *   - Autokey XOR decrypt/encrypt (counter_init=0x43, prev_init=sum(ver_bytes)&0xFF)
 *   - Okumura LZSS decompress & fast Int32Array hash-chain compress (4096 ring, 0xFEE)
 *   - Pure XOR-delta patch application + strict Bootloader (0x1FE000..0x1FFFFF) guard
 *   - Full round-trip decompress & MD5 verification before producing output .dat
 */

'use strict';

const HDR_LEN = 0x5C;
const COUNTER_INIT = 0x43;
const RING_SIZE = 4096;
const RING_CURSOR = 0xFEE;

const IMAGE_VER_RANGES = [
  [0x04, 0x0C], // image1: MAIN CPU
  [0x0C, 0x14], // image2: SUB CPU
  [0x14, 0x1C], // image3: DSP
  [0x1C, 0x3C], // image4: EXTROM
];

// ============================================================================
// Pure-JS MD5 (RFC 1321) -> returns 16-byte Uint8Array
// ============================================================================
const MD5_S = new Uint8Array([
  7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
  5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
  4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
  6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
]);

const MD5_K = new Uint32Array(64);
for (let i = 0; i < 64; i++) {
  MD5_K[i] = Math.floor(Math.abs(Math.sin(i + 1)) * 0x100000000) >>> 0;
}

function md5Bytes(input) {
  const len = input.length;
  const fullBlocks = len >>> 6;
  const rem = len & 63;

  let a0 = 0x67452301;
  let b0 = 0xefcdab89;
  let c0 = 0x98badcfe;
  let d0 = 0x10325476;

  const M = new Uint32Array(16);

  function processBlock(buf, off) {
    for (let j = 0; j < 16; j++) {
      const idx = off + (j << 2);
      M[j] = (buf[idx] | (buf[idx + 1] << 8) | (buf[idx + 2] << 16) | (buf[idx + 3] << 24)) >>> 0;
    }
    let A = a0, B = b0, C = c0, D = d0;
    for (let i = 0; i < 64; i++) {
      let F, g;
      if (i < 16) {
        F = (B & C) | ((~B) & D);
        g = i;
      } else if (i < 32) {
        F = (D & B) | ((~D) & C);
        g = (5 * i + 1) & 15;
      } else if (i < 48) {
        F = B ^ C ^ D;
        g = (3 * i + 5) & 15;
      } else {
        F = C ^ (B | (~D));
        g = (7 * i) & 15;
      }
      F = (F + A + MD5_K[i] + M[g]) >>> 0;
      A = D;
      D = C;
      C = B;
      const s = MD5_S[i];
      B = (B + ((F << s) | (F >>> (32 - s)))) >>> 0;
    }
    a0 = (a0 + A) >>> 0;
    b0 = (b0 + B) >>> 0;
    c0 = (c0 + C) >>> 0;
    d0 = (d0 + D) >>> 0;
  }

  for (let blk = 0; blk < fullBlocks; blk++) {
    processBlock(input, blk << 6);
  }

  // Final 1 or 2 padded 64-byte blocks
  const tailLen = rem < 56 ? 64 : 128;
  const tail = new Uint8Array(tailLen);
  tail.set(input.subarray(fullBlocks << 6), 0);
  tail[rem] = 0x80;

  const bitLenLo = (len << 3) >>> 0;
  const bitLenHi = Math.floor(len / 0x20000000) >>> 0;
  const dv = new DataView(tail.buffer);
  dv.setUint32(tailLen - 8, bitLenLo, true);
  dv.setUint32(tailLen - 4, bitLenHi, true);

  processBlock(tail, 0);
  if (tailLen === 128) processBlock(tail, 64);

  const out = new Uint8Array(16);
  const outDv = new DataView(out.buffer);
  outDv.setUint32(0, a0, true);
  outDv.setUint32(4, b0, true);
  outDv.setUint32(8, c0, true);
  outDv.setUint32(12, d0, true);
  return out;
}

// ============================================================================
// SHA-256 -> hex string (uses Web Crypto SubtleCrypto, with pure-JS fallback)
// ============================================================================
const SHA256_K = new Uint32Array([
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
]);

function sha256FallbackHex(input) {
  const len = input.length;
  const fullBlocks = len >>> 6;
  const rem = len & 63;

  let h0 = 0x6a09e667, h1 = 0xbb67ae85, h2 = 0x3c6ef372, h3 = 0xa54ff53a;
  let h4 = 0x510e527f, h5 = 0x9b05688c, h6 = 0x1f83d9ab, h7 = 0x5be0cd19;
  const w = new Uint32Array(64);

  function block(buf, off) {
    for (let i = 0; i < 16; i++) {
      const p = off + (i << 2);
      w[i] = ((buf[p] << 24) | (buf[p + 1] << 16) | (buf[p + 2] << 8) | buf[p + 3]) >>> 0;
    }
    for (let i = 16; i < 64; i++) {
      const s0 = ((w[i - 15] >>> 7) | (w[i - 15] << 25)) ^ ((w[i - 15] >>> 18) | (w[i - 15] << 14)) ^ (w[i - 15] >>> 3);
      const s1 = ((w[i - 2] >>> 17) | (w[i - 2] << 15)) ^ ((w[i - 2] >>> 19) | (w[i - 2] << 13)) ^ (w[i - 2] >>> 10);
      w[i] = (w[i - 16] + s0 + w[i - 7] + s1) >>> 0;
    }
    let a = h0, b = h1, c = h2, d = h3, e = h4, f = h5, g = h6, h = h7;
    for (let i = 0; i < 64; i++) {
      const S1 = ((e >>> 6) | (e << 26)) ^ ((e >>> 11) | (e << 21)) ^ ((e >>> 25) | (e << 7));
      const ch = (e & f) ^ ((~e) & g);
      const t1 = (h + S1 + ch + SHA256_K[i] + w[i]) >>> 0;
      const S0 = ((a >>> 2) | (a << 30)) ^ ((a >>> 13) | (a << 19)) ^ ((a >>> 22) | (a << 10));
      const maj = (a & b) ^ (a & c) ^ (b & c);
      const t2 = (S0 + maj) >>> 0;
      h = g; g = f; f = e; e = (d + t1) >>> 0;
      d = c; c = b; b = a; a = (t1 + t2) >>> 0;
    }
    h0 = (h0 + a) >>> 0; h1 = (h1 + b) >>> 0; h2 = (h2 + c) >>> 0; h3 = (h3 + d) >>> 0;
    h4 = (h4 + e) >>> 0; h5 = (h5 + f) >>> 0; h6 = (h6 + g) >>> 0; h7 = (h7 + h) >>> 0;
  }

  for (let b = 0; b < fullBlocks; b++) block(input, b << 6);

  const tailLen = rem < 56 ? 64 : 128;
  const tail = new Uint8Array(tailLen);
  tail.set(input.subarray(fullBlocks << 6), 0);
  tail[rem] = 0x80;
  const dv = new DataView(tail.buffer);
  dv.setUint32(tailLen - 8, Math.floor(len / 0x20000000) >>> 0, false);
  dv.setUint32(tailLen - 4, (len << 3) >>> 0, false);
  block(tail, 0);
  if (tailLen === 128) block(tail, 64);

  return [h0, h1, h2, h3, h4, h5, h6, h7]
    .map((x) => x.toString(16).padStart(8, '0'))
    .join('');
}

async function sha256Hex(u8) {
  if (globalThis.crypto && globalThis.crypto.subtle) {
    const digest = await globalThis.crypto.subtle.digest('SHA-256', u8);
    return bytesToHex(new Uint8Array(digest));
  }
  return sha256FallbackHex(u8);
}

function bytesToHex(u8) {
  let s = '';
  for (let i = 0; i < u8.length; i++) {
    s += u8[i].toString(16).padStart(2, '0');
  }
  return s;
}

function bytesEqual(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (a[i] !== b[i]) return false;
  }
  return true;
}

// ============================================================================
// Stream Decompression Helpers (gzip & deflate-raw)
// ============================================================================
async function decompressStreamBytes(u8, format) {
  if (typeof DecompressionStream === 'undefined') {
    throw new Error('Browser does not support DecompressionStream. Please use Chrome/Edge 80+, Firefox 113+, or Safari 16.4+.');
  }
  const ds = new DecompressionStream(format);
  const writer = ds.writable.getWriter();
  writer.write(u8);
  writer.close();
  const reader = ds.readable.getReader();
  const chunks = [];
  let total = 0;
  while (true) {
    const { value, done } = await reader.read();
    if (done) break;
    chunks.push(value);
    total += value.byteLength;
  }
  const out = new Uint8Array(total);
  let off = 0;
  for (const c of chunks) {
    out.set(c, off);
    off += c.byteLength;
  }
  return out;
}

// ============================================================================
// Minimal ZIP Reader (extracts 52E127.dat from official 52E127.zip)
// ============================================================================
async function extractDatFromZip(zipBytes) {
  const dv = new DataView(zipBytes.buffer, zipBytes.byteOffset, zipBytes.byteLength);
  // Locate End of Central Directory (EOCD: 0x06054b50)
  const minEocd = Math.max(0, zipBytes.length - 65557);
  let eocdOff = -1;
  for (let i = zipBytes.length - 22; i >= minEocd; i--) {
    if (dv.getUint32(i, true) === 0x06054b50) {
      eocdOff = i;
      break;
    }
  }
  if (eocdOff < 0) {
    throw new Error('Invalid ZIP file: End of Central Directory not found.');
  }

  const entryCount = dv.getUint16(eocdOff + 10, true);
  let cdOff = dv.getUint32(eocdOff + 16, true);
  const decoder = new TextDecoder('utf-8');

  let bestEntry = null;
  for (let i = 0; i < entryCount; i++) {
    if (cdOff + 46 > zipBytes.length || dv.getUint32(cdOff, true) !== 0x02014b50) {
      throw new Error('Corrupt ZIP Central Directory.');
    }
    const method = dv.getUint16(cdOff + 10, true);
    const compSize = dv.getUint32(cdOff + 20, true);
    const uncompSize = dv.getUint32(cdOff + 24, true);
    const nameLen = dv.getUint16(cdOff + 28, true);
    const extraLen = dv.getUint16(cdOff + 30, true);
    const commentLen = dv.getUint16(cdOff + 32, true);
    const localHdrOff = dv.getUint32(cdOff + 42, true);
    const name = decoder.decode(zipBytes.subarray(cdOff + 46, cdOff + 46 + nameLen));
    cdOff += 46 + nameLen + extraLen + commentLen;

    const lower = name.toLowerCase();
    if (lower.endsWith('.dat')) {
      const entry = { name, method, compSize, uncompSize, localHdrOff };
      if (lower.endsWith('52e127.dat')) {
        bestEntry = entry;
        break;
      }
      if (!bestEntry) bestEntry = entry;
    }
  }

  if (!bestEntry) {
    throw new Error('No .dat firmware file found inside the uploaded ZIP archive.');
  }

  const lh = bestEntry.localHdrOff;
  if (lh + 30 > zipBytes.length || dv.getUint32(lh, true) !== 0x04034b50) {
    throw new Error('Corrupt ZIP local file header.');
  }
  const lhNameLen = dv.getUint16(lh + 26, true);
  const lhExtraLen = dv.getUint16(lh + 28, true);
  const dataStart = lh + 30 + lhNameLen + lhExtraLen;
  const compData = zipBytes.subarray(dataStart, dataStart + bestEntry.compSize);

  let datBytes;
  if (bestEntry.method === 0) {
    datBytes = compData.slice();
  } else if (bestEntry.method === 8) {
    datBytes = await decompressStreamBytes(compData, 'deflate-raw');
  } else {
    throw new Error(`Unsupported ZIP compression method: ${bestEntry.method}`);
  }

  if (datBytes.length !== bestEntry.uncompSize) {
    throw new Error(`ZIP extraction size mismatch (${datBytes.length} != ${bestEntry.uncompSize}).`);
  }
  return { datBytes, extractedName: bestEntry.name };
}

// ============================================================================
// ID-52 Container Header, Autokey XOR, and Okumura LZSS
// ============================================================================
function sumSeedFb(header, vs, ve) {
  let s = 0;
  for (let i = vs; i < ve; i++) s += header[i];
  return s & 0xFF;
}

function parseId52Header(raw) {
  if (raw.length < HDR_LEN + 2) {
    throw new Error('File is too small to be an ICOM ID-52 firmware (.dat).');
  }
  if (raw[0] !== 0x33 || raw[1] !== 0x88 || raw[2] !== 0x66 || raw[3] !== 0x77) {
    throw new Error('Invalid firmware magic header (expected 33 88 66 77).');
  }

  const dv = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
  const images = [];
  let off = HDR_LEN;
  for (let idx = 0; idx < 4; idx++) {
    const hdrOff = 0x3C + idx * 8;
    const stored = dv.getUint32(hdrOff, false);
    const decoded = dv.getUint32(hdrOff + 4, false);
    const [vs, ve] = IMAGE_VER_RANGES[idx];
    const seedFb = sumSeedFb(raw, vs, ve);
    const md5Offset = off + stored;
    if (md5Offset + 16 > raw.length - 2) {
      throw new Error(`Corrupt container: image${idx + 1} block extends past EOF.`);
    }
    images.push({
      index: idx + 1,
      hdrOff,
      fileOffset: off,
      stored,
      decoded,
      md5Offset,
      seedFb,
    });
    off = md5Offset + 16;
  }

  if (off + 2 !== raw.length || raw[off] !== 0x38 || raw[off + 1] !== 0x67) {
    throw new Error('Invalid model trailer (expected 38 67 for ICOM ID-52).');
  }

  return { images, trailerOffset: off };
}

function autokeyDecrypt(data, fb, counterInit = COUNTER_INIT) {
  const n = data.length;
  const out = new Uint8Array(n);
  let prev = fb & 0xFF;
  let cnt = counterInit & 0xFF;
  for (let k = 0; k < n; k++) {
    const p = (data[k] ^ ((prev + cnt) & 0xFF)) & 0xFF;
    out[k] = p;
    prev = p;
    cnt = (cnt + 1) & 0xFF;
  }
  return out;
}

function autokeyEncrypt(data, fb, counterInit = COUNTER_INIT) {
  const n = data.length;
  const out = new Uint8Array(n);
  let prev = fb & 0xFF;
  let cnt = counterInit & 0xFF;
  for (let k = 0; k < n; k++) {
    const p = data[k];
    out[k] = (p ^ ((prev + cnt) & 0xFF)) & 0xFF;
    prev = p;
    cnt = (cnt + 1) & 0xFF;
  }
  return out;
}

function lzssDecompress(data, expectedLen) {
  const ring = new Uint8Array(RING_SIZE);
  let cur = RING_CURSOR;
  let out = new Uint8Array(expectedLen || 4096);
  let outPos = 0;
  let i = 0;
  const n = data.length;

  function ensureCap(extra) {
    if (outPos + extra <= out.length) return;
    let nextCap = out.length * 2;
    while (nextCap < outPos + extra) nextCap *= 2;
    const next = new Uint8Array(nextCap);
    next.set(out.subarray(0, outPos), 0);
    out = next;
  }

  while (i < n) {
    const flags = data[i++];
    for (let bit = 0; bit < 8; bit++) {
      if (i >= n) break;
      if (flags & (1 << bit)) {
        const b = data[i++];
        ensureCap(1);
        out[outPos++] = b;
        ring[cur] = b;
        cur = (cur + 1) & 0xFFF;
      } else {
        if (i + 1 >= n) {
          i = n;
          break;
        }
        const lo = data[i++];
        const hi = data[i++];
        let off = lo | ((hi & 0xF0) << 4);
        const mlen = (hi & 0x0F) + 3;
        ensureCap(mlen);
        for (let k = 0; k < mlen; k++) {
          const b = ring[off & 0xFFF];
          out[outPos++] = b;
          ring[cur] = b;
          cur = (cur + 1) & 0xFFF;
          off++;
        }
      }
    }
  }
  return outPos === out.length ? out : out.subarray(0, outPos).slice();
}

/**
 * Fast typed-array Okumura LZSS compressor matching RX600 @ 0xFFEB6C13.
 * Uses 16-bit 3-byte hash head table + 4096 circular prev chain (zero GC).
 */
function lzssCompress(data, onProgress, maxChain = 16) {
  const n = data.length;
  // Worst-case size: 1 flag byte per 8 literal bytes
  const out = new Uint8Array(n + ((n >>> 3) + 64));
  let outPos = 0;

  const head = new Int32Array(65536);
  head.fill(-1);
  const prev = new Int32Array(RING_SIZE);
  prev.fill(-1);

  let pos = 0;
  let cur = RING_CURSOR;
  let nextProgressPos = 262144; // report every 256 KiB

  function insertPos(p) {
    const h = ((data[p] << 8) ^ (data[p + 1] << 4) ^ data[p + 2]) & 0xFFFF;
    prev[p & 0xFFF] = head[h];
    head[h] = p;
  }

  while (pos < n) {
    if (onProgress && pos >= nextProgressPos) {
      onProgress(pos / n);
      nextProgressPos = pos + 262144;
    }

    const flagPos = outPos++;
    let flags = 0;

    for (let bit = 0; bit < 8; bit++) {
      if (pos >= n) break;

      let bestLen = 0;
      let bestDist = 0;
      const maxLen = n - pos < 18 ? n - pos : 18;

      if (maxLen >= 3) {
        // Fast RLE check (dist = 1) for 0x00 / 0xFF padding runs
        if (pos > 0 && data[pos] === data[pos - 1]) {
          const b = data[pos];
          let rlen = 1;
          while (rlen < maxLen && data[pos + rlen] === b) rlen++;
          if (rlen >= 3) {
            bestLen = rlen;
            bestDist = 1;
          }
        }

        // Hash-chain search if not already at maxLen
        if (bestLen < maxLen) {
          const b0 = data[pos];
          const b1 = data[pos + 1];
          const b2 = data[pos + 2];
          const h = ((b0 << 8) ^ (b1 << 4) ^ b2) & 0xFFFF;
          const minCand = pos > (RING_SIZE - 1) ? pos - (RING_SIZE - 1) : 0;
          let cand = head[h];
          let steps = 0;

          while (cand >= minCand && steps < maxChain) {
            steps++;
            // Quick rejection on current bestLen byte & first 3 bytes
            if (
              data[cand] === b0 &&
              data[cand + 1] === b1 &&
              data[cand + 2] === b2 &&
              (bestLen < 3 || data[cand + bestLen] === data[pos + bestLen])
            ) {
              let l = 3;
              while (l < maxLen && data[cand + l] === data[pos + l]) l++;
              if (l > bestLen) {
                bestLen = l;
                bestDist = pos - cand;
                if (bestLen === maxLen) break;
              }
            }
            const nextCand = prev[cand & 0xFFF];
            if (nextCand >= cand) break; // safety guard against stale wrap
            cand = nextCand;
          }
        }
      }

      if (bestLen >= 3) {
        const ringOff = (cur - bestDist) & 0xFFF;
        out[outPos++] = ringOff & 0xFF;
        out[outPos++] = ((ringOff >> 4) & 0xF0) | ((bestLen - 3) & 0x0F);

        if (bestDist === 1 && bestLen === 18) {
          if (pos + 2 < n) insertPos(pos);
          if (pos + 17 < n) insertPos(pos + 15);
        } else {
          const limit = pos + bestLen < n - 2 ? pos + bestLen : n - 2;
          for (let p = pos; p < limit; p++) insertPos(p);
        }
        pos += bestLen;
        cur = (cur + bestLen) & 0xFFF;
      } else {
        flags |= (1 << bit);
        out[outPos++] = data[pos];
        if (pos + 2 < n) insertPos(pos);
        pos++;
        cur = (cur + 1) & 0xFFF;
      }
    }

    out[flagPos] = flags;
  }

  if (onProgress) onProgress(1);
  return out.subarray(0, outPos).slice();
}

// ============================================================================
// Full Firmware Patching Pipeline
// ============================================================================
async function patchFirmware({
  fileBytes,
  fileName,
  variant,
  manifest,
  fetchPatch,
  onProgress,
}) {
  const report = (pct, stepKey, detail) => {
    if (onProgress) onProgress({ pct, stepKey, detail });
  };

  const t0 = Date.now();
  let raw = fileBytes instanceof Uint8Array ? fileBytes : new Uint8Array(fileBytes);

  // Step 1: Extract .dat if user uploaded 52E127.zip
  if (raw.length >= 4 && raw[0] === 0x50 && raw[1] === 0x4B && raw[2] === 0x03 && raw[3] === 0x04) {
    report(4, 'unzip', fileName || '52E127.zip');
    const res = await extractDatFromZip(raw);
    raw = res.datBytes;
  }

  // Step 2: Verify stock 52E127.dat container & SHA-256
  report(8, 'verify_stock', `${raw.length.toLocaleString()} B`);
  if (raw.length !== manifest.baseFirmware.fileSize) {
    throw new Error(
      `Unsupported firmware size (${raw.length.toLocaleString()} B). ` +
      `Expected official ICOM ID-52 v${manifest.baseFirmware.version} (${manifest.baseFirmware.filename}, ${manifest.baseFirmware.fileSize.toLocaleString()} B).`
    );
  }

  const stockSha = await sha256Hex(raw);
  if (stockSha !== manifest.baseFirmware.sha256) {
    throw new Error(
      `SHA-256 mismatch! Please upload the unmodified official ICOM ${manifest.baseFirmware.filename} (v${manifest.baseFirmware.version}).\n` +
      `Got: ${stockSha.slice(0, 16)}...\nExpected: ${manifest.baseFirmware.sha256.slice(0, 16)}...`
    );
  }

  const parsed = parseId52Header(raw);
  for (const im of parsed.images) {
    const blk = raw.subarray(im.fileOffset, im.fileOffset + im.stored);
    const md5Stored = raw.subarray(im.md5Offset, im.md5Offset + 16);
    const md5Calc = md5Bytes(blk);
    if (!bytesEqual(md5Calc, md5Stored)) {
      throw new Error(`Stock image${im.index} MD5 checksum mismatch.`);
    }
  }

  // Step 3: Build updated 92-byte header (apply version tag changes like 3.31 -> 3.32CN)
  const newHeader = raw.slice(0, HDR_LEN);
  const decoder = new TextDecoder('ascii');
  const encoder = new TextEncoder();
  for (const hp of (variant.headerPatches || [])) {
    const curAscii = decoder.decode(newHeader.subarray(hp.offset, hp.offset + hp.length));
    if (curAscii !== hp.origAscii) {
      throw new Error(`Header version mismatch at 0x${hp.offset.toString(16)}: got "${curAscii}", expected "${hp.origAscii}".`);
    }
    const newBytes = encoder.encode(hp.newAscii);
    if (newBytes.length !== hp.length) {
      throw new Error(`Invalid header patch length at 0x${hp.offset.toString(16)}.`);
    }
    newHeader.set(newBytes, hp.offset);
  }

  // Step 4: Process images 1..4
  const finalBlocks = [];
  const finalMd5s = [];
  const finalDecodedLens = [];

  const patchedImageIndices = Object.keys(variant.imagePatches).map((k) => Number(k));
  const hasImg4Patch = patchedImageIndices.includes(4);

  for (let idx = 0; idx < 4; idx++) {
    const imgNum = idx + 1;
    const im = parsed.images[idx];
    const [vs, ve] = IMAGE_VER_RANGES[idx];
    const newSeedFb = sumSeedFb(newHeader, vs, ve);
    const patchMeta = variant.imagePatches[String(imgNum)];

    if (!patchMeta) {
      if (newSeedFb !== im.seedFb) {
        throw new Error(`Internal error: seed_fb changed on unmodified image${imgNum}.`);
      }
      // Reuse original compressed block + MD5 verbatim (0 ms!)
      finalBlocks.push(raw.subarray(im.fileOffset, im.fileOffset + im.stored));
      finalMd5s.push(raw.subarray(im.md5Offset, im.md5Offset + 16));
      finalDecodedLens.push(im.decoded);
      continue;
    }

    // Weight progress ranges nicely depending on whether 16 MiB image4 is also patched
    const pBase = imgNum === 1 ? 15 : 42;
    const pSpan = imgNum === 1 ? (hasImg4Patch ? 25 : 78) : 52;

    report(pBase, 'fetch_patch', `image${imgNum} (${(patchMeta.gzipSize / 1024).toFixed(1)} KB)`);
    const patchGz = await fetchPatch(patchMeta.file);
    const patchSha = await sha256Hex(patchGz);
    if (patchSha !== patchMeta.patchSha256) {
      throw new Error(`Patch integrity check failed for ${patchMeta.file} (SHA-256 mismatch).`);
    }

    report(pBase + Math.round(pSpan * 0.12), 'unpack_image', `image${imgNum}`);
    const stockBlk = raw.subarray(im.fileOffset, im.fileOffset + im.stored);
    const stockLzss = autokeyDecrypt(stockBlk, im.seedFb);
    const imgBuf = lzssDecompress(stockLzss, im.decoded);
    if (imgBuf.length !== im.decoded) {
      throw new Error(`Stock image${imgNum} decompress length mismatch.`);
    }

    const stockImgSha = await sha256Hex(imgBuf);
    if (stockImgSha !== manifest.baseFirmware.images[idx].sha256) {
      throw new Error(`Stock image${imgNum} SHA-256 mismatch after decompression.`);
    }

    report(pBase + Math.round(pSpan * 0.22), 'apply_patch', `image${imgNum}`);
    const delta = await decompressStreamBytes(patchGz, 'gzip');
    if (delta.length !== imgBuf.length) {
      throw new Error(`Patch size mismatch for image${imgNum} (${delta.length} != ${imgBuf.length}).`);
    }

    // Strict Bootloader safety check on image1 (0x1FE000..0x1FFFFF)
    let stockBootloader = null;
    if (imgNum === manifest.bootloaderGuard.imageIndex) {
      const blOff = manifest.bootloaderGuard.offset;
      const blLen = manifest.bootloaderGuard.length;
      for (let i = blOff; i < blOff + blLen; i++) {
        if (delta[i] !== 0) {
          throw new Error(`SECURITY ABORT: Patch attempts to modify Bootloader byte at 0x${i.toString(16)}!`);
        }
      }
      stockBootloader = imgBuf.slice(blOff, blOff + blLen);
    }

    // Apply XOR delta in place
    for (let i = 0; i < imgBuf.length; i++) {
      imgBuf[i] ^= delta[i];
    }

    // Verify Bootloader untouched & target SHA-256 exact match
    if (stockBootloader) {
      const blOff = manifest.bootloaderGuard.offset;
      const blLen = manifest.bootloaderGuard.length;
      const patchedBl = imgBuf.subarray(blOff, blOff + blLen);
      if (!bytesEqual(stockBootloader, patchedBl)) {
        throw new Error('SECURITY ABORT: Bootloader verification failed after patching!');
      }
      const blSha = await sha256Hex(patchedBl);
      if (blSha !== manifest.bootloaderGuard.sha256) {
        throw new Error('SECURITY ABORT: Bootloader SHA-256 mismatch!');
      }
    }

    const patchedSha = await sha256Hex(imgBuf);
    if (patchedSha !== patchMeta.targetSha256) {
      throw new Error(`Patched image${imgNum} SHA-256 mismatch! Aborting for safety.`);
    }

    // Compress patched image with Okumura LZSS
    report(pBase + Math.round(pSpan * 0.30), 'repack_lzss', `image${imgNum}`);
    const comp = lzssCompress(imgBuf, (frac) => {
      const pct = pBase + Math.round(pSpan * (0.30 + frac * 0.50));
      report(pct, 'repack_lzss', `image${imgNum} (${Math.round(frac * 100)}%)`);
    });

    // Round-trip self-verification of LZSS stream!
    report(pBase + Math.round(pSpan * 0.85), 'verify_roundtrip', `image${imgNum}`);
    const rtDecomp = lzssDecompress(comp, imgBuf.length);
    if (!bytesEqual(rtDecomp, imgBuf)) {
      throw new Error(`Round-trip LZSS verification failed for image${imgNum}!`);
    }

    // Autokey encrypt with NEW header seed_fb + compute raw MD5
    const enc = autokeyEncrypt(comp, newSeedFb);
    const rtDec = autokeyDecrypt(enc, newSeedFb);
    if (!bytesEqual(rtDec, comp)) {
      throw new Error(`Round-trip autokey verification failed for image${imgNum}!`);
    }

    const blkMd5 = md5Bytes(enc);
    finalBlocks.push(enc);
    finalMd5s.push(blkMd5);
    finalDecodedLens.push(imgBuf.length);
  }

  // Step 5: Assemble final .dat container & update 92-byte header size table
  report(96, 'assemble', variant.outputFilename);
  const hdrDv = new DataView(newHeader.buffer, newHeader.byteOffset, newHeader.byteLength);
  let totalLen = HDR_LEN + 2;
  for (let idx = 0; idx < 4; idx++) {
    hdrDv.setUint32(0x3C + idx * 8, finalBlocks[idx].length, false);
    hdrDv.setUint32(0x3C + idx * 8 + 4, finalDecodedLens[idx], false);
    totalLen += finalBlocks[idx].length + 16;
  }

  const out = new Uint8Array(totalLen);
  out.set(newHeader, 0);
  let cursor = HDR_LEN;
  for (let idx = 0; idx < 4; idx++) {
    out.set(finalBlocks[idx], cursor);
    cursor += finalBlocks[idx].length;
    out.set(finalMd5s[idx], cursor);
    cursor += 16;
  }
  out[cursor++] = 0x38;
  out[cursor++] = 0x67;

  // Step 6: Final container sanity & MD5 re-check
  const finalParsed = parseId52Header(out);
  for (const im of finalParsed.images) {
    const blk = out.subarray(im.fileOffset, im.fileOffset + im.stored);
    const md5Stored = out.subarray(im.md5Offset, im.md5Offset + 16);
    if (!bytesEqual(md5Bytes(blk), md5Stored)) {
      throw new Error(`Final container MD5 verification failed for image${im.index}.`);
    }
  }

  const outputSha256 = await sha256Hex(out);
  const elapsedMs = Date.now() - t0;
  report(100, 'done', `${(elapsedMs / 1000).toFixed(2)}s`);

  return {
    outputBytes: out,
    outputFilename: variant.outputFilename,
    outputSha256,
    elapsedMs,
    bootloaderVerified: true,
    imageSizes: finalParsed.images.map((im) => ({
      index: im.index,
      stored: im.stored,
      decoded: im.decoded,
    })),
  };
}

// ============================================================================
// Web Worker Message Handler (Browser)
// ============================================================================
if (typeof self !== 'undefined' && typeof self.postMessage === 'function' && typeof window === 'undefined') {
  self.onmessage = async (ev) => {
    const msg = ev.data;
    if (!msg || msg.type !== 'patch') return;
    try {
      const result = await patchFirmware({
        fileBytes: new Uint8Array(msg.fileBuffer),
        fileName: msg.fileName,
        variant: msg.variant,
        manifest: msg.manifest,
        fetchPatch: async (relUrl) => {
          const url = new URL(relUrl, msg.baseUrl).href;
          const resp = await fetch(url, { cache: 'no-cache' });
          if (!resp.ok) {
            throw new Error(`Failed to fetch patch ${relUrl} (HTTP ${resp.status}).`);
          }
          return new Uint8Array(await resp.arrayBuffer());
        },
        onProgress: (prog) => {
          self.postMessage({ type: 'progress', ...prog });
        },
      });
      const buf = result.outputBytes.buffer;
      self.postMessage(
        {
          type: 'done',
          outputBuffer: buf,
          outputFilename: result.outputFilename,
          outputSha256: result.outputSha256,
          elapsedMs: result.elapsedMs,
          bootloaderVerified: result.bootloaderVerified,
          imageSizes: result.imageSizes,
        },
        [buf]
      );
    } catch (err) {
      self.postMessage({
        type: 'error',
        message: err && err.message ? err.message : String(err),
      });
    }
  };
}

// CommonJS export for automated Node.js verification tests
if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    md5Bytes,
    sha256Hex,
    sha256FallbackHex,
    extractDatFromZip,
    parseId52Header,
    autokeyDecrypt,
    autokeyEncrypt,
    lzssDecompress,
    lzssCompress,
    patchFirmware,
  };
}
