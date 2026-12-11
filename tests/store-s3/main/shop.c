// The catalogue as the STORE pages show it (shop.h).
#include "shop.h"
#include <stdlib.h>
#include <string.h>
#include "fwsc.h"

static int lower(int ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; }

static int cmp_name(const char *a, const char *b) {
  for (;; a++, b++) {
    int x = lower((unsigned char)*a), y = lower((unsigned char)*b);
    if (x != y || !x) return x - y;
  }
}

static bool holds(const char *s, const char *f) {   // f in s, case ignored
  size_t n = strlen(f);
  for (; *s; s++) {
    size_t i = 0;
    while (i < n && s[i] && lower((unsigned char)s[i]) == lower((unsigned char)f[i])) i++;
    if (i == n) return true;
  }
  return !n;
}

static const cat_t *s_c;         // (qsort's comparisons: one view at a time)
static unsigned s_sort;

static int cmp(const void *pa, const void *pb) {
  const cat_fw_t *a = &s_c->fw[*(const uint16_t *)pa], *b = &s_c->fw[*(const uint16_t *)pb];
  int d = 0;
  if (s_sort == SHOP_POPULAR) d = a->stars > b->stars ? -1 : a->stars < b->stars ? 1 : 0;
  else if (s_sort == SHOP_NEWEST) d = -strcmp(a->date, b->date);   // ("2026-12-09": the text's order is the date's)
  if (!d) d = cmp_name(a->name, b->name);
  if (!d) d = *(const uint16_t *)pa - *(const uint16_t *)pb;       // (a stable order)
  return d;
}

unsigned shop_view(const cat_t *c, uint16_t *out, unsigned sort, unsigned cat, const char *filter,
                   const shop_slot_t *lib, unsigned nlib) {
  unsigned n = 0, first = 0;              // (SHOP_LIB: out[0 .. first) the updates)
  if (!filter) filter = "";
  for (int pass = cat == SHOP_LIB ? 0 : 1; pass < 2; pass++) {
    for (unsigned i = 0; i < c->nfw && i <= 0xFFFFu; i++) {
      const cat_fw_t *f = &c->fw[i];
      if (cat == SHOP_LIB) {
        bool in = false;
        for (unsigned k = 0; k < nlib && !in; k++) in = shop_same(c, i, &lib[k]);
        if (!in || (shop_update_slot(c, i, lib, nlib) >= 0) != !pass) continue;
      } else if (cat != SHOP_ALL && (cat >= c->ncats || !(f->cats >> cat & 1u)))
        continue;
      if (filter[0] && !holds(f->name, filter) && !holds(f->author, filter)) continue;
      out[n++] = (uint16_t)i;
    }
    if (!pass) first = n;
  }
  s_c = c;
  s_sort = sort < SHOP_NSORT ? sort : SHOP_POPULAR;
  qsort(out, first, sizeof out[0], cmp);
  qsort(out + first, n - first, sizeof out[0], cmp);
  return n;
}

bool shop_file_ok(const cat_file_t *f) {
  return !f->extra && f->flash <= FWSC_APP_LIMIT && f->size <= SHOP_PKG_MAX;
}

int shop_first_file(const cat_t *c, unsigned fw) {
  const cat_fw_t *f = &c->fw[fw];
  for (unsigned i = 0; i < f->nfiles; i++)
    if (shop_file_ok(&c->file[f->file0 + i])) return (int)i;
  return -1;
}

void shop_name(char *out, const char *in) {
  unsigned k = 0;
  while (*in == ' ') in++;
  for (; *in && k < SHOP_NAME_MAX; in++)
    if (*in >= 0x20 && *in < 0x7F) out[k++] = *in;
  while (k && out[k - 1] == ' ') k--;
  out[k] = 0;
}

static void norm(char *out, const char *s);
static bool same_name(const char *a, const cat_fw_t *f, bool fm1);

void shop_lib_match(const cat_t *c, shop_slot_t *lib, unsigned nlib) {
  for (unsigned i = 0; i < nlib; i++) {
    lib[i].match = -1;
    lib[i].by_crc = false;
    if (!lib[i].name[0]) continue;
    for (unsigned k = 0; k < c->nfw && lib[i].crc && lib[i].match < 0; k++)
      for (unsigned j = 0; j < c->fw[k].nfiles; j++)
        if (c->file[c->fw[k].file0 + j].code == lib[i].crc) {
          lib[i].match = (int)k;
          lib[i].by_crc = true;
          break;
        }
    if (lib[i].match >= 0) continue;
    char a[SHOP_NAME_MAX + 1];              // else an entry of that very name, if any ("FM1 Tonic": not TONIC)
    norm(a, lib[i].name);
    for (unsigned k = 0; k < c->nfw && lib[i].match < 0; k++)
      if (same_name(a, &c->fw[k], false)) lib[i].match = (int)k;
  }
}

// s cut as a slot's name would be (shop_name), then its letters and digits only, lower case
static void norm(char *out, const char *s) {
  char cut[SHOP_NAME_MAX + 1];
  unsigned k = 0;
  shop_name(cut, s);
  for (const char *p = cut; *p; p++)
    if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) out[k++] = *p;
    else if (*p >= 'A' && *p <= 'Z') out[k++] = (char)(*p + 32);
  out[k] = 0;
}

// s (norm's) without "fm1" at its start or its end, when more is left: many firmwares name themselves "X FM-1"
// over USB ("LOOM-8 FM-1", "FRASIL FM-1") where the catalogue says "X"
static void strip_fm1(char *s) {
  size_t n = strlen(s);
  if (n > 3 && !memcmp(s, "fm1", 3)) memmove(s, s + 3, (n -= 3) + 1);
  if (n > 3 && !memcmp(s + n - 3, "fm1", 3)) s[n -= 3] = 0;
}

// slot name a (norm's) is entry f's name or id; with fm1, also without "FM-1" at either end of a
static bool same_name(const char *a, const cat_fw_t *f, bool fm1) {
  char x[SHOP_NAME_MAX + 1], cn[SHOP_NAME_MAX + 1], ci[SHOP_NAME_MAX + 1];
  if (!a[0]) return false;
  norm(cn, f->name);
  norm(ci, f->id);
  if (!strcmp(a, cn) || !strcmp(a, ci)) return true;
  if (!fm1) return false;
  memcpy(x, a, strlen(a) + 1);
  strip_fm1(x);
  return !strcmp(x, cn) || !strcmp(x, ci);
}

bool shop_same(const cat_t *c, unsigned fw, const shop_slot_t *s) {
  const cat_fw_t *f = &c->fw[fw];
  char a[SHOP_NAME_MAX + 1];
  if (!s->name[0]) return false;
  if (s->match >= 0) return (unsigned)s->match == fw;
  norm(a, s->name);
  if (same_name(a, f, true)) return true;
  size_t n = strlen(s->name);           // "name 2" .. "name 9", with the catalogue's maker
  if (n > 2 && s->name[n - 2] == ' ' && s->name[n - 1] >= '2' && s->name[n - 1] <= '9' && s->maker[0]) {
    char base[SHOP_NAME_MAX + 1], m[SHOP_NAME_MAX + 1], cm[SHOP_NAME_MAX + 1];
    memcpy(base, s->name, n - 2);
    base[n - 2] = 0;
    norm(a, base);
    norm(m, s->maker);
    norm(cm, f->author);
    if (m[0] && !strcmp(m, cm) && same_name(a, f, true)) return true;
  }
  return false;
}

int shop_update_slot(const cat_t *c, unsigned fw, const shop_slot_t *lib, unsigned nlib) {
  const cat_fw_t *f = &c->fw[fw];
  if (!f->nfiles) return -1;
  for (unsigned j = 0; j < f->nfiles; j++)    // (a file without its CRC: a slot's build is not known to be another)
    if (!c->file[f->file0 + j].code) return -1;
  int k = -1;
  for (unsigned i = 0; i < nlib; i++) {
    if (!shop_same(c, fw, &lib[i])) continue;
    if (lib[i].by_crc) return -1;              // a catalogue build already
    if (k < 0) k = (int)i;
  }
  return k;
}

unsigned shop_flags(const cat_t *c, unsigned fw, const shop_slot_t *lib, unsigned nlib) {
  const cat_fw_t *f = &c->fw[fw];
  unsigned fl = 0;
  for (unsigned i = 0; i < nlib && !(fl & SHOP_F_LIB); i++)
    if (shop_same(c, fw, &lib[i])) fl |= SHOP_F_LIB;
  if ((fl & SHOP_F_LIB) && shop_update_slot(c, fw, lib, nlib) >= 0) fl |= SHOP_F_UPDATE;
  if (shop_first_file(c, fw) < 0) fl |= SHOP_F_PC;
  if (f->pre) fl |= SHOP_F_PRE;
  if (f->nfiles > 1) fl |= SHOP_F_MULTI;
  return fl;
}
