// The store's catalogue (catalog.h): a small JSON reader for its one format.
#include "catalog.h"
#include <stdio.h>
#include <string.h>

typedef struct {
  char *p, *end;
  const char *err;
} rd_t;

static void ws(rd_t *r) {
  while (r->p < r->end && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')) r->p++;
}

static bool eat(rd_t *r, char c) {
  ws(r);
  if (r->p < r->end && *r->p == c) {
    r->p++;
    return true;
  }
  return false;
}

static int hexv(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// A string, unescaped in place and ended with 0 (the text is ASCII: \u00XX kept, others '?').
static char *str(rd_t *r) {
  ws(r);
  if (r->p >= r->end || *r->p != '"') {
    r->err = "string expected";
    return NULL;
  }
  char *s = ++r->p, *o = s;
  while (r->p < r->end && *r->p != '"') {
    char c = *r->p++;
    if (c == '\\' && r->p < r->end) {
      c = *r->p++;
      switch (c) {
        case 'n': c = '\n'; break;
        case 't': c = '\t'; break;
        case 'r': c = '\r'; break;
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case 'u': {
          int v = 0;
          for (int i = 0; i < 4; i++) {
            int h = r->p < r->end ? hexv(*r->p++) : -1;
            if (h < 0) {
              r->err = "bad \\u escape";
              return NULL;
            }
            v = v << 4 | h;
          }
          c = v >= 32 && v < 127 ? (char)v : '?';
          break;
        }
        default: break;            // \" \\ \/
      }
    }
    *o++ = c;
  }
  if (r->p >= r->end) {
    r->err = "string not ended";
    return NULL;
  }
  r->p++;                          // (the closing quote: o is at or before it)
  *o = 0;
  return s;
}

static bool num(rd_t *r, uint32_t *v) {
  ws(r);
  uint64_t x = 0;
  char *b = r->p;
  while (r->p < r->end && *r->p >= '0' && *r->p <= '9') x = x * 10 + (uint64_t)(*r->p++ - '0');
  if (r->p == b || x > 0xFFFFFFFFu) {
    r->err = "number expected";
    return false;
  }
  *v = (uint32_t)x;
  return true;
}

static bool lit(rd_t *r, bool *v) {
  ws(r);
  if (r->end - r->p >= 4 && !memcmp(r->p, "true", 4)) {
    r->p += 4;
    *v = true;
    return true;
  }
  if (r->end - r->p >= 5 && !memcmp(r->p, "false", 5)) {
    r->p += 5;
    *v = false;
    return true;
  }
  r->err = "true or false expected";
  return false;
}

static bool skip(rd_t *r, int depth);

static bool skip_list(rd_t *r, char close, bool keys, int depth) {
  if (eat(r, close))
    return true;
  do {
    if (keys && (!str(r) || !eat(r, ':'))) {
      r->err = r->err ? r->err : "':' expected";
      return false;
    }
    if (!skip(r, depth + 1))
      return false;
  } while (eat(r, ','));
  if (!eat(r, close)) {
    r->err = "',' or end expected";
    return false;
  }
  return true;
}

static bool skip(rd_t *r, int depth) {    // any value (a key this chip does not know)
  ws(r);
  if (depth > 16 || r->p >= r->end) {
    r->err = "value expected";
    return false;
  }
  char c = *r->p;
  if (c == '"')
    return str(r) != NULL;
  if (c == '{') {
    r->p++;
    return skip_list(r, '}', true, depth);
  }
  if (c == '[') {
    r->p++;
    return skip_list(r, ']', false, depth);
  }
  if (c == 't' || c == 'f') {
    bool b;
    return lit(r, &b);
  }
  if (c == 'n' && r->end - r->p >= 4 && !memcmp(r->p, "null", 4)) {
    r->p += 4;
    return true;
  }
  if (c == '-')
    r->p++;
  uint32_t v;
  if (!num(r, &v))
    return false;
  if (r->p < r->end && *r->p == '.') {     // (a fraction: no key of this format has one)
    r->p++;
    while (r->p < r->end && *r->p >= '0' && *r->p <= '9') r->p++;
  }
  return true;
}

// for each "key": value of an object; returns the key, NULL at the end (r->err on error)
static char *next_key(rd_t *r, bool *first) {
  if (*first) {
    *first = false;
    if (!eat(r, '{')) {
      r->err = "object expected";
      return NULL;
    }
    if (eat(r, '}'))
      return NULL;
  } else if (!eat(r, ',')) {
    if (!eat(r, '}'))
      r->err = "',' or '}' expected";
    return NULL;
  }
  char *k = str(r);
  if (!k || !eat(r, ':')) {
    r->err = r->err ? r->err : "':' expected";
    return NULL;
  }
  return k;
}

// for each value of an array: true while there is one
static bool next_item(rd_t *r, bool *first) {
  if (*first) {
    *first = false;
    if (!eat(r, '[')) {
      r->err = "array expected";
      return false;
    }
    return !eat(r, ']');
  }
  if (eat(r, ','))
    return true;
  if (!eat(r, ']'))
    r->err = "',' or ']' expected";
  return false;
}

static bool sha(const char *h, uint8_t *out) {
  if (!h || strlen(h) != 64)
    return false;
  for (int i = 0; i < 32; i++) {
    int a = hexv(h[2 * i]), b = hexv(h[2 * i + 1]);
    if (a < 0 || b < 0)
      return false;
    out[i] = (uint8_t)(a << 4 | b);
  }
  return true;
}

static bool file_obj(rd_t *r, cat_file_t *f) {
  memset(f, 0, sizeof *f);
  const char *h = NULL;
  bool first = true;
  char *k;
  while ((k = next_key(r, &first))) {
    if (!strcmp(k, "label")) f->label = str(r);
    else if (!strcmp(k, "file")) f->file = str(r);
    else if (!strcmp(k, "url")) f->url = str(r);
    else if (!strcmp(k, "product")) f->product = str(r);
    else if (!strcmp(k, "sha256")) h = str(r);
    else if (!strcmp(k, "size")) num(r, &f->size);
    else if (!strcmp(k, "flash")) num(r, &f->flash);
    else if (!strcmp(k, "code")) num(r, &f->code);
    else if (!strcmp(k, "extra")) {
      bool fi = true;
      while (next_item(r, &fi) && str(r)) f->extra++;
    } else skip(r, 0);
    if (r->err)
      return false;
  }
  if (r->err)
    return false;
  if (!f->file || !f->size || !sha(h, f->sha256)) {
    r->err = "a file without name, size or SHA-256";
    return false;
  }
  if (!f->label) f->label = "";
  if (!f->product) f->product = "";
  return true;
}

static bool fw_obj(rd_t *r, cat_t *c) {
  cat_fw_t fw = {0};
  bool keep = c->nfw < c->cap_fw, first = true;
  char *k;
  fw.file0 = (uint16_t)c->nfile;
  while ((k = next_key(r, &first))) {
    if (!strcmp(k, "id")) fw.id = str(r);
    else if (!strcmp(k, "name")) fw.name = str(r);
    else if (!strcmp(k, "author")) fw.author = str(r);
    else if (!strcmp(k, "repo")) fw.repo = str(r);
    else if (!strcmp(k, "license")) fw.license = str(r);
    else if (!strcmp(k, "desc")) fw.desc = str(r);
    else if (!strcmp(k, "version")) fw.version = str(r);
    else if (!strcmp(k, "date")) fw.date = str(r);
    else if (!strcmp(k, "stars")) num(r, &fw.stars);
    else if (!strcmp(k, "pre")) lit(r, &fw.pre);
    else if (!strcmp(k, "cats")) {
      bool fi = true;
      while (next_item(r, &fi)) {
        const char *s = str(r);
        if (!s)
          break;
        for (unsigned i = 0; i < c->ncats; i++)
          if (!strcmp(s, c->cat[i])) fw.cats |= (uint16_t)(1u << i);
      }
    } else if (!strcmp(k, "files")) {
      bool fi = true;
      while (next_item(r, &fi)) {
        cat_file_t f;
        if (!file_obj(r, &f))
          return false;
        if (keep && c->nfile < c->cap_file) {
          c->file[c->nfile++] = f;
          fw.nfiles++;
        }
      }
    } else skip(r, 0);
    if (r->err)
      return false;
  }
  if (r->err)
    return false;
  if (!fw.id || !fw.name || !fw.repo || !fw.version) {
    r->err = "an entry without id, name, repo or version";
    return false;
  }
  if (!fw.author) fw.author = "";
  if (!fw.license) fw.license = "";
  if (!fw.desc) fw.desc = "";
  if (!fw.date) fw.date = "";
  if (keep && fw.nfiles)
    c->fw[c->nfw++] = fw;
  else
    c->nfile = fw.file0;                   // (no room: its files go too)
  return true;
}

const char *cat_parse(cat_t *c, char *buf, uint32_t len) {
  rd_t r = {.p = buf, .end = buf + len};
  buf[len] = 0;
  c->nfw = c->nfile = c->ncats = 0;
  c->generated = "";
  uint32_t format = 0;
  bool first = true, fw_seen = false;
  char *k;
  while ((k = next_key(&r, &first))) {
    if (!strcmp(k, "format")) {
      num(&r, &format);
      if (!r.err && format != CAT_FORMAT)
        return "catalogue format not supported";
    } else if (!strcmp(k, "generated")) {
      c->generated = str(&r);
    } else if (!strcmp(k, "cats")) {
      bool fi = true;
      while (next_item(&r, &fi)) {
        const char *s = str(&r);
        if (s && c->ncats < CAT_MAX_CATS) c->cat[c->ncats++] = s;
      }
    } else if (!strcmp(k, "fw")) {
      if (format != CAT_FORMAT)
        return "format must come before the entries";
      fw_seen = true;
      bool fi = true;
      while (next_item(&r, &fi))
        if (!fw_obj(&r, c))
          break;
    } else {
      skip(&r, 0);
    }
    if (r.err)
      return r.err;
  }
  if (r.err)
    return r.err;
  if (!fw_seen)
    return "no entries";
  return NULL;
}

void cat_url(const cat_fw_t *fw, const cat_file_t *f, char *out, unsigned max) {
  if (f->url)
    snprintf(out, max, "%s", f->url);
  else
    snprintf(out, max, "https://github.com/%s/releases/download/%s/%s", fw->repo, fw->version, f->file);
}

const cat_fw_t *cat_find(const cat_t *c, const char *id) {
  for (unsigned i = 0; i < c->nfw; i++)
    if (!strcmp(c->fw[i].id, id)) return &c->fw[i];
  return NULL;
}
