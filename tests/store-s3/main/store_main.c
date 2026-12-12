// The store program (wifi-store branch): the launcher's STORE pages. The chip's main firmware starts it when the
// launcher asks (STORE, launcher/PROTOCOL.md), and the chip goes back to the main firmware when the pages are left
// (S_EXIT), when the launcher goes away, when a computer is plugged in, or on any restart: this program never
// confirms itself, so the bootloader starts the main firmware again (../../usbkey-s3/main/storeprog_impl.c). It has
// what the main firmware leaves out: the WiFi, the HTTPS client, the catalogue and the slot writer.
//
// Two tasks. This one owns the USB link to the launcher and answers it at once (rows, cards, the state). The worker
// does what takes seconds (WiFi, downloads, writing a slot), one job at a time, and says how far it is; this task
// passes that on as STATUS frames.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_rtc_time.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "miniz.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "soc/soc.h"
#include "soc/usb_serial_jtag_reg.h"
#include "catalog.h"
#include "fwsc.h"
#include "link.h"
#include "net.h"
#include "shop.h"
#include "slotstore.h"

#define CATALOG_URL "https://raw.githubusercontent.com/cclaustre/fm1-switcher-catalog/catalog/catalog.json"
#define CAT_CAP     (1024u * 1024u)   // catalog.json at most (265 KB on 2026-12-09)
#define MAX_FW      1000u
#define MAX_FILE    1200u
#define CHIP_KEY    0x980Fu           // the FM-1's flash cipher key (main.c EXPECTED_KEY)
#define LAUNCHER_PRODUCT     "FM-1 Switcher"   // (library_impl.c: the names of now and of before 2026-12-06)
#define LAUNCHER_PRODUCT_OLD "FM-1 Launcher"
#define LINK_WAIT_MS 20000            // the launcher on USB again after the restart
#define JOIN_MS      20000            // a WiFi network joined
#define QMAX         32u              // installs waiting
#define LEGACY_SLOTS 11u              // the older slot layout (library_impl.c): raw 1 MiB images, details in NVS
#define CODE_START   0x4000u          // the identity CRC's area (library_impl.c code_crc)
#define CODE_END     0x90000u
#define PIN_VBUS     GPIO_NUM_4       // a computer on the FM-1's USB-C (main.c)
#define DLINES 56                     // the launcher's chip log (library_impl.c dlog): NVS "dlog"
#define DLEN   40

// SysEx (launcher/PROTOCOL.md, "The store")
enum { CMD_HELLO = 0x01, CMD_STATUS = 0x43,
       S_STATE = 0x30, S_SCAN = 0x31, S_JOIN = 0x32, S_VIEW = 0x33, S_ROWS = 0x34, S_CARD = 0x35, S_INSTALL = 0x36,
       S_EXIT = 0x37, S_FORGET = 0x38, S_CATS = 0x39, S_RELOAD = 0x3A,
       S_INFO = 0x60, S_AP = 0x61, S_COUNT = 0x62, S_ROW = 0x63, S_CARDI = 0x64, S_DESC = 0x65, S_FILE = 0x66,
       S_CAT = 0x67 };
enum { W_NONE, W_JOINING, W_UP, W_FAILED };          // S_INFO: the WiFi
enum { C_NONE, C_LOADING, C_READY, C_FAILED };       // S_INFO: the catalogue
enum { J_NONE, J_CONNECT, J_SCAN, J_JOIN, J_CATALOG, J_INSTALL };
#define ROW_QUEUED 0x10u              // S_ROW flag: waiting in the install queue

static nvs_handle_t s_nvs;
static const esp_partition_t *p_slots, *p_lan, *p_cur;
static ss_store_t s_ss;
static uint8_t *s_img;                // a slot image being made (1 MiB)
static bool s_legacy[LEGACY_SLOTS];
static portMUX_TYPE s_mx = portMUX_INITIALIZER_UNLOCKED;

// the library as the STORE pages see it (the worker changes it, under s_mx)
static shop_slot_t s_lib[SS_NSLOTS];                // the slots (name "": empty)
static shop_slot_t s_libv[SS_NSLOTS];               // (send_rows, send_card: a copy, matched to the catalogue)

// the catalogue
static char *s_catbuf;
static cat_t s_cat;
static uint16_t *s_view;
static unsigned s_nview;
static volatile int s_wifi = W_NONE, s_catst = C_NONE;

// the worker
static SemaphoreHandle_t s_go;
static volatile int s_job;                          // the job running (J_NONE: idle); set by this task
static volatile bool s_quit, s_writing;            // leaving / a slot being written (the exit waits for it)
static net_ap_t s_aps[NET_SCAN_MAX];
static volatile int s_nap;
static uint8_t s_join;                              // J_JOIN: the network (s_aps)
static char s_pass[NET_PASS_MAX + 1];
static struct { uint16_t fw; uint8_t file; } s_q[QMAX];
static volatile unsigned s_qn, s_qi;               // installs asked / done (s_qi < s_qn: going on)

// what the worker has to say, for the launcher
static char s_say[48];
static uint8_t s_say_code;
static volatile uint32_t s_say_seq, s_info_seq, s_aps_seq;

static int64_t now_us(void) { return esp_timer_get_time(); }

// ---------------------------------------------------------------- the chip log (library_impl.c's format)
static char s_dl[DLINES][DLEN];
static int s_dn;

static void dlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void dlog(const char *fmt, ...) {
  char t[DLEN];
  uint32_t ms = (uint32_t)(esp_rtc_get_time_us() / 1000);
  int k = snprintf(t, sizeof t, "%3lu.%lu ", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 100));
  va_list ap;
  va_start(ap, fmt);
  if (k > 0 && k < (int)sizeof t) vsnprintf(t + k, sizeof t - k, fmt, ap);
  va_end(ap);
  taskENTER_CRITICAL(&s_mx);
  if (s_dn == DLINES) {
    memmove(s_dl[0], s_dl[1], (DLINES - 1) * DLEN);
    s_dn--;
  }
  memcpy(s_dl[s_dn++], t, DLEN);
  taskEXIT_CRITICAL(&s_mx);
}

static void dlog_save(void) {
  static char copy[DLINES][DLEN];
  int n;
  taskENTER_CRITICAL(&s_mx);
  n = s_dn;
  memcpy(copy, s_dl, (size_t)n * DLEN);
  taskEXIT_CRITICAL(&s_mx);
  nvs_set_blob(s_nvs, "dlog", copy, (size_t)n * DLEN);
  nvs_commit(s_nvs);
}

static void dlog_load(void) {
  size_t n = sizeof s_dl;
  s_dn = 0;
  if (nvs_get_blob(s_nvs, "dlog", s_dl, &n) == ESP_OK) s_dn = (int)(n / DLEN);
  for (int i = 0; i < s_dn; i++) s_dl[i][DLEN - 1] = 0;
}

// ---------------------------------------------------------------- pins
// The chip's own USB (USB-Serial-JTAG) lets go of D+/D-: in the FM-1 they are the FM-1's USB lines, and the ROM
// left its pull-up on (main.c does the same at its start).
static void release_usb_serial_jtag_pads(void) {
  uint32_t v = REG_READ(USB_SERIAL_JTAG_CONF0_REG);
  v |= USB_SERIAL_JTAG_PAD_PULL_OVERRIDE;
  v &= ~(USB_SERIAL_JTAG_DP_PULLUP | USB_SERIAL_JTAG_DP_PULLDOWN | USB_SERIAL_JTAG_DM_PULLUP |
         USB_SERIAL_JTAG_DM_PULLDOWN);
  v &= ~USB_SERIAL_JTAG_USB_PAD_ENABLE;
  REG_WRITE(USB_SERIAL_JTAG_CONF0_REG, v);
}

static void vbus_init(void) {
  gpio_config_t v = {.pin_bit_mask = 1ULL << PIN_VBUS, .mode = GPIO_MODE_INPUT,
                     .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_ENABLE,
                     .intr_type = GPIO_INTR_DISABLE};
  gpio_config(&v);
}

static bool vbus_present(void) {
  int high = 0;
  for (int i = 0; i < 3; i++) {
    high += gpio_get_level(PIN_VBUS);
    esp_rom_delay_us(200);
  }
  return high == 3;
}

// ---------------------------------------------------------------- frames to the launcher
static uint8_t s_out[256];
static int s_on;

static void fr_begin(uint8_t cmd) {
  s_on = 0;
  s_out[s_on++] = 0xF0;
  s_out[s_on++] = 0x7D;
  s_out[s_on++] = 0x46;
  s_out[s_on++] = 0x4C;
  s_out[s_on++] = cmd;
}
static void fr_u7(unsigned v) { if (s_on < (int)sizeof s_out - 1) s_out[s_on++] = (uint8_t)(v & 0x7F); }
static void fr_u14(unsigned v) { fr_u7(v >> 7); fr_u7(v); }
static void fr_u21(uint32_t v) { fr_u7(v >> 14); fr_u7(v >> 7); fr_u7(v); }
static void fr_text(const char *s, unsigned max) {   // printable ASCII, max letters
  for (unsigned k = 0; s && *s && k < max; s++)
    if (*s >= 0x20 && *s < 0x7F && s_on < (int)sizeof s_out - 2) {
      s_out[s_on++] = (uint8_t)*s;
      k++;
    }
}
static void fr_zero(void) { fr_u7(0); }
static void fr_end(void) {
  s_out[s_on++] = 0xF7;
  link_send(s_out, s_on);
}

static void send_status(int code, const char *text) {
  fr_begin(CMD_STATUS);
  fr_u7((unsigned)code);
  fr_text(text, 40);
  fr_end();
}

// The installs that still fit, an estimate shown in the launcher: the slots empty, but no more than the room left
// allows (ss_room: each counted at the largest slot's size). Not a limit: ss_save decides from the exact size. (ss_room
// reads the block map the worker may be changing: an install's blocks counted or not yet, the next S_INFO says it.)
static unsigned free_slots(void) {
  unsigned n = 0;
  taskENTER_CRITICAL(&s_mx);
  for (unsigned i = 0; i < SS_NSLOTS; i++) n += !s_lib[i].name[0];
  taskEXIT_CRITICAL(&s_mx);
  uint32_t room = ss_room(&s_ss);
  return room < n ? (unsigned)room : n;
}

// ---------------------------------------------------------------- the networks saved
// Up to WN_MAX, most recently joined first, in one NVS blob "wnets" (the password in plain text, as "wpass" was:
// PROTOCOL.md). Before 2026-12-11 one network: "wssid", "wpass" (moved into "wnets" at the start: wn_init).
// Their names are kept in RAM too (s_wns, under s_mx) for S_INFO and S_AP; the passwords only in the blob, read
// when a network is joined.
#define WN_MAX 8
typedef struct {
  char ssid[NET_SSID_MAX + 1];
  char pass[NET_PASS_MAX + 1];
} wnet_t;
static SemaphoreHandle_t s_wnmx;                    // the blob's read-change-write (the worker, the link task)
static wnet_t s_wbuf[WN_MAX];                       // (under s_wnmx; wiped after each use)
static char s_wns[WN_MAX][NET_SSID_MAX + 1];
static unsigned s_nwn;
static char s_joined[NET_SSID_MAX + 1];             // the network being joined or joined (under s_mx)

static unsigned wn_read(void) {                     // s_wbuf
  size_t n = sizeof s_wbuf;
  memset(s_wbuf, 0, sizeof s_wbuf);
  if (nvs_get_blob(s_nvs, "wnets", s_wbuf, &n) != ESP_OK) return 0;
  unsigned c = (unsigned)(n / sizeof(wnet_t));
  for (unsigned i = 0; i < c; i++) {
    s_wbuf[i].ssid[NET_SSID_MAX] = 0;
    s_wbuf[i].pass[NET_PASS_MAX] = 0;
  }
  return c;
}

static void wn_write(unsigned c) {                  // s_wbuf[0 .. c), then the names in RAM
  if (c) nvs_set_blob(s_nvs, "wnets", s_wbuf, c * sizeof(wnet_t));
  else nvs_erase_key(s_nvs, "wnets");
  nvs_commit(s_nvs);
  taskENTER_CRITICAL(&s_mx);
  for (unsigned i = 0; i < WN_MAX; i++) memcpy(s_wns[i], i < c ? s_wbuf[i].ssid : "", i < c ? sizeof s_wns[i] : 1);
  s_nwn = c;
  taskEXIT_CRITICAL(&s_mx);
}

static unsigned wn_drop(unsigned c, const char *ssid) {   // ssid out of s_wbuf[0 .. c); the count left
  for (unsigned i = 0; i < c; i++)
    if (!strcmp(s_wbuf[i].ssid, ssid)) {
      memmove(&s_wbuf[i], &s_wbuf[i + 1], (c - i - 1) * sizeof(wnet_t));
      memset(&s_wbuf[--c], 0, sizeof(wnet_t));
      i--;
    }
  return c;
}

static void wn_init(void) {
  s_wnmx = xSemaphoreCreateMutex();
  xSemaphoreTake(s_wnmx, portMAX_DELAY);
  unsigned c = wn_read();
  size_t n = NET_SSID_MAX, pn = NET_PASS_MAX + 1;
  if (!c && nvs_get_blob(s_nvs, "wssid", s_wbuf[0].ssid, &n) == ESP_OK && n &&
      nvs_get_str(s_nvs, "wpass", s_wbuf[0].pass, &pn) == ESP_OK) {   // the one network of before
    s_wbuf[0].ssid[n] = 0;
    c = 1;
    wn_write(c);
    nvs_erase_key(s_nvs, "wssid");
    nvs_erase_key(s_nvs, "wpass");
    nvs_commit(s_nvs);
  } else wn_write(c);
  memset(s_wbuf, 0, sizeof s_wbuf);
  xSemaphoreGive(s_wnmx);
}

static void wn_add(const char *ssid, const char *pass) {   // first in the list (the least recent goes when full)
  xSemaphoreTake(s_wnmx, portMAX_DELAY);
  unsigned c = wn_drop(wn_read(), ssid);
  if (c == WN_MAX) c--;
  memmove(&s_wbuf[1], &s_wbuf[0], c * sizeof(wnet_t));
  memset(&s_wbuf[0], 0, sizeof(wnet_t));
  snprintf(s_wbuf[0].ssid, sizeof s_wbuf[0].ssid, "%s", ssid);
  snprintf(s_wbuf[0].pass, sizeof s_wbuf[0].pass, "%s", pass);
  wn_write(c + 1);
  memset(s_wbuf, 0, sizeof s_wbuf);
  xSemaphoreGive(s_wnmx);
}

static void wn_forget(const char *ssid) {           // NULL: all
  xSemaphoreTake(s_wnmx, portMAX_DELAY);
  wn_write(ssid ? wn_drop(wn_read(), ssid) : 0);
  memset(s_wbuf, 0, sizeof s_wbuf);
  xSemaphoreGive(s_wnmx);
}

static bool wn_pass(const char *ssid, char *pass) { // ssid's password into pass (NET_PASS_MAX + 1); false: not saved
  bool found = false;
  xSemaphoreTake(s_wnmx, portMAX_DELAY);
  unsigned c = wn_read();
  for (unsigned i = 0; i < c && !found; i++)
    if (!strcmp(s_wbuf[i].ssid, ssid)) {
      memcpy(pass, s_wbuf[i].pass, NET_PASS_MAX + 1);
      found = true;
    }
  memset(s_wbuf, 0, sizeof s_wbuf);
  xSemaphoreGive(s_wnmx);
  return found;
}

static bool wn_saved(const char *ssid) {
  bool r = false;
  taskENTER_CRITICAL(&s_mx);
  for (unsigned i = 0; i < s_nwn && !r; i++) r = !strcmp(s_wns[i], ssid);
  taskEXIT_CRITICAL(&s_mx);
  return r;
}

// S_INFO: WiFi state, catalogue state, entries (2), free slots, installs waiting, categories, networks saved, a name
// (the network being joined or joined; else the one joined last)
static void send_info(void) {
  char ssid[NET_SSID_MAX + 1];
  unsigned nwn;
  taskENTER_CRITICAL(&s_mx);
  memcpy(ssid, s_wifi == W_JOINING || s_wifi == W_UP ? s_joined : s_wns[0], sizeof ssid);
  nwn = s_nwn;
  taskEXIT_CRITICAL(&s_mx);
  if (!nwn && s_wifi != W_JOINING && s_wifi != W_UP) ssid[0] = 0;
  fr_begin(S_INFO);
  fr_u7((unsigned)s_wifi);
  fr_u7((unsigned)s_catst);
  fr_u14(s_catst == C_READY ? s_cat.nfw : 0);
  fr_u7(free_slots());
  fr_u7(s_qn - s_qi);
  fr_u7(s_catst == C_READY ? s_cat.ncats : 0);
  fr_u7(nwn);
  fr_text(ssid, NET_SSID_MAX);
  fr_end();
}

// ---------------------------------------------------------------- the worker
static void say(int code, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(int code, const char *fmt, ...) {
  char t[sizeof s_say];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(t, sizeof t, fmt, ap);
  va_end(ap);
  taskENTER_CRITICAL(&s_mx);
  memcpy(s_say, t, sizeof t);
  s_say_code = (uint8_t)code;
  s_say_seq++;
  taskEXIT_CRITICAL(&s_mx);
}

static void info_due(void) { s_info_seq++; }

static void lib_refresh(void) {
  static shop_slot_t lib[SS_NSLOTS];    // (the worker's)
  memset(lib, 0, sizeof lib);
  for (unsigned i = 0; i < SS_NSLOTS; i++) {
    lib[i].match = -1;
    if (ss_used(&s_ss, i)) {
      const ss_meta_t *m = ss_meta(&s_ss, i);
      snprintf(lib[i].name, sizeof lib[i].name, "%s", m->name[0] ? m->name : "?");   // ("?": used, no name)
      snprintf(lib[i].maker, sizeof lib[i].maker, "%s", m->maker);
      lib[i].crc = m->code_crc;
    } else if (i < LEGACY_SLOTS && s_legacy[i])
      snprintf(lib[i].name, sizeof lib[i].name, "%s", "(older layout)");
  }
  taskENTER_CRITICAL(&s_mx);
  memcpy(s_lib, lib, sizeof lib);
  taskEXIT_CRITICAL(&s_mx);
}

static const char *s_what;    // a download's name, for its progress
static unsigned s_pct;

static bool progress(void *ctx, uint32_t got, uint32_t total) {
  (void)ctx;
  unsigned pct = total ? (unsigned)((uint64_t)got * 100 / total) : 0;
  if (pct != s_pct) {
    s_pct = pct;
    say(1, "%s %u%%", s_what, pct);
  }
  return !s_quit;
}

static void catalogue(void) {
  s_catst = C_LOADING;
  info_due();
  s_what = "Catalogue";
  s_pct = 101;
  say(1, "Catalogue...");
  uint32_t len = 0;
  int e = net_get(CATALOG_URL, (uint8_t *)s_catbuf, CAT_CAP - 1, &len, progress, NULL);
  const char *why = e != NET_OK ? net_text(e) : cat_parse(&s_cat, s_catbuf, len);
  if (why) {
    s_catst = C_FAILED;
    dlog("Store: catalogue: %s", why);
    say(2, "Catalogue: %s", why);
  } else {
    s_catst = C_READY;
    dlog("Store: catalogue %u", s_cat.nfw);
    say(0, "%u firmwares", s_cat.nfw);
  }
  info_due();
}

static bool join(const char *ssid, const char *pass, bool save) {
  taskENTER_CRITICAL(&s_mx);
  snprintf(s_joined, sizeof s_joined, "%s", ssid);
  taskEXIT_CRITICAL(&s_mx);
  s_wifi = W_JOINING;
  info_due();
  say(1, "Joining the network...");     // (never its name: the log and the status stay free of it)
  int e = net_start();
  if (e == NET_OK) e = net_connect(ssid, pass, JOIN_MS);
  if (e != NET_OK) {
    s_wifi = W_FAILED;
    dlog("Store: WiFi: %s", net_text(e));
    say(2, "WiFi: %s", net_text(e));
    info_due();
    return false;
  }
  if (save) wn_add(ssid, pass);                // (first in the list: the most recent)
  s_wifi = W_UP;
  dlog("Store: WiFi up");
  say(0, "Connected");
  info_due();
  return true;
}

// The first slot free (not in use, not an older-layout slot), -1 none.
static int slot_free(void) {
  for (unsigned i = 0; i < SS_NSLOTS; i++)
    if (!ss_used(&s_ss, i) && !(i < LEGACY_SLOTS && s_legacy[i])) return (int)i;
  return -1;
}

static int name_cmp(const char *a, const char *b) {
  for (;; a++, b++) {
    int x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
    if (x != y || !x) return x - y;
  }
}

// name, or "name 2" .. "name 9" when a slot already has it (a firmware installed again, a newer version)
static void unique(char *name) {
  char base[SHOP_NAME_MAX + 1];
  snprintf(base, sizeof base, "%s", name);
  size_t b = strlen(base) > SHOP_NAME_MAX - 2 ? SHOP_NAME_MAX - 2 : strlen(base);
  for (int n = 2; n <= 10; n++) {
    bool taken = false;
    for (unsigned i = 0; i < SS_NSLOTS && !taken; i++)
      taken = ss_used(&s_ss, i) && !name_cmp(ss_meta(&s_ss, i)->name, name);
    if (!taken || n == 10) return;
    memcpy(name, base, b);
    name[b] = ' ';
    name[b + 1] = (char)('0' + n);
    name[b + 2] = 0;
  }
}

static uint16_t image_kb(const uint8_t *img) {   // (library_impl.c image_kb)
  uint32_t n = 0;
  for (uint32_t s = 0x4000u; s < 0xFF000u; s += 0x1000u) {
    const uint32_t *w = (const uint32_t *)&img[s];
    for (uint32_t i = 0; i < 0x1000u / 4; i++)
      if (w[i] != 0xFFFFFFFFu) { n++; break; }
  }
  return (uint16_t)(n * 4);
}

// The library keeps "current" (the firmware it opened from) as a slot holding the same image (NVS "curslot",
// "cursum": library_impl.c current_in_slot). Before an update writes over that slot, img (its image) goes to the
// current partition, as library_impl.c persist_current does: written and read back first, then "curslot" cleared.
// The library then finds it there, under the same details (NVS 'c'). A power cut between leaves it as a slot.
static const char *keep_current(unsigned slot, uint32_t raw_crc, const uint8_t *img) {
  uint8_t cs = 0xFF;
  uint32_t sum = 0;
  nvs_get_u8(s_nvs, "curslot", &cs);
  nvs_get_u32(s_nvs, "cursum", &sum);
  if (cs != slot || sum != raw_crc) return NULL;   // (not "current", or no longer its image)
  if (!p_cur) return "No current partition";
  static uint8_t tmp[4096];
  for (uint32_t o = 0; o < SS_RAW_SIZE; o += sizeof tmp) {
    if (esp_partition_read(p_cur, o, tmp, sizeof tmp) != ESP_OK) return "Flash error";
    if (!memcmp(tmp, &img[o], sizeof tmp)) continue;
    if (esp_partition_erase_range(p_cur, o, sizeof tmp) != ESP_OK ||
        esp_partition_write(p_cur, o, &img[o], sizeof tmp) != ESP_OK ||
        esp_partition_read(p_cur, o, tmp, sizeof tmp) != ESP_OK || memcmp(tmp, &img[o], sizeof tmp))
      return "Flash error";
  }
  nvs_set_u8(s_nvs, "curslot", 0xFF);
  if (nvs_commit(s_nvs) != ESP_OK) return "Flash error";
  dlog("Store: current moved out of slot %u", slot + 1);
  return NULL;
}

// One install: the package downloaded, checked against the catalogue's SHA-256 and by fwsc_check, made into a slot
// image over the launcher's (the same as a computer's install over it: the FM-1's boot area, its data and key_mac
// stay), stored in the first slot free. An update (shop_update_slot: a slot holds another build of it) goes over
// that slot's image instead, into that slot, which keeps its name, maker and rating. NULL, or what is wrong.
// *slot: where it went; *upd: an update.
static const char *install_one(unsigned fwi, unsigned fi, const char *tag, int *slot, bool *upd) {
  const cat_fw_t *fw = &s_cat.fw[fwi];
  const cat_file_t *f = &s_cat.file[fw->file0 + fi];
  static shop_slot_t lib[SS_NSLOTS];          // (the worker's)
  taskENTER_CRITICAL(&s_mx);
  memcpy(lib, s_lib, sizeof lib);
  taskEXIT_CRITICAL(&s_mx);
  shop_lib_match(&s_cat, lib, SS_NSLOTS);
  int u = shop_update_slot(&s_cat, fwi, lib, SS_NSLOTS);
  *upd = u >= 0;
  *slot = *upd ? u : slot_free();
  if (*slot < 0) return "Library full";
  // (the room: only ss_save knows it, from the image compressed, after the download and before it writes anything.
  // No estimate refuses one here: a 400 KB firmware with 800 KB free goes in. Not enough: "Library full", nothing
  // written, the download for nothing.)
  if (!shop_file_ok(f)) return "Needs a computer";
  ss_meta_t old;
  if (*upd) {
    // an update: over the slot's own image (as a computer's install over that firmware: its saved data stays),
    // read before the download (ss_load works in the buffers the package then takes)
    old = *ss_meta(&s_ss, (unsigned)*slot);
    say(1, "%s: reading slot %d", tag, *slot + 1);
    if (ss_load(&s_ss, (unsigned)*slot, s_img) != SS_OK) return "Slot unreadable";
  } else {
    uint8_t lan = 0;
    nvs_get_u8(s_nvs, "lanok", &lan);
    if (!lan) return "No launcher kept";
  }
  // the package and fwsc_check's copy: in the slot store's buffers when they fit (they are free until ss_save)
  bool own = f->size > SS_RAW_SIZE;
  uint8_t *pkg = own ? heap_caps_malloc(f->size, MALLOC_CAP_SPIRAM) : s_ss.zbuf;
  uint8_t *work = own ? heap_caps_malloc(f->size, MALLOC_CAP_SPIRAM) : s_ss.vbuf;
  const char *why = NULL;
  if (!pkg || !work) { why = "Out of memory"; goto out; }
  char url[300];
  cat_url(fw, f, url, sizeof url);
  s_what = tag;
  s_pct = 101;
  say(1, "%s...", tag);
  uint32_t len = 0;
  int e = net_get(url, pkg, f->size, &len, progress, NULL);
  if (e != NET_OK) { why = net_text(e); goto out; }
  if (len != f->size) { why = "Wrong size"; goto out; }
  uint8_t h[32];
  size_t hl = 0;
  if (psa_hash_compute(PSA_ALG_SHA_256, pkg, len, h, sizeof h, &hl) != PSA_SUCCESS || hl != 32 ||
      memcmp(h, f->sha256, 32)) {
    why = "Download damaged";
    goto out;
  }
  say(1, "%s: checking", tag);
  fwsc_info_t info;
  why = fwsc_check(pkg, len, work, CHIP_KEY, &info);
  if (why) goto out;
  if (info.extra) { why = "Needs a computer"; goto out; }
  if (*upd) {
    why = keep_current((unsigned)*slot, old.raw_crc, s_img);   // (s_img: still the slot's image)
    if (why) goto out;
  } else if (esp_partition_read(p_lan, 0, s_img, SS_RAW_SIZE) != ESP_OK) {
    why = "Launcher unreadable";
    goto out;
  }
  fwsc_image(&info, s_img);
  if (own) {
    heap_caps_free(pkg);
    heap_caps_free(work);
  }
  pkg = work = NULL;
  ss_meta_t m;
  memset(&m, 0, sizeof m);
  m.code_crc = ss_crc32(&s_img[CODE_START], CODE_END - CODE_START);
  m.kb = image_kb(s_img);
  uint16_t seq = 0;
  nvs_get_u16(s_nvs, "seq", &seq);
  m.seq = (uint16_t)(seq + 1);
  m.ver = 0;                                  // (its bcdDevice: learned when it first runs, library_impl.c)
  if (*upd) {                                 // the slot's name, maker and rating stay (the user's, maybe)
    memcpy(m.name, old.name, sizeof m.name);
    memcpy(m.maker, old.maker, sizeof m.maker);
    m.rating = old.rating;
  } else {
    shop_name(m.name, fw->name);
    if (!m.name[0]) snprintf(m.name, sizeof m.name, "%s", "Store");
    unique(m.name);
    shop_name(m.maker, fw->author);
  }
  say(1, "%s: storing", tag);
  s_writing = true;
  int r = ss_save(&s_ss, (unsigned)*slot, s_img, &m);
  if (r == SS_OK) {
    nvs_set_u16(s_nvs, "seq", m.seq);
    nvs_commit(s_nvs);
  }
  s_writing = false;
  lib_refresh();
  if (r != SS_OK)
    why = r == SS_E_FULL ? "Library full" : r == SS_E_IO ? "Flash error" : "Store error";
out:
  if (own) {
    heap_caps_free(pkg);
    heap_caps_free(work);
  }
  return why;
}

// The install queue, in order, until it is empty. Ends the job (s_job) in the same step as it finds the queue empty,
// so that an install asked meanwhile either is taken here or starts the job again (handle, S_INSTALL).
static void installs(void) {
  unsigned ok = 0, bad = 0;
again:
  for (;;) {
    unsigned i, n;
    uint16_t fwi = 0;
    uint8_t fi = 0;
    taskENTER_CRITICAL(&s_mx);
    i = s_qi;
    n = s_qn;
    if (i < n) {
      fwi = s_q[i].fw;
      fi = s_q[i].file;
    }
    taskEXIT_CRITICAL(&s_mx);
    if (i >= n || s_quit) break;
    char name[SHOP_NAME_MAX + 1], tag[48];
    shop_name(name, s_cat.fw[fwi].name);
    snprintf(tag, sizeof tag, "%u/%u %s", i + 1, n, name);
    int slot = -1;
    bool upd = false;
    const char *why = install_one(fwi, fi, tag, &slot, &upd);
    if (why) {
      bad++;
      dlog("Store: %.14s: %.16s", name, why);
      say(2, "%.12s: %s", name, why);
    } else {
      ok++;
      dlog("Store: %.18s %s %d", name, upd ? "updated" : "in", slot + 1);
      say(i + 1 < n ? 1 : 0, upd ? "%s updated (slot %d)" : "%s in slot %d", name, slot + 1);
    }
    taskENTER_CRITICAL(&s_mx);
    s_qi = i + 1;
    taskEXIT_CRITICAL(&s_mx);
    info_due();
  }
  dlog_save();
  if (ok + bad > 1) {
    if (bad) say(2, "%u installed, %u failed", ok, bad);
    else say(0, "%u installed", ok);
  }
  bool more;
  taskENTER_CRITICAL(&s_mx);
  more = s_qi < s_qn && !s_quit;
  if (!more) {
    s_qi = s_qn = 0;
    s_job = J_NONE;
  }
  taskEXIT_CRITICAL(&s_mx);
  info_due();
  if (more) goto again;
}

// After a scan of n networks (s_aps): none heard, or only weak ones, says the antenna may be off (the chip cannot
// sense it: a guess from what it hears). True when it said so.
static bool antenna_hint(int n) {
  if (n <= 0) {
    dlog("Store: no network heard");
    say(2, "No network heard: is the antenna on?");
    return true;
  }
  if (s_aps[0].rssi < NET_WEAK_DBM) {        // (the strongest first)
    dlog("Store: weak networks only (%d dBm)", s_aps[0].rssi);
    say(2, "Weak signal: is the antenna on?");
    return true;
  }
  return false;
}

// At the start: the networks in range (their list then goes to the WiFi page as a scan's), and the strongest one
// saved joined with its password; the next ones saved if that fails. None: W_FAILED (the WiFi page).
static void auto_join(void) {
  say(1, "Looking for networks...");
  int e = net_start();
  int n = e == NET_OK ? net_scan(s_aps, NET_SCAN_MAX) : e;
  s_nap = n > 0 ? n : 0;
  s_aps_seq++;
  bool tried = false;
  for (int i = 0; i < s_nap; i++) {           // (net_scan: strongest first)
    bool seen = false;                        // (one network may answer from several points)
    for (int k = 0; k < i && !seen; k++) seen = !strcmp(s_aps[k].ssid, s_aps[i].ssid);
    char pass[NET_PASS_MAX + 1];
    if (seen || !s_aps[i].ssid[0] || !wn_pass(s_aps[i].ssid, pass)) continue;
    tried = true;
    bool ok = join(s_aps[i].ssid, pass, true);
    memset(pass, 0, sizeof pass);
    if (ok) {
      if (s_catst != C_READY) catalogue();
      return;
    }
  }
  if (tried) return;                          // (join said why)
  s_wifi = W_FAILED;
  if (n < 0) {
    dlog("Store: WiFi: %s", net_text(n));
    say(2, "WiFi: %s", net_text(n));
  } else if (!antenna_hint(n)) {
    dlog("Store: no network saved in range");
    say(2, "No saved network here");
  }
  info_due();
}

static void worker(void *arg) {
  (void)arg;
  for (;;) {
    xSemaphoreTake(s_go, portMAX_DELAY);
    int j = s_job;
    switch (j) {
      case J_CONNECT:
        auto_join();
        break;
      case J_SCAN: {
        say(1, "Looking for networks...");
        int e = net_start();
        int n = e == NET_OK ? net_scan(s_aps, NET_SCAN_MAX) : e;
        s_nap = n > 0 ? n : 0;
        s_aps_seq++;
        if (n < 0) say(2, "WiFi: %s", net_text(n));
        else if (!antenna_hint(n)) say(0, "%d networks", n);
        break;
      }
      case J_JOIN:
        if (join(s_aps[s_join].ssid, s_pass, true) && s_catst != C_READY) catalogue();
        memset(s_pass, 0, sizeof s_pass);
        break;
      case J_CATALOG:
        catalogue();
        break;
      case J_INSTALL:
        installs();                             // (it ends the job itself)
        break;
      default:
        break;
    }
    if (j != J_INSTALL) s_job = J_NONE;
  }
}

// Starts job j if the worker is free. False: it is busy (what with, said to the launcher).
static bool start(int j) {
  if (s_job != J_NONE) {
    send_status(2, s_job == J_INSTALL ? "Busy: installing" : "Busy: please wait");
    return false;
  }
  s_job = j;
  xSemaphoreGive(s_go);
  return true;
}

// ---------------------------------------------------------------- the launcher's requests
// s_libv: the slots now, each matched to the catalogue by its identity CRC
static void lib_view(void) {
  taskENTER_CRITICAL(&s_mx);
  memcpy(s_libv, s_lib, sizeof s_libv);
  taskEXIT_CRITICAL(&s_mx);
  shop_lib_match(&s_cat, s_libv, SS_NSLOTS);
}

static void send_rows(unsigned pos, unsigned count) {
  lib_view();
  for (unsigned p = pos; p < pos + count && p < s_nview; p++) {
    unsigned fwi = s_view[p], fl = shop_flags(&s_cat, fwi, s_libv, SS_NSLOTS);
    for (unsigned k = s_qi; k < s_qn; k++)
      if (s_q[k].fw == fwi) fl |= ROW_QUEUED;
    const cat_fw_t *fw = &s_cat.fw[fwi];
    fr_begin(S_ROW);
    fr_u14(p);
    fr_u14(fwi);
    fr_u21(fw->stars > 0x1FFFFF ? 0x1FFFFF : fw->stars);
    fr_u7(fl);
    fr_text(fw->name, 30);
    fr_zero();
    fr_text(fw->author, 24);
    fr_end();
  }
}

static void send_card(unsigned fwi) {
  lib_view();
  const cat_fw_t *fw = &s_cat.fw[fwi];
  int first = shop_first_file(&s_cat, fwi);
  fr_begin(S_CARDI);
  fr_u14(fwi);
  fr_u21(fw->stars > 0x1FFFFF ? 0x1FFFFF : fw->stars);
  fr_u7(shop_flags(&s_cat, fwi, s_libv, SS_NSLOTS));
  fr_u7(fw->nfiles);
  fr_u7(first < 0 ? 0x7F : (unsigned)first);
  fr_text(fw->name, 30);
  fr_zero();
  fr_text(fw->author, 30);
  fr_zero();
  fr_text(fw->version, 20);
  fr_zero();
  fr_text(fw->date, 10);
  fr_zero();
  fr_text(fw->license, 20);
  fr_end();
  const char *d = fw->desc;                 // in parts of 60 letters at most, part 0 first
  unsigned part = 0, len = (unsigned)strlen(d);
  do {
    unsigned n = len > 60 ? 60 : len;
    fr_begin(S_DESC);
    fr_u14(fwi);
    fr_u7(part++);
    fr_u7(len <= 60 ? 1 : 0);                // the last part
    for (unsigned i = 0; i < n; i++) fr_u7(d[i] >= 0x20 && d[i] < 0x7F ? (unsigned)d[i] : ' ');
    fr_end();
    d += n;
    len -= n;
  } while (len && part < 8);
  for (unsigned i = 0; i < fw->nfiles && i < 16; i++) {
    const cat_file_t *f = &s_cat.file[fw->file0 + i];
    fr_begin(S_FILE);
    fr_u14(fwi);
    fr_u7(i);
    fr_u7(shop_file_ok(f) ? 1 : 0);
    fr_u14((f->size + 1023) / 1024);
    fr_text(f->label[0] ? f->label : f->file, 30);
    fr_end();
  }
}

static void handle(const uint8_t *f, int n) {
  uint8_t cmd = f[4];
  const uint8_t *a = f + 5;
  int na = n - 6;                               // the bytes between cmd and F7
  switch (cmd) {
    case CMD_HELLO:
    case S_STATE:
      send_info();
      break;
    case S_SCAN:
      start(J_SCAN);
      break;
    case S_JOIN: {
      if (na < 1 || a[0] >= s_nap) { send_status(2, "Scan again"); break; }
      if (s_job != J_NONE) { start(J_JOIN); break; }   // (says busy)
      int k = 0;
      for (int i = 1; i < na && k < NET_PASS_MAX; i++)
        if (a[i] >= 0x20 && a[i] < 0x7F) s_pass[k++] = (char)a[i];
      s_pass[k] = 0;
      if (!s_aps[a[0]].open && !k && !wn_pass(s_aps[a[0]].ssid, s_pass)) {   // (none typed: the one saved)
        send_status(2, "Type the password");
        break;
      }
      if (!s_aps[a[0]].open && strlen(s_pass) < 8) {
        memset(s_pass, 0, sizeof s_pass);
        send_status(2, "8 letters at least");
        break;
      }
      if (s_aps[a[0]].open) s_pass[0] = 0;
      s_join = a[0];
      start(J_JOIN);
      break;
    }
    case S_VIEW: {
      if (s_catst != C_READY) { send_status(2, "No catalogue yet"); break; }
      char filt[SHOP_FILTER_MAX + 1];
      int k = 0;
      for (int i = 2; i < na && k < (int)SHOP_FILTER_MAX; i++)
        if (a[i] >= 0x20 && a[i] < 0x7F) filt[k++] = (char)a[i];
      filt[k] = 0;
      unsigned sort = na > 0 ? a[0] : SHOP_POPULAR, cat = na > 1 ? a[1] : SHOP_ALL;
      if (cat == SHOP_LIB) lib_view();          // (s_libv: the slots now, matched)
      s_nview = shop_view(&s_cat, s_view, sort, cat, filt, s_libv, SS_NSLOTS);
      fr_begin(S_COUNT);
      fr_u14(s_nview);
      fr_u7(sort);
      fr_u7(cat);
      fr_end();
      break;
    }
    case S_ROWS:
      if (s_catst == C_READY && na >= 3) send_rows((unsigned)a[0] << 7 | a[1], a[2] > 16 ? 16 : a[2]);
      break;
    case S_CARD:
      if (s_catst == C_READY && na >= 2 && ((unsigned)a[0] << 7 | a[1]) < s_cat.nfw) send_card((unsigned)a[0] << 7 | a[1]);
      break;
    case S_INSTALL: {
      unsigned fwi = na >= 3 ? (unsigned)a[0] << 7 | a[1] : 0xFFFF, fi = na >= 3 ? a[2] : 0;
      if (s_catst != C_READY || fwi >= s_cat.nfw) { send_status(2, "No such firmware"); break; }
      if (fi == 0x7F) {                         // the first file the chip can install
        int k = shop_first_file(&s_cat, fwi);
        if (k < 0) { send_status(2, "Needs a computer"); break; }
        fi = (unsigned)k;
      }
      if (fi >= s_cat.fw[fwi].nfiles) { send_status(2, "No such file"); break; }
      if (!shop_file_ok(&s_cat.file[s_cat.fw[fwi].file0 + fi])) { send_status(2, "Needs a computer"); break; }
      bool there = false, added = false, idle, other;
      unsigned left;
      taskENTER_CRITICAL(&s_mx);                 // (with the worker's end of the queue: installs)
      other = s_job != J_NONE && s_job != J_INSTALL;
      for (unsigned k = s_qi; k < s_qn; k++) there |= s_q[k].fw == fwi;
      if (!other && !there && s_qn < QMAX) {
        s_q[s_qn].fw = (uint16_t)fwi;
        s_q[s_qn].file = (uint8_t)fi;
        s_qn++;
        added = true;
      }
      left = s_qn - s_qi;
      idle = s_job == J_NONE;
      taskEXIT_CRITICAL(&s_mx);
      if (other) { send_status(2, "Busy: please wait"); break; }
      if (!there && !added) { send_status(2, "Queue full: wait"); break; }
      if (idle) start(J_INSTALL);
      else if (added) {
        char t[40];
        snprintf(t, sizeof t, "Queued (%u waiting)", left);
        send_status(1, t);
      }
      send_info();
      break;
    }
    case S_EXIT:
      s_quit = true;
      break;
    case S_FORGET:                              // <network (S_AP index)>: that one; nothing: all
      if (na >= 1 && (a[0] >= s_nap || !wn_saved(s_aps[a[0]].ssid))) { send_status(2, "Not saved"); break; }
      wn_forget(na >= 1 ? s_aps[a[0]].ssid : NULL);
      dlog(na >= 1 ? "Store: network forgotten" : "Store: networks forgotten");
      send_status(0, na >= 1 ? "Network forgotten" : "All networks forgotten");
      s_aps_seq++;                              // (the list again: its SAVED tags)
      send_info();
      break;
    case S_CATS:
      if (s_catst == C_READY)
        for (unsigned i = 0; i < s_cat.ncats; i++) {
          fr_begin(S_CAT);
          fr_u7(i);
          fr_text(s_cat.cat[i], 16);
          fr_end();
        }
      break;
    case S_RELOAD:
      if (s_wifi != W_UP) { send_status(2, "No WiFi"); break; }
      if (s_job != J_NONE) { start(J_CATALOG); break; }   // (says busy)
      s_catst = C_LOADING;                              // (no row served from now on: the buffer is rewritten)
      start(J_CATALOG);
      break;
    default:
      break;
  }
}

// What the worker said since, to the launcher (its progress at most every 150 ms; an end always).
static void tell(void) {
  static uint32_t said, infod, apsd;
  static int64_t at;
  if (s_say_seq != said) {
    char t[sizeof s_say];
    uint8_t code;
    uint32_t seq;
    taskENTER_CRITICAL(&s_mx);
    memcpy(t, s_say, sizeof t);
    code = s_say_code;
    seq = s_say_seq;
    taskEXIT_CRITICAL(&s_mx);
    if (code != 1 || now_us() - at >= 150000) {
      said = seq;
      at = now_us();
      send_status(code, t);
    }
  }
  if (s_aps_seq != apsd) {
    apsd = s_aps_seq;
    for (int i = 0; i < s_nap; i++) {
      fr_begin(S_AP);
      fr_u7((unsigned)i);
      fr_u7(s_aps[i].rssi < 0 ? (unsigned)(-s_aps[i].rssi) & 0x7F : 0);
      fr_u7((s_aps[i].open ? 1u : 0u) | (s_aps[i].ssid[0] && wn_saved(s_aps[i].ssid) ? 2u : 0u));   // bit 1: saved
      fr_text(s_aps[i].ssid, NET_SSID_MAX);
      fr_end();
    }
    fr_begin(S_AP);                             // the end of the list: index 7F, how many
    fr_u7(0x7F);
    fr_u7((unsigned)s_nap);
    fr_end();
  }
  if (s_info_seq != infod) {
    infod = s_info_seq;
    send_info();
  }
}

// ---------------------------------------------------------------- start and end
static void back(const char *why) {
  if (why) dlog("Store: %s", why);
  dlog("Store: back to the library");
  if (s_nvs) dlog_save();
  send_status(1, "Back to the library...");
  link_close();
  fflush(stdout);
  vTaskDelay(pdMS_TO_TICKS(50));
  esp_restart();                 // (never confirmed: the bootloader starts the main firmware)
}

static int st_read(void *c, uint32_t off, void *buf, uint32_t n) {
  (void)c;
  return esp_partition_read(p_slots, off, buf, n) != ESP_OK;
}
static int st_erase(void *c, uint32_t off, uint32_t n) {
  (void)c;
  return esp_partition_erase_range(p_slots, off, n) != ESP_OK;
}
static int st_write(void *c, uint32_t off, const void *buf, uint32_t n) {
  (void)c;
  return esp_partition_write(p_slots, off, buf, n) != ESP_OK;
}
static int st_dir_get(void *c, unsigned i, uint16_t *b) {   // NVS "h0".."h31" (library_impl.c)
  (void)c;
  char k[8];
  snprintf(k, sizeof k, "h%u", i);
  *b = SS_NONE;
  esp_err_t e = nvs_get_u16(s_nvs, k, b);
  if (e == ESP_ERR_NVS_NOT_FOUND) { *b = SS_NONE; return 0; }
  return e != ESP_OK;
}
static int st_dir_set(void *c, unsigned i, uint16_t b) {
  (void)c;
  char k[8];
  snprintf(k, sizeof k, "h%u", i);
  return nvs_set_u16(s_nvs, k, b) != ESP_OK || nvs_commit(s_nvs) != ESP_OK;
}
static int st_jrnl_get(void *c, uint64_t *v) {
  (void)c;
  *v = 0;
  esp_err_t e = nvs_get_u64(s_nvs, "swp", v);
  if (e == ESP_ERR_NVS_NOT_FOUND) { *v = 0; return 0; }
  return e != ESP_OK;
}
static int st_jrnl_set(void *c, uint64_t v) {
  (void)c;
  return nvs_set_u64(s_nvs, "swp", v) != ESP_OK || nvs_commit(s_nvs) != ESP_OK;
}
static void st_yield(void *c) { (void)c; vTaskDelay(1); }

// NVS, the partitions, the buffers, the slot store as the main firmware keeps it. NULL, or what is wrong.
static const char *setup(void) {
  esp_err_t e = nvs_flash_init();
  if (e != ESP_OK) return "NVS";                // (never erased here: it is the main firmware's)
  if (nvs_open("fm1lib", NVS_READWRITE, &s_nvs) != ESP_OK) { s_nvs = 0; return "NVS"; }
  dlog_load();
  dlog("Store: start");
  p_slots = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x43, "slots");
  p_lan = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x42, "launcher");
  p_cur = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x41, "current");
  if (!p_slots || !p_lan || p_slots->size > SS_MAX_BLOCKS * SS_BLOCK) return "No slots partition";
  if (psa_crypto_init() != PSA_SUCCESS) return "Crypto";
  s_catbuf = heap_caps_malloc(CAT_CAP, MALLOC_CAP_SPIRAM);
  s_cat.fw = heap_caps_malloc(MAX_FW * sizeof(cat_fw_t), MALLOC_CAP_SPIRAM);
  s_cat.file = heap_caps_malloc(MAX_FILE * sizeof(cat_file_t), MALLOC_CAP_SPIRAM);
  s_cat.cap_fw = MAX_FW;
  s_cat.cap_file = MAX_FILE;
  s_view = heap_caps_malloc(MAX_FW * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
  s_img = heap_caps_malloc(SS_RAW_SIZE, MALLOC_CAP_SPIRAM);
  s_ss.zbuf = heap_caps_malloc(SS_ZCAP, MALLOC_CAP_SPIRAM);
  s_ss.vbuf = heap_caps_malloc(SS_RAW_SIZE, MALLOC_CAP_SPIRAM);
  s_ss.tdefl = heap_caps_malloc(sizeof(tdefl_compressor), MALLOC_CAP_SPIRAM);
  s_ss.tinfl = heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM);
  if (!s_catbuf || !s_cat.fw || !s_cat.file || !s_view || !s_img || !s_ss.zbuf || !s_ss.vbuf || !s_ss.tdefl ||
      !s_ss.tinfl)
    return "PSRAM";
  s_ss.read = st_read;
  s_ss.erase = st_erase;
  s_ss.write = st_write;
  s_ss.dir_get = st_dir_get;
  s_ss.dir_set = st_dir_set;
  s_ss.jrnl_get = st_jrnl_get;
  s_ss.jrnl_set = st_jrnl_set;
  s_ss.yield = st_yield;
  s_ss.sfc = true;
  s_ss.sfc_key = CHIP_KEY;
  s_ss.nblocks = p_slots->size / SS_BLOCK;
  if (ss_mount(&s_ss) != SS_OK) return "Slot store";
  // older-layout slots (library_impl.c lib_init): kept out of the allocations, never written here
  for (unsigned i = 0; i < LEGACY_SLOTS; i++) {
    char k[8];
    uint8_t used = 0;
    snprintf(k, sizeof k, "u%u", i);
    nvs_get_u8(s_nvs, k, &used);
    s_legacy[i] = used && !ss_used(&s_ss, i);
    if (s_legacy[i]) ss_reserve(&s_ss, i * (SS_RAW_SIZE / SS_BLOCK), SS_RAW_SIZE / SS_BLOCK, true);
  }
  lib_refresh();
  return NULL;
}

#ifndef STORE_BENCH
#define STORE_BENCH 0     // 1: the devkit's console bench (mode N, bench.c) instead of the launcher's pages
#endif

#if STORE_BENCH
#include "driver/uart.h"
#endif

void app_main(void) {
  release_usb_serial_jtag_pads();
#if STORE_BENCH
  uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0);
  printf("\nFM-1 Switcher store program, bench: N=network test, Q=back to the main firmware\n");
  for (;;) {
    uint8_t ch;
    if (uart_read_bytes(UART_NUM_0, &ch, 1, portMAX_DELAY) != 1) continue;
    if (ch == 'N' || ch == 'n') { net_bench(); printf("\n== END ==\n"); }
    else if (ch == 'Q' || ch == 'q') esp_restart();
  }
#endif
  vbus_init();
  if (vbus_present()) back("computer on USB-C");
  const char *why = setup();
  if (why) back(why);
  if (!link_start()) back("USB host");
  // the launcher asked for the store, so the FM-1 runs it: it enumerates again now that the host is up
  char prod[33];
  if (!link_open(LINK_WAIT_MS, prod, sizeof prod)) back("launcher not on USB");
  if (strcmp(prod, LAUNCHER_PRODUCT) && strcmp(prod, LAUNCHER_PRODUCT_OLD)) back("not the launcher on USB");
  s_go = xSemaphoreCreateBinary();
  if (!s_go || xTaskCreatePinnedToCore(worker, "store", 16384, NULL, 4, NULL, 1) != pdPASS) back("no worker");
  wn_init();
  send_info();
  if (s_nwn) start(J_CONNECT);                  // (networks saved: the one in range joined at once)
  uint8_t f[LINK_FRAME_MAX];
  for (;;) {
    int n = link_poll(f, 10);
    if (n < 0) back("launcher gone");
    if (n > 0) handle(f, n);
    tell();
    if (vbus_present()) back("computer on USB-C");
    if (s_quit && !s_writing) back(NULL);
  }
}
