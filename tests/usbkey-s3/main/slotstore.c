// The firmware library's store. See slotstore.h.
//
// Header block (4 KiB, little-endian):
//   0  magic "FMS1"          4  version (1)       6  slot saved in (not checked)   7  format
//   8  code CRC             12  raw CRC          16  data bytes 20  data CRC
//  24  KiB used             26  save order       28  bcdDevice  30  data blocks (n)
//  32  name (24, 0-ended)   56  maker (24)       80  sector bitmap (32 bytes): sparse, sector i
//                                                   stored; deflate-sfc, sector i deciphered
//  55  the rating (0-3; since 2026-12-06: the name's last byte, always 0 before, and never read
//      as the name, which is 20 characters at most)
// 112  n block numbers (u16)                   4088  deflate-sfc: the cipher key (u16)
// 4092  CRC-32 of bytes 0..4091
#include "slotstore.h"

#include <math.h>
#include <string.h>

#include "miniz.h"

#define H_MAGIC   0x31534D46u   // "FMS1"
#define H_VERSION 1u
#define H_RATING  55u
#define H_LIST    112u
#define H_KEY     (SS_BLOCK - 8u)
#define H_CRC     (SS_BLOCK - 4u)
#define H_MAXLIST ((H_KEY - H_LIST) / 2u)
#define CHUNK     0x8000u       // compression input per call (a yield between calls)
#define SFC_BASE  0x4000u       // the cipher starts here (the app area; the boot area has its own)
#ifndef SS_PROBES
#define SS_PROBES TDEFL_DEFAULT_MAX_PROBES   // deflate's match search depth
#endif

// ---------------------------------------------------------------- helpers
static uint32_t s_crc_tab[256];

uint32_t ss_crc32(const uint8_t *d, uint32_t n) {
  if (!s_crc_tab[1]) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1));
      s_crc_tab[i] = c;
    }
  }
  uint32_t c = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < n; i++) c = s_crc_tab[(c ^ d[i]) & 0xFF] ^ (c >> 8);
  return ~c;
}

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static bool bit(const uint8_t *m, uint32_t i) { return (m[i >> 3] >> (i & 7)) & 1; }
static void bit_set(uint8_t *m, uint32_t i, bool on) {
  if (on) m[i >> 3] |= (uint8_t)(1u << (i & 7));
  else m[i >> 3] &= (uint8_t)~(1u << (i & 7));
}

static void say(ss_store_t *s, const char *m) { if (s->log) s->log(s->ctx, m); }
static void yield(ss_store_t *s) { if (s->yield) s->yield(s->ctx); }

static void copy_name(char *d, const char *src) {
  size_t i = 0;
  for (; src && src[i] && i < SS_NAME_MAX; i++) d[i] = src[i];
  d[i] = 0;
}

static bool sector_blank(const uint8_t *p) {
  const uint32_t *w = (const uint32_t *)p;
  for (uint32_t i = 0; i < SS_BLOCK / 4; i++)
    if (w[i] != 0xFFFFFFFFu) return false;
  return true;
}

// ---------------------------------------------------------------- FM-1 cipher
// JieLi SFC, as felucca-bsp tools/fm1pkg.py writes it: from SFC_BASE on, each
// 32-byte block is XORed with the ENC keystream (CRC-16 0x1021 shift register,
// low byte out) seeded with key ^ (the block's offset from SFC_BASE >> 2), 16 bits
// kept. XOR: the same call ciphers and deciphers the sector at flash address addr.
static void sfc_sector(uint8_t *p, uint32_t addr, uint16_t key) {
  for (uint32_t o = 0; o < SS_BLOCK; o += 32) {
    uint32_t k = (key ^ ((addr + o - SFC_BASE) >> 2)) & 0xFFFFu;
    for (uint32_t i = 0; i < 32; i++) {
      p[o + i] ^= (uint8_t)k;
      k = ((k << 1) ^ ((k & 0x8000u) ? 0x1021u : 0u)) & 0xFFFFu;
    }
  }
}

// Bits per byte of the sector's byte histogram (0 .. 8): ciphered code is close to
// 8, plain code well below.
static float sector_entropy(const uint8_t *p) {
  uint16_t h[256];
  memset(h, 0, sizeof h);
  for (uint32_t i = 0; i < SS_BLOCK; i++) h[p[i]]++;
  float e = 0;
  for (int i = 0; i < 256; i++)
    if (h[i]) {
      float q = (float)h[i] / SS_BLOCK;
      e -= q * log2f(q);
    }
  return e;
}

// vbuf = raw with the cipher undone in every sector from SFC_BASE that then has
// clearly less entropy (map: those sectors). False: none (vbuf unused then).
static bool sfc_undo(ss_store_t *s, const uint8_t *raw, uint8_t *map) {
  bool any = false;
  memset(map, 0, SS_SECTORS / 8);
  memcpy(s->vbuf, raw, SS_RAW_SIZE);
  for (uint32_t i = SFC_BASE / SS_BLOCK; i < SS_SECTORS; i++) {
    uint8_t *p = s->vbuf + i * SS_BLOCK;
    if (sector_blank(p)) continue;
    float before = sector_entropy(p);
    sfc_sector(p, i * SS_BLOCK, s->sfc_key);
    if (sector_entropy(p) + 0.05f < before) {
      map[i >> 3] |= (uint8_t)(1u << (i & 7));
      any = true;
    } else {
      sfc_sector(p, i * SS_BLOCK, s->sfc_key);   // (back as it was)
    }
    if ((i & 31) == 31) { if (s->yield) s->yield(s->ctx); }
  }
  return any;
}

// The cipher put back in the map's sectors of img (after inflate).
static void sfc_redo(uint8_t *img, const uint8_t *map, uint16_t key) {
  for (uint32_t i = SFC_BASE / SS_BLOCK; i < SS_SECTORS; i++)
    if ((map[i >> 3] >> (i & 7)) & 1) sfc_sector(img + i * SS_BLOCK, i * SS_BLOCK, key);
}

// ---------------------------------------------------------------- headers
// Reads block blk as a header into s->hbuf and checks it. Fills *m and s->list.
static int hdr_read(ss_store_t *s, uint16_t blk, unsigned slot, ss_meta_t *m, uint32_t *nblk,
                    uint32_t *data_len, uint32_t *data_crc) {
  if (blk >= s->nblocks) return SS_E_CORRUPT;
  if (s->read(s->ctx, (uint32_t)blk * SS_BLOCK, s->hbuf, SS_BLOCK)) return SS_E_IO;
  const uint8_t *h = s->hbuf;
  (void)slot;   // (h[6], the slot it was saved in, is not checked: ss_swap moves headers to other slots)
  if (get32(h) != H_MAGIC || get16(h + 4) != H_VERSION) return SS_E_CORRUPT;
  if (ss_crc32(h, H_CRC) != get32(h + H_CRC)) return SS_E_CORRUPT;
  uint32_t n = get16(h + 30);
  if (n > H_MAXLIST || (h[7] != SS_FMT_DEFLATE && h[7] != SS_FMT_SPARSE && h[7] != SS_FMT_DEFLATE_SFC))
    return SS_E_CORRUPT;
  uint32_t len = get32(h + 16);
  if (len > (uint32_t)n * SS_BLOCK || len + SS_BLOCK <= (uint32_t)n * SS_BLOCK) return SS_E_CORRUPT;
  for (uint32_t i = 0; i < n; i++) {
    s->list[i] = (uint16_t)get16(h + H_LIST + 2 * i);
    if (s->list[i] >= s->nblocks || s->list[i] == blk) return SS_E_CORRUPT;
  }
  if (m) {
    memset(m, 0, sizeof *m);
    m->code_crc = get32(h + 8);
    m->raw_crc = get32(h + 12);
    m->kb = (uint16_t)get16(h + 24);
    m->seq = (uint16_t)get16(h + 26);
    m->ver = (uint16_t)get16(h + 28);
    memcpy(m->name, h + 32, SS_NAME_MAX);
    m->name[SS_NAME_MAX] = 0;
    memcpy(m->maker, h + 56, SS_NAME_MAX);
    m->maker[SS_NAME_MAX] = 0;
    m->rating = h[H_RATING] <= SS_RATING_MAX ? h[H_RATING] : 0;
    m->fmt = h[7];
    m->stored = (n + 1u) * SS_BLOCK;
  }
  if (nblk) *nblk = n;
  if (data_len) *data_len = len;
  if (data_crc) *data_crc = get32(h + 20);
  return SS_OK;
}

// Builds a header in s->hbuf (the list from s->list, the bitmap from map or none,
// the cipher key for SS_FMT_DEFLATE_SFC).
static void hdr_build(ss_store_t *s, unsigned slot, const ss_meta_t *m, uint8_t fmt, uint32_t n,
                      uint32_t data_len, uint32_t data_crc, const uint8_t *map, uint16_t key) {
  uint8_t *h = s->hbuf;
  memset(h, 0, SS_BLOCK);
  put32(h, H_MAGIC);
  put16(h + 4, H_VERSION);
  h[6] = (uint8_t)slot;
  h[7] = fmt;
  put32(h + 8, m->code_crc);
  put32(h + 12, m->raw_crc);
  put32(h + 16, data_len);
  put32(h + 20, data_crc);
  put16(h + 24, m->kb);
  put16(h + 26, m->seq);
  put16(h + 28, m->ver);
  put16(h + 30, n);
  strncpy((char *)h + 32, m->name, SS_NAME_MAX);
  strncpy((char *)h + 56, m->maker, SS_NAME_MAX);
  h[H_RATING] = m->rating <= SS_RATING_MAX ? m->rating : 0;
  if (map) memcpy(h + 80, map, SS_SECTORS / 8);
  for (uint32_t i = 0; i < n; i++) put16(h + H_LIST + 2 * i, s->list[i]);
  if (fmt == SS_FMT_DEFLATE_SFC) put16(h + H_KEY, key);
  put32(h + H_CRC, ss_crc32(h, H_CRC));
}

// ---------------------------------------------------------------- blocks
uint32_t ss_free_blocks(const ss_store_t *s) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < s->nblocks; i++)
    if (!bit(s->used, i) && !bit(s->resv, i)) n++;
  return n;
}

uint32_t ss_room(const ss_store_t *s) {
  uint32_t est = 0;
  for (unsigned i = 0; i < SS_NSLOTS; i++)
    if (s->hdr[i] != SS_NONE) {
      uint32_t b = (s->meta[i].stored + SS_BLOCK - 1) / SS_BLOCK;   // (header block included)
      if (b > est) est = b;
    }
  if (!est) est = SS_EST_BLOCKS;
  return ss_free_blocks(s) / est;
}

void ss_reserve(ss_store_t *s, uint32_t first, uint32_t count, bool on) {
  for (uint32_t i = first; i < first + count && i < s->nblocks; i++) bit_set(s->resv, i, on);
}

// The n lowest free blocks into out[], marked used. False: not enough.
static bool alloc(ss_store_t *s, uint16_t *out, uint32_t n) {
  uint32_t k = 0;
  for (uint32_t i = 0; i < s->nblocks && k < n; i++)
    if (!bit(s->used, i) && !bit(s->resv, i)) out[k++] = (uint16_t)i;
  if (k < n) return false;
  for (uint32_t i = 0; i < n; i++) bit_set(s->used, out[i], true);
  return true;
}

static void release(ss_store_t *s, const uint16_t *b, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) bit_set(s->used, b[i], false);
}

// Writes data (n blocks, the last one padded with 0xFF) to blocks b[], each run
// of consecutive blocks erased and written at once, then read back and compared
// (into s->vbuf). 0 = success.
static int write_blocks(ss_store_t *s, const uint16_t *b, uint32_t n, const uint8_t *data, uint32_t len) {
  uint32_t i = 0;
  while (i < n) {
    uint32_t j = i + 1;
    while (j < n && b[j] == b[j - 1] + 1) j++;
    uint32_t off = (uint32_t)b[i] * SS_BLOCK, bytes = (j - i) * SS_BLOCK;
    uint32_t src = i * SS_BLOCK, have = src < len ? len - src : 0;
    if (have > bytes) have = bytes;
    if (s->erase(s->ctx, off, bytes)) return SS_E_IO;
    if (have && s->write(s->ctx, off, data + src, have)) return SS_E_IO;
    for (uint32_t p = 0; p < bytes; p += 0x10000u) {          // read back, 64 KiB at a time
      uint32_t q = bytes - p > 0x10000u ? 0x10000u : bytes - p;
      if (s->read(s->ctx, off + p, s->vbuf, q)) return SS_E_IO;
      for (uint32_t k = 0; k < q; k++)
        if (s->vbuf[k] != (p + k < have ? data[src + p + k] : 0xFF)) return SS_E_IO;
    }
    yield(s);
    i = j;
  }
  return SS_OK;
}

static int read_blocks(ss_store_t *s, const uint16_t *b, uint32_t n, uint8_t *out) {
  uint32_t i = 0;
  while (i < n) {
    uint32_t j = i + 1;
    while (j < n && b[j] == b[j - 1] + 1) j++;
    if (s->read(s->ctx, (uint32_t)b[i] * SS_BLOCK, out + i * SS_BLOCK, (j - i) * SS_BLOCK)) return SS_E_IO;
    i = j;
  }
  return SS_OK;
}

// The header block hb (built in s->hbuf) written, read back and checked.
static int write_header(ss_store_t *s, uint16_t hb) {
  uint32_t off = (uint32_t)hb * SS_BLOCK;
  if (s->erase(s->ctx, off, SS_BLOCK) || s->write(s->ctx, off, s->hbuf, SS_BLOCK)) return SS_E_IO;
  if (s->read(s->ctx, off, s->vbuf, SS_BLOCK) || memcmp(s->vbuf, s->hbuf, SS_BLOCK)) return SS_E_IO;
  return SS_OK;
}

// Frees the blocks of the slot's header hb (read again from flash).
static void free_slot_blocks(ss_store_t *s, unsigned slot, uint16_t hb) {
  uint32_t n = 0;
  if (hdr_read(s, hb, slot, NULL, &n, NULL, NULL) == SS_OK) release(s, s->list, n);
  bit_set(s->used, hb, false);
}

// ---------------------------------------------------------------- mount
int ss_mount(ss_store_t *s) {
  if (!s->read || !s->erase || !s->write || !s->dir_get || !s->dir_set || s->nblocks > SS_MAX_BLOCKS ||
      !s->zbuf || !s->vbuf || !s->tdefl || !s->tinfl)
    return SS_E_ARG;
  memset(s->used, 0, sizeof s->used);
  memset(s->resv, 0, sizeof s->resv);
  s->stuck = false;
  // A swap a power cut stopped: done again from its journal (each step sets a
  // value, so doing one twice changes nothing).
  uint64_t j = 0;
  if (s->jrnl_get && s->jrnl_set && !s->jrnl_get(s->ctx, &j) && (j >> 63)) {
    unsigned a = (unsigned)(j & 0xFF), b = (unsigned)((j >> 8) & 0xFF);
    uint16_t ha = (uint16_t)(j >> 16), hb = (uint16_t)(j >> 32);
    if (a < SS_NSLOTS && b < SS_NSLOTS && a != b) {
      if (s->dir_set(s->ctx, a, hb) || s->dir_set(s->ctx, b, ha)) return SS_E_IO;
      say(s, "a swap stopped by a power cut: finished");
    }
    if (s->jrnl_set(s->ctx, 0)) return SS_E_IO;
  }
  for (unsigned i = 0; i < SS_NSLOTS; i++) {
    s->hdr[i] = SS_NONE;
    memset(&s->meta[i], 0, sizeof s->meta[i]);
    uint16_t hb = SS_NONE;
    if (s->dir_get(s->ctx, i, &hb) || hb == SS_NONE) continue;
    uint32_t n = 0;
    ss_meta_t m;
    if (hdr_read(s, hb, i, &m, &n, NULL, NULL) != SS_OK) {
      say(s, "slot header unreadable: the slot is shown empty");
      continue;
    }
    bool clash = bit(s->used, hb);
    for (uint32_t k = 0; k < n && !clash; k++) clash = bit(s->used, s->list[k]);
    if (clash) {
      say(s, "slot shares blocks with another one: shown empty");
      continue;
    }
    bit_set(s->used, hb, true);
    for (uint32_t k = 0; k < n; k++) bit_set(s->used, s->list[k], true);
    s->hdr[i] = hb;
    s->meta[i] = m;
  }
  return SS_OK;
}

bool ss_used(const ss_store_t *s, unsigned slot) { return slot < SS_NSLOTS && s->hdr[slot] != SS_NONE; }
const ss_meta_t *ss_meta(const ss_store_t *s, unsigned slot) { return slot < SS_NSLOTS ? &s->meta[slot] : NULL; }

// ---------------------------------------------------------------- codec
// raw -> s->zbuf (raw deflate). Returns the length, 0 on failure.
static uint32_t deflate_raw(ss_store_t *s, const uint8_t *raw) {
  tdefl_compressor *c = (tdefl_compressor *)s->tdefl;
  if (tdefl_init(c, NULL, NULL, SS_PROBES) != TDEFL_STATUS_OKAY) return 0;
  size_t inpos = 0, outpos = 0;
  for (;;) {
    size_t in_n = SS_RAW_SIZE - inpos > CHUNK ? CHUNK : SS_RAW_SIZE - inpos;
    size_t out_n = SS_ZCAP - outpos;
    tdefl_flush fl = inpos + in_n == SS_RAW_SIZE ? TDEFL_FINISH : TDEFL_NO_FLUSH;
    tdefl_status st = tdefl_compress(c, raw + inpos, &in_n, s->zbuf + outpos, &out_n, fl);
    inpos += in_n;
    outpos += out_n;
    if (st == TDEFL_STATUS_DONE) return (uint32_t)outpos;
    if (st != TDEFL_STATUS_OKAY || outpos >= SS_ZCAP) return 0;
    yield(s);
  }
}

// s->zbuf (len bytes of raw deflate) -> out (SS_RAW_SIZE). True: exactly SS_RAW_SIZE bytes came out.
static bool inflate_raw(ss_store_t *s, uint32_t len, uint8_t *out) {
  tinfl_decompressor *d = (tinfl_decompressor *)s->tinfl;
  tinfl_init(d);
  size_t in_n = len, out_n = SS_RAW_SIZE;
  tinfl_status st = tinfl_decompress(d, s->zbuf, &in_n, out, out, &out_n, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  return st == TINFL_STATUS_DONE && out_n == SS_RAW_SIZE;
}

// ---------------------------------------------------------------- save
int ss_save(ss_store_t *s, unsigned slot, const uint8_t *raw, const ss_meta_t *meta) {
  if (slot >= SS_NSLOTS || !raw || !meta) return SS_E_ARG;
  if (s->stuck) return SS_E_IO;
  ss_meta_t m = *meta;
  m.raw_crc = ss_crc32(raw, SS_RAW_SIZE);

  // The sparse form's size: the non-blank sectors.
  uint8_t map[SS_SECTORS / 8];
  uint32_t sparse = 0;
  memset(map, 0, sizeof map);
  for (uint32_t i = 0; i < SS_SECTORS; i++)
    if (!sector_blank(raw + i * SS_BLOCK)) {
      bit_set(map, i, true);
      sparse += SS_BLOCK;
    }

  // The FM-1's cipher undone where it helps (into vbuf), then deflate, kept only if
  // it is smaller and gives the image back exactly.
  uint8_t xmap[SS_SECTORS / 8];
  bool dec = s->sfc && sfc_undo(s, raw, xmap);
  uint8_t fmt = SS_FMT_SPARSE;
  uint32_t len = deflate_raw(s, dec ? s->vbuf : raw);
  if (len && len < sparse) {
    yield(s);
    bool ok = inflate_raw(s, len, s->vbuf);
    if (ok && dec) sfc_redo(s->vbuf, xmap, s->sfc_key);
    if (ok && memcmp(s->vbuf, raw, SS_RAW_SIZE) == 0) fmt = dec ? SS_FMT_DEFLATE_SFC : SS_FMT_DEFLATE;
    else say(s, "deflate check failed: stored without compression");
  }
  if (fmt == SS_FMT_SPARSE) {
    len = 0;
    for (uint32_t i = 0; i < SS_SECTORS; i++)
      if (bit(map, i)) {
        memcpy(s->zbuf + len, raw + i * SS_BLOCK, SS_BLOCK);
        len += SS_BLOCK;
      }
  }
  uint32_t n = (len + SS_BLOCK - 1) / SS_BLOCK;
  uint32_t data_crc = ss_crc32(s->zbuf, len);
  yield(s);

  // New blocks only (the slot's old ones stay until the directory moves).
  uint16_t hb;
  if (n > H_MAXLIST) return SS_E_FULL;
  if (ss_free_blocks(s) < n + 1) return SS_E_FULL;
  if (!alloc(s, &hb, 1)) return SS_E_FULL;
  if (!alloc(s, s->list, n)) {
    release(s, &hb, 1);
    return SS_E_FULL;
  }
  int e = write_blocks(s, s->list, n, s->zbuf, len);
  if (e == SS_OK) {
    hdr_build(s, slot, &m, fmt, n, len, data_crc,
              fmt == SS_FMT_SPARSE ? map : fmt == SS_FMT_DEFLATE_SFC ? xmap : NULL, s->sfc_key);
    e = write_header(s, hb);
  }
  if (e == SS_OK && s->dir_set(s->ctx, slot, hb)) e = SS_E_IO;
  if (e != SS_OK) {
    release(s, s->list, n);
    release(s, &hb, 1);
    return e;
  }
  uint16_t old = s->hdr[slot];
  s->hdr[slot] = hb;
  m.fmt = fmt;
  m.stored = (n + 1u) * SS_BLOCK;
  s->meta[slot] = m;
  if (old != SS_NONE) free_slot_blocks(s, slot, old);
  return SS_OK;
}

int ss_import(ss_store_t *s, unsigned slot, uint32_t off, uint8_t *raw, const ss_meta_t *meta) {
  if (!raw || off % SS_BLOCK || off + SS_RAW_SIZE > s->nblocks * SS_BLOCK) return SS_E_ARG;
  if (s->read(s->ctx, off, raw, SS_RAW_SIZE)) return SS_E_IO;
  return ss_save(s, slot, raw, meta);
}

// ---------------------------------------------------------------- load
int ss_load(ss_store_t *s, unsigned slot, uint8_t *raw) {
  if (slot >= SS_NSLOTS || !raw) return SS_E_ARG;
  if (s->hdr[slot] == SS_NONE) return SS_E_EMPTY;
  ss_meta_t m;
  uint32_t n, len, dcrc;
  int e = hdr_read(s, s->hdr[slot], slot, &m, &n, &len, &dcrc);
  if (e != SS_OK) return e;
  uint8_t map[SS_SECTORS / 8];
  memcpy(map, s->hbuf + 80, sizeof map);
  uint16_t key = (uint16_t)get16(s->hbuf + H_KEY);
  if (read_blocks(s, s->list, n, s->zbuf)) return SS_E_IO;
  if (ss_crc32(s->zbuf, len) != dcrc) return SS_E_CORRUPT;
  yield(s);
  if (m.fmt == SS_FMT_DEFLATE || m.fmt == SS_FMT_DEFLATE_SFC) {
    if (!inflate_raw(s, len, raw)) return SS_E_CORRUPT;
    if (m.fmt == SS_FMT_DEFLATE_SFC) sfc_redo(raw, map, key);
  } else {
    uint32_t k = 0;
    for (uint32_t i = 0; i < SS_SECTORS; i++) {
      if (bit(map, i)) {
        if (k + SS_BLOCK > len) return SS_E_CORRUPT;
        memcpy(raw + i * SS_BLOCK, s->zbuf + k, SS_BLOCK);
        k += SS_BLOCK;
      } else {
        memset(raw + i * SS_BLOCK, 0xFF, SS_BLOCK);
      }
    }
    if (k != len) return SS_E_CORRUPT;
  }
  yield(s);
  return ss_crc32(raw, SS_RAW_SIZE) == m.raw_crc ? SS_OK : SS_E_CORRUPT;
}

// ---------------------------------------------------------------- erase, details
int ss_erase(ss_store_t *s, unsigned slot) {
  if (slot >= SS_NSLOTS) return SS_E_ARG;
  if (s->stuck) return SS_E_IO;
  uint16_t old = s->hdr[slot];
  if (s->dir_set(s->ctx, slot, SS_NONE)) return SS_E_IO;
  s->hdr[slot] = SS_NONE;
  memset(&s->meta[slot], 0, sizeof s->meta[slot]);
  if (old != SS_NONE) free_slot_blocks(s, slot, old);
  return SS_OK;
}

int ss_set_meta(ss_store_t *s, unsigned slot, const ss_meta_t *meta) {
  if (slot >= SS_NSLOTS || !meta) return SS_E_ARG;
  if (s->stuck) return SS_E_IO;
  uint16_t old = s->hdr[slot];
  if (old == SS_NONE) return SS_E_EMPTY;
  ss_meta_t m;
  uint32_t n, len, dcrc;
  int e = hdr_read(s, old, slot, &m, &n, &len, &dcrc);
  if (e != SS_OK) return e;
  uint8_t map[SS_SECTORS / 8];
  memcpy(map, s->hbuf + 80, sizeof map);
  uint16_t key = (uint16_t)get16(s->hbuf + H_KEY);
  m.code_crc = meta->code_crc;
  m.kb = meta->kb;
  m.seq = meta->seq;
  m.ver = meta->ver;
  copy_name(m.name, meta->name);
  copy_name(m.maker, meta->maker);
  m.rating = meta->rating <= SS_RATING_MAX ? meta->rating : 0;
  uint16_t hb;
  if (!alloc(s, &hb, 1)) return SS_E_FULL;
  hdr_build(s, slot, &m, m.fmt, n, len, dcrc, m.fmt == SS_FMT_DEFLATE ? NULL : map, key);
  e = write_header(s, hb);
  if (e == SS_OK && s->dir_set(s->ctx, slot, hb)) e = SS_E_IO;
  if (e != SS_OK) {
    release(s, &hb, 1);
    return e;
  }
  s->hdr[slot] = hb;
  s->meta[slot] = m;
  bit_set(s->used, old, false);   // the data blocks stay: the new header lists them
  return SS_OK;
}

// ---------------------------------------------------------------- swap
int ss_swap(ss_store_t *s, unsigned a, unsigned b) {
  if (a >= SS_NSLOTS || b >= SS_NSLOTS || !s->jrnl_set) return SS_E_ARG;
  if (s->stuck) return SS_E_IO;
  uint16_t ha = s->hdr[a], hb = s->hdr[b];
  if (a == b || ha == hb) return SS_OK;          // (the same slot, or both empty)
  uint64_t j = 1ull << 63 | (uint64_t)a | (uint64_t)b << 8 | (uint64_t)ha << 16 | (uint64_t)hb << 32;
  if (s->jrnl_set(s->ctx, j)) return SS_E_IO;
  if (s->dir_set(s->ctx, a, hb) || s->dir_set(s->ctx, b, ha)) {
    // Back as it was; if even that fails, the journal finishes the swap at the next mount.
    if (s->dir_set(s->ctx, a, ha) || s->dir_set(s->ctx, b, hb) || s->jrnl_set(s->ctx, 0)) s->stuck = true;
    return SS_E_IO;
  }
  if (s->jrnl_set(s->ctx, 0)) s->stuck = true;   // (swapped; the next mount would only do it again)
  s->hdr[a] = hb;
  s->hdr[b] = ha;
  ss_meta_t t = s->meta[a];
  s->meta[a] = s->meta[b];
  s->meta[b] = t;
  return s->stuck ? SS_E_IO : SS_OK;
}
