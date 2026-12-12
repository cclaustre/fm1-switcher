// PC test of main/slotstore.c with a simulated NOR flash (erase to 0xFF, writes
// only clear bits) and power cuts at every flash or directory operation.
//   run_test.ps1   (zig cc; miniz.c v1.14 from the session's download folder)
//   test.exe [FM-1 app .bin files to measure the compression on]
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../main/slotstore.h"
#include "miniz.h"

#define PART_BLOCKS 2816u                 // the chip's "slots" partition: 11 MiB
#define PART_SIZE (PART_BLOCKS * SS_BLOCK)

static uint8_t *g_flash;
static uint16_t g_dir[SS_NSLOTS];
static long g_cut = -1;                   // operations left before a power cut (-1: none)
static jmp_buf g_jb;
static int g_fail;
static long g_ops;

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static void op(void) {
  g_ops++;
  if (g_cut >= 0 && g_cut-- == 0) longjmp(g_jb, 1);
}

static int f_read(void *c, uint32_t off, void *buf, uint32_t n) {
  (void)c;
  if (off + n > PART_SIZE) return -1;
  memcpy(buf, g_flash + off, n);
  return 0;
}
static int f_erase(void *c, uint32_t off, uint32_t n) {
  (void)c;
  if (off % SS_BLOCK || n % SS_BLOCK || off + n > PART_SIZE) return -1;
  for (uint32_t p = 0; p < n; p += SS_BLOCK) {    // a cut between sectors: the first ones erased
    op();
    memset(g_flash + off + p, 0xFF, SS_BLOCK);
  }
  return 0;
}
static int f_write(void *c, uint32_t off, const void *buf, uint32_t n) {
  (void)c;
  if (off + n > PART_SIZE) return -1;
  const uint8_t *b = buf;
  for (uint32_t p = 0; p < n; p += 256) {         // page by page; a cut leaves the page half written
    uint32_t q = n - p > 256 ? 256 : n - p;
    if (g_cut == 0) {
      for (uint32_t k = 0; k < q / 2; k++) g_flash[off + p + k] &= b[p + k];
    }
    op();
    for (uint32_t k = 0; k < q; k++) g_flash[off + p + k] &= b[p + k];   // NOR: bits only cleared
  }
  return 0;
}
static int d_get(void *c, unsigned i, uint16_t *b) { (void)c; *b = g_dir[i]; return 0; }
static int d_set(void *c, unsigned i, uint16_t b) { (void)c; op(); g_dir[i] = b; return 0; }
static uint64_t g_jrnl;
static int j_get(void *c, uint64_t *v) { (void)c; *v = g_jrnl; return 0; }
static int j_set(void *c, uint64_t v) { (void)c; op(); g_jrnl = v; return 0; }
static void lg(void *c, const char *m) { (void)c; printf("    store: %s\n", m); }

static uint8_t *g_zbuf, *g_vbuf;
static void *g_tdefl, *g_tinfl;

static bool g_sfc = true;                 // the store's FM-1 cipher handling (as on the chip)

static void store_init(ss_store_t *s) {
  memset(s, 0, sizeof *s);
  s->read = f_read; s->erase = f_erase; s->write = f_write;
  s->dir_get = d_get; s->dir_set = d_set; s->log = lg;
  s->jrnl_get = j_get; s->jrnl_set = j_set;
  s->nblocks = PART_BLOCKS;
  s->zbuf = g_zbuf; s->vbuf = g_vbuf; s->tdefl = g_tdefl; s->tinfl = g_tinfl;
  s->sfc = g_sfc;
  s->sfc_key = 0x980F;
}

// felucca-bsp tools/fm1pkg.py's enc() and sfc(), as written there (the key not cut to
// 16 bits first): the test's own copy, to check the store's.
static void pkg_enc(uint8_t *b, uint32_t n, uint32_t key) {
  for (uint32_t i = 0; i < n; i++) {
    b[i] ^= key & 0xFF;
    key = ((key << 1) ^ ((key & 0x8000) ? 0x1021 : 0)) & 0xFFFF;
  }
}
static void pkg_sfc(uint8_t *region, uint32_t size, uint32_t key) {
  for (uint32_t i = 0; i < size; i += 32) pkg_enc(region + i, size - i < 32 ? size - i : 32, key ^ (i >> 2));
}

static uint32_t g_rng = 1;
static uint32_t rnd(void) { g_rng = g_rng * 1103515245u + 12345u; return g_rng >> 8; }

// A firmware-like image: boot area, code-like bytes, settings, factory sector, the rest blank.
static void make_image(uint8_t *img, uint32_t seed, uint32_t code_kb, uint32_t data_kb) {
  g_rng = seed * 2654435761u + 7;
  memset(img, 0xFF, SS_RAW_SIZE);
  for (uint32_t i = 0; i < 0x4000; i++) img[i] = (uint8_t)rnd();
  uint8_t dict[64];
  for (int i = 0; i < 64; i++) dict[i] = (uint8_t)rnd();
  for (uint32_t i = 0; i < code_kb * 1024; i++)    // a small alphabet: compressible like code
    img[0x4000 + i] = (rnd() & 3) ? dict[rnd() & 63] : (uint8_t)rnd();
  for (uint32_t i = 0; i < data_kb * 1024; i++) img[0xE0000 + i] = (uint8_t)rnd();
  for (uint32_t i = 0; i < 0x200; i++) img[0xFF000 + i] = (uint8_t)rnd();
}

static ss_meta_t meta_for(const char *name, uint32_t code) {
  ss_meta_t m;
  memset(&m, 0, sizeof m);
  snprintf(m.name, sizeof m.name, "%s", name);
  snprintf(m.maker, sizeof m.maker, "Maker %u", (unsigned)code);
  m.code_crc = code;
  m.kb = 640;
  m.seq = (uint16_t)code;
  m.ver = 0x0102;
  return m;
}

static uint8_t *g_img[8], *g_out;

// Every slot of the expectation loads to its image; the free count matches.
static void check_state(const char *what, const int *expect) {
  ss_store_t s;
  store_init(&s);
  g_cut = -1;
  CHECK(ss_mount(&s) == SS_OK, "%s: mount", what);
  uint32_t used = 0;
  for (unsigned i = 0; i < SS_NSLOTS; i++) {
    if (expect[i] < 0) {
      CHECK(!ss_used(&s, i), "%s: slot %u should be empty", what, i);
      continue;
    }
    CHECK(ss_used(&s, i), "%s: slot %u should hold image %d", what, i, expect[i]);
    if (!ss_used(&s, i)) continue;
    int e = ss_load(&s, i, g_out);
    CHECK(e == SS_OK, "%s: slot %u load %d", what, i, e);
    CHECK(e != SS_OK || memcmp(g_out, g_img[expect[i]], SS_RAW_SIZE) == 0, "%s: slot %u data differ", what, i);
    used += ss_meta(&s, i)->stored / SS_BLOCK;
  }
  CHECK(ss_free_blocks(&s) == PART_BLOCKS - used, "%s: free %u, expected %u", what,
        (unsigned)ss_free_blocks(&s), (unsigned)(PART_BLOCKS - used));
}

// The image an interrupted operation left in a slot: the old or the new one, nothing else.
static int which_image(unsigned slot, int a, int b) {
  ss_store_t s;
  store_init(&s);
  g_cut = -1;
  if (ss_mount(&s) != SS_OK || !ss_used(&s, slot)) return -1;
  if (ss_load(&s, slot, g_out) != SS_OK) return -2;
  if (a >= 0 && memcmp(g_out, g_img[a], SS_RAW_SIZE) == 0) return a;
  if (b >= 0 && memcmp(g_out, g_img[b], SS_RAW_SIZE) == 0) return b;
  return -3;
}

static uint8_t *g_snap_flash;
static uint16_t g_snap_dir[SS_NSLOTS];
static uint64_t g_snap_jrnl;
static void snap(void) {
  memcpy(g_snap_flash, g_flash, PART_SIZE);
  memcpy(g_snap_dir, g_dir, sizeof g_dir);
  g_snap_jrnl = g_jrnl;
}
static void restore(void) {
  memcpy(g_flash, g_snap_flash, PART_SIZE);
  memcpy(g_dir, g_snap_dir, sizeof g_dir);
  g_jrnl = g_snap_jrnl;
}

static void wipe(void) {
  memset(g_flash, 0xFF, PART_SIZE);
  for (unsigned i = 0; i < SS_NSLOTS; i++) g_dir[i] = SS_NONE;
  g_jrnl = 0;
}

static const char *fmt_name(uint8_t f) {
  return f == SS_FMT_DEFLATE ? "deflate" : f == SS_FMT_DEFLATE_SFC ? "deflate-sfc" : "sparse";
}

// A file of exactly 1 MiB is a whole FM-1 flash image (a dump); anything else an
// app .bin, put alone (plain, as built) at 0x4000 of an image. Saved with and
// without the cipher handling.
static void measure(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) { printf("  (cannot open %s)\n", path); return; }
  memset(g_img[7], 0xFF, SS_RAW_SIZE);
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  size_t n;
  if (size == (long)SS_RAW_SIZE) {
    n = fread(g_img[7], 1, SS_RAW_SIZE, f);
  } else {
    for (uint32_t i = 0; i < 0x4000; i++) g_img[7][i] = (uint8_t)rnd();
    n = fread(g_img[7] + 0x4000, 1, SS_RAW_SIZE - 0x5000, f);
  }
  fclose(f);
  for (int pass = 0; pass < 2; pass++) {
    g_sfc = pass == 0;
    wipe();
    ss_store_t s;
    store_init(&s);
    ss_mount(&s);
    ss_meta_t m = meta_for("real", 1);
    clock_t t = clock();
    int e = ss_save(&s, 0, g_img[7], &m);
    double ms = (clock() - t) * 1000.0 / CLOCKS_PER_SEC;
    CHECK(e == SS_OK, "save %s: %d", path, e);
    if (e == SS_OK) {
      CHECK(ss_load(&s, 0, g_out) == SS_OK && memcmp(g_out, g_img[7], SS_RAW_SIZE) == 0, "reload %s", path);
      printf("  %-50s %7u B, cipher handling %-3s -> %4u KiB stored (%s), %.0f ms on this PC\n", path,
             (unsigned)n, g_sfc ? "on" : "off", (unsigned)(ss_meta(&s, 0)->stored / 1024),
             fmt_name(ss_meta(&s, 0)->fmt), ms);
    }
  }
  g_sfc = true;
}

int main(int argc, char **argv) {
  g_flash = malloc(PART_SIZE);
  g_snap_flash = malloc(PART_SIZE);
  g_zbuf = malloc(SS_ZCAP);
  g_vbuf = malloc(SS_RAW_SIZE);
  g_out = malloc(SS_RAW_SIZE);
  g_tdefl = malloc(sizeof(tdefl_compressor));
  g_tinfl = malloc(sizeof(tinfl_decompressor));
  for (int i = 0; i < 8; i++) g_img[i] = malloc(SS_RAW_SIZE);
  make_image(g_img[0], 1, 600, 64);
  make_image(g_img[1], 2, 720, 128);
  make_image(g_img[2], 3, 300, 16);
  make_image(g_img[3], 4, 0, 0);       // blank code: boot + factory only
  for (uint32_t i = 0; i < SS_RAW_SIZE; i++) g_img[4][i] = (uint8_t)rnd();   // incompressible
  make_image(g_img[5], 1, 600, 64);
  g_img[5][0xE0010] ^= 0x5A;           // image 0 with one byte of settings changed
  int expect[SS_NSLOTS];

  printf("1. save / load / mount\n");
  wipe();
  {
    ss_store_t s;
    store_init(&s);
    CHECK(ss_mount(&s) == SS_OK, "mount");
    CHECK(ss_free_blocks(&s) == PART_BLOCKS, "free at start");
    for (int i = 0; i < 5; i++) {
      ss_meta_t m = meta_for("img", (uint32_t)i);
      int e = ss_save(&s, (unsigned)i, g_img[i], &m);
      CHECK(e == SS_OK, "save %d: %d", i, e);
      printf("  image %d: %u KiB stored, %s\n", i, (unsigned)(ss_meta(&s, i)->stored / 1024),
             fmt_name(ss_meta(&s, i)->fmt));
    }
    CHECK(ss_meta(&s, 4)->fmt == SS_FMT_SPARSE, "incompressible image: sparse");
  }
  for (unsigned i = 0; i < SS_NSLOTS; i++) expect[i] = i < 5 ? (int)i : -1;
  check_state("after 5 saves", expect);

  printf("2. replace, erase, details\n");
  {
    ss_store_t s;
    store_init(&s);
    ss_mount(&s);
    ss_meta_t m = meta_for("img5", 5);
    m.rating = 1;
    CHECK(ss_save(&s, 0, g_img[5], &m) == SS_OK, "replace slot 0");
    CHECK(ss_erase(&s, 2) == SS_OK, "erase slot 2");
    ss_meta_t r = *ss_meta(&s, 1);
    snprintf(r.name, sizeof r.name, "%s", "Sloop");
    CHECK(ss_set_meta(&s, 1, &r) == SS_OK, "rename slot 1");
    r = *ss_meta(&s, 1);
    r.rating = 3;
    CHECK(ss_set_meta(&s, 1, &r) == SS_OK, "rate slot 1");
    r = *ss_meta(&s, 3);
    r.rating = 9;                          // out of range: none
    CHECK(ss_set_meta(&s, 3, &r) == SS_OK, "rate slot 3 out of range");
  }
  expect[0] = 5; expect[2] = -1;
  check_state("after replace/erase/rename", expect);
  {
    ss_store_t s;
    store_init(&s);
    ss_mount(&s);
    CHECK(strcmp(ss_meta(&s, 1)->name, "Sloop") == 0, "name kept: %s", ss_meta(&s, 1)->name);
    CHECK(strcmp(ss_meta(&s, 1)->maker, "Maker 1") == 0, "maker kept: %s", ss_meta(&s, 1)->maker);
    CHECK(ss_meta(&s, 1)->rating == 3, "rating kept: %u", ss_meta(&s, 1)->rating);
    CHECK(ss_meta(&s, 0)->rating == 1, "rating saved: %u", ss_meta(&s, 0)->rating);
    CHECK(ss_meta(&s, 3)->rating == 0, "rating out of range: %u", ss_meta(&s, 3)->rating);
    CHECK(ss_meta(&s, 4)->rating == 0, "no rating: %u", ss_meta(&s, 4)->rating);
  }

  printf("3. power cuts during a save over a slot, an erase, a rename\n");
  {
    long cuts = 0, kinds[4] = {0};
    snap();
    for (long k = 0;; k++) {               // save image 0 over slot 1 (image 1), cut after k operations
      restore();
      ss_store_t s;
      store_init(&s);
      ss_mount(&s);
      ss_meta_t m = meta_for("img0", 0);
      g_cut = k;
      int done = 0;
      if (!setjmp(g_jb)) { ss_save(&s, 1, g_img[0], &m); done = 1; }
      g_cut = -1;
      int w = which_image(1, 1, 0);
      CHECK(w == 0 || w == 1, "save cut at %ld: slot 1 holds %d", k, w);
      if (w == 0) kinds[0]++; else if (w == 1) kinds[1]++;
      int ex[SS_NSLOTS];
      memcpy(ex, expect, sizeof ex);
      ex[1] = w;
      if (w >= 0) check_state("after a cut save", ex);
      cuts++;
      if (done) break;
    }
    printf("  save: %ld cut points, old image kept %ld times, new %ld\n", cuts, kinds[1], kinds[0]);
    for (long k = 0;; k++) {               // rename slot 3, cut after k
      restore();
      ss_store_t s;
      store_init(&s);
      ss_mount(&s);
      ss_meta_t r = *ss_meta(&s, 3);
      snprintf(r.name, sizeof r.name, "%s", "Renamed");
      g_cut = k;
      int done = 0;
      if (!setjmp(g_jb)) { ss_set_meta(&s, 3, &r); done = 1; }
      g_cut = -1;
      check_state("after a cut rename", expect);
      if (done) break;
    }
    for (long k = 0;; k++) {               // erase slot 4, cut after k
      restore();
      ss_store_t s;
      store_init(&s);
      ss_mount(&s);
      g_cut = k;
      int done = 0;
      if (!setjmp(g_jb)) { ss_erase(&s, 4); done = 1; }
      g_cut = -1;
      int ex[SS_NSLOTS];
      memcpy(ex, expect, sizeof ex);
      ex[4] = which_image(4, 4, -1) == 4 ? 4 : -1;
      check_state("after a cut erase", ex);
      if (done) break;
    }
    // swap slots 1 and 3 (both used), then 3 and 7 (7 empty), cut after k: swapped or not, never mixed
    const unsigned pairs[2][2] = {{1, 3}, {3, 7}};
    for (int p = 0; p < 2; p++) {
      long kept = 0, moved = 0;
      for (long k = 0;; k++) {
        restore();
        ss_store_t s;
        store_init(&s);
        ss_mount(&s);
        unsigned a = pairs[p][0], b = pairs[p][1];
        g_cut = k;
        int done = 0;
        if (!setjmp(g_jb)) { CHECK(ss_swap(&s, a, b) == SS_OK, "swap %u %u", a, b); done = 1; }
        g_cut = -1;
        int ex[SS_NSLOTS], sw[SS_NSLOTS];
        memcpy(ex, expect, sizeof ex);
        memcpy(sw, expect, sizeof sw);
        sw[a] = expect[b];
        sw[b] = expect[a];
        ss_store_t m;                       // the next power-on: finishes the swap if its journal says so
        store_init(&m);
        CHECK(ss_mount(&m) == SS_OK, "mount after a cut swap");
        int is_sw = ss_used(&m, a) == (sw[a] >= 0) && ss_used(&m, b) == (sw[b] >= 0) &&
                    (sw[a] < 0 || (ss_load(&m, a, g_out) == SS_OK && !memcmp(g_out, g_img[sw[a]], SS_RAW_SIZE)));
        check_state("after a cut swap", is_sw ? sw : ex);
        CHECK(g_jrnl == 0, "journal cleared after the mount");
        if (is_sw) moved++; else kept++;
        if (done) {
          CHECK(is_sw, "a finished swap is a swap");
          break;
        }
      }
      printf("  swap %u <-> %u: %ld cut points, not swapped %ld times, swapped %ld\n", pairs[p][0], pairs[p][1],
             kept + moved, kept, moved);
    }
    restore();
    {                                     // a finished swap, then a save over one of the two: still right
      ss_store_t s;
      store_init(&s);
      ss_mount(&s);
      CHECK(ss_swap(&s, 0, 1) == SS_OK, "swap 0 1");
      CHECK(ss_meta(&s, 0)->rating == 3 && ss_meta(&s, 1)->rating == 1, "ratings swapped: %u %u",
            ss_meta(&s, 0)->rating, ss_meta(&s, 1)->rating);
      ss_meta_t m = meta_for("img2", 2);
      CHECK(ss_save(&s, 0, g_img[2], &m) == SS_OK, "save over the swapped slot 0");
      int ex[SS_NSLOTS];
      memcpy(ex, expect, sizeof ex);
      ex[0] = 2;
      ex[1] = expect[0];
      check_state("after a swap and a save", ex);
    }
    restore();
  }

  printf("4. a damaged block is found at load\n");
  {
    ss_store_t s;
    store_init(&s);
    ss_mount(&s);
    snap();
    uint16_t hb = s.hdr[3];
    uint32_t n = 0;
    (void)n;
    // the first data block of slot 3: listed in its header at byte 112
    uint32_t blk = (uint32_t)g_flash[hb * SS_BLOCK + 112] | (uint32_t)g_flash[hb * SS_BLOCK + 113] << 8;
    g_flash[blk * SS_BLOCK + 100] ^= 0x01;
    CHECK(ss_load(&s, 3, g_out) == SS_E_CORRUPT, "damaged data: corrupt");
    restore();
    g_flash[hb * SS_BLOCK + 40] ^= 0x01;   // the header itself
    ss_store_t s2;
    store_init(&s2);
    ss_mount(&s2);
    CHECK(!ss_used(&s2, 3), "damaged header: slot shown empty");
    restore();
  }

  printf("5. older layout: import of a 1 MiB slot kept out of the allocations\n");
  {
    wipe();
    memcpy(g_flash + 2u * SS_RAW_SIZE, g_img[1], SS_RAW_SIZE);   // old slot 3 (index 2) at 2 MiB
    memcpy(g_flash + 0u * SS_RAW_SIZE, g_img[0], SS_RAW_SIZE);   // old slot 1 (index 0) at 0
    ss_store_t s;
    store_init(&s);
    ss_mount(&s);
    ss_reserve(&s, 0, 256, true);
    ss_reserve(&s, 512, 256, true);
    ss_meta_t m = meta_for("old2", 2);
    CHECK(ss_import(&s, 2, 2u * SS_RAW_SIZE, g_img[6], &m) == SS_OK, "import slot 2");
    ss_reserve(&s, 512, 256, false);
    ss_meta_t m0 = meta_for("old0", 0);
    CHECK(ss_import(&s, 0, 0, g_img[6], &m0) == SS_OK, "import slot 0");
    ss_reserve(&s, 0, 256, false);
    int ex[SS_NSLOTS];
    for (unsigned i = 0; i < SS_NSLOTS; i++) ex[i] = -1;
    ex[0] = 0; ex[2] = 1;
    check_state("after imports", ex);
  }

  printf("6. capacity\n");
  {
    wipe();
    ss_store_t s;
    store_init(&s);
    ss_mount(&s);
    unsigned n = 0;
    CHECK(ss_room(&s) == PART_BLOCKS / SS_EST_BLOCKS, "room at start: %u", (unsigned)ss_room(&s));
    for (unsigned i = 0; i < SS_NSLOTS; i++) {
      ss_meta_t m = meta_for("fill", i);
      uint32_t room = ss_room(&s);
      int e = ss_save(&s, i, g_img[1], &m);
      CHECK(!(room && e == SS_E_FULL), "fill %u: room %u, yet refused", i, (unsigned)room);   // (pessimistic)
      if (e == SS_E_FULL) break;
      CHECK(e == SS_OK, "fill %u: %d", i, e);
      n++;
    }
    printf("  image 1 (720 KiB of code, 128 KiB of settings, synthetic): %u slots fit in 11 MiB, "
           "%u counted at the start (900 KiB each)\n", n, (unsigned)(PART_BLOCKS / SS_EST_BLOCKS));
    if (n < SS_NSLOTS) {
      ss_meta_t m = meta_for("more", 99);
      CHECK(ss_save(&s, n, g_img[1], &m) == SS_E_FULL, "full: refused");
      CHECK(ss_erase(&s, 0) == SS_OK, "erase one");
      CHECK(ss_save(&s, n, g_img[1], &m) == SS_OK, "then it fits");
    }
  }

  printf("7. the FM-1 cipher: a ciphered image comes back exactly, smaller than without the handling\n");
  {
    make_image(g_img[6], 9, 600, 64);
    pkg_sfc(g_img[6] + 0x4000, 600 * 1024, 0x980F);    // the app area ciphered as fm1pkg.py does
    uint32_t kib[2] = {0, 0};
    for (int pass = 0; pass < 2; pass++) {
      g_sfc = pass == 0;
      wipe();
      ss_store_t s;
      store_init(&s);
      ss_mount(&s);
      ss_meta_t m = meta_for("ciphered", 9);
      CHECK(ss_save(&s, 0, g_img[6], &m) == SS_OK, "save ciphered (%d)", pass);
      kib[pass] = ss_meta(&s, 0)->stored / 1024;
      if (pass == 0) CHECK(ss_meta(&s, 0)->fmt == SS_FMT_DEFLATE_SFC, "format deflate-sfc: %u", ss_meta(&s, 0)->fmt);
      ss_store_t s2;                                  // mounted again: the key and the map from the header
      store_init(&s2);
      s2.sfc_key = 0x1234;                            // (a load uses the header's key, not this one)
      ss_mount(&s2);
      CHECK(ss_load(&s2, 0, g_out) == SS_OK && memcmp(g_out, g_img[6], SS_RAW_SIZE) == 0, "reload ciphered (%d)", pass);
      if (pass == 0) {
        ss_meta_t r = *ss_meta(&s2, 0);
        snprintf(r.name, sizeof r.name, "%s", "Renamed");
        CHECK(ss_set_meta(&s2, 0, &r) == SS_OK, "rename deflate-sfc");
        ss_store_t s3;
        store_init(&s3);
        ss_mount(&s3);
        CHECK(ss_load(&s3, 0, g_out) == SS_OK && memcmp(g_out, g_img[6], SS_RAW_SIZE) == 0, "reload after rename");
      }
    }
    g_sfc = true;
    printf("  600 KiB of synthetic code, ciphered: %u KiB stored with the handling, %u KiB without\n", kib[0], kib[1]);
    CHECK(kib[0] < kib[1], "the handling saves room");
  }

  printf("8. real FM-1 images (1 MiB dumps) and apps (alone in an image)\n");
  for (int i = 1; i < argc; i++) measure(argv[i]);

  printf(g_fail ? "\n%d FAILURES\n" : "\nALL PASSED\n", g_fail);
  return g_fail ? 1 : 0;
}
