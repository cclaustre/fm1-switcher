// FM-1 update packages (fwsc.h).
#include "fwsc.h"
#include <string.h>

uint16_t fwsc_crc16(const uint8_t *d, uint32_t n, uint16_t crc) {   // CRC-16/XMODEM (poly 0x1021)
  for (uint32_t i = 0; i < n; i++) {
    crc ^= (uint16_t)d[i] << 8;
    for (int b = 0; b < 8; b++) crc = crc & 0x8000 ? (uint16_t)(crc << 1 ^ 0x1021) : (uint16_t)(crc << 1);
  }
  return crc;
}

// JieLi ENC: XOR with a CRC-16 keystream (its own inverse); out may be in.
static void enc(const uint8_t *in, uint8_t *out, uint32_t n, uint16_t key) {
  for (uint32_t i = 0; i < n; i++) {
    out[i] = in[i] ^ (uint8_t)key;
    key = key & 0x8000 ? (uint16_t)(key << 1 ^ 0x1021) : (uint16_t)(key << 1);
  }
}

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

const char *fwsc_check(const uint8_t *pkg, uint32_t len, uint8_t *work, uint16_t chip_key, fwsc_info_t *info) {
  memset(info, 0, sizeof *info);
  if (len < 20u * 0x30u + 0x40u)
    return "too short";
  // the identity markers out: work = the UFW logical image
  uint32_t n = 0;
  bool ended = false;
  for (unsigned i = 0; i < 20; i++) {
    memcpy(work + n, pkg + i * 0x30u, 0x2F);
    n += 0x2F;
    uint8_t m = pkg[i * 0x30u + 0x2F];
    if (m == 0x7D)
      ended = true;
    else if (!ended && i < FWSC_PRODUCT_MAX)
      info->product[i] = (char)(uint8_t)(m - i - 1);
  }
  memcpy(work + n, pkg + 20u * 0x30u, len - 20u * 0x30u);
  n += len - 20u * 0x30u;
  uint8_t hdr[0x40];
  enc(work, hdr, sizeof hdr, 0xFFFF);
  if (get16(hdr) != fwsc_crc16(hdr + 2, 0x3E, 0))
    return "package header CRC";
  if (memcmp(hdr + 16, "AC791N", 6))
    return "not an AC791N package";
  uint32_t total = get32(hdr + 4), nfiles = get16(hdr + 8);
  if (nfiles < 1 || nfiles > 16 || total > n || 0x40u + 0x50u * nfiles > n)
    return "package file count or size";
  if (get16(hdr + 2) != fwsc_crc16(work + 0x40, 0x50u * nfiles, 0))
    return "package file list CRC";
  for (uint32_t f = 0; f < nfiles; f++) {
    uint8_t e[0x50];
    enc(work + 0x40 + 0x50 * f, e, sizeof e, 0xFFFF);
    uint32_t dcrc = get16(e + 4), off = get32(e + 8), size = get32(e + 12);
    char name[17];
    memcpy(name, e + 0x40, 16);
    name[16] = 0;
    if (off > n || size > n - off)
      return "a file lies outside the package";
    bool fl = !strcmp(name, "flash.bin"), ota = !strcmp(name, "ota.bin");
    // flash.bin and ota.bin carry a CRC-16 of their bytes; M-VAVE's packages give
    // the other files a value computed otherwise (the catalogue's SHA-256 covers them)
    if ((fl || ota) && fwsc_crc16(work + off, size, 0) != dcrc)
      return fl ? "flash.bin CRC" : "ota.bin CRC";
    if (!fl && !ota && size && strcmp(name, "info.log") && strcmp(name, "tail.bin"))
      info->extra++;
    if (fl) {
      info->flash = work + off;
      info->flash_len = size;
    }
  }
  if (!info->flash)
    return "no flash.bin";
  if (info->flash_len < FWSC_APP_START + 0x20u || info->flash_len > FWSC_FLASH_MAX)
    return "flash.bin size";
  // the app area's first entry (SFC block 0: ENC with the chip key itself) must check out
  uint8_t h[32];
  enc(info->flash + FWSC_APP_START, h, sizeof h, chip_key);
  if (get16(h) != fwsc_crc16(h + 2, 30, 0) || memcmp(h + 16, "app_area_head", 13))
    return "not for this chip key";
  return NULL;
}

void fwsc_image(const fwsc_info_t *info, uint8_t *img) {
  uint32_t end = info->flash_len < FWSC_APP_LIMIT ? info->flash_len : FWSC_APP_LIMIT;
  memcpy(img + FWSC_APP_START, info->flash + FWSC_APP_START, end - FWSC_APP_START);
}
