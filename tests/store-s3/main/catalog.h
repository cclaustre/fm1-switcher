// The store's catalogue (catalog.json, format 1: fm1-switcher-catalog's README).
// Parsed in place: the strings point into the buffer, unescaped and ended there.
// Portable C (no ESP-IDF): tests\store_test runs it on a PC.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define CAT_FORMAT   1
#define CAT_MAX_CATS 16

typedef struct {
  const char *label, *file, *url, *product;   // url: NULL when the usual one (cat_url)
  uint32_t size, flash, extra;                 // extra: files the chip does not write
  uint32_t code;                               // the identity CRC its flash.bin gives a slot (0: not given)
  uint8_t sha256[32];
} cat_file_t;

typedef struct {
  const char *id, *name, *author, *repo, *license, *desc, *version, *date;
  uint32_t stars;
  uint16_t cats;            // bit i: cat_t.cat[i]
  bool pre;
  uint16_t file0, nfiles;   // cat_t.file[file0 ..]
} cat_fw_t;

typedef struct {
  const char *generated;
  const char *cat[CAT_MAX_CATS];
  unsigned ncats;
  cat_fw_t *fw;             // the caller's arrays
  cat_file_t *file;
  unsigned nfw, nfile, cap_fw, cap_file;
} cat_t;

// Parses buf (len bytes, changed in place; one byte past len must be writable).
// Returns NULL, or what is wrong. Entries past the arrays' room are left out.
const char *cat_parse(cat_t *c, char *buf, uint32_t len);
// The download URL of file f of fw (into out, max bytes).
void cat_url(const cat_fw_t *fw, const cat_file_t *f, char *out, unsigned max);
// The firmware with this id, or NULL.
const cat_fw_t *cat_find(const cat_t *c, const char *id);
