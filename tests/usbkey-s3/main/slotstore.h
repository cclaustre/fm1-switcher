// The firmware library's store: each slot keeps a 1 MiB FM-1 image, compressed
// (deflate, the ESP32-S3 ROM's miniz) or, when that does not pay or does not
// check out, as its non-blank 4 KiB sectors only. Images live in 4 KiB blocks of
// one flash partition; a header block per slot lists them, with the slot's
// details. A directory (slot -> header block) is kept by the caller (NVS), and
// changing one entry is the only commit: a save writes new blocks only, then
// moves the entry, so a power cut leaves either the old slot or the new one.
//
// Portable C (no ESP-IDF): the chip supplies flash and directory callbacks, and
// tests\slotstore_test runs the same file on a PC with a simulated flash.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SS_RAW_SIZE   0x100000u   // one FM-1 flash image
#define SS_BLOCK      0x1000u
#define SS_SECTORS    (SS_RAW_SIZE / SS_BLOCK)
#define SS_NSLOTS     32u
#define SS_NAME_MAX   20u
#define SS_RATING_MAX 3u          // a slot's rating: 0 (none) to 3 stars
#define SS_NONE      0xFFFFu     // directory entry of an empty slot
#define SS_MAX_BLOCKS 4096u       // partition blocks supported (16 MiB)
#define SS_ZCAP       (SS_RAW_SIZE + 0x10000u)   // compressed buffer size needed

// SS_FMT_DEFLATE_SFC: deflate of the image with the FM-1's flash cipher undone in
// the sectors where that helps (see sfc below); the header lists those sectors.
enum { SS_FMT_DEFLATE = 1, SS_FMT_SPARSE = 2, SS_FMT_DEFLATE_SFC = 3 };
enum { SS_OK = 0, SS_E_FULL = -1, SS_E_IO = -2, SS_E_CORRUPT = -3, SS_E_EMPTY = -4, SS_E_ARG = -5 };

typedef struct {
  uint32_t code_crc;   // the identity CRC (the caller's: code area only)
  uint32_t raw_crc;    // CRC-32 of the whole 1 MiB image (set by the store)
  uint16_t kb;         // KiB used in the image
  uint16_t seq;        // save order
  uint16_t ver;        // the firmware's bcdDevice
  char name[SS_NAME_MAX + 1];
  char maker[SS_NAME_MAX + 1];
  uint8_t rating;      // the user's: 0 (none) to SS_RATING_MAX stars
  uint8_t fmt;         // set by the store
  uint32_t stored;     // bytes taken in the partition, header block included (set by the store)
} ss_meta_t;

typedef struct ss_store {
  // Flash, offsets in the partition (4 KiB aligned for erase): 0 = success.
  int (*read)(void *ctx, uint32_t off, void *buf, uint32_t n);
  int (*erase)(void *ctx, uint32_t off, uint32_t n);
  int (*write)(void *ctx, uint32_t off, const void *buf, uint32_t n);
  // Directory: the header block of each slot (SS_NONE: empty). dir_set must be
  // atomic (one NVS entry); 0 = success.
  int (*dir_get)(void *ctx, unsigned slot, uint16_t *blk);
  int (*dir_set)(void *ctx, unsigned slot, uint16_t blk);
  // Swap journal: one value, written atomically (one NVS entry), 0 = none. ss_swap
  // writes it before it changes two directory entries; ss_mount finishes a swap
  // a power cut stopped. May be NULL (no ss_swap then). 0 = success.
  int (*jrnl_get)(void *ctx, uint64_t *v);
  int (*jrnl_set)(void *ctx, uint64_t v);
  void (*yield)(void *ctx);                  // during long work (may be NULL)
  void (*log)(void *ctx, const char *msg);   // (may be NULL)
  void *ctx;
  uint32_t nblocks;                          // partition size / SS_BLOCK, <= SS_MAX_BLOCKS
  // The FM-1 ciphers its code in flash (JieLi SFC: from 0x4000 on, each 32-byte
  // block XORed with a CRC-16 keystream seeded with the chip key and the block's
  // address), so it does not compress. sfc on: ss_save undoes it, with sfc_key,
  // in every sector that then looks less random, before deflate. Off: plain deflate.
  bool sfc;
  uint16_t sfc_key;
  // Work memory, from the caller: zbuf SS_ZCAP bytes, vbuf SS_RAW_SIZE bytes,
  // tdefl sizeof(tdefl_compressor), tinfl sizeof(tinfl_decompressor).
  uint8_t *zbuf, *vbuf;
  void *tdefl, *tinfl;

  // State (ss_mount).
  uint16_t hdr[SS_NSLOTS];                   // header block per slot, SS_NONE: empty
  ss_meta_t meta[SS_NSLOTS];
  uint8_t used[SS_MAX_BLOCKS / 8];           // blocks of the store's slots
  uint8_t resv[SS_MAX_BLOCKS / 8];           // blocks the caller keeps out (older layout)
  uint8_t hbuf[SS_BLOCK];                    // a header
  uint16_t list[SS_BLOCK / 2];               // a block list
  bool stuck;                                // a swap's journal could not be cleared: no
                                             // more writes until the next ss_mount
} ss_store_t;

int ss_mount(ss_store_t *s);
bool ss_used(const ss_store_t *s, unsigned slot);
const ss_meta_t *ss_meta(const ss_store_t *s, unsigned slot);
uint32_t ss_free_blocks(const ss_store_t *s);
// The firmwares that still fit, for a count shown before any image is known (the
// store's "n free"): each counted at the size of the largest slot stored now, header
// block included, or SS_EST_BLOCKS (900 KiB and a header block) when none is. An
// estimate only, prudent: a firmware usually takes about 400 KiB here. Only ss_save
// decides, from the exact size (it needs the whole new copy free before it lets the
// old one go, a slot replaced included).
#define SS_EST_BLOCKS (900u * 1024u / SS_BLOCK + 1u)
uint32_t ss_room(const ss_store_t *s);
// Keeps blocks [first, first + count) out of the allocations (on) or gives them back.
void ss_reserve(ss_store_t *s, uint32_t first, uint32_t count, bool on);
// Stores raw (SS_RAW_SIZE bytes) in slot; meta: code_crc, kb, seq, ver, name, maker, rating.
int ss_save(ss_store_t *s, unsigned slot, const uint8_t *raw, const ss_meta_t *meta);
// The same, the image read from the partition at off (an older layout's slot)
// into raw first.
int ss_import(ss_store_t *s, unsigned slot, uint32_t off, uint8_t *raw, const ss_meta_t *meta);
// Fills raw (SS_RAW_SIZE bytes) with the slot's image, checked against its CRC.
int ss_load(ss_store_t *s, unsigned slot, uint8_t *raw);
int ss_erase(ss_store_t *s, unsigned slot);
// New details for a stored slot (name, maker, ver, seq, code_crc, rating), image unchanged.
int ss_set_meta(ss_store_t *s, unsigned slot, const ss_meta_t *meta);
// Slots a and b trade places (either may be empty). A power cut leaves them
// swapped or not, never both pointing at the same image.
int ss_swap(ss_store_t *s, unsigned a, unsigned b);
uint32_t ss_crc32(const uint8_t *d, uint32_t n);
