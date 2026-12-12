// Library mode and launcher capture. Included by main.c (it uses its statics):
// the USB_KEY / ROM / loader / write path there, the slots, the USB-MIDI host
// and the start-up gesture here. Protocol: launcher/PROTOCOL.md.
//
// Mode B (the real behaviour): the FM-1 starts normally. The devkit, as the
// USB host, watches each firmware that starts:
//   - it reads the firmware's USB names (product, manufacturer, bcdDevice);
//   - for GESTURE_MS it listens to the firmware's USB-MIDI output: the lowest
//     and highest keys (two notes 26 semitones apart, whatever the octave
//     setting) pressed in turn, low high low high low high, within
//     GESTURE_SEQ_MS and with no other note between, open the library (see
//     seq_note_on). (Until 2026-12-04 the two pressed together did, then held
//     2 s until 2026-12-06: AMB-1 plays such pairs by itself and went back to
//     the library at each start.) Keys
//     held through the power-on gave nothing with Felucca (2026-12-01); the
//     likely causes, not verified: the capacitive keys calibrate at start-up,
//     or the firmware only reports a key going down;
//   - the library: soft key (SysEx F0 22 24 35 7D F7, the firmware jumps to
//     the ROM), the running firmware kept as "current" (with its real name),
//     the launcher written and started, then served (LOAD / SAVE / ERASE);
//   - no gesture: nothing happens, the firmware keeps running.
// For a firmware whose notes do not make the gesture: three quick power-ons in
// a row (the first two switched off within QUICK_ON_MS). At the third, the
// library opens as soon as the firmware is up on USB, as after a gesture (soft
// key). Until 2026-12-03 the third one sent the ROM key at once instead: the ROM
// never took it (log: "ROM key: no ACK in 5 s"), most likely because the chip,
// powered with the FM-1, starts too late for it (not verified).
// Last fallback, for a firmware with no USB-MIDI or one that ignores the soft
// key: the ROM by the USB_KEY at the next power-on (armed by a restart, or the
// devkit's BOOT button). Armed, it waits KEY_WAIT_MS at most for the ROM's ACK.
//
// Two firmwares are handled when they start, with no gesture:
//   - the launcher (installed from a computer, or the FM-1 was switched off in
//     it): read through the ROM; a new one replaces the stored one (the first
//     one seen, when none is stored). Then it is served: the library opens;
//   - the chip updater (UPDATER_PRODUCT): it carries a firmware for this chip.
//     The chip reads it block by block, checks it, writes it to its spare app
//     slot and restarts on it. The new firmware runs on trial: it confirms
//     itself (app_confirm) once it reaches the FM-1 over USB, else the
//     bootloader goes back to the previous one. Up to date: the library opens.
// Protocol: launcher/PROTOCOL.md ("A new launcher", "Chip update").

#include "nvs.h"
#include "nvs_flash.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_sleep.h"
#include "esp_rtc_time.h"
#include "driver/rtc_io.h"
#include "soc/usb_wrap_reg.h"
#include "slotstore.h"
#include "miniz.h"         // (the ROM's: the store's work memory sizes)

// Slots: compressed images in the "slots" partition (slotstore.c), since
// 2026-12-03. Before, 11 raw slots of 1 MiB (slot i at i MiB, details in NVS
// "u3", "n3"...): they are moved into the store at start when there is room
// (LEGACY_SLOTS), and read in place until then.
#define NSLOTS        SS_NSLOTS
#define LEGACY_SLOTS  11u
#define SLOT_NAME_MAX 20u
#define CODE_START    0x4000u    // the identity CRC: the code area, not the
#define CODE_END      0x90000u   // settings a firmware saves at the top
#define LAUNCHER_WAIT_MS 20000
#define GESTURE_MS    10000      // listening window after a firmware starts
#define GESTURE_SPAN  26         // F3 .. G5: the FM-1's lowest and highest keys
#define GESTURE_PRESSES 6        // ...pressed in turn, lowest first: low high low high low high
#define GESTURE_SEQ_MS  3000     // ...all within this (from the first press to the last)
#define LAUNCHER_PRODUCT "FM-1 Switcher"   // the mod's name since 2026-12-06...
#define LAUNCHER_PRODUCT_OLD "FM-1 Launcher" // ...before (an older one may still be installed)
#define PIN_BOOT      GPIO_NUM_0 // the devkit's BOOT button: arms the fallback
#define QUICK_BOOTS   3          // power-ons in a row that arm the fallback...
#define QUICK_ON_MS   3000       // ...each of the first ones switched off within this
#define KEY_WAIT_MS   30000      // the fallback's key gives up after this (armed by a restart)...
#define KEY_POWERON_MS 5000      // ...or after this at a power-on (the FM-1 started with the chip)
#define QUICK_SETTLE_MS 1500     // third quick power-on: the firmware's time on USB before the soft key
#define UPDATER_PRODUCT "FM-1 Switcher Update"   // 20 characters: s_seen_name keeps it whole
#define UPDATER_PRODUCT_OLD "FM-1 Chip Update"
#define UPD_BLOCK     2048u      // bytes asked at a time
#define UPD_CHUNK     112u       // bytes in one DATA frame (128 once encoded)
#define UPD_TRIES     4          // asks of one block before giving up
#define UPD_OFFER_MS  5000       // the updater's OFFER must come within this
#ifndef IDLE_SLEEP
#define IDLE_SLEEP    1          // deep sleep once there is nothing left to do (see idle_sleep)
#endif
#define IDLE_NO_DEV_MS 30000     // no device at all for this long: nothing left to do either

typedef struct {
  uint8_t used;
  uint32_t crc;
  uint16_t kb;       // KiB used (non-blank sectors, 0x4000-0xFEFFF)
  uint16_t seq;      // save order (1, 2, 3...)
  uint16_t ver;      // the firmware's bcdDevice (0: unknown)
  char name[SLOT_NAME_MAX + 1];
  char maker[SLOT_NAME_MAX + 1];
  uint8_t rating;      // 0 (none) to SS_RATING_MAX stars (store slots only)
  uint16_t stored_kb;  // KiB taken in the chip's flash (slots only)
  uint8_t fmt;         // SS_FMT_..., 0: a slot of the older layout (raw 1 MiB)
  uint32_t raw_crc;    // CRC-32 of the whole image (store slots only)
} slot_t;

static const esp_partition_t *p_cur, *p_lan, *p_slots;
static nvs_handle_t s_nvs;
static bool s_nvs_ok;
static slot_t s_slot[NSLOTS];
static slot_t s_cur;     // the "current" firmware's details (used = present)
static uint8_t *s_a;     // the "current" firmware image
static bool s_a_ok;      // s_a holds it (kept as a slot: read from there when needed, cur_image)
static int s_cur_slot = -1;   // "current" kept as this slot, which holds the same image (NVS "curslot")
static uint8_t *s_lan;   // the launcher image
static uint8_t *s_b;     // a slot read for LOAD
static uint8_t *s_c;     // what the FM-1 holds (ROM reads)
static bool s_c_known;   // s_c is what this chip last wrote or read there, in full (a LOAD's guess, flash_sync)
static bool s_lan_ok;   // s_lan holds a launcher (none yet: the first one seen is kept)
static ss_store_t s_ss;  // the slots (slotstore.c)
static bool s_legacy[LEGACY_SLOTS];   // slot i still in the older layout (raw, at i MiB)
static int s_saved_back = -1;         // the slot the library just updated with the current one (shown once)
static int s_back_failed = -1, s_back_err;   // the slot save_back could not update, and why (shown once)

// What the devkit saw of the firmware that ran before the ROM (empty: unknown).
static char s_seen_name[SLOT_NAME_MAX + 1], s_seen_maker[SLOT_NAME_MAX + 1];
static uint16_t s_seen_ver;
static int s_loaded_slot = -1;   // the slot just loaded: named when its firmware starts

// ---------------------------------------------------------------- diagnostics
// What the chip did, for the launcher's LOG view (the console needs a wire the
// final board has not): the last power-ons (NVS "boots"), then the last DLINES
// lines of what it did, over several starts (NVS "dlog", saved when the chip
// sleeps, restarts, or a launcher session or load ends; a start that saves none,
// e.g. switched off within a second, leaves no lines, only its "boots" record).
// Each start begins with a line "= ..." (no time). Times: seconds since the chip
// was powered (its RTC counter: it starts with the FM-1, through J5; the RC clock
// behind it is a few % off).
// (Until 2026-12-03 evening only this start and the previous one were kept: a
// computer install after a test then pushed the test's lines out.)
#define NBOOTS 6
#define DLINES 56
#define DLEN   40
typedef struct {
  uint8_t reason;     // esp_reset_reason_t
  uint8_t quick;      // the quick power-on count after this one (3: the key went at once)
  uint8_t mode;       // 'B' or 'K'
  uint8_t key;        // mode K: 0 cut before the end (switched off), 1 ROM ACK, 2 no ACK
  uint16_t t_main;    // ms from power to the chip's first step
  uint16_t t_key;     // ms from power to the first key packet
  uint16_t t_ack;     // ms from power to the ACK
  uint16_t pad;
} boot_rec_t;
static boot_rec_t s_boots[NBOOTS];   // [0]: this start
static char s_dl[DLINES][DLEN];
static int s_dn;

static uint32_t rtc_ms(void) { return (uint32_t)(esp_rtc_get_time_us() / 1000); }

static const char *reset_text(int why) {
  switch (why) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_BROWNOUT: return "power-on (brownout)";
    case ESP_RST_SW: return "restart";
    case ESP_RST_DEEPSLEEP: return "wake";
    case ESP_RST_PANIC: return "CRASH";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "WATCHDOG";
    default: return "reset";
  }
}

static void dlog_put(const char *t) {
  if (s_dn == DLINES) {                        // full: the oldest goes
    memmove(s_dl[0], s_dl[1], (DLINES - 1) * DLEN);
    s_dn--;
  }
  memcpy(s_dl[s_dn++], t, DLEN);
}

static void dlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void dlog(const char *fmt, ...) {
  char t[DLEN];
  uint32_t ms = rtc_ms();
  int k = snprintf(t, sizeof t, "%3lu.%lu ", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 100));
  va_list ap;
  va_start(ap, fmt);
  if (k > 0 && k < (int)sizeof t) vsnprintf(t + k, sizeof t - k, fmt, ap);
  va_end(ap);
  dlog_put(t);
}

// The launcher's STORE pages (storeprog_impl.c, included further down).
static bool s_store_back;              // this start follows the store program: the launcher is served at once
static void store_back_check(bool power_on);
static void do_store(void);

static void boots_save(void) {
  if (!s_nvs_ok) return;
  nvs_set_blob(s_nvs, "boots", s_boots, sizeof s_boots);
  nvs_commit(s_nvs);
}

// The lines kept for the next starts (the chip sleeps or restarts).
static void dlog_save(void) {
  if (!s_nvs_ok) return;
  nvs_set_blob(s_nvs, "dlog", s_dl, (size_t)s_dn * DLEN);
  nvs_commit(s_nvs);
}

// The earlier starts' lines (an older chip's blob, 24 lines, loads too).
static void dlog_load(void) {
  size_t n = sizeof s_dl;
  s_dn = 0;
  if (nvs_get_blob(s_nvs, "dlog", s_dl, &n) == ESP_OK) s_dn = (int)(n / DLEN);
  for (int i = 0; i < s_dn; i++) s_dl[i][DLEN - 1] = 0;
}

static uint32_t code_crc(const uint8_t *img) { return crc32_ieee(&img[CODE_START], CODE_END - CODE_START); }

// ---------------------------------------------------------------- the launcher's padding (2026-12-07)
// felucca-bsp's packer (tools/fm1pkg.py) pads app.bin with FF up to its fixed slot (0x8DFBC), then SFC-ciphers the
// whole app area: on the FM-1 the launcher (~120 KB of code) fills all of [0x4000, 0x93000), and each entry rewrote
// those 143 sectors. The FM-1's SPL (M-VAVE's uboot.boot, the same in every dump of this FM-1; disassembled
// 2026-12-07, README) checks the CRC16 of the flash header and of each 32-byte directory entry, never the data of
// app.bin or of app_area_head. So the sectors of app.bin that hold only that padding are not written when the
// launcher goes in: the previous firmware's bytes stay there, past the launcher's code, never run nor read. Only with
// that SPL (LAN_SPL_CRC: the CRC-32 of its container as stored, ciphered), and only from one sector past the last
// non-FF byte of app.bin to its end; every sector outside app.bin is written as before. s_lan stays the launcher as
// installed; the identity checks against it (lan_match) skip those sectors.
#define LAN_SPL_OFF   0xA0u
#define LAN_SPL_LEN   0x3830u
#define LAN_SPL_CRC   0xDE82F90Au   // (dumps of 2026-12-01: fm1_s3_dump, stock_015_mflasher, fm1_apres_restauration 1-3)
#define LAN_SFC_BASE  0x4000u
#define LAN_AREA_END  0x93000u
static uint8_t s_lan_pad[NSEC];     // 1: sector WRITE_MIN + i * 4 KiB of s_lan is padding only
static uint32_t s_lan_pad_n;        // how many (0: the launcher is written whole)

static uint32_t lan_get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t lan_get32(const uint8_t *p) { return lan_get16(p) | lan_get16(p + 2) << 16; }
// JieLi ENC: XOR with the low byte of a CRC-16 (0x1021) shift register seeded with key
static void lan_enc(uint8_t *b, uint32_t n, uint32_t key) {
  for (uint32_t i = 0; i < n; i++) {
    b[i] ^= (uint8_t)key;
    key = ((key << 1) ^ (key & 0x8000u ? 0x1021u : 0u)) & 0xFFFFu;
  }
}
// SFC (fm1pkg.py sfc): ENC per 32-byte block from LAN_SFC_BASE, seeded with key ^ (its offset from there >> 2).
// addr: the flash address of b[0], a multiple of 32.
static void lan_sfc(uint8_t *b, uint32_t addr, uint32_t n, uint32_t key) {
  for (uint32_t o = 0; o < n; o += 32)
    lan_enc(b + o, n - o < 32 ? n - o : 32, (key ^ ((addr + o - LAN_SFC_BASE) >> 2)) & 0xFFFFu);
}
// The 32-byte directory entry at flash address at, deciphered; true when its own CRC16 is right.
static bool lan_entry(const uint8_t *img, uint32_t at, uint32_t key, uint8_t *e) {
  memcpy(e, &img[at], 32);
  lan_sfc(e, at, 32, key);
  return jl_crc16(e + 2, 30, 0) == lan_get16(e);
}

static void lan_pad_scan(void) {
  static uint8_t sec[SECTOR_SIZE];
  uint8_t e[32];
  memset(s_lan_pad, 0, sizeof s_lan_pad);
  s_lan_pad_n = 0;
  if (!s_lan_ok) return;
  // the SPL: its boot record (flash header + 0x20, ENC from 0xFFFF), then its container as stored
  memcpy(e, &s_lan[0x20], 32);
  lan_enc(e, 32, 0xFFFFu);
  if (jl_crc16(e + 2, 30, 0) != lan_get16(e) || lan_get32(e + 4) != LAN_SPL_OFF || lan_get32(e + 8) != LAN_SPL_LEN ||
      crc32_ieee(&s_lan[LAN_SPL_OFF], LAN_SPL_LEN) != LAN_SPL_CRC) {
    log_t("Launcher padding: another bootloader than the one studied: the launcher is written whole");
    dlog("Pad: other SPL, launcher whole");
    return;
  }
  // the chip key: the one that deciphers app_area_head (the first entry of the app area, its CRC16 right); 980F first
  uint32_t key = 0x10000u;
  for (uint32_t k = 0; k < 0x10000u && key > 0xFFFFu; k++) {
    uint32_t kk = k ^ 0x980Fu;
    if (lan_entry(s_lan, LAN_SFC_BASE, kk, e) && e[12] == 0x83 && !memcmp(e + 16, "app_area_head", 14)) key = kk;
  }
  if (key > 0xFFFFu) {
    log_t("Launcher padding: no app_area_head deciphers: the launcher is written whole");
    dlog("Pad: no app dir, launcher whole");
    return;
  }
  // app.bin: its entry in the app area's directory (offsets from LAN_SFC_BASE)
  uint32_t a0 = 0, a1 = 0;
  for (uint32_t at = LAN_SFC_BASE + 32; at < LAN_SFC_BASE + 0x120u; at += 32)
    if (lan_entry(s_lan, at, key, e) && e[12] == 0x82 && !memcmp(e + 16, "app.bin", 8)) {
      a0 = LAN_SFC_BASE + lan_get32(e + 4);
      a1 = a0 + lan_get32(e + 8);
      break;
    }
  if (!a1 || a0 < LAN_SFC_BASE + 0x120u || a1 <= a0 || a1 > LAN_AREA_END) {
    log_t("Launcher padding: no app.bin in the app area (or out of it): the launcher is written whole");
    dlog("Pad: no app.bin, launcher whole");
    return;
  }
  // its last byte that is not FF once deciphered
  uint32_t last = 0;
  for (uint32_t s = (a1 - 1) & ~(SECTOR_SIZE - 1); !last; s -= SECTOR_SIZE) {
    memcpy(sec, &s_lan[s], SECTOR_SIZE);
    lan_sfc(sec, s, SECTOR_SIZE, key);
    uint32_t lo = s < a0 ? a0 : s, hi = s + SECTOR_SIZE < a1 ? s + SECTOR_SIZE : a1;
    for (uint32_t a = hi; a > lo && !last; a--)
      if (sec[a - 1 - s] != 0xFF) last = a - 1;
    if (s <= a0) break;
  }
  if (!last) return;                 // (all FF: not a launcher)
  // padding: from one sector past the one holding that byte, the sectors wholly inside app.bin, each all FF deciphered
  uint32_t from = ((last + SECTOR_SIZE) & ~(SECTOR_SIZE - 1)) + SECTOR_SIZE;
  for (uint32_t s = from; s + SECTOR_SIZE <= a1; s += SECTOR_SIZE) {
    memcpy(sec, &s_lan[s], SECTOR_SIZE);
    lan_sfc(sec, s, SECTOR_SIZE, key);
    if (!all_ff(sec, SECTOR_SIZE)) continue;   // (cannot happen past last; kept as a check)
    s_lan_pad[(s - WRITE_MIN) / SECTOR_SIZE] = 1;
    s_lan_pad_n++;
  }
  log_t("Launcher padding: key %04lX, app.bin %06lX-%06lX, code to %06lX: %lu sectors of padding not written",
        (unsigned long)key, (unsigned long)a0, (unsigned long)a1, (unsigned long)last, (unsigned long)s_lan_pad_n);
  dlog("Launcher pad: %lu sectors", (unsigned long)s_lan_pad_n);
}

// The guard: NVS "padtry" is set before a launcher write that may leave padding, cleared once the launcher shows up
// on USB (serve_launcher, launcher_check). Still set at the next library entry: that launcher never came (power cut,
// or it did not start), so the padding is written again from then on, for good (NVS "padoff"; s_lan_pad still
// serves lan_match: an FM-1 left with the previous firmware's bytes there is still known as the launcher).
static bool s_pad_off;
static void pad_guard_load(void) {
  uint8_t v = 0;
  s_pad_off = s_nvs_ok && nvs_get_u8(s_nvs, "padoff", &v) == ESP_OK && v;
}
static bool pad_skip_ok(void) {              // (a launcher write is next)
  uint8_t v = 0;
  if (s_pad_off || !s_lan_pad_n || !s_nvs_ok) return false;
  if (nvs_get_u8(s_nvs, "padtry", &v) == ESP_OK && v) {
    s_pad_off = true;
    nvs_set_u8(s_nvs, "padoff", 1);
    nvs_set_u8(s_nvs, "padtry", 0);
    nvs_commit(s_nvs);
    log_t("Launcher padding: the last launcher written so never showed up on USB: written whole from now on");
    dlog("Pad: launcher never came, off");
    return false;
  }
  nvs_set_u8(s_nvs, "padtry", 1);
  nvs_commit(s_nvs);
  return true;
}
static void pad_seen(void) {                 // (the launcher is on USB)
  uint8_t v = 0;
  if (s_nvs_ok && nvs_get_u8(s_nvs, "padtry", &v) == ESP_OK && v) {
    nvs_set_u8(s_nvs, "padtry", 0);
    nvs_commit(s_nvs);
  }
}
static bool s_pad_skip;                      // this launcher write leaves the padding (write_verified)

// img holds the launcher (s_lan), the padding aside (s_lan_pad): the code area compared byte for byte.
static bool lan_match(const uint8_t *img) {
  if (!s_lan_ok) return false;
  for (uint32_t s = CODE_START; s < CODE_END; s += SECTOR_SIZE) {
    if (s >= WRITE_MIN && s < WRITE_END && s_lan_pad[(s - WRITE_MIN) / SECTOR_SIZE]) continue;
    if (memcmp(&img[s], &s_lan[s], SECTOR_SIZE)) return false;
  }
  return true;
}

// KiB used: the 4 KiB sectors that are not blank (all 0xFF).
static uint16_t image_kb(const uint8_t *img) {
  uint32_t n = 0;
  for (uint32_t s = WRITE_MIN; s < WRITE_END; s += SECTOR_SIZE) {
    const uint32_t *w = (const uint32_t *)&img[s];
    for (uint32_t i = 0; i < SECTOR_SIZE / 4; i++)
      if (w[i] != 0xFFFFFFFFu) { n++; break; }
  }
  return (uint16_t)(n * 4);
}

static bool image_present(const uint8_t *img) {
  for (int i = 0; i < 64; i++)
    if (img[i] != 0xFF) return true;
  return false;
}

static void copy_name(char *d, const char *s) { snprintf(d, SLOT_NAME_MAX + 1, "%s", s ? s : ""); }

// The colour of a firmware known only by its name (its code is not read yet):
// the code CRC of a slot with that name, so it matches the launcher's colour.
static uint32_t name_colour_crc(const char *name) {
  for (unsigned i = 0; i < NSLOTS; i++)
    if (s_slot[i].used && !strcmp(s_slot[i].name, name)) return s_slot[i].crc;
  return crc32_ieee((const uint8_t *)name, strlen(name));
}

// A placeholder name (FW-xxxx), to be replaced by a real one when known.
static bool name_is_placeholder(const char *n) { return !n[0] || (n[0] == 'F' && n[1] == 'W' && n[2] == '-'); }

// The launcher and the updater, under their names of now or of before 2026-12-06.
static bool is_launcher(const char *n) { return !strcmp(n, LAUNCHER_PRODUCT) || !strcmp(n, LAUNCHER_PRODUCT_OLD); }
static bool is_updater(const char *n) { return !strcmp(n, UPDATER_PRODUCT) || !strcmp(n, UPDATER_PRODUCT_OLD); }

// ---------------------------------------------------------------- slots (NVS)
static void key_name(char *k, char c, unsigned i) { snprintf(k, 8, "%c%u", c, i); }

static void meta_load(char tag, unsigned i, slot_t *s) {
  char k[8];
  size_t n;
  memset(s, 0, sizeof *s);
  key_name(k, 'u', i); k[0] = tag == 'c' ? 'U' : 'u'; nvs_get_u8(s_nvs, k, &s->used);
  key_name(k, 'c', i); k[0] = tag == 'c' ? 'C' : 'c'; nvs_get_u32(s_nvs, k, &s->crc);
  key_name(k, 'k', i); k[0] = tag == 'c' ? 'K' : 'k'; nvs_get_u16(s_nvs, k, &s->kb);
  key_name(k, 'q', i); k[0] = tag == 'c' ? 'Q' : 'q'; nvs_get_u16(s_nvs, k, &s->seq);
  key_name(k, 'v', i); k[0] = tag == 'c' ? 'V' : 'v'; nvs_get_u16(s_nvs, k, &s->ver);
  key_name(k, 'n', i); k[0] = tag == 'c' ? 'N' : 'n'; n = sizeof s->name;
  if (nvs_get_str(s_nvs, k, s->name, &n) != ESP_OK) s->name[0] = 0;
  key_name(k, 'm', i); k[0] = tag == 'c' ? 'M' : 'm'; n = sizeof s->maker;
  if (nvs_get_str(s_nvs, k, s->maker, &n) != ESP_OK) s->maker[0] = 0;
}

// tag 's': slot i ("u3", "n3", ...); tag 'c': the current firmware ("U0", "N0", ...).
static void meta_save(char tag, unsigned i, const slot_t *s) {
  char k[8];
  key_name(k, tag == 'c' ? 'U' : 'u', i); nvs_set_u8(s_nvs, k, s->used);
  key_name(k, tag == 'c' ? 'C' : 'c', i); nvs_set_u32(s_nvs, k, s->crc);
  key_name(k, tag == 'c' ? 'K' : 'k', i); nvs_set_u16(s_nvs, k, s->kb);
  key_name(k, tag == 'c' ? 'Q' : 'q', i); nvs_set_u16(s_nvs, k, s->seq);
  key_name(k, tag == 'c' ? 'V' : 'v', i); nvs_set_u16(s_nvs, k, s->ver);
  key_name(k, tag == 'c' ? 'N' : 'n', i); nvs_set_str(s_nvs, k, s->name);
  key_name(k, tag == 'c' ? 'M' : 'm', i); nvs_set_str(s_nvs, k, s->maker);
  nvs_commit(s_nvs);
}

// ---------------------------------------------------------------- slots (store)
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
// The directory: NVS "h0".."h31", the header block of each slot (one entry: atomic).
static int st_dir_get(void *c, unsigned i, uint16_t *b) {
  (void)c;
  char k[8];
  key_name(k, 'h', i);
  *b = SS_NONE;
  esp_err_t e = nvs_get_u16(s_nvs, k, b);
  if (e == ESP_ERR_NVS_NOT_FOUND) { *b = SS_NONE; return 0; }
  return e != ESP_OK;
}
static int st_dir_set(void *c, unsigned i, uint16_t b) {
  (void)c;
  char k[8];
  key_name(k, 'h', i);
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
static void st_log(void *c, const char *m) { (void)c; log_t("Store: %s", m); }

// The slot last loaded into the FM-1 (NVS "last", 0xFF: none): the library opened
// from the same firmware puts its settings back there (save_back). Forgotten when a
// computer is seen (it may have installed a fresh copy of that firmware).
static uint8_t last_get(void) {
  uint8_t v = 0xFF;
  if (s_nvs_ok) nvs_get_u8(s_nvs, "last", &v);
  return v;
}
static void last_set(uint8_t v) {
  if (!s_nvs_ok || last_get() == v) return;
  nvs_set_u8(s_nvs, "last", v);
  nvs_set_u32(s_nvs, "lastid", 0);     // (its USB identity: learned again, see seen_id)
  nvs_commit(s_nvs);
}
static void last_forget(void) { last_set(0xFF); }

// The ROM's 4 KiB READ_MEMORY / WRITE_MEMORY (main.c big_probe), NVS "mrbig" / "mwbig": IO_UNKNOWN when there is no
// NVS (bench modes: tried at each session).
static uint8_t io_state_get(const char *key) {
  uint8_t v = IO_UNKNOWN;
  if (s_nvs_ok) nvs_get_u8(s_nvs, key, &v);
  return v;
}
static void io_state_set(const char *key, uint8_t v) {
  if (!s_nvs_ok) return;
  nvs_set_u8(s_nvs, key, v);
  nvs_commit(s_nvs);
}

// The USB identity of the running firmware (product, maker, bcdDevice), as one
// number: NVS "lastid" keeps the one of the slot last loaded, so the splash at a
// gesture can show that slot's name (the user's) before the flash is read. A
// firmware the chip did not see installed (a computer while it slept) has the same
// identity only if it gives the same names and version.
static uint32_t seen_id(void) {
  uint8_t b[2 * (SLOT_NAME_MAX + 1) + 2];
  size_t n = 0;
  for (const char *p = s_seen_name; *p; p++) b[n++] = (uint8_t)*p;
  b[n++] = 0;
  for (const char *p = s_seen_maker; *p; p++) b[n++] = (uint8_t)*p;
  b[n++] = 0;
  b[n++] = (uint8_t)s_seen_ver;
  b[n++] = (uint8_t)(s_seen_ver >> 8);
  return crc32_ieee(b, n) | 1u;          // (never 0: 0 = unknown)
}
static void lastid_learn(void) {
  if (!s_nvs_ok || !s_seen_name[0] || is_launcher(s_seen_name) || is_updater(s_seen_name))
    return;                              // (the library opened from these: what runs after is another firmware)
  uint32_t v = 0;
  nvs_get_u32(s_nvs, "lastid", &v);
  if (v == seen_id()) return;
  nvs_set_u32(s_nvs, "lastid", seen_id());
  nvs_commit(s_nvs);
}
// The slot the running firmware was loaded from, judged by its USB identity; -1: unknown.
static int last_by_id(void) {
  uint8_t last = last_get();
  uint32_t v = 0;
  if (last >= NSLOTS || !s_slot[last].used || !s_seen_name[0]) return -1;
  nvs_get_u32(s_nvs, "lastid", &v);
  return v && v == seen_id() ? last : -1;
}

static void legacy_drop(unsigned i);

// s_slot[i] from the store, the older layout or nothing.
static void slot_fill(unsigned i) {
  slot_t *s = &s_slot[i];
  memset(s, 0, sizeof *s);
  if (ss_used(&s_ss, i)) {
    const ss_meta_t *m = ss_meta(&s_ss, i);
    s->used = 1;
    s->crc = m->code_crc;
    s->kb = m->kb;
    s->seq = m->seq;
    s->ver = m->ver;
    copy_name(s->name, m->name);
    copy_name(s->maker, m->maker);
    s->rating = m->rating;
    s->stored_kb = (uint16_t)(m->stored / 1024);
    s->fmt = m->fmt;
    s->raw_crc = m->raw_crc;
  } else if (i < LEGACY_SLOTS && s_legacy[i]) {
    meta_load('s', i, s);
    s->stored_kb = FLASH_SIZE / 1024;
  }
}

static void to_ss(const slot_t *d, ss_meta_t *m) {
  memset(m, 0, sizeof *m);
  m->code_crc = d->crc;
  m->kb = d->kb;
  m->seq = d->seq;
  m->ver = d->ver;
  copy_name(m->name, d->name);
  copy_name(m->maker, d->maker);
  m->rating = d->rating;
}

static const char *ss_text(int e) {
  return e == SS_E_FULL ? "Library full" : e == SS_E_CORRUPT ? "Slot damaged" : e == SS_E_EMPTY ? "Empty slot"
       : e == SS_E_IO ? "Flash error" : "Error";
}

// The slot's image into buf (1 MiB). SS_OK or an SS_E_ code.
static int slot_read(unsigned i, uint8_t *buf) {
  if (ss_used(&s_ss, i)) return ss_load(&s_ss, i, buf);
  if (i < LEGACY_SLOTS && s_legacy[i])
    return esp_partition_read(p_slots, i * FLASH_SIZE, buf, FLASH_SIZE) == ESP_OK ? SS_OK : SS_E_IO;
  return SS_E_EMPTY;
}

// img stored in slot i with details d (an older-layout slot there is dropped once it is done).
static int slot_write(unsigned i, const uint8_t *img, const slot_t *d) {
  ss_meta_t m;
  to_ss(d, &m);
  int e = ss_save(&s_ss, i, img, &m);
  if (e == SS_OK && i < LEGACY_SLOTS && s_legacy[i]) legacy_drop(i);
  slot_fill(i);
  if (e != SS_OK) log_t("Slot %u: %s (%d)", i + 1, ss_text(e), e);
  return e;
}

static int slot_clear(unsigned i) {
  int e = SS_OK;
  if (ss_used(&s_ss, i)) e = ss_erase(&s_ss, i);
  if (e == SS_OK && i < LEGACY_SLOTS && s_legacy[i]) legacy_drop(i);
  slot_fill(i);
  if (last_get() == i) last_forget();
  return e;
}

// New details (name, maker, version) for slot i, its image unchanged.
static int slot_details(unsigned i, const slot_t *d) {
  int e = SS_OK;
  if (ss_used(&s_ss, i)) {
    ss_meta_t m;
    to_ss(d, &m);
    e = ss_set_meta(&s_ss, i, &m);
  } else if (i < LEGACY_SLOTS && s_legacy[i]) {
    meta_save('s', i, d);
  } else {
    e = SS_E_EMPTY;
  }
  slot_fill(i);
  return e;
}

// An older-layout slot is gone (moved into the store, replaced or cleared).
static void legacy_drop(unsigned i) {
  slot_t z;
  memset(&z, 0, sizeof z);
  meta_save('s', i, &z);
  s_legacy[i] = false;
  ss_reserve(&s_ss, i * (FLASH_SIZE / SS_BLOCK), FLASH_SIZE / SS_BLOCK, false);
}

// Real names learned for a code: every slot holding it with a placeholder name
// takes them (the same firmware stored before its name was known).
static void learn_names(uint32_t crc, const char *name, const char *maker, uint16_t ver) {
  if (!name || !name[0] || is_launcher(name)) return;
  for (unsigned i = 0; i < NSLOTS; i++) {
    slot_t d = s_slot[i];
    if (!d.used || d.crc != crc || !name_is_placeholder(d.name)) continue;
    copy_name(d.name, name);
    copy_name(d.maker, maker);
    d.ver = ver;
    if (slot_details(i, &d) == SS_OK) log_t("Slot %u named \"%s\"", i + 1, d.name);
  }
}

// The USB name of a firmware may be another one's too (felucca-bsp gives
// "Felucca" to every firmware that names nothing): a number after it, when a
// slot with that name holds other code.
static void unique_name(char *name, uint32_t crc) {
  char base[SLOT_NAME_MAX + 1];
  copy_name(base, name);
  size_t b = strlen(base);
  if (b > SLOT_NAME_MAX - 2) b = SLOT_NAME_MAX - 2;
  for (int n = 2; n <= 10; n++) {             // the name, then "name 2" .. "name 9"
    bool taken = false;
    for (unsigned i = 0; i < NSLOTS && !taken; i++)
      taken = s_slot[i].used && s_slot[i].crc != crc && !strcmp(s_slot[i].name, name);
    if (!taken || n == 10) return;
    memcpy(name, base, b);
    name[b] = ' ';
    name[b + 1] = (char)('0' + n);
    name[b + 2] = 0;
  }
}

// The current firmware's details from its image and what was seen of it on USB.
static void describe_current(void) {
  s_cur.used = 1;
  s_cur.crc = code_crc(s_a);
  s_cur.kb = image_kb(s_a);
  s_cur.seq = 0;
  if (s_seen_name[0]) learn_names(s_cur.crc, s_seen_name, s_seen_maker, s_seen_ver);
  // A slot with the same code first (its name may be the user's): the one last loaded, else the first.
  int k = -1;
  uint8_t last = last_get();
  if (last < NSLOTS && s_slot[last].used && s_slot[last].crc == s_cur.crc) k = last;
  for (unsigned i = 0; i < NSLOTS && k < 0; i++)
    if (s_slot[i].used && s_slot[i].crc == s_cur.crc) k = (int)i;
  if (k >= 0) {
    copy_name(s_cur.name, s_slot[k].name);
    copy_name(s_cur.maker, s_slot[k].maker);
    s_cur.ver = s_seen_name[0] ? s_seen_ver : s_slot[k].ver;
    return;
  }
  if (s_seen_name[0]) {
    copy_name(s_cur.name, s_seen_name);
    copy_name(s_cur.maker, s_seen_maker);
    s_cur.ver = s_seen_ver;
    unique_name(s_cur.name, s_cur.crc);
    return;
  }
  snprintf(s_cur.name, sizeof s_cur.name, "FW-%04lX", (unsigned long)(s_cur.crc & 0xFFFF));
  s_cur.maker[0] = 0;
  s_cur.ver = 0;
}

// 1 MiB of src into a chip partition: only the 4 KiB sectors that differ are
// erased and written, each read back and compared. (Until 2026-12-03 the whole
// MiB was erased and written at every library opening, settings change or not.)
static uint32_t s_part_written;     // sectors the last part_write wrote
static bool part_write(const esp_partition_t *p, uint32_t off, const uint8_t *src) {
  static uint8_t tmp[SECTOR_SIZE];
  uint32_t o;
  s_part_written = 0;
  for (o = 0; o < FLASH_SIZE; o += SECTOR_SIZE) {
    if (esp_partition_read(p, off + o, tmp, SECTOR_SIZE) != ESP_OK) goto fail;
    if (!memcmp(tmp, &src[o], SECTOR_SIZE)) continue;
    if (esp_partition_erase_range(p, off + o, SECTOR_SIZE) != ESP_OK ||
        esp_partition_write(p, off + o, &src[o], SECTOR_SIZE) != ESP_OK ||
        esp_partition_read(p, off + o, tmp, SECTOR_SIZE) != ESP_OK || memcmp(tmp, &src[o], SECTOR_SIZE))
      goto fail;
    s_part_written++;
    if ((s_part_written & 15) == 0) vTaskDelay(1);
  }
  return true;
fail:
  log_t("ERROR: writing partition %s at +0x%06lX", p->label, (unsigned long)(off + o));
  return false;
}

static void persist_current(void) {
  log_t("Copying the current firmware (%s) to the current partition...", s_cur.name);
  int64_t t = now_us();
  // The details go first: a power cut while the image is written then leaves "no
  // current firmware" (HOME refused), not a mix of two images that HOME would write
  // into the FM-1 under the old details.
  slot_t none = {0};
  meta_save('c', 0, &none);
  nvs_set_u8(s_nvs, "curok", 0);    // (the older layout's flag: lib_init falls back on it)
  nvs_set_u8(s_nvs, "curslot", 0xFF);
  nvs_commit(s_nvs);
  s_cur_slot = -1;
  if (!part_write(p_cur, 0, s_a)) { dlog("Current copy FAILED"); return; }
  meta_save('c', 0, &s_cur);
  log_t("Current firmware kept (%lu sectors written)", (unsigned long)s_part_written);
  dlog("Current kept: %lu sectors, %.1f s", (unsigned long)s_part_written, (now_us() - t) / 1e6);
}

// The store slot holding exactly the image whose whole CRC-32 is sum (and code
// CRC code): slot first (when >= 0), then the others; never skip. -1: none.
static int slot_with(uint32_t sum, uint32_t code, int first, int skip) {
  for (int j = -1; j < (int)NSLOTS; j++) {
    int i = j < 0 ? first : j;
    if (i < 0 || i == skip || (j >= 0 && i == first)) continue;
    const slot_t *s = &s_slot[i];
    if (s->used && s->fmt && s->raw_crc == sum && s->crc == code) return i;
  }
  return -1;
}

// "Current" kept as slot k, which holds the same image (sum: its whole CRC-32),
// instead of a copy in the current partition. (Until 2026-12-06 the image always
// went to the partition: up to 1 MiB written at each library opening, though the
// firmware came from a slot that save_back had just made the same.) The details
// are cleared first, as in persist_current: a power cut halfway leaves no current
// firmware, never one with another firmware's details.
static void current_in_slot(int k, uint32_t sum) {
  nvs_set_u8(s_nvs, "U0", 0);
  nvs_commit(s_nvs);
  nvs_set_u8(s_nvs, "curslot", (uint8_t)k);
  nvs_set_u32(s_nvs, "cursum", sum);
  meta_save('c', 0, &s_cur);        // (commits)
  s_cur_slot = k;
  log_t("Current firmware kept as slot %d (the same image)", k + 1);
  dlog("Current = slot %d", k + 1);
}

// The current image into s_a, from its slot when it is kept as one. False: no
// current firmware, or its slot no longer gives it back.
static bool cur_image(void) {
  if (s_a_ok) return true;
  if (!s_cur.used || s_cur_slot < 0) return false;
  uint32_t sum = 0;
  nvs_get_u32(s_nvs, "cursum", &sum);
  int64_t t = now_us();
  s_a_ok = s_slot[s_cur_slot].raw_crc == sum && slot_read((unsigned)s_cur_slot, s_a) == SS_OK;
  dlog(s_a_ok ? "Current read: %.1f s" : "Current read FAILED (%.1f s)", (now_us() - t) / 1e6);
  return s_a_ok;
}

// After a SWAP or an ERASE: "current" kept as a slot follows its image (found by
// its CRC); none left: copied to the partition when s_a holds it, else gone.
static void cur_relocate(void) {
  if (s_cur_slot < 0) return;
  uint32_t sum = 0;
  nvs_get_u32(s_nvs, "cursum", &sum);
  int k = slot_with(sum, s_cur.crc, s_cur_slot, -1);
  if (k == s_cur_slot) return;
  if (k >= 0) {
    nvs_set_u8(s_nvs, "curslot", (uint8_t)k);
    nvs_commit(s_nvs);
    s_cur_slot = k;
    return;
  }
  if (s_a_ok) {
    persist_current();
    return;
  }
  log_t("The current firmware's slot is gone: no current firmware");
  dlog("Current gone with its slot");
  slot_t none = {0};
  meta_save('c', 0, &none);
  nvs_set_u8(s_nvs, "curslot", 0xFF);
  nvs_commit(s_nvs);
  memset(&s_cur, 0, sizeof s_cur);
  s_cur_slot = -1;
}

static void print_library(void) {
  printf("Library: %u slots\n", (unsigned)NSLOTS);
  for (unsigned i = 0; i < NSLOTS; i++) {
    const slot_t *s = &s_slot[i];
    if (s->used)
      printf("  %2u  %-20s %-16s v%04X %4u KB, %4u KB stored (%s)  #%u\n", i + 1, s->name, s->maker, s->ver, s->kb,
             s->stored_kb,
             s->fmt == SS_FMT_DEFLATE_SFC ? "deflate, cipher undone" : s->fmt == SS_FMT_DEFLATE ? "deflate"
             : s->fmt == SS_FMT_SPARSE ? "sparse" : "older layout",
             s->seq);
  }
  printf("  current: %s", s_cur.used ? s_cur.name : "-");
  if (s_cur_slot >= 0) printf(" (kept as slot %d)", s_cur_slot + 1);
  printf(", last loaded: %d, free: %lu KB\n", (int)last_get(),
         (unsigned long)(ss_free_blocks(&s_ss) * (SS_BLOCK / 1024)));
}

static bool s_quick_fired;   // this power-on is the third quick one

static bool nvs_start(void) {
  if (s_nvs_ok) return true;
  esp_err_t e = nvs_flash_init();
  if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    e = nvs_flash_init();
  }
  s_nvs_ok = e == ESP_OK && nvs_open("fm1lib", NVS_READWRITE, &s_nvs) == ESP_OK;
  return s_nvs_ok;
}

// A power-on that lasts QUICK_ON_MS is not a quick one: the count starts over.
static volatile bool s_quick_pending;
static void quick_clear_task(void *arg) {
  vTaskDelay(pdMS_TO_TICKS(QUICK_ON_MS));
  nvs_set_u8(s_nvs, "quick", 0);
  nvs_commit(s_nvs);
  s_quick_pending = false;
  vTaskDelete(NULL);
}

// The final chip is powered with the FM-1 (J5 switch): once a firmware has
// started and its gesture window has closed, it has nothing left to do until the
// next power-on. It then goes into deep sleep with no wake-up source (ESP-IDF:
// "in sleep modes indefinitely until external reset"): CPU, crystal, PLL, flash
// and PSRAM supply stop. Switching the FM-1 off and on (or the RST button)
// starts it again. Off for a mode typed on the console (bench sessions), and
// everywhere with IDLE_SLEEP 0.
static bool s_sleep_ok;

static void idle_sleep(const char *why) {
  if (!s_sleep_ok) return;
  // The power-on count must be cleared first, or the next normal power-ons
  // would count as quick ones.
  for (int i = 0; s_quick_pending && i < QUICK_ON_MS / 50 + 20; i++) vTaskDelay(pdMS_TO_TICKS(50));
  log_t("%s: the chip sleeps until the FM-1 is switched off and on", why);
  dlog("Sleep: %s", why);
  dlog_save();
  fflush(stdout);
  uart_wait_tx_done(CONFIG_ESP_CONSOLE_UART_NUM, pdMS_TO_TICKS(100));

  // Off the USB lines, as if the chip were not there: both USB controllers let
  // go of the pads (no pull-up, no pull-down, pad disabled), then every pin
  // wired to the bus is isolated (no input, output or pull; held while asleep).
  release_usb_serial_jtag_pads();
  uint32_t v = REG_READ(USB_WRAP_OTG_CONF_REG);
  v |= USB_WRAP_PAD_PULL_OVERRIDE;
  v &= ~(USB_WRAP_DP_PULLUP | USB_WRAP_DP_PULLDOWN | USB_WRAP_DM_PULLUP | USB_WRAP_DM_PULLDOWN);
  v &= ~USB_WRAP_USB_PAD_ENABLE;
  REG_WRITE(USB_WRAP_OTG_CONF_REG, v);
  const gpio_num_t pins[] = {PIN_DP, PIN_DM, PIN_PU_DP, PIN_PU_DM, PIN_VBUS};
  for (size_t i = 0; i < sizeof pins / sizeof pins[0]; i++) {
    if (rtc_gpio_is_valid_gpio(pins[i])) {
      rtc_gpio_isolate(pins[i]);
    } else {
      gpio_set_direction(pins[i], GPIO_MODE_DISABLE);
      gpio_set_pull_mode(pins[i], GPIO_FLOATING);
    }
  }
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_deep_sleep_start();
}

// At start, before anything slow. Counts power-ons only (the devkit's RST
// button is one too; esp_restart is not): the third quick one sets
// s_quick_fired (the library opens once the firmware is up, see watch_firmware).
// Returns true when the ROM key must go now: a fallback still armed.
// A power-on of the final chip is a switch-on of the FM-1. A quick off-on may
// not drain the board's capacitors: the chip then starts from a brownout reset,
// which counts too (until 2026-12-03 only ESP_RST_POWERON did).
static bool s_power_on;      // this start is a power-on (or a brownout), not a restart

static bool boot_early(void) {
  if (!nvs_start()) return false;
  uint8_t key = 0, q = 0;
  nvs_get_u8(s_nvs, "keynext", &key);
  esp_reset_reason_t why = esp_reset_reason();
  s_power_on = why == ESP_RST_POWERON || why == ESP_RST_BROWNOUT;
  // An armed key is used at this power-on, whatever comes of it: the chip starts
  // with the FM-1, so the ROM only takes the key right now, and a later power-on
  // must be a normal one again (until 2026-12-03 it stayed armed when the FM-1 was
  // switched off before the ACK: every power-on then sent the key for 30 s and
  // the gesture never came).
  if (key && s_power_on) nvs_set_u8(s_nvs, "keynext", 0);
  if (s_power_on) {
    nvs_get_u8(s_nvs, "quick", &q);
    if (++q >= QUICK_BOOTS) {    // the library opens at this start, once the firmware is up
      q = 0;
      s_quick_fired = true;
    }
    nvs_set_u8(s_nvs, "quick", q);
  }
  // This start in the power-on history (LOG), in the same commit.
  size_t bn = sizeof s_boots;
  if (nvs_get_blob(s_nvs, "boots", s_boots, &bn) != ESP_OK || bn != sizeof s_boots) memset(s_boots, 0, sizeof s_boots);
  memmove(&s_boots[1], &s_boots[0], (NBOOTS - 1) * sizeof s_boots[0]);
  memset(&s_boots[0], 0, sizeof s_boots[0]);
  s_boots[0].reason = (uint8_t)why;
  s_boots[0].quick = s_quick_fired ? QUICK_BOOTS : q;
  s_boots[0].mode = key ? 'K' : 'B';
  s_boots[0].t_main = (uint16_t)rtc_ms();
  nvs_set_blob(s_nvs, "boots", s_boots, sizeof s_boots);
  nvs_commit(s_nvs);
  if (s_power_on) {
    if (q) {
      s_quick_pending = true;
      xTaskCreate(quick_clear_task, "quick", 3072, NULL, 1, NULL);
    }
    printf("Power-on %u of %u quick ones\n", (unsigned)(q ? q : QUICK_BOOTS), (unsigned)QUICK_BOOTS);
  }
  dlog_load();
  char t[DLEN];
  snprintf(t, sizeof t, "= %s q%u/%u%s, up %u ms", reset_text(why), (unsigned)s_boots[0].quick,
           (unsigned)QUICK_BOOTS, key ? " KEY" : s_quick_fired ? " LIB" : "", (unsigned)s_boots[0].t_main);
  dlog_put(t);
  store_back_check(s_power_on);  // (back from the store program: storeprog_impl.c)
  return key != 0;
}

// Mode B / K / L set-up: partitions, NVS, PSRAM buffers, the saved images.
static bool lib_init(uint8_t mode) {
  p_cur = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x41, "current");
  p_lan = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x42, "launcher");
  p_slots = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x43, "slots");
  if (!p_cur || !p_lan || !p_slots || p_slots->size < LEGACY_SLOTS * FLASH_SIZE ||
      p_slots->size > SS_MAX_BLOCKS * SS_BLOCK) {
    printf("ERROR: no current/launcher/slots partitions (flash again with partitions.csv)\n");
    return false;
  }
  if (!nvs_start()) {
    printf("ERROR: NVS\n");
    return false;
  }
  s_a = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
  s_lan = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
  s_b = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
  s_c = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
  // The store's work memory: the compressor in internal RAM when it fits (faster), else PSRAM.
  s_ss.zbuf = heap_caps_malloc(SS_ZCAP, MALLOC_CAP_SPIRAM);
  s_ss.vbuf = heap_caps_malloc(SS_RAW_SIZE, MALLOC_CAP_SPIRAM);
  s_ss.tdefl = heap_caps_malloc(sizeof(tdefl_compressor), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!s_ss.tdefl) s_ss.tdefl = heap_caps_malloc(sizeof(tdefl_compressor), MALLOC_CAP_SPIRAM);
  s_ss.tinfl = heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!s_ss.tinfl) s_ss.tinfl = heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM);
  if (!s_a || !s_lan || !s_b || !s_c || !s_ss.zbuf || !s_ss.vbuf || !s_ss.tdefl || !s_ss.tinfl) {
    printf("ERROR: PSRAM\n");
    return false;
  }
  s_ss.read = st_read;
  s_ss.erase = st_erase;
  s_ss.write = st_write;
  s_ss.dir_get = st_dir_get;
  s_ss.dir_set = st_dir_set;
  s_ss.jrnl_get = st_jrnl_get;
  s_ss.jrnl_set = st_jrnl_set;
  s_ss.sfc = true;                  // FM-1 images: their cipher undone before deflate
  s_ss.sfc_key = EXPECTED_KEY;      // (the chip key; a FM-1 with another one is refused anyway)
  s_ss.yield = st_yield;
  s_ss.log = st_log;
  s_ss.nblocks = p_slots->size / SS_BLOCK;
  if (ss_mount(&s_ss) != SS_OK) {
    printf("ERROR: slot store\n");
    return false;
  }

  // Slots of the older layout (raw 1 MiB at i MiB, details in NVS): kept out of
  // the store's allocations, then moved in, one by one, while there is room.
  uint16_t seq = 0;
  nvs_get_u16(s_nvs, "seq", &seq);
  for (unsigned i = 0; i < LEGACY_SLOTS; i++) {
    slot_t o;
    meta_load('s', i, &o);
    s_legacy[i] = false;
    if (!o.used) continue;
    if (ss_used(&s_ss, i)) {              // moved before, its old record left by a power cut
      slot_t z;
      memset(&z, 0, sizeof z);
      meta_save('s', i, &z);
      continue;
    }
    s_legacy[i] = true;
    ss_reserve(&s_ss, i * (FLASH_SIZE / SS_BLOCK), FLASH_SIZE / SS_BLOCK, true);
  }
  for (unsigned i = 0; i < LEGACY_SLOTS; i++) {
    if (!s_legacy[i]) continue;
    slot_t o;
    meta_load('s', i, &o);
    if (esp_partition_read(p_slots, i * FLASH_SIZE, s_b, FLASH_SIZE) != ESP_OK) continue;
    if (!o.kb) o.kb = image_kb(s_b);
    if (!o.seq) o.seq = ++seq;
    int64_t t = now_us();
    if (slot_write(i, s_b, &o) == SS_OK)
      printf("Slot %u (%s) moved to the compressed store: %u KB, %.1f s\n", i + 1, o.name,
             (unsigned)s_slot[i].stored_kb, (now_us() - t) / 1e6);
    else
      printf("Slot %u (%s) stays in the older layout for now (no room)\n", i + 1, o.name);
  }
  nvs_set_u16(s_nvs, "seq", seq);
  nvs_commit(s_nvs);
  for (unsigned i = 0; i < NSLOTS; i++) slot_fill(i);

  // Once: slots stored before the store undid the FM-1's flash cipher (2026-12-03,
  // plain deflate or sparse: about 30 % bigger) are stored again.
  uint8_t pack = 0;
  nvs_get_u8(s_nvs, "pack", &pack);
  if (pack < 1) {
    for (unsigned i = 0; i < NSLOTS; i++) {
      if (!ss_used(&s_ss, i) || s_slot[i].fmt == SS_FMT_DEFLATE_SFC) continue;
      slot_t d = s_slot[i];
      unsigned before = d.stored_kb;
      int64_t t = now_us();
      if (slot_read(i, s_b) == SS_OK && slot_write(i, s_b, &d) == SS_OK)
        printf("Slot %u (%s) stored again: %u -> %u KB, %.1f s\n", i + 1, d.name, before,
               (unsigned)s_slot[i].stored_kb, (now_us() - t) / 1e6);
    }
    nvs_set_u8(s_nvs, "pack", 1);
    nvs_commit(s_nvs);
  }

  // The current firmware: its image in the current partition, its details in NVS
  // (an older version kept only "curok" / "curname").
  // Or kept as a slot (NVS "curslot", "cursum": current_in_slot): its image is read
  // only when needed (cur_image); a slot that moved (a SWAP cut short) is found by it.
  meta_load('c', 0, &s_cur);
  uint8_t ok = s_cur.used, cs = 0xFF;
  nvs_get_u8(s_nvs, "curslot", &cs);
  s_a_ok = false;
  s_cur_slot = -1;
  if (cs != 0xFF) {                          // (details cleared: a power cut in current_in_slot)
    uint32_t sum = 0;
    nvs_get_u32(s_nvs, "cursum", &sum);
    int k = ok ? slot_with(sum, s_cur.crc, cs < NSLOTS ? cs : -1, -1) : -1;
    if (k >= 0) {
      s_cur_slot = k;
      s_cur.kb = s_slot[k].kb;
      if (k != cs) {
        nvs_set_u8(s_nvs, "curslot", (uint8_t)k);
        nvs_commit(s_nvs);
      }
    } else {
      memset(&s_cur, 0, sizeof s_cur);
    }
  } else {
    if (!ok) nvs_get_u8(s_nvs, "curok", &ok);
    if (ok && esp_partition_read(p_cur, 0, s_a, FLASH_SIZE) == ESP_OK && image_present(s_a)) {
      s_a_ok = true;
      if (!s_cur.used) {
        size_t n = sizeof s_cur.name;
        s_cur.used = 1;
        if (nvs_get_str(s_nvs, "curname", s_cur.name, &n) != ESP_OK) s_cur.name[0] = 0;
      }
      s_cur.crc = code_crc(s_a);
      s_cur.kb = image_kb(s_a);
    } else {
      memset(&s_cur, 0, sizeof s_cur);
    }
  }
  print_library();

  if (mode != 'L') {
    uint8_t lan = 0;
    nvs_get_u8(s_nvs, "lanok", &lan);
    s_lan_ok = lan && esp_partition_read(p_lan, 0, s_lan, FLASH_SIZE) == ESP_OK && image_present(s_lan);
    if (s_lan_ok) printf("Launcher: code CRC %08lX\n", (unsigned long)code_crc(s_lan));
    else printf("No launcher yet: install switcher.fwsc on the FM-1 from a computer, the chip keeps it when it starts.\n");
    lan_pad_scan();
    pad_guard_load();
    if (s_pad_off) dlog("Pad: off (a launcher never came)");
  }
  return true;
}

// The fallback stays armed ("keynext") until the key is used or given up
// (app_main: key_disarm), or until the next power-on, which uses it once and
// clears it first (boot_early).
static void key_disarm(void) {
  nvs_set_u8(s_nvs, "keynext", 0);
  nvs_commit(s_nvs);
}

// A chip update runs on trial until this: it reached the FM-1 over USB (a
// firmware's MIDI interface, or the ROM's loader, answered). Without it, the
// next restart goes back to the previous firmware.
static void app_confirm(void) {
  static bool done;
  if (done) return;
  done = true;
  esp_ota_img_states_t st;
  const esp_partition_t *run = esp_ota_get_running_partition();
  if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) log_t("Chip firmware confirmed: it stays");
    else log_t("ERROR: the chip firmware could not be confirmed");
  }
}

static void arm_key_and_restart(const char *why) {
  log_t("%s: the next power-on of the FM-1 opens the library (ROM key). Switch the FM-1 off, then on"
        " (within %d s).", why, KEY_WAIT_MS / 1000);
  nvs_set_u8(s_nvs, "keynext", 1);
  nvs_commit(s_nvs);
  dlog("%s: ROM key armed", why);
  dlog_save();
  fflush(stdout);
  vTaskDelay(pdMS_TO_TICKS(100));
  esp_restart();
}

// ---------------------------------------------------------------- USB-MIDI host
static usb_transfer_t *s_tmin, *s_tmout;
static uint8_t s_mid_in_ep, s_mid_out_ep;
static volatile bool s_min_active;

#define QN 24            // frames waiting (a chip update block: 19 DATA frames)
#define QF 160           // bytes in a frame, F0 and F7 included (DATA: 140)
static uint8_t s_q[QN][QF];
static uint8_t s_qlen[QN];
static volatile uint8_t s_qhead, s_qtail;
static uint8_t s_fr[QF];
static int s_frn = -1;           // -1: outside a SysEx
static uint8_t s_held[16];       // notes held on the firmware's USB-MIDI output (bit per note)
static volatile bool s_gesture;
#define NLOG 16
static volatile uint16_t s_nlog[NLOG];   // note events for the console: note | on << 8
static volatile uint8_t s_nlog_w, s_nlog_r;

static void sx_byte(uint8_t b) {
  if (b == 0xF0) s_frn = 0;
  if (s_frn < 0) return;
  if (s_frn < QF) s_fr[s_frn++] = b;
  if (b == 0xF7) {
    uint8_t next = (uint8_t)((s_qhead + 1) % QN);
    if (next != s_qtail && s_frn <= QF) {
      memcpy(s_q[s_qhead], s_fr, s_frn);
      s_qlen[s_qhead] = (uint8_t)s_frn;
      s_qhead = next;
    }
    s_frn = -1;
  }
}

static bool held(int n) { return n >= 0 && n < 128 && (s_held[n >> 3] >> (n & 7) & 1); }

// The gesture: the lowest key, the highest, the lowest, the highest, the lowest, the
// highest (GESTURE_PRESSES note-ons alternating between two notes GESTURE_SPAN apart, the lower one first), all within
// GESTURE_SEQ_MS, with no other note-on between them. Note-offs do not matter. Before: the two keys held together
// 2 s; AMB-1 plays by itself ("Notes: 29 on, 36..84, 7 held") and some of its chords held two such notes 2 s (65+91,
// then 38+64): each start of it went back to the library. A firmware playing on its own does not alternate between
// exactly two notes three times in a row with nothing else; an arpeggio on such a pair would (not seen yet).
// s_seq_lo: the lower note (-1: none yet), s_seq_k: presses so far, s_seq_t: the first one's time.
static int s_seq_lo = -1, s_seq_first = -1;
static unsigned s_seq_k, s_seq_best;
static int s_seq_best_lo = -1;
static int64_t s_seq_t;

static void seq_note_on(int n) {
  int64_t t = now_us();
  if (s_seq_k && t - s_seq_t > (int64_t)GESTURE_SEQ_MS * 1000) s_seq_k = 0;   // too slow: over
  if (s_seq_k >= 2) {
    int want = (s_seq_k & 1) ? s_seq_lo + GESTURE_SPAN : s_seq_lo;   // (even count: the high one just came)
    if (n == want) {
      s_seq_k++;
    } else {
      s_seq_k = 0;                       // another note: over (it may start a new one, below)
    }
  } else if (s_seq_k == 1) {
    if (n == s_seq_first + GESTURE_SPAN) {
      s_seq_lo = s_seq_first;
      s_seq_k = 2;
    } else {
      s_seq_k = 0;
    }
  }
  if (s_seq_k == 0) {                    // a first press: the lower note, maybe
    s_seq_first = n;
    s_seq_lo = -1;
    s_seq_k = 1;
    s_seq_t = t;
  }
  if (s_seq_k >= 2 && s_seq_k > s_seq_best) {    // for the LOG: the longest run
    s_seq_best = s_seq_k;
    s_seq_best_lo = s_seq_lo;
  }
  if (s_seq_k >= GESTURE_PRESSES) {
    s_gesture = true;
    s_seq_k = 0;
  }
}

static void note(uint8_t n, bool on) {
  n &= 0x7F;
  if ((uint8_t)(s_nlog_w + 1) % NLOG != s_nlog_r) {
    s_nlog[s_nlog_w] = (uint16_t)(n | (on ? 0x100 : 0));
    s_nlog_w = (uint8_t)((s_nlog_w + 1) % NLOG);
  }
  if (on) s_held[n >> 3] |= (uint8_t)(1u << (n & 7));
  else s_held[n >> 3] &= (uint8_t)~(1u << (n & 7));
  if (on) seq_note_on(n);
}

// A run still going when the window ends: the rest of its GESTURE_SEQ_MS.
static bool seq_going(void) {
  return s_seq_k >= 2 && now_us() - s_seq_t <= (int64_t)GESTURE_SEQ_MS * 1000;
}

static void midi_in_cb(usb_transfer_t *t) {
  s_min_active = false;
  if (t->status != USB_TRANSFER_STATUS_COMPLETED) return;
  for (int i = 0; i + 3 < t->actual_num_bytes; i += 4) {
    const uint8_t *p = &t->data_buffer[i];
    int cin = p[0] & 0x0F, n = cin == 0x4 || cin == 0x7 ? 3 : cin == 0x6 ? 2 : cin == 0x5 ? 1 : 0;
    for (int k = 0; k < n; k++) sx_byte(p[1 + k]);
    if (cin == 0x9) note(p[2], p[3] != 0);          // note on (velocity 0 = off)
    else if (cin == 0x8) note(p[2], false);         // note off
  }
  if (!s_dev_gone) {
    t->num_bytes = 64;
    if (usb_host_transfer_submit(t) == ESP_OK) s_min_active = true;
  }
}

// Finds the MIDI streaming interface on s_dev, claims it, starts the IN reads.
static bool midi_claim(void) {
  const usb_config_desc_t *cfg = NULL;
  int itf = -1, alt = 0;
  s_mid_in_ep = s_mid_out_ep = 0;
  if (usb_host_get_active_config_descriptor(s_dev, &cfg) != ESP_OK || !cfg) return false;
  const uint8_t *p = (const uint8_t *)cfg;
  int total = cfg->wTotalLength, off = 0;
  bool in_midi = false;
  while (off + 2 <= total) {
    uint8_t len = p[off], type = p[off + 1];
    if (len == 0) break;
    if (type == 0x04 && len >= 9) {
      in_midi = p[off + 5] == 0x01 && p[off + 6] == 0x03;
      if (in_midi && itf < 0) { itf = p[off + 2]; alt = p[off + 3]; }
    } else if (type == 0x05 && len >= 7 && in_midi && (p[off + 3] & 3) == 2) {
      if (p[off + 2] & 0x80) { if (!s_mid_in_ep) s_mid_in_ep = p[off + 2]; }
      else if (!s_mid_out_ep) s_mid_out_ep = p[off + 2];
    }
    off += len;
  }
  if (itf < 0 || !s_mid_in_ep || !s_mid_out_ep) {
    printf("    no USB-MIDI interface\n");
    return false;
  }
  if (usb_host_interface_claim(s_client, s_dev, itf, alt) != ESP_OK) {
    printf("    ERROR: cannot claim MIDI interface %d\n", itf);
    return false;
  }
  s_claimed_itf = itf;
  printf("    USB-MIDI: interface %d, bulk OUT %02X IN %02X\n", itf, s_mid_out_ep, s_mid_in_ep);
  if (!s_tmin) {
    ESP_ERROR_CHECK(usb_host_transfer_alloc(64, 0, &s_tmin));
    ESP_ERROR_CHECK(usb_host_transfer_alloc(64, 0, &s_tmout));
  }
  s_qhead = s_qtail = 0;
  s_frn = -1;
  memset(s_held, 0, sizeof s_held);
  s_gesture = false;
  s_seq_lo = s_seq_first = s_seq_best_lo = -1;
  s_seq_k = s_seq_best = 0;
  s_tmin->device_handle = s_dev;
  s_tmin->bEndpointAddress = s_mid_in_ep;
  s_tmin->callback = midi_in_cb;
  s_tmin->num_bytes = 64;
  s_tmin->timeout_ms = 0;
  if (usb_host_transfer_submit(s_tmin) != ESP_OK) return false;
  s_min_active = true;
  return true;
}

// Stops the IN reads (the endpoint flushed if the device is still there).
static void midi_stop(void) {
  if (s_min_active && !s_dev_gone && s_dev) {
    usb_host_endpoint_halt(s_dev, s_mid_in_ep);
    usb_host_endpoint_flush(s_dev, s_mid_in_ep);
  }
  int64_t end = now_us() + 500000;
  while (s_min_active && now_us() < end) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
  if (!s_dev_gone && s_dev) usb_host_endpoint_clear(s_dev, s_mid_in_ep);
}

// A whole SysEx frame (F0 .. F7) to the device, as USB-MIDI packets, in as many
// 64-byte transfers as it takes. (One transfer holds 16 packets, 48 bytes: until
// 2026-12-03 the rest was dropped, F7 included, so a SLOT frame with a long name
// and maker, e.g. "Felucca" / "Hugelton Instruments" at 49 bytes, never reached the
// launcher, which then showed that slot as unknown, "...".)
static bool midi_send(const uint8_t *f, int n) {
  uint8_t *o = s_tmout->data_buffer;
  int i = 0;
  while (i < n) {
    int k = 0;
    while (i < n && k + 4 <= 64) {
      int rem = n - i;
      int take = rem > 3 ? 3 : rem;
      o[k] = rem > 3 ? 0x04 : rem == 1 ? 0x05 : rem == 2 ? 0x06 : 0x07;
      for (int j = 0; j < 3; j++) o[k + 1 + j] = j < take ? f[i + j] : 0;
      k += 4;
      i += take;
    }
    if (!xfer_sync(s_tmout, s_mid_out_ep, k, NULL)) return false;
  }
  return true;
}

// Soft key: the running firmware jumps to its ROM (fm1-base, Felucca; other
// firmwares: unverified). Then the ROM must enumerate within ms. True: the ROM
// is open and claimed.
static bool soft_key_to_rom(int ms) {
  static const uint8_t softkey[] = {0xF0, 0x22, 0x24, 0x35, 0x7D, 0xF7};
  log_t("Soft key: the firmware enters ROM mode");
  dlog("Soft key sent");
  midi_send(softkey, sizeof softkey);
  int64_t end = now_us() + 3000000;
  while (!s_dev_gone && now_us() < end) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
  bool gone = s_dev_gone;
  midi_stop();
  dev_close();
  if (!gone) {
    log_t("The firmware ignored the soft key (it is still connected)");
    dlog("Soft key ignored");
    return false;
  }
  dlog("Firmware gone");
  bool ok = open_rom(ms);
  dlog(ok ? "ROM on USB" : "No ROM on USB");
  return ok;
}

// ---------------------------------------------------------------- protocol
enum { CMD_HELLO = 0x01, CMD_LIST = 0x02, CMD_LOG = 0x03, CMD_LOAD = 0x10, CMD_SAVE = 0x11, CMD_ERASE = 0x12,
       CMD_RENAME = 0x13, CMD_SWAP = 0x14, CMD_RATE = 0x15, CMD_SORT = 0x16, CMD_STORE = 0x17,
       CMD_INFO = 0x41, CMD_SLOT = 0x42, CMD_STATUS = 0x43, CMD_SPACE = 0x44, CMD_SLOTX = 0x45, CMD_LOGLINE = 0x46,
       CMD_UPD_OFFER = 0x20, CMD_UPD_DATA = 0x21, CMD_UPD_READ = 0x50 };   // chip update
#define SLOT_CURRENT 0x7F

static void fl_send(uint8_t cmd, const uint8_t *data, int n, const char *text, const char *text2) {
  uint8_t f[80];
  int k = 0;
  f[k++] = 0xF0; f[k++] = 0x7D; f[k++] = 0x46; f[k++] = 0x4C; f[k++] = cmd;
  for (int i = 0; i < n && k < 40; i++) f[k++] = data[i] & 0x7F;
  for (int i = 0; text && text[i] && k < 64; i++) f[k++] = (uint8_t)text[i] & 0x7F;
  if (text2) {                                   // a second text after a 00 byte
    f[k++] = 0x00;
    for (int i = 0; text2[i] && k < 78; i++) f[k++] = (uint8_t)text2[i] & 0x7F;
  }
  f[k++] = 0xF7;
  midi_send(f, k);
}

// 32 bits in 5 bytes of 7 bits (low first); 14 / 16 bits in 2 / 3 (high first).
static void put35(uint8_t *d, uint32_t v) { for (int i = 0; i < 5; i++) d[i] = (uint8_t)((v >> (7 * i)) & 0x7F); }
static void put14(uint8_t *d, uint32_t v) { d[0] = (uint8_t)((v >> 7) & 0x7F); d[1] = (uint8_t)(v & 0x7F); }
static void put16(uint8_t *d, uint32_t v) { d[0] = (uint8_t)((v >> 14) & 0x03); put14(d + 1, v & 0x3FFF); }

static void send_status(int code, const char *text) {
  uint8_t c = (uint8_t)code;
  log_t("-> STATUS %d %s", code, text);
  fl_send(CMD_STATUS, &c, 1, text, NULL);
}

// SLOT v3: slot, state, flags, crc(5), KB(2), order(2), version(3), name, 00, maker.
// Flags: bit 0 same code as current; bit 1 (v4) also the slot it was last loaded from or saved to;
// bits 2-3 (v5) the rating, 0-3 stars (older launchers read bits 0 and 1 only).
static void send_slot(unsigned i) {
  const slot_t *s = &s_slot[i];
  bool same = s->used && s_cur.used && s->crc == s_cur.crc;
  uint8_t d[15] = {(uint8_t)i, s->used,
                   (uint8_t)((same ? 1 : 0) | (same && last_get() == i ? 2 : 0) | (s->used ? (s->rating & 3) << 2 : 0))};
  put35(d + 3, s->used ? s->crc : 0);
  put14(d + 8, s->used ? s->kb : 0);
  put14(d + 10, s->used ? s->seq : 0);
  put16(d + 12, s->used ? s->ver : 0);
  fl_send(CMD_SLOT, d, sizeof d, s->used ? s->name : "", s->used ? s->maker : "");
}

// INFO v3: slots, current present, crc(5), KB(2), version(3), name, 00, maker
static void send_info(void) {
  uint8_t d[12] = {(uint8_t)NSLOTS, s_cur.used};
  put35(d + 2, s_cur.used ? s_cur.crc : 0);
  put14(d + 7, s_cur.used ? s_cur.kb : 0);
  put16(d + 9, s_cur.used ? s_cur.ver : 0);
  fl_send(CMD_INFO, d, sizeof d, s_cur.used ? s_cur.name : "", s_cur.used ? s_cur.maker : "");
}

// LOG (v4): LOGLINE frames <line> <text>, line 0 first (the launcher clears its
// list on it): the last NBOOTS starts, then the last DLINES event lines (several
// starts, each from its "=" line). Times are ms (starts) or seconds (events)
// since the chip was powered.
static void send_log(void) {
  char t[56];
  uint8_t n = 0;
  fl_send(CMD_LOGLINE, &n, 1, "Starts, newest first (ms):", NULL);
  n++;
  for (int i = 0; i < NBOOTS; i++) {
    const boot_rec_t *b = &s_boots[i];
    if (!b->mode) continue;
    int k = snprintf(t, sizeof t, "%d %s q%u %c m%u", -i, reset_text(b->reason), b->quick, b->mode, b->t_main);
    if (b->mode == 'K' && k > 0 && k < (int)sizeof t) {
      if (b->key == 1) snprintf(t + k, sizeof t - k, " key%u ack%u", b->t_key, b->t_ack);
      else snprintf(t + k, sizeof t - k, " key%u %s", b->t_key, b->key == 2 ? "NO ACK" : "cut");
    }
    fl_send(CMD_LOGLINE, &n, 1, t, NULL);
    n++;
  }
  fl_send(CMD_LOGLINE, &n, 1, "Events, newest first (s):", NULL);
  n++;
  // Newest first: each start's "=" line comes after its events.
  for (int i = s_dn - 1; i >= 0 && n < 0x7F; i--, n++) fl_send(CMD_LOGLINE, &n, 1, s_dl[i], NULL);
  log_t("-> LOG: %u lines", n);
}

// SLOTX (v4, ignored by older launchers): slot, KiB taken in the chip (2), format (0 older layout, 1 deflate, 2 sparse)
static void send_slotx(unsigned i) {
  const slot_t *s = &s_slot[i];
  uint8_t d[4] = {(uint8_t)i};
  put14(d + 1, s->used ? s->stored_kb : 0);
  d[3] = s->used ? s->fmt : 0;
  fl_send(CMD_SLOTX, d, sizeof d, NULL, NULL);
}

// SPACE (v4): free KiB (2), total KiB (2) of the slots' partition
static void send_space(void) {
  uint8_t d[4];
  put14(d, ss_free_blocks(&s_ss) * (SS_BLOCK / 1024));
  put14(d + 2, s_ss.nblocks * (SS_BLOCK / 1024));
  fl_send(CMD_SPACE, d, sizeof d, NULL, NULL);
}

static void send_slots(void) {
  for (unsigned i = 0; i < NSLOTS; i++) {
    send_slot(i);
    send_slotx(i);
  }
  send_space();
}

static void do_save(unsigned s) {
  if (!s_cur.used) { send_status(2, "No current firmware"); return; }
  send_status(1, "Saving...");
  if (!cur_image()) { send_status(2, "Current unreadable"); return; }
  uint16_t seq = 0;
  nvs_get_u16(s_nvs, "seq", &seq);
  slot_t d = s_cur;
  d.seq = (uint16_t)(seq + 1);
  d.rating = s_slot[s].used && s_slot[s].crc == s_cur.crc ? s_slot[s].rating : 0;   // (the same firmware: kept)
  int e = slot_write(s, s_a, &d);
  if (e != SS_OK) {
    send_slot(s);
    send_slotx(s);
    send_space();
    send_status(2, ss_text(e));
    return;
  }
  nvs_set_u16(s_nvs, "seq", d.seq);
  nvs_commit(s_nvs);
  last_set((uint8_t)s);       // the FM-1's next settings of this firmware go back here
  lastid_learn();             // (the names seen before the library opened: this firmware's)
  send_slots();               // (the "active" flag may have moved)
  char t[32];
  snprintf(t, sizeof t, "Stored in %u (%u KB)", s + 1, (unsigned)s_slot[s].stored_kb);
  send_status(0, t);
}

static void do_erase(unsigned s) {
  if ((int)s == s_cur_slot && slot_with(s_slot[s].raw_crc, s_cur.crc, -1, (int)s) < 0) {
    send_status(1, "Keeping current...");      // (kept as this slot only: read now, copied once it goes)
    cur_image();
  }
  int e = slot_clear(s);
  cur_relocate();
  send_slot(s);
  send_slotx(s);
  send_space();
  send_status(e == SS_OK ? 0 : 2, e == SS_OK ? "Slot cleared" : ss_text(e));
}

// Slots a and b trade places (one may be empty: a move); the slot last loaded and
// "current" kept as a slot follow their images. SS_E_ARG: an older-layout slot.
static int swap_slots(unsigned a, unsigned b) {
  int e = SS_OK;
  if ((a < LEGACY_SLOTS && s_legacy[a]) || (b < LEGACY_SLOTS && s_legacy[b])) e = SS_E_ARG;
  else if (a != b) e = ss_swap(&s_ss, a, b);
  if (e == SS_OK && a != b) {
    uint8_t last = last_get();
    if (last == a || last == b) {             // the slot last loaded moved (its USB identity stays)
      nvs_set_u8(s_nvs, "last", last == a ? (uint8_t)b : (uint8_t)a);
      nvs_commit(s_nvs);
    }
    log_t("Slots %u and %u swapped", a + 1, b + 1);
  }
  slot_fill(a);
  slot_fill(b);
  cur_relocate();                             // ("current" kept as a or b follows it)
  return e;
}

// SWAP: slots a and b trade places. The launcher sends the next one only after this STATUS.
static void do_swap(unsigned a, unsigned b) {
  int e = swap_slots(a, b);
  send_slot(a);
  send_slotx(a);
  send_slot(b);
  send_slotx(b);
  if (e == SS_OK) {
    char t[32];
    snprintf(t, sizeof t, "Moved to %u", b + 1);
    send_status(0, t);
  } else {
    send_status(2, e == SS_E_ARG ? "Older layout: save it again" : ss_text(e));
  }
}

// RATE (v5): a slot's rating, 0 (none) to SS_RATING_MAX stars, kept in its header
// (it follows the firmware when slots move, and goes when the slot is cleared).
static void do_rate(unsigned s, unsigned r) {
  if (!s_slot[s].used) { send_status(2, "Empty slot"); return; }
  if (r > SS_RATING_MAX) { send_status(2, "No such rating"); return; }
  int e = SS_OK;
  if (s_slot[s].rating != r) {
    if (!ss_used(&s_ss, s)) {
      e = SS_E_ARG;                           // an older-layout slot: no header to keep it in
    } else {
      slot_t d = s_slot[s];
      d.rating = (uint8_t)r;
      e = slot_details(s, &d);
    }
  }
  send_slot(s);
  send_slotx(s);
  send_space();
  if (e == SS_OK) {
    char t[32];
    if (r) snprintf(t, sizeof t, "Rated %u star%s", r, r > 1 ? "s" : "");
    else snprintf(t, sizeof t, "Rating cleared");
    log_t("Slot %u rated %u", s + 1, r);
    send_status(0, t);
  } else {
    send_status(2, e == SS_E_ARG ? "Older layout: save it again" : ss_text(e));
  }
}

// SORT (v5): the slots in rating order, the best first (the same rating: in slot
// order), the empty ones last. Done as swaps, each one safe from a power cut (a
// cut leaves the order half done, every firmware whole).
static void do_sort(void) {
  for (unsigned i = 0; i < LEGACY_SLOTS && i < NSLOTS; i++)
    if (s_legacy[i]) { send_status(2, "Older layout: save it again"); return; }
  send_status(1, "Sorting...");
  uint8_t want[NSLOTS], at[NSLOTS];          // want[k]: the slot (as it is now) that goes to k; at[p]: the one at p
  unsigned k = 0, moves = 0;
  for (int r = SS_RATING_MAX; r >= 0; r--)
    for (unsigned i = 0; i < NSLOTS; i++)
      if (s_slot[i].used && s_slot[i].rating == r) want[k++] = (uint8_t)i;
  for (unsigned i = 0; i < NSLOTS; i++)
    if (!s_slot[i].used) want[k++] = (uint8_t)i;
  for (unsigned i = 0; i < NSLOTS; i++) at[i] = (uint8_t)i;
  int e = SS_OK;
  for (k = 0; k < NSLOTS && e == SS_OK; k++) {
    unsigned p = k;
    while (p < NSLOTS - 1 && at[p] != want[k]) p++;   // (at k or after: the places before are done)
    if (p == k) continue;
    if (s_slot[k].used || s_slot[p].used) {           // (two empty slots: nothing to move)
      e = swap_slots(k, p);
      if (e == SS_OK) moves++;
    }
    uint8_t t = at[k];
    at[k] = at[p];
    at[p] = t;
  }
  send_slots();
  if (e != SS_OK) { send_status(2, ss_text(e)); return; }
  char t[32];
  if (moves) snprintf(t, sizeof t, "Sorted: %u move%s", moves, moves > 1 ? "s" : "");
  else snprintf(t, sizeof t, "Already in order");
  log_t("Sorted by rating: %u swaps", moves);
  send_status(0, t);
}

// RENAME: a slot's new name (the current firmware's too when it is that firmware
// and still had the slot's old name).
static void do_rename(unsigned s, const char *name) {
  if (!s_slot[s].used) { send_status(2, "Empty slot"); return; }
  if (!name[0]) { send_status(2, "No name"); return; }
  char old[SLOT_NAME_MAX + 1];
  copy_name(old, s_slot[s].name);
  slot_t d = s_slot[s];
  copy_name(d.name, name);
  int e = slot_details(s, &d);
  if (e == SS_OK && s_cur.used && s_cur.crc == d.crc && !strcmp(s_cur.name, old)) {
    copy_name(s_cur.name, name);
    meta_save('c', 0, &s_cur);
    send_info();
  }
  send_slot(s);
  send_slotx(s);
  send_space();
  send_status(e == SS_OK ? 0 : 2, e == SS_OK ? "Renamed" : ss_text(e));
}

// The slot save_back writes (the one last loaded: same code, another image), or -1.
// sum: the whole CRC-32 of s_a.
static int back_slot(uint32_t sum) {
  uint8_t last = last_get();
  if (last >= NSLOTS || !s_slot[last].used || s_slot[last].crc != s_cur.crc) return -1;
  return s_slot[last].fmt && s_slot[last].raw_crc == sum ? -1 : last;
}

// The library opened from the firmware last loaded (same code): its settings and
// sounds, as the FM-1 holds them now, go back into its slot.
static void save_back(uint32_t sum) {
  int last = back_slot(sum);
  if (last < 0) return;
  slot_t d = s_slot[last];
  d.kb = s_cur.kb;
  log_t("Slot %u (%s): its settings saved back...", last + 1, d.name);
  int e = slot_write(last, s_a, &d);
  if (e == SS_OK) {
    s_saved_back = last;
    log_t("Slot %u updated: %u KB", last + 1, (unsigned)s_slot[last].stored_kb);
  } else {                          // (the slot keeps its older settings; the FM-1's are kept as "current")
    s_back_failed = last;
    s_back_err = e;
  }
}

// "Slot n not updated: why" into m (40 bytes at least), when save_back failed: then forgotten.
static bool back_fail_text(char *m, size_t n) {
  if (s_back_failed < 0) return false;
  snprintf(m, n, "Slot %d not updated: %s", s_back_failed + 1, ss_text(s_back_err));
  s_back_failed = -1;
  return true;
}

// The firmware the library opened from: its settings back into its slot
// (save_back), then kept as "current" (so it survives a power cut in the library):
// as a slot that holds the same image (current_in_slot: nothing written), else as a
// copy in the chip's current partition. Done once the library has shown its list
// (tell: the launcher hears about it). Until 2026-12-06 it was done before the
// launcher was served, which showed "Waiting for the chip..." through it: seconds,
// up to 1 MiB written. The commands the launcher sends meanwhile wait (one task), so
// none sees it half done.
static bool s_keep_pending;
static void finish_current(bool tell) {
  if (!s_keep_pending) return;
  s_keep_pending = false;
  uint32_t sum = ss_crc32(s_a, FLASH_SIZE);
  uint8_t last = last_get();
  int keep = slot_with(sum, s_cur.crc, last < NSLOTS ? last : -1, -1);
  if (tell && (keep < 0 || back_slot(sum) >= 0)) send_status(1, "Keeping current...");
  int64_t t = now_us();
  s_saved_back = s_back_failed = -1;   // (one a launcher that went at once never heard of: old news)
  save_back(sum);
  int sb = s_saved_back;
  if (sb >= 0) {
    dlog("Saved back to %d: %.1f s", sb + 1, (now_us() - t) / 1e6);
    keep = sb;                      // (it now holds this image)
  }
  if (keep >= 0) current_in_slot(keep, sum);
  else persist_current();
  if (!tell) return;                // (s_saved_back, s_back_failed: said at the next HELLO)
  s_saved_back = -1;
  char m[48];
  if (back_fail_text(m, sizeof m)) {   // (the slot unchanged: its details as the launcher has them)
    send_space();
    send_status(2, m);
    return;
  }
  if (sb >= 0) {
    send_slot((unsigned)sb);
    send_slotx((unsigned)sb);
    send_space();
    snprintf(m, sizeof m, "Slot %d updated", sb + 1);
  }
  send_status(0, sb >= 0 ? m : "Ready");
}

// rom_begin with the library's shorter first wait (NVS "cbw", ms): if the ROM then
// never answers, the next sessions wait FIRST_CBW_DELAY_MS again, as
// FM-1-transporter does. (The FM-1 restarts on its firmware by itself: nothing
// was written yet.)
#define CBW_SHORT_MS 300
static bool rom_open_begin(void) {
  uint16_t ms = CBW_SHORT_MS;
  if (s_nvs_ok) nvs_get_u16(s_nvs, "cbw", &ms);
  s_cbw_ms = ms;
  if (rom_begin()) return true;
  if (s_inq_failed && ms < FIRST_CBW_DELAY_MS && s_nvs_ok) {
    nvs_set_u16(s_nvs, "cbw", FIRST_CBW_DELAY_MS);
    nvs_commit(s_nvs);
    dlog("ROM silent after %u ms: %d ms next", ms, FIRST_CBW_DELAY_MS);
  }
  return false;
}


// Writes the sectors of img that differ from the FM-1's (flash_sync); each one is read back
// and compared as it is written, so no second pass over the whole flash follows: what was not
// written was not touched. The boot area must already match (never written). cur then holds
// what the flash holds: img, but in the launcher's padding when img is the launcher (s_lan_pad, its sectors left as
// they are). guess: cur was not read in this ROM session (see flash_sync).
static bool write_verified(uint8_t *cur, const uint8_t *img, const char *what, bool guess) {
  int64_t t = now_us();
  bool ok = flash_sync(cur, img, guess, img == s_lan && s_pad_skip ? s_lan_pad : NULL);
  s_pad_skip = false;
  s_c_known = ok && cur == s_c;
  if (!ok) {
    dlog("%s: %s", what, memcmp(cur, img, WRITE_MIN) ? "boot area differs" : "WRITE FAILED");
    return false;
  }
  dlog("%s: %lu, %.1f s", what, (unsigned long)s_ws.sectors, (now_us() - t) / 1e6);   // (33 characters at most)
  if (s_ws.kept) dlog("Padding left: %lu sectors", (unsigned long)s_ws.kept);
  if (s_ws.sectors) {
    dlog("Erase %.1f program %.1f read %.1f s", s_ws.t_erase / 1e6, s_ws.t_prog / 1e6, s_ws.t_check / 1e6);
    // where the program time goes (the helper's speed, 2026-12-06): data sent / PROGRAM calls, status polls in
    // thousands (page programs, sector erases, block erases), then what one call, a 4 KiB READ, its READ_MEMORY
    // and one poll cost
    dlog("Send %.1f run %.1f s", s_ws.t_up / 1e6, s_ws.t_run / 1e6);
    dlog("Polls k pg%lu se%lu be%lu", (unsigned long)(s_ws.pg / 1000), (unsigned long)(s_ws.se / 1000),
         (unsigned long)(s_ws.be / 1000));
    if (s_cal_nop >= 0)
      dlog("Call %.1f RD %.1f MR %.1f/%.1f ms", s_cal_nop, s_cal_rd, s_cal_mr, s_cal_mr4);   // (/ one 4 KiB)
    if (s_cal_nop >= 0)
      dlog("MW 4K %.1f ms, MW %u", s_cal_mw4, s_mw_size);
    if (s_fast) dlog("Fast RD %.1f poll %.2f us", s_cal_rdf, s_cal_pollf);
    else dlog("Fast clock off");
    if (s_cal_nop >= 0)
      dlog("Poll %.2f us", s_cal_poll);
  }
  if (s_ws.blocks)
    dlog("%lu blocks, 1st programs %.2f s", (unsigned long)s_ws.blocks, s_ws.t_first / 1e6);
  return true;
}

// Read pass 1, timed for the LOG.
static bool read_timed(uint8_t *dst) {
  int64_t t = now_us();
  bool ok = read_pass(dst, 1);
  if (dst == s_c) s_c_known = ok;
  if (ok) dlog("Flash read: %.1f s (MR %u)", (now_us() - t) / 1e6, s_mr_size);
  else dlog("Flash read FAILED (%.1f s)", (now_us() - t) / 1e6);
  return ok;
}

// Writes img through the open ROM and boots it. The NVS "pend" record makes the
// next entry finish a write that stopped halfway.
static bool rom_write_image(const uint8_t *img, uint8_t pend) {
  nvs_set_u8(s_nvs, "pend", pend);
  nvs_commit(s_nvs);
  if (!rom_open_begin()) { rom_end(false); return false; }
  // The FM-1 holds the launcher this chip wrote (or read) moments ago: that guess spares the
  // full read; the sectors it says need no write are still read and compared (flash_sync).
  bool guess = s_c_known;
  if (guess) dlog("No full read (guess: launcher)");
  bool ok = (guess || read_timed(s_c)) && write_verified(s_c, img, "Written", guess);
  if (ok) {
    nvs_set_u8(s_nvs, "pend", 0xFF);
    nvs_commit(s_nvs);
  }
  rom_end(ok);
  return ok;
}

// A LOAD's slot is read (inflated, ~0.3 s) on the other core while the launcher goes to
// its ROM (~0.8 s), not before.
static struct {
  volatile bool done;
  unsigned slot;
  int err;
  int64_t us;
} s_rd;

static void slot_read_task(void *arg) {
  (void)arg;
  int64_t t = now_us();
  s_rd.err = slot_read(s_rd.slot, s_b);
  s_rd.us = now_us() - t;
  s_rd.done = true;
  vTaskDelete(NULL);
}

static void slot_read_start(unsigned s) {
  s_rd.slot = s;
  s_rd.done = false;
  if (xTaskCreatePinnedToCore(slot_read_task, "slot_rd", 8192, NULL, 4, NULL, 1) != pdPASS) {
    s_rd.err = slot_read(s, s_b);   // (no task: here, as before)
    s_rd.us = 0;
    s_rd.done = true;
  }
}

// Waits for slot_read_task (USB events kept going: the ROM is open). True when s_b holds the slot.
static bool slot_read_wait(void) {
  int64_t t = now_us();
  while (!s_rd.done) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
  dlog("Slot %u read: %.2f s (waited %.2f)", s_rd.slot + 1, s_rd.us / 1e6, (now_us() - t) / 1e6);
  return s_rd.err == SS_OK;
}

static const char *s_hello_err;   // a LOAD's error found once in the ROM: said at the next HELLO

// After a LOAD from slot s: "current" is that slot at once (the FM-1 now runs it). Until 2026-12-06 it changed only
// when the library next opened from the loaded firmware, so a computer install in between (the chip updater, a new
// launcher) came back to the firmware before it: Skiff loaded, the updater installed, "Current: AMB-1".
// Not when the previous current firmware is kept nowhere else (not in a slot, a copy in the current partition):
// HOME still gives it back, as before, until the library opens from the new firmware.
static void current_is_loaded(unsigned s) {
  finish_current(false);             // (a current firmware read at this opening, kept first)
  if (s_cur.used && s_cur_slot < 0) {
    dlog("Current kept: not in a slot");
    return;
  }
  const slot_t *d = &s_slot[s];
  if (!d->used || !d->fmt) return;   // (a slot of the older layout: not kept as current)
  memset(&s_cur, 0, sizeof s_cur);
  s_cur.used = 1;
  s_cur.crc = d->crc;
  s_cur.kb = d->kb;
  s_cur.ver = d->ver;
  copy_name(s_cur.name, d->name);
  copy_name(s_cur.maker, d->maker);
  s_a_ok = false;                    // (s_a held the previous one)
  current_in_slot((int)s, d->raw_crc);
}

// LOAD: the launcher goes to its ROM (soft key), the image is written, it boots.
// Returns true when the launcher session is over (whatever the outcome).
static bool do_load(unsigned s) {
  const uint8_t *img;
  if (s == SLOT_CURRENT) {
    if (!s_cur.used) { send_status(2, "No current firmware"); return false; }
    if (!s_a_ok) send_status(1, "Reading...");
    if (!cur_image()) { send_status(2, "Current unreadable"); return false; }
    img = s_a;
  } else {
    if (!s_slot[s].used) { send_status(2, "Empty slot"); return false; }
    slot_read_start(s);
    img = s_b;
  }
  send_status(1, "Loading...");
  if (s == SLOT_CURRENT) splash_set("LOADING", s_cur.name, s_cur.crc);
  else splash_set("LOADING", s_slot[s].name, s_slot[s].crc);
  bool rom = soft_key_to_rom(10000);
  if (s != SLOT_CURRENT && !slot_read_wait()) {
    // Nothing written: the ROM restarts the FM-1 on the launcher by itself, which says it.
    log_t("LOAD stopped: slot %u unreadable (%s)", s + 1, ss_text(s_rd.err));
    dlog("Slot %u: %s", s + 1, ss_text(s_rd.err));
    s_hello_err = ss_text(s_rd.err);
    if (rom) dev_close();
    return true;
  }
  if (!rom) {
    log_t("FAILED: no ROM mode after the soft key");
    return true;
  }
  bool ok = rom_write_image(img, (uint8_t)s);
  s_loaded_slot = ok && s != SLOT_CURRENT ? (int)s : -1;
  if (ok && s != SLOT_CURRENT) {
    last_set((uint8_t)s);
    current_is_loaded(s);
  }
  if (ok && s == SLOT_CURRENT) {   // the current one again: its slot, when one holds that code
    uint8_t last = last_get();
    if (last < NSLOTS && !(s_slot[last].used && s_slot[last].crc == s_cur.crc)) last_forget();
  }
  log_t(ok ? "Firmware loaded: the FM-1 restarts on it"
           : "LOAD FAILED: power-cycle the FM-1 with the devkit in mode B, it will be resumed");
  return true;
}

// Serves the open launcher (MIDI claimed) until a LOAD ends the session or it goes away.
static void serve_open_launcher(void) {
  log_t("Launcher connected: %s", s_dev_product);
  dlog("Launcher connected");
  bool hello = false;
  for (;;) {
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(20));
    pc_check();
    if (s_dev_gone) {
      log_t("The launcher disconnected");
      dlog("Launcher gone");
      finish_current(false);
      dlog_save();
      midi_stop();
      dev_close();
      return;
    }
    while (s_qtail != s_qhead) {
      const uint8_t *f = s_q[s_qtail];
      int n = s_qlen[s_qtail];
      s_qtail = (uint8_t)((s_qtail + 1) % QN);
      if (n < 6 || f[1] != 0x7D || f[2] != 0x46 || f[3] != 0x4C) continue;
      uint8_t cmd = f[4], arg = n > 6 ? f[5] : 0;
      log_t("<- cmd %02X arg %u", cmd, arg);
      if (cmd == CMD_HELLO) {
        if (!hello) {                                // the time the library shows its list
          hello = true;
          dlog("Library open");
          dlog_save();
        }
        send_info();
        if (s_hello_err) {                           // a LOAD that stopped in the ROM
          send_status(2, s_hello_err);
          s_hello_err = NULL;
        }
        if (s_saved_back >= 0) {                     // what the library did at its opening
          char t[32];
          snprintf(t, sizeof t, "Slot %d updated", s_saved_back + 1);
          send_status(0, t);
          s_saved_back = -1;
        }
        {
          char t[48];
          if (back_fail_text(t, sizeof t)) send_status(2, t);
        }
      } else if (cmd == CMD_LIST) {
        send_slots();
        finish_current(true);                        // (the list is on screen first)
      } else if (cmd == CMD_LOG) {
        send_log();
      } else if (cmd == CMD_RENAME && arg < NSLOTS) {
        char nm[SLOT_NAME_MAX + 1];
        int k = 0;
        for (int i = 6; i < n - 1 && k < (int)SLOT_NAME_MAX; i++)
          if (f[i] >= 0x20 && f[i] < 0x7F) nm[k++] = (char)f[i];
        while (k && nm[k - 1] == ' ') k--;
        nm[k] = 0;
        do_rename(arg, nm);
      } else if (cmd == CMD_SWAP && arg < NSLOTS && n >= 8 && f[6] < NSLOTS) {
        do_swap(arg, f[6]);
      } else if (cmd == CMD_RATE && arg < NSLOTS && n >= 8) {
        do_rate(arg, f[6]);
      } else if (cmd == CMD_SORT) {
        do_sort();
      } else if (cmd == CMD_STORE) {
        do_store();                                  // (returns only when the store could not start)
      } else if (cmd == CMD_SAVE && arg < NSLOTS) {
        do_save(arg);
      } else if (cmd == CMD_ERASE && arg < NSLOTS) {
        do_erase(arg);
      } else if (cmd == CMD_LOAD && (arg < NSLOTS || arg == SLOT_CURRENT)) {
        if (do_load(arg)) {
          dlog_save();
          return;
        }
      }
    }
  }
}

// Waits for the launcher to enumerate after a write, then serves it.
static void serve_launcher(void) {
  log_t("Waiting for the launcher (USB-MIDI)...");
  int addr = wait_new_dev(LAUNCHER_WAIT_MS);
  if (addr < 0) {
    log_t("FAILED: the launcher did not show up on USB");
    dlog("Launcher not on USB");
    dlog_save();
    return;
  }
  bool rom = false;
  if (!dev_open((uint8_t)addr, &rom)) return;
  if (rom || !midi_claim()) {
    log_t("FAILED: %s", rom ? "this is the ROM, not the launcher" : "no MIDI");
    dev_close();
    return;
  }
  pad_seen();
  serve_open_launcher();
}

// The ROM is open and claimed: keep the running firmware as "current" (unless
// it is the launcher, or a load stopped halfway), write the launcher, serve it.
static void library_rom(void) {
  if (!rom_open_begin()) { rom_end(false); return; }
  app_confirm();
  if (!read_timed(s_c)) { rom_end(false); return; }

  // A load that stopped halfway: finish it (the flash holds no usable firmware).
  uint8_t pend = 0xFF;
  nvs_get_u8(s_nvs, "pend", &pend);
  if (pend != 0xFF) {
    const uint8_t *img = NULL;
    if (pend == SLOT_CURRENT && s_cur.used && cur_image()) img = s_a;
    else if (pend < NSLOTS && s_slot[pend].used && slot_read(pend, s_b) == SS_OK) img = s_b;
    if (img) {
      log_t("RESUMING an interrupted load (%s)", pend == SLOT_CURRENT ? "current" : s_slot[pend].name);
      bool ok = write_verified(s_c, img, "Load resumed", false);
      if (ok) {
        nvs_set_u8(s_nvs, "pend", 0xFF);
        nvs_commit(s_nvs);
      }
      rom_end(ok);
      log_t(ok ? "Resume done: the FM-1 restarts on the chosen firmware" : "RESUME FAILED: try again");
      return;
    }
    nvs_set_u8(s_nvs, "pend", 0xFF);
    nvs_commit(s_nvs);
  }
  if (!s_lan_ok) {
    log_t("No launcher yet: install switcher.fwsc on the FM-1 from a computer. The FM-1 restarts on its firmware.");
    rom_end(true);
    return;
  }

  bool fresh = false;
  if (lan_match(s_c)) {             // (its padding aside: what an entry leaves there is the previous firmware's)
    log_t("The FM-1 already holds the launcher: current stays %s", s_cur.used ? s_cur.name : "-");
  } else if (is_updater(s_seen_name)) {
    log_t("The FM-1 holds the chip updater: current stays %s", s_cur.used ? s_cur.name : "-");
  } else {
    memcpy(s_a, s_c, FLASH_SIZE);
    s_a_ok = true;
    s_cur_slot = -1;                // (kept again by finish_current; NVS keeps the previous one until then)
    describe_current();
    fresh = true;
    uint8_t last = last_get();
    if (last < NSLOTS && s_slot[last].used && s_slot[last].crc == s_cur.crc) lastid_learn();
    log_t("Current: %s %s v%04X (code CRC %08lX)", s_cur.name, s_cur.maker, s_cur.ver,
          (unsigned long)s_cur.crc);
  }
  s_pad_skip = pad_skip_ok();
  bool ok = write_verified(s_c, s_lan, "Launcher written", false);
  if (!ok) pad_seen();              // (a failed write says nothing of the padding: the guard is for a launcher written)
  rom_end(ok);
  if (!ok) return;
  s_keep_pending = fresh;           // kept once the library shows its list (finish_current)
  serve_launcher();
  finish_current(false);            // (the launcher went away, or never came: kept all the same)
}

// ---------------------------------------------------------------- a new launcher
// The launcher started by itself (MIDI claimed): installed from a computer, or
// the FM-1 was switched off in it. Its code is read through the ROM; a new one
// replaces the stored one. Then it is served (the library opens).
static void launcher_check(void) {
  log_t("The launcher started: comparing it with the stored one");
  pad_seen();
  splash_set("LIBRARY", LAUNCHER_PRODUCT, 0);
  dlog("Launcher started alone");
  if (!soft_key_to_rom(10000)) arm_key_and_restart("No ROM mode after the soft key");
  if (!rom_open_begin()) { rom_end(false); return; }
  app_confirm();
  if (!read_timed(s_c)) { rom_end(false); return; }
  bool fresh = !s_lan_ok || !lan_match(s_c);   // (the padding aside: an entry leaves the previous firmware's there)
  if (fresh && !(read_pass(s_b, 2) && memcmp(s_b, s_c, FLASH_SIZE) == 0)) {
    log_t("FAILED: the two reads differ, the stored launcher is kept");
    fresh = false;
  }
  rom_end(true);       // the launcher starts again (before the long write)
  if (fresh) {
    memcpy(s_lan, s_c, FLASH_SIZE);
    s_lan_ok = part_write(p_lan, 0, s_lan);
    nvs_set_u8(s_nvs, "lanok", s_lan_ok);
    nvs_commit(s_nvs);
    lan_pad_scan();
    if (s_lan_ok) log_t("New launcher kept: code CRC %08lX", (unsigned long)code_crc(s_lan));
  } else if (s_lan_ok) {
    log_t("Same launcher as the stored one");
  }
  serve_launcher();
}

// ---------------------------------------------------------------- chip update
static uint8_t s_fr_in[QF];      // the frame fl_next returns

// The next frame of ours (F0 7D 46 4C cmd .. F7) into s_fr_in: its length, 0
// when none came within ms, -1 when the device is gone.
static int fl_next(int ms) {
  int64_t end = now_us() + (int64_t)ms * 1000;
  for (;;) {
    while (s_qtail != s_qhead) {
      int n = s_qlen[s_qtail];
      memcpy(s_fr_in, s_q[s_qtail], n);
      s_qtail = (uint8_t)((s_qtail + 1) % QN);
      if (n >= 6 && s_fr_in[n - 1] == 0xF7 && s_fr_in[1] == 0x7D && s_fr_in[2] == 0x46 && s_fr_in[3] == 0x4C)
        return n;
    }
    if (s_dev_gone) return -1;
    if (now_us() >= end) return 0;
    pc_check();
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
  }
}

static uint32_t get35(const uint8_t *p) {
  uint32_t v = 0;
  for (int i = 4; i >= 0; i--) v = v << 7 | (p[i] & 0x7Fu);
  return v;
}

// Groups of 8 bytes back to 7 (the first one holds the 7 top bits). Returns the
// bytes made, -1 over max.
static int upd_decode(const uint8_t *e, int ne, uint8_t *out, int max) {
  int k = 0;
  for (int i = 0; i < ne;) {
    uint8_t top = e[i++];
    for (int j = 0; j < 7 && i < ne; j++, i++) {
      if (k >= max) return -1;
      out[k++] = (uint8_t)((e[i] & 0x7F) | ((top >> j) & 1) << 7);
    }
  }
  return k;
}

// One block [off, off + len) of the image into s_b, asked again when a piece is
// missing or damaged.
static bool upd_fetch(uint32_t off, uint32_t len) {
  uint32_t nf = (len + UPD_CHUNK - 1) / UPD_CHUNK, all = (1u << nf) - 1;
  for (int t = 0; t < UPD_TRIES; t++) {
    uint8_t d[7];
    put35(d, off);
    put14(d + 5, len);
    fl_send(CMD_UPD_READ, d, sizeof d, NULL, NULL);
    uint32_t got = 0;
    int64_t end = now_us() + 1000000;
    while (got != all && now_us() < end) {
      int n = fl_next(20);
      if (n < 0) return false;
      if (n < 13 || s_fr_in[4] != CMD_UPD_DATA) continue;
      uint32_t fo = get35(&s_fr_in[5]);
      if (fo < off || fo >= off + len || (fo - off) % UPD_CHUNK) continue;
      uint32_t want = off + len - fo < UPD_CHUNK ? off + len - fo : UPD_CHUNK;
      uint8_t raw[UPD_CHUNK], sum = 0;
      if (upd_decode(&s_fr_in[11], n - 12, raw, UPD_CHUNK) != (int)want) continue;
      for (uint32_t i = 0; i < want; i++) sum += raw[i];
      if ((sum & 0x7F) != s_fr_in[10]) continue;
      memcpy(&s_b[fo], raw, want);
      got |= 1u << ((fo - off) / UPD_CHUNK);
    }
    if (got == all) return true;
    log_t("Update: block at %06lX incomplete, asking again", (unsigned long)off);
  }
  return false;
}

// The store program: its package (received like a chip update) and its start.
#include "storeprog_impl.c"

// Ends the update session: the updater keeps running and shows the last status.
static void upd_close(void) {
  midi_stop();
  dev_close();
}

// The updater started (MIDI claimed): see the top of this file.
static void chip_update(void) {
  log_t("Chip updater connected: waiting for its offer");
  uint32_t size = 0, crc = 0;
  char label[40] = "";
  int64_t end = now_us() + (int64_t)UPD_OFFER_MS * 1000;
  while (!size && now_us() < end) {
    int n = fl_next(50);
    if (n < 0) { upd_close(); return; }
    if (n < 17 || s_fr_in[4] != CMD_UPD_OFFER) continue;
    if (s_fr_in[5] != 1) {
      send_status(2, "Unknown updater version");
      upd_close();
      return;
    }
    size = get35(&s_fr_in[6]);
    crc = get35(&s_fr_in[11]);
    int k = 0;
    for (int i = 16; i < n - 1 && k < (int)sizeof label - 1; i++)
      if (s_fr_in[i] >= 0x20 && s_fr_in[i] < 0x7F) label[k++] = (char)s_fr_in[i];
    label[k] = 0;
  }
  if (!size) {
    log_t("FAILED: no offer from the updater");
    upd_close();
    return;
  }
  log_t("Offer: %lu bytes, CRC-32 %08lX, built %s", (unsigned long)size, (unsigned long)crc, label);

  const esp_partition_t *dst = esp_ota_get_next_update_partition(NULL);
  if (!dst) {
    send_status(2, "No spare slot: flash by USB once");
    upd_close();
    return;
  }
  if (size < 0x20 + sizeof(esp_app_desc_t) || size > dst->size || size > FLASH_SIZE) {
    send_status(2, "Image size refused");
    upd_close();
    return;
  }

  // The first block: is it a firmware for this chip, and a new one?
  uint32_t first = size < UPD_BLOCK ? size : UPD_BLOCK;
  if (!upd_fetch(0, first)) {
    send_status(2, "Transfer failed");
    upd_close();
    return;
  }
  if (!memcmp(s_b, STP_MAGIC, 8)) {             // a store package (storeprog_impl.c)
    bool ok;
    const char *t = store_receive(size, crc, first, &ok);
    if (!ok || !s_lan_ok) {
      send_status(ok ? 0 : 2, ok ? "Store kept. No launcher yet" : t);
      upd_close();
      return;
    }
    send_status(0, t);
    host_wait_ms(1500);                          // (time to read it)
    splash_set("LIBRARY", UPDATER_PRODUCT, 0);
    if (!soft_key_to_rom(10000)) arm_key_and_restart("No ROM mode after the soft key");
    library_rom();
    return;
  }
  esp_app_desc_t nd;
  memcpy(&nd, &s_b[0x20], sizeof nd);
  const esp_app_desc_t *cur = esp_app_get_description();
  if (nd.magic_word != ESP_APP_DESC_MAGIC_WORD || strncmp(nd.project_name, cur->project_name, sizeof nd.project_name)) {
    send_status(2, "Not a firmware for this chip");
    upd_close();
    return;
  }
  if (!memcmp(nd.app_elf_sha256, cur->app_elf_sha256, sizeof nd.app_elf_sha256)) {
    log_t("The chip already runs this build");
    if (!s_lan_ok) {
      send_status(0, "Chip up to date. No launcher yet");
      upd_close();
      return;
    }
    send_status(0, "Chip up to date: opening the library");
    host_wait_ms(1500);                          // (time to read it)
    splash_set("LIBRARY", UPDATER_PRODUCT, 0);
    if (!soft_key_to_rom(10000)) arm_key_and_restart("No ROM mode after the soft key");
    library_rom();
    return;
  }

  // A new build: the whole image, then its CRC.
  log_t("New chip firmware: %.32s %.16s %.16s", nd.version, nd.date, nd.time);
  int64_t t0 = now_us();
  int shown = 0;
  send_status(1, "Receiving 0%");
  for (uint32_t off = first; off < size; off += UPD_BLOCK) {
    uint32_t len = size - off < UPD_BLOCK ? size - off : UPD_BLOCK;
    if (!upd_fetch(off, len)) {
      send_status(2, "Transfer failed");
      upd_close();
      return;
    }
    int pct = (int)((uint64_t)(off + len) * 100 / size);
    if (pct / 10 != shown / 10) {
      char t[24];
      shown = pct;
      snprintf(t, sizeof t, "Receiving %d%%", pct);
      send_status(1, t);
    }
  }
  log_t("Image received in %.1f s", (now_us() - t0) / 1e6);
  if (crc32_ieee(s_b, size) != crc) {
    send_status(2, "CRC error: try again");
    upd_close();
    return;
  }

  send_status(1, "Writing the chip...");
  esp_ota_handle_t h;
  esp_err_t e = esp_ota_begin(dst, size, &h);
  if (e == ESP_OK) {
    for (uint32_t o = 0; o < size && e == ESP_OK; o += 4096) e = esp_ota_write(h, &s_b[o], size - o < 4096 ? size - o : 4096);
    if (e == ESP_OK) e = esp_ota_end(h);         // checks the image
    else esp_ota_abort(h);
  }
  if (e == ESP_OK) e = esp_ota_set_boot_partition(dst);
  if (e != ESP_OK) {
    log_t("FAILED: writing %s: %s", dst->label, esp_err_to_name(e));
    send_status(2, "Write failed: old firmware kept");
    upd_close();
    return;
  }
  log_t("Chip firmware written to %s: restarting on it (on trial)", dst->label);
  send_status(0, "Chip updated: restarting");
  host_wait_ms(300);
  upd_close();
  dlog("Chip updated: restart");
  dlog_save();
  fflush(stdout);
  esp_restart();
}

// A firmware just started (not the ROM): learn its names, then listen for the
// gesture. Returns when it is over (gesture handled, or the window closed).
// quick: the third quick power-on, the library opens with no gesture.
static void watch_firmware(bool quick) {
  copy_name(s_seen_name, s_dev_product);         // (cut to SLOT_NAME_MAX)
  copy_name(s_seen_maker, s_dev_maker);
  s_seen_ver = s_dev_bcd;
  dlog("On USB: %s", s_seen_name);

  bool from_store = s_store_back;                // (the first device of this start only)
  s_store_back = false;
  if (s_loaded_slot >= 0) {                      // the firmware a LOAD just wrote: its real names
    slot_t *s = &s_slot[s_loaded_slot];
    learn_names(s->crc, s_seen_name, s_seen_maker, s_seen_ver);
    if (s->used && !s->ver && s_seen_ver) {      // its version too, when the slot had none (installed by the store)
      slot_t d = *s;
      d.ver = s_seen_ver;
      if (slot_details((unsigned)s_loaded_slot, &d) == SS_OK) log_t("Slot %d: version %04X", s_loaded_slot + 1, d.ver);
    }
    if (last_get() == s_loaded_slot) lastid_learn();
    s_loaded_slot = -1;
  }
  if (!midi_claim()) {
    log_t("\"%s\" has no USB-MIDI: no gesture or soft key with it", s_seen_name);
    dev_close();
    idle_sleep(quick ? "no MIDI (triple)" : "no USB-MIDI");
    return;
  }
  app_confirm();
  if (is_launcher(s_dev_product) && from_store) {   // back from the store program: the launcher it served
    log_t("Back from the store: serving the launcher");
    dlog("Back from the store");
    pad_seen();
    serve_open_launcher();
    return;
  }
  if (is_launcher(s_dev_product)) {   // the launcher started by itself
    launcher_check();
    return;
  }
  if (is_updater(s_dev_product)) {    // a firmware for this chip
    chip_update();
    return;
  }
  // The third quick power-on: the library opens at once, as after a gesture. The
  // firmware is given QUICK_SETTLE_MS first (a soft key sent the moment it is
  // enumerated: unverified that every firmware handles it already).
  if (quick) {
    log_t("\"%s\" started: third quick power-on, the library opens", s_seen_name);
    dlog("Triple power-on: library");
  } else {
    log_t("\"%s\" started. Press its lowest and highest keys in turn, low high low high low high, within %d s,"
          " to open the library.", s_seen_name, GESTURE_MS / 1000);
  }
  s_nlog_r = s_nlog_w;
  int64_t end = now_us() + (int64_t)(quick ? QUICK_SETTLE_MS : GESTURE_MS) * 1000;
  unsigned ons = 0, lo = 127, hi = 0, most = 0;   // for the LOG: the notes the firmware sent
  // (a run going on when the window ends: it gets the rest of its GESTURE_SEQ_MS; the gesture itself is
  // seen in midi_in_cb, seq_note_on)
  while ((now_us() < end || (!quick && seq_going())) && !s_dev_gone && !s_gesture) {
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
    pc_check();
    while (s_nlog_r != s_nlog_w) {             // what the firmware sends, for the console
      uint16_t e = s_nlog[s_nlog_r];
      s_nlog_r = (uint8_t)((s_nlog_r + 1) % NLOG);
      log_t("  note %u %s", e & 0x7F, e & 0x100 ? "on" : "off");
      if (e & 0x100) {
        unsigned nt = e & 0x7F, h = 0;
        ons++;
        if (nt < lo) lo = nt;
        if (nt > hi) hi = nt;
        for (int i = 0; i < 128; i++) h += held(i);
        if (h > most) most = h;
      }
    }
  }
  if (quick) s_gesture = true;
  else if (ons) dlog("Notes: %u on, %u..%u, %u held", ons, lo, hi, most);
  else dlog("No notes in %d s", GESTURE_MS / 1000);
  if (!quick && s_seq_best >= 2)                 // the longest low-high run (6: the gesture)
    dlog("Low-high %d+%d: %u of %d", s_seq_best_lo, s_seq_best_lo + GESTURE_SPAN, s_seq_best, GESTURE_PRESSES);
  if (s_dev_gone) {
    dlog("Firmware left USB");
    midi_stop();
    dev_close();
    return;
  }
  if (!s_gesture) {
    log_t("No gesture: \"%s\" keeps running", s_seen_name);
    midi_stop();
    dev_close();
    idle_sleep("no gesture");
    return;
  }
  if (!s_lan_ok) {
    log_t("GESTURE, but no launcher yet: install switcher.fwsc on the FM-1 from a computer");
    midi_stop();
    dev_close();
    idle_sleep("no launcher stored");
    return;
  }
  log_t("GESTURE: opening the library");
  if (!quick) dlog("Gesture");
  // The name shown while the flash is read: the slot's (the user's) when this is
  // the firmware last loaded, else the one it gives on USB.
  int ls = last_by_id();
  if (ls >= 0) splash_set("LIBRARY", s_slot[ls].name, s_slot[ls].crc);
  else splash_set("LIBRARY", s_seen_name, name_colour_crc(s_seen_name));
  if (!soft_key_to_rom(10000)) arm_key_and_restart("No ROM mode after the soft key");
  library_rom();
}

// Mode B: the real behaviour (see the top of this file).
static void library_watch(void) {
  gpio_config_t b = {.pin_bit_mask = 1ULL << PIN_BOOT, .mode = GPIO_MODE_INPUT,
                     .pull_up_en = GPIO_PULLUP_ENABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
                     .intr_type = GPIO_INTR_DISABLE};
  gpio_config(&b);
  gpio_output_disable(PIN_DP);          // (no key, no pulses in this mode: the USB host takes the pins)
  gpio_output_disable(PIN_DM);
  gpio_set_pull_mode(PIN_DP, GPIO_FLOATING);
  gpio_set_pull_mode(PIN_DM, GPIO_FLOATING);
  host_start();
  log_t("Watching the FM-1. Library: switch it on, then press the lowest and highest keys in turn, 3 times.");
  log_t("Fallback (firmware without USB notes): BOOT button on the devkit, then power-cycle the FM-1.");
  int64_t idle_since = now_us();
  for (;;) {
    int addr = -1;
    while (addr < 0) {
      pc_check();
      if (!gpio_get_level(PIN_BOOT)) arm_key_and_restart("BOOT button");
      if (s_sleep_ok && now_us() - idle_since > (int64_t)IDLE_NO_DEV_MS * 1000)
        idle_sleep("no device");
      addr = wait_new_dev(20);      // (short: a computer plugged in is seen within ~20 ms)
    }
    log_t("Device enumerated:");
    bool rom = false;
    if (!dev_open((uint8_t)addr, &rom)) continue;
    bool quick = s_quick_fired;         // (for the first device only: not for a firmware a LOAD starts)
    s_quick_fired = false;
    if (rom) {
      s_store_back = false;             // (the FM-1 is not on the launcher the store served)
      if (rom_claim()) {
        s_seen_name[0] = 0;
        splash_set("LIBRARY", "FM-1", 0);
        library_rom();
      } else {
        dev_close();
      }
      idle_since = now_us();
      continue;
    }
    watch_firmware(quick);
    idle_since = now_us();
  }
}

// Mode K (or the fallback armed): the ROM is open (key at power-on), the
// firmware's names are unknown.
static void library_key(void) {
  s_seen_name[0] = s_seen_maker[0] = 0;
  s_seen_ver = 0;
  splash_set("LIBRARY", "FM-1", 0);
  library_rom();
}

// Mode L: the FM-1 runs the launcher (installed with switcher.fwsc); keep its
// raw image for the library mode.
static void capture_launcher(void) {
  if (!rom_begin()) { rom_end(false); return; }
  bool ok = read_pass(s_lan, 1) && read_pass(s_c, 2) && memcmp(s_lan, s_c, FLASH_SIZE) == 0;
  rom_end(ok);   // before the long devkit write: the loader would time out
  if (!ok) { log_t("FAILED: the two reads differ"); return; }
  if (!part_write(p_lan, 0, s_lan)) return;
  nvs_set_u8(s_nvs, "lanok", 1);
  nvs_commit(s_nvs);
  s_lan_ok = true;
  lan_pad_scan();
  log_t("Launcher captured: code CRC %08lX. Mode B (default) is ready.", (unsigned long)code_crc(s_lan));
}
