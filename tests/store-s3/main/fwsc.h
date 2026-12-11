// FM-1 update packages (.fwsc): the checks the store's catalogue builder makes
// (fm1-switcher-catalog/build_catalog.py check_fwsc), and the slot image a
// package gives. Portable C (no ESP-IDF): tests\store_test runs it on a PC.
//
// A .fwsc is a JieLi UFW package with the firmware's USB identity mixed in: one
// marker byte after each of its first 20 0x2F-byte blocks. Inside: a header
// (ENC-ciphered), a file list (ENC, 0x50 bytes a file), and the files, among
// them flash.bin (the FM-1 flash from 0, its app area already SFC-ciphered with
// the chip key) and ota.bin (the loader a computer install runs; unused here).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define FWSC_FLASH_MAX  0x100000u   // a whole-flash image at most
#define FWSC_APP_START  0x4000u     // the slot image takes flash.bin from here...
#define FWSC_APP_LIMIT  0xFF000u    // ...up to here at most (key_mac: the unit's own, kept)
#define FWSC_PRODUCT_MAX 20u

typedef struct {
  char product[FWSC_PRODUCT_MAX + 1];   // the USB identity (FM-1_918...)
  const uint8_t *flash;                 // flash.bin, inside the unmarked copy (fwsc_check's work buffer)
  uint32_t flash_len;
  uint32_t extra;                       // other files than flash.bin and ota.bin (M-VAVE's packages)
} fwsc_info_t;

// Checks pkg (len bytes). work: len bytes, receives the package without its
// markers; info->flash points into it. Returns NULL when the chip can install it,
// else why not (a short English phrase).
const char *fwsc_check(const uint8_t *pkg, uint32_t len, uint8_t *work, uint16_t chip_key, fwsc_info_t *info);

// The slot image (1 MiB) of a checked package: img holds the FM-1's own image
// (its head, settings and key_mac stay), flash.bin replaces 0x4000 up to its end
// (at most FWSC_APP_LIMIT). The same as a computer install, which leaves the rest.
void fwsc_image(const fwsc_info_t *info, uint8_t *img);

uint16_t fwsc_crc16(const uint8_t *d, uint32_t n, uint16_t crc);
