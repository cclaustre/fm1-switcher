// PC test of the store's portable parts: catalog.c (the catalogue), shop.c (what the STORE pages show of it) and
// fwsc.c (packages and the slot image they give). run_test.ps1 builds and runs it.
//   store_test CATALOG.json [PACKAGE.fwsc ...]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "catalog.h"
#include "fwsc.h"
#include "shop.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t *load(const char *path, uint32_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc((size_t)n + 1);
  if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
  fclose(f);
  *len = (uint32_t)n;
  return b;
}

static void test_catalog(const char *path) {
  uint32_t len;
  char *buf = (char *)load(path, &len);
  CHECK(buf, "cannot read %s", path);
  if (!buf) return;
  static cat_fw_t fw[1024];
  static cat_file_t file[2048];
  cat_t c = {.fw = fw, .file = file, .cap_fw = 1024, .cap_file = 2048};
  const char *e = cat_parse(&c, buf, len);
  CHECK(!e, "parse: %s", e);
  printf("catalogue %s: %u firmwares, %u files, %u categories\n", c.generated, c.nfw, c.nfile, c.ncats);
  const cat_fw_t *f = cat_find(&c, "felucca");
  CHECK(f && !strcmp(f->name, "Felucca") && f->nfiles == 1, "felucca entry");
  if (f) {
    char url[256];
    cat_url(f, &c.file[f->file0], url, sizeof url);
    printf("  felucca %s by %s, %u stars, %s: %s\n", f->version, f->author, (unsigned)f->stars, f->license, url);
    CHECK(!strcmp(url, "https://github.com/hugelton/Felucca/releases/download/v1.8.4/felucca-1.8.4.fwsc"), "url %s", url);
  }
  const cat_fw_t *d = cat_find(&c, "fm1-dock");
  CHECK(d && d->nfiles == 5 && !c.file[d->file0].label[0], "fm1-dock variants");
  // every entry well formed
  for (unsigned i = 0; i < c.nfw; i++) {
    CHECK(c.fw[i].nfiles >= 1 && c.fw[i].file0 + c.fw[i].nfiles <= c.nfile, "entry %u files", i);
    for (unsigned k = 0; k < c.fw[i].nfiles; k++) {
      const cat_file_t *x = &c.file[c.fw[i].file0 + k];
      CHECK(x->size > 0 && x->flash >= 0x4020 && x->flash <= FWSC_FLASH_MAX, "%s file %u sizes", c.fw[i].id, k);
    }
  }
  // the arrays' room: entries past it are left out, the rest still reads
  char *again = (char *)load(path, &len);
  cat_t small = {.fw = fw, .file = file, .cap_fw = 10, .cap_file = 12};
  e = cat_parse(&small, again, len);
  CHECK(!e && small.nfw <= 10 && small.nfile <= 12, "small arrays: %s, %u, %u", e ? e : "ok", small.nfw, small.nfile);
  // damaged text is refused, not misread
  const char *bad[] = {"", "{", "{\"format\":2,\"fw\":[]}", "{\"format\":1}", "{\"format\":1,\"fw\":[{\"id\":\"x\"}]}",
                       "{\"format\":1,\"fw\":[{\"id\":\"x\",\"name\":\"X\",\"repo\":\"a/b\",\"version\":\"v1\",\"files\":[{\"file\":\"a.fwsc\",\"size\":1,\"sha256\":\"00\"}]}]}"};
  for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    char t[512];
    snprintf(t, sizeof t, "%s", bad[i]);
    cat_t b = {.fw = fw, .file = file, .cap_fw = 4, .cap_file = 4};
    CHECK(cat_parse(&b, t, (uint32_t)strlen(t)) != NULL, "bad text %u accepted", i);
  }
  free(buf);
  free(again);
}

static int lower(int ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; }
static int ci_cmp(const char *a, const char *b) {
  for (;; a++, b++) {
    int x = lower((unsigned char)*a), y = lower((unsigned char)*b);
    if (x != y || !x) return x - y;
  }
}
static int ci_holds(const char *s, const char *f) {
  size_t n = strlen(f);
  for (; *s; s++) {
    size_t i = 0;
    while (i < n && s[i] && lower((unsigned char)s[i]) == lower((unsigned char)f[i])) i++;
    if (i == n) return 1;
  }
  return !n;
}

// shop.c: what the STORE pages show, on the real catalogue
static void test_shop(const char *path) {
  uint32_t len;
  char *buf = (char *)load(path, &len);
  if (!buf) return;
  static cat_fw_t fw[1024];
  static cat_file_t file[2048];
  static uint16_t v[1024];
  cat_t c = {.fw = fw, .file = file, .cap_fw = 1024, .cap_file = 2048};
  if (cat_parse(&c, buf, len)) { free(buf); return; }
  // the orders
  unsigned n = shop_view(&c, v, SHOP_POPULAR, SHOP_ALL, "", NULL, 0);
  CHECK(n == c.nfw, "all: %u of %u", n, c.nfw);
  for (unsigned i = 1; i < n; i++) {
    const cat_fw_t *a = &c.fw[v[i - 1]], *b = &c.fw[v[i]];
    CHECK(a->stars > b->stars || (a->stars == b->stars && ci_cmp(a->name, b->name) <= 0), "popular order at %u", i);
  }
  printf("shop: most stars %s (%u), then %s (%u)\n", c.fw[v[0]].name, (unsigned)c.fw[v[0]].stars, c.fw[v[1]].name,
         (unsigned)c.fw[v[1]].stars);
  n = shop_view(&c, v, SHOP_NEWEST, SHOP_ALL, NULL, NULL, 0);
  CHECK(n == c.nfw, "newest: %u", n);
  for (unsigned i = 1; i < n; i++) CHECK(strcmp(c.fw[v[i - 1]].date, c.fw[v[i]].date) >= 0, "newest order at %u", i);
  printf("shop: newest %s (%s)\n", c.fw[v[0]].name, c.fw[v[0]].date);
  n = shop_view(&c, v, SHOP_AZ, SHOP_ALL, "", NULL, 0);
  for (unsigned i = 1; i < n; i++) CHECK(ci_cmp(c.fw[v[i - 1]].name, c.fw[v[i]].name) <= 0, "A-Z order at %u", i);
  // every entry once
  static uint8_t seen[1024];
  memset(seen, 0, sizeof seen);
  for (unsigned i = 0; i < n; i++) seen[v[i]]++;
  for (unsigned i = 0; i < c.nfw; i++) CHECK(seen[i] == 1, "entry %u seen %u times", i, seen[i]);
  // the categories
  for (unsigned k = 0; k < c.ncats; k++) {
    unsigned want = 0;
    for (unsigned i = 0; i < c.nfw; i++) want += c.fw[i].cats >> k & 1u;
    n = shop_view(&c, v, SHOP_POPULAR, k, "", NULL, 0);
    CHECK(n == want, "category %s: %u, want %u", c.cat[k], n, want);
    for (unsigned i = 0; i < n; i++) CHECK(c.fw[v[i]].cats >> k & 1u, "category %s holds %u", c.cat[k], v[i]);
    printf("shop: %s %u\n", c.cat[k], n);
  }
  CHECK(shop_view(&c, v, SHOP_POPULAR, c.ncats, "", NULL, 0) == 0, "a category past the last");
  // the filter: name or author, case ignored
  n = shop_view(&c, v, SHOP_AZ, SHOP_ALL, "FELUCCA", NULL, 0);
  unsigned want = 0;
  for (unsigned i = 0; i < c.nfw; i++) want += ci_holds(c.fw[i].name, "felucca") || ci_holds(c.fw[i].author, "felucca");
  CHECK(n == want && n >= 1, "filter felucca: %u, want %u", n, want);
  for (unsigned i = 0; i < n; i++)
    CHECK(ci_holds(c.fw[v[i]].name, "felucca") || ci_holds(c.fw[v[i]].author, "felucca"), "filter holds %u", v[i]);
  CHECK(shop_view(&c, v, SHOP_AZ, SHOP_ALL, "zzqqxxjj", NULL, 0) == 0, "a filter matching nothing");
  // files the chip installs by itself
  unsigned ok = 0, pc = 0, multi = 0;
  for (unsigned i = 0; i < c.nfw; i++) {
    int k = shop_first_file(&c, i);
    unsigned fl = shop_flags(&c, i, NULL, 0);
    CHECK((k < 0) == !!(fl & SHOP_F_PC), "entry %u: PC flag", i);
    CHECK(!!(fl & SHOP_F_MULTI) == (c.fw[i].nfiles > 1), "entry %u: MULTI flag", i);
    CHECK(!!(fl & SHOP_F_PRE) == !!c.fw[i].pre, "entry %u: PRE flag", i);
    if (k >= 0) {
      const cat_file_t *f = &c.file[c.fw[i].file0 + k];
      CHECK(!f->extra && f->flash <= FWSC_APP_LIMIT && f->size <= SHOP_PKG_MAX, "entry %u file %d ok", i, k);
      ok++;
    } else pc++;
    multi += c.fw[i].nfiles > 1;
  }
  printf("shop: %u installable by the chip, %u need a computer, %u with several files\n", ok, pc, multi);
  // "in the library": by the identity CRC when the catalogue gives it, else by name
  unsigned ncode = 0;
  for (unsigned i = 0; i < c.nfile; i++) ncode += c.file[i].code != 0;
  printf("shop: %u of %u files with an identity CRC\n", ncode, c.nfile);
  const cat_fw_t *f = cat_find(&c, "felucca");
  const cat_fw_t *g = cat_find(&c, "sloop");
  CHECK(f && g, "felucca and sloop in the catalogue");
  if (f && g) {
    unsigned fi = (unsigned)(f - c.fw), gi = (unsigned)(g - c.fw);
    uint32_t fcode = c.file[f->file0].code, gcode = c.file[g->file0].code;
    c.file[f->file0].code = 0x11111111u;   // (as a catalogue with CRCs gives them)
    c.file[g->file0].code = 0x22222222u;
#define SLOT(n, m, k) {.name = n, .maker = m, .crc = k}
    shop_slot_t lib[] = {SLOT("", "", 0), SLOT("FELUCCA", "", 0), SLOT("Other", "", 0x33333333u)};
    shop_lib_match(&c, lib, 3);
    CHECK(!lib[0].by_crc && !lib[1].by_crc && !lib[2].by_crc, "no CRC match");
    CHECK(lib[1].match == (int)fi, "FELUCCA: felucca by its very name (%d)", lib[1].match);
    CHECK(shop_flags(&c, fi, lib, 3) & SHOP_F_LIB, "felucca by name, case ignored");
    CHECK(!(shop_flags(&c, fi, lib, 1) & SHOP_F_LIB), "felucca not in");
    CHECK(!(shop_flags(&c, gi, lib, 3) & SHOP_F_LIB), "sloop not in");
    // a computer's install: the slot named by its USB product, its CRC the catalogue's
    shop_slot_t usb[] = {SLOT("Looper X", "", 0x22222222u)};
    shop_lib_match(&c, usb, 1);
    CHECK(usb[0].match == (int)gi, "CRC match: %d", usb[0].match);
    CHECK(shop_flags(&c, gi, usb, 1) & SHOP_F_LIB, "sloop by its CRC");
    // a firmware the bsp names "Felucca" but that is another entry: that one only
    shop_slot_t bsp[] = {SLOT("Felucca", "", 0x22222222u)};
    shop_lib_match(&c, bsp, 1);
    CHECK(!(shop_flags(&c, fi, bsp, 1) & SHOP_F_LIB) && (shop_flags(&c, gi, bsp, 1) & SHOP_F_LIB), "CRC over name");
    // an older build (its CRC unknown to the catalogue): by name, punctuation ignored, or "name 2" with the maker
    char nm2[SHOP_NAME_MAX + 1], mk[SHOP_NAME_MAX + 1];
    shop_name(mk, f->author);
    snprintf(nm2, sizeof nm2, "%.17s 2", f->name);
    shop_slot_t old[] = {SLOT("", "", 0), SLOT("", "", 0x44444444u)};
    snprintf(old[0].name, sizeof old[0].name, "%s", nm2);
    snprintf(old[0].maker, sizeof old[0].maker, "%s", mk);
    shop_lib_match(&c, old, 1);
    CHECK(shop_flags(&c, fi, old, 1) & SHOP_F_LIB, "\"%s\" by %s", nm2, mk);
    snprintf(old[0].maker, sizeof old[0].maker, "%s", "Someone else");
    CHECK(!(shop_flags(&c, fi, old, 1) & SHOP_F_LIB), "\"%s\" by someone else", nm2);
    snprintf(old[1].name, sizeof old[1].name, "%s", "s-loop");
    shop_lib_match(&c, old + 1, 1);
    CHECK(shop_flags(&c, gi, old + 1, 1) & SHOP_F_LIB, "s-loop for SLOOP");
    // "FM-1" at either end of the slot's name (seen on the board: "LOOM-8 FM-1", "FRASIL FM-1", other builds)
    static const char *const FM[][2] = {{"loom-8", "LOOM-8 FM-1"}, {"frasil", "FRASIL FM-1"}, {"sloop", "FM-1 SLOOP"},
                                        {"dub-1", "DUB-1 FM1"}};
    for (unsigned k = 0; k < sizeof FM / sizeof FM[0]; k++) {
      const cat_fw_t *e = cat_find(&c, FM[k][0]);
      CHECK(e, "%s in the catalogue", FM[k][0]);
      if (!e) continue;
      shop_slot_t s1[] = {SLOT("", "", 0x55555555u)};
      snprintf(s1[0].name, sizeof s1[0].name, "%s", FM[k][1]);
      shop_lib_match(&c, s1, 1);
      CHECK(shop_flags(&c, (unsigned)(e - c.fw), s1, 1) & SHOP_F_LIB, "\"%s\" for %s", FM[k][1], e->name);
      unsigned others = 0;   // and no other entry
      for (unsigned i = 0; i < c.nfw; i++) others += i != (unsigned)(e - c.fw) && shop_same(&c, i, &s1[0]);
      CHECK(!others, "\"%s\": %u other entries", FM[k][1], others);
    }
    // a name that is one entry's as is and another's without "FM-1": the first only
    const cat_fw_t *t1 = cat_find(&c, "tonic"), *t2 = NULL;
    for (unsigned i = 0; i < c.nfw; i++)
      if (!strcmp(c.fw[i].name, "FM1 Tonic")) t2 = &c.fw[i];
    if (t1 && t2) {
      shop_slot_t tn[] = {SLOT("FM1 Tonic", "", 0x55555555u)};
      shop_lib_match(&c, tn, 1);
      CHECK(shop_same(&c, (unsigned)(t2 - c.fw), &tn[0]) && !shop_same(&c, (unsigned)(t1 - c.fw), &tn[0]),
            "\"FM1 Tonic\": that entry, not TONIC");
      snprintf(tn[0].name, sizeof tn[0].name, "%s", "TONIC");
      shop_lib_match(&c, tn, 1);
      CHECK(shop_same(&c, (unsigned)(t1 - c.fw), &tn[0]) && !shop_same(&c, (unsigned)(t2 - c.fw), &tn[0]),
            "\"TONIC\": that entry, not FM1 Tonic");
    } else printf("shop: no TONIC / FM1 Tonic pair in this catalogue\n");
    // UPDATE: another build in a slot, none of the catalogue's
    {
      shop_slot_t u[] = {SLOT("", "", 0), SLOT("Felucca FM-1", "", 0x99999999u), SLOT("Other", "", 0x77777777u)};
      shop_lib_match(&c, u, 3);
      unsigned fl = shop_flags(&c, fi, u, 3);
      CHECK((fl & SHOP_F_LIB) && (fl & SHOP_F_UPDATE) && shop_update_slot(&c, fi, u, 3) == 1, "update felucca: %#x", fl);
      u[0] = (shop_slot_t)SLOT("Felucca", "", 0x11111111u);   // and a catalogue build too: no update
      shop_lib_match(&c, u, 3);
      fl = shop_flags(&c, fi, u, 3);
      CHECK((fl & SHOP_F_LIB) && !(fl & SHOP_F_UPDATE) && shop_update_slot(&c, fi, u, 3) < 0, "felucca up to date");
      u[0] = (shop_slot_t)SLOT("", "", 0);
      uint32_t keep = c.file[f->file0].code;   // a file without its CRC: not known to be another build
      c.file[f->file0].code = 0;
      shop_lib_match(&c, u, 3);
      fl = shop_flags(&c, fi, u, 3);
      CHECK((fl & SHOP_F_LIB) && !(fl & SHOP_F_UPDATE), "no CRC, no update: %#x", fl);
      c.file[f->file0].code = keep;
      // the library view: what the slots hold, the updates first (felucca: another build; sloop: a catalogue one)
      shop_slot_t lv[] = {SLOT("Felucca FM-1", "", 0x99999999u), SLOT("x", "", 0x22222222u), SLOT("", "", 0)};
      shop_lib_match(&c, lv, 3);
      unsigned nv = shop_view(&c, v, SHOP_AZ, SHOP_LIB, "", lv, 3);
      CHECK(nv == 2 && v[0] == fi && v[1] == gi, "library view: %u (%u, %u)", nv, nv ? v[0] : 0, nv > 1 ? v[1] : 0);
      CHECK(shop_view(&c, v, SHOP_AZ, SHOP_LIB, "sloop", lv, 3) == 1 && v[0] == gi, "library view, filtered");
      CHECK(shop_view(&c, v, SHOP_AZ, SHOP_LIB, "", lv, 0) == 0, "library view, no slot");
      shop_lib_match(&c, u + 2, 1);
      CHECK(!(shop_flags(&c, gi, u + 2, 1) & (SHOP_F_LIB | SHOP_F_UPDATE)), "sloop: not in");
    }
    shop_slot_t bare[] = {SLOT("FM-1", "", 0x55555555u)};
    shop_lib_match(&c, bare, 1);
    unsigned nb = 0;
    for (unsigned i = 0; i < c.nfw; i++) nb += shop_same(&c, i, &bare[0]);
    printf("shop: a slot named \"FM-1\" holds %u entries\n", nb);
#undef SLOT
    c.file[f->file0].code = fcode;
    c.file[g->file0].code = gcode;
  }
  // slot names
  char nm[SHOP_NAME_MAX + 1];
  shop_name(nm, "  Hello\x01 World  ");
  CHECK(!strcmp(nm, "Hello World"), "name trimmed: [%s]", nm);
  shop_name(nm, "A name much longer than twenty letters");
  CHECK(!strcmp(nm, "A name much longer t"), "name cut: [%s]", nm);
  shop_name(nm, "Twenty letters here x");   // (cut after "here ": the space dropped)
  CHECK(!strcmp(nm, "Twenty letters here"), "cut at a space: [%s]", nm);
  free(buf);
}

static void test_package(const char *path) {
  uint32_t len;
  uint8_t *pkg = load(path, &len);
  CHECK(pkg, "cannot read %s", path);
  if (!pkg) return;
  uint8_t *work = malloc(len), *img = malloc(0x100000), *base = malloc(0x100000);
  fwsc_info_t in;
  const char *e = fwsc_check(pkg, len, work, 0x980F, &in);
  CHECK(!e, "%s: %s", path, e);
  printf("package %s: %s, flash.bin %#x, %u extra\n", path, in.product, (unsigned)in.flash_len, (unsigned)in.extra);
  // the slot image: the base outside the app area, flash.bin inside
  for (uint32_t i = 0; i < 0x100000; i++) base[i] = (uint8_t)(i * 7 + 3);
  memcpy(img, base, 0x100000);
  if (!e) {
    fwsc_image(&in, img);
    uint32_t end = in.flash_len < FWSC_APP_LIMIT ? in.flash_len : FWSC_APP_LIMIT;
    CHECK(!memcmp(img, base, FWSC_APP_START), "head changed");
    CHECK(!memcmp(img + FWSC_APP_START, in.flash + FWSC_APP_START, end - FWSC_APP_START), "app area");
    CHECK(!memcmp(img + end, base + end, 0x100000 - end), "above the app area changed");
  }
  // a wrong chip key, and damage at a few places, are refused
  fwsc_info_t x;
  CHECK(fwsc_check(pkg, len, work, 0x1234, &x) != NULL, "wrong key accepted");
  // (the header, the file list, inside flash.bin; other files than flash.bin and ota.bin are
  // not CRC-checked, so the end is damaged only where ota.bin ends the package)
  uint32_t at[] = {5, 0x30 * 3 + 2, 20 * 0x30 + 0x10000, in.extra ? 20 * 0x30 + 0x8000 : len - 10};
  for (unsigned i = 0; i < 4; i++) {
    pkg[at[i]] ^= 0x40;
    CHECK(fwsc_check(pkg, len, work, 0x980F, &x) != NULL, "damage at %#x accepted", (unsigned)at[i]);
    pkg[at[i]] ^= 0x40;
  }
  CHECK(fwsc_check(pkg, 500, work, 0x980F, &x) != NULL, "short package accepted");
  free(pkg);
  free(work);
  free(img);
  free(base);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    printf("store_test CATALOG.json [PACKAGE.fwsc ...]\n");
    return 2;
  }
  test_catalog(argv[1]);
  test_shop(argv[1]);
  for (int i = 2; i < argc; i++) test_package(argv[i]);
  printf(fails ? "%d FAILED\n" : "all passed\n", fails);
  return fails != 0;
}
