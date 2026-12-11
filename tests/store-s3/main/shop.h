// What the launcher's STORE pages show of the catalogue (wifi-store branch): the entries in the order and the
// selection asked for, and what each one is to this chip. Portable C (no ESP-IDF): tests\store_test runs it on a PC.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "catalog.h"

enum { SHOP_POPULAR, SHOP_NEWEST, SHOP_AZ, SHOP_NSORT };
#define SHOP_ALL      0x7Fu   // no category chosen
#define SHOP_LIB      0x7Eu   // not a category: the entries the library holds (SHOP_F_LIB), the updates first
#define SHOP_NAME_MAX 20u     // a slot's name (slotstore.h SS_NAME_MAX)
#define SHOP_FILTER_MAX 20u
#define SHOP_PKG_MAX  0x180000u   // a package the chip downloads, at most (the FM-1's flash is 1 MiB)

// A row's flags (PROTOCOL.md, S_ROW)
#define SHOP_F_LIB   0x01u    // a slot holds that firmware (shop_same)
#define SHOP_F_PC    0x02u    // no file the chip can install: install it from a computer
#define SHOP_F_PRE   0x04u    // a pre-release
#define SHOP_F_MULTI 0x08u    // several files to choose from
#define SHOP_F_UPDATE 0x20u   // a slot holds another build than the catalogue's (shop_update_slot); with SHOP_F_LIB
                              // (0x10: the store's "waiting to be installed")

struct shop_slot;
// The entries of category cat (SHOP_ALL: every one; SHOP_LIB: those a slot of lib holds, nlib slots matched by
// shop_lib_match, the updates first) whose name or author holds filter (case ignored; "" or NULL: all), sorted:
// most stars first, newest first, or by name. Their indexes into c->fw go to out (c->nfw room); returns how many.
unsigned shop_view(const cat_t *c, uint16_t *out, unsigned sort, unsigned cat, const char *filter,
                   const struct shop_slot *lib, unsigned nlib);
// 1 when the chip can install file f by itself: flash.bin alone (no other file for the FM-1), within the app area
// and the download buffer.
bool shop_file_ok(const cat_file_t *f);
// The first file of entry fw the chip can install, -1 none.
int shop_first_file(const cat_t *c, unsigned fw);
// A slot's name from a catalogue's: printable ASCII only, SHOP_NAME_MAX letters at most, no space at either end.
void shop_name(char *out, const char *in);

// A slot, as the "in the library" flag sees it.
typedef struct shop_slot {
  char name[SHOP_NAME_MAX + 1];    // "": the slot is empty
  char maker[SHOP_NAME_MAX + 1];
  uint32_t crc;                    // its identity CRC (library_impl.c code_crc), 0: not known
  int match;                       // shop_lib_match: the entry it holds for sure, -1 none known
  bool by_crc;                     // match: by the CRC (a catalogue build), else by the very name
} shop_slot_t;
// Sets each slot's match: the entry with a file of that CRC; else the entry of that very name or id (letters and
// digits only, case ignored).
void shop_lib_match(const cat_t *c, shop_slot_t *lib, unsigned nlib);
// 1 when slot s holds a build of entry fw. A slot that matches an entry (shop_lib_match): that entry only. Else by
// name, letters and digits only, case ignored, and "FM-1" at either end of the slot's left out ("LOOM-8 FM-1", as
// a computer's install names it, for LOOM-8): the entry's name or id; or, with the entry's author as its maker,
// that name followed by " 2" .. " 9" (the name a second firmware of that name gets).
bool shop_same(const cat_t *c, unsigned fw, const shop_slot_t *s);
// The slot an install of entry fw updates: the first that holds another build of it (shop_same, not by the CRC),
// when no slot holds one of the catalogue's and every file of the entry has its CRC. -1: none.
int shop_update_slot(const cat_t *c, unsigned fw, const shop_slot_t *lib, unsigned nlib);
// Entry fw's row flags; lib: the slots (nlib of them), matched.
unsigned shop_flags(const cat_t *c, unsigned fw, const shop_slot_t *lib, unsigned nlib);
