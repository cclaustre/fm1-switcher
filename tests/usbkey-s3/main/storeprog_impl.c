// ---------------------------------------------------------------- the store program (wifi-store branch)
// The launcher's STORE pages (its WiFi and catalogue) run in a separate program, fm1_store (tests/store-s3), so this
// firmware has no WiFi and stays as small as it was.
//
// It comes in a store package (launcher/store_updater_app): an FM-1 firmware that speaks the chip updater's
// protocol (chip_update), and whose image is a stp_hdr_t, then the program deflated (raw deflate). Chips without
// this file refuse it: its first block holds no app description ("Not a firmware for this chip").
//
// The chip keeps the package as it came in the "fwimg" partition: that partition is the devkit's restore image
// (mode D), and the store takes it only when it is empty or already holds a store package. When the store is
// asked for (store_start), the program is written into the app partition this firmware does not run from (that
// partition only holds the previous firmware until a chip update is confirmed), then the chip restarts on it.
// The store program never confirms itself: whenever it restarts (page left, crash, watchdog), the bootloader
// marks its start as failed and starts this firmware again. A chip update writes over the store's partition: the
// next store_start writes it again from fwimg.
#define STP_MAGIC     "FM1STOR1"
#define STP_PROJECT   "fm1_store"
#define STP_DICT      32768u      // tinfl's window (TINFL_LZ_DICT_SIZE): output wraps in it
#define STP_HEAD_KEEP 0x120u      // the program's first bytes kept while inflating: its app description

typedef struct {
  char magic[8];              // STP_MAGIC; written last in fwimg
  uint32_t raw_size;          // the program (fm1_store.bin)
  uint32_t raw_crc;           // CRC-32 (IEEE) of the program
  uint32_t z_size;            // the deflated bytes that follow this header
  uint32_t z_crc;             // CRC-32 of those
  uint8_t elf_sha[32];        // the program's app_elf_sha256 (its app description)
  char version[32];           // its version, for the log
} stp_hdr_t;                  // 88 bytes (make_updater.py: "<8sIIII32s32s")
_Static_assert(sizeof(stp_hdr_t) == 88, "stp_hdr_t layout");

static uint32_t stp_crc(uint32_t c, const uint8_t *d, uint32_t n) {   // (c: ~0 first, ~c at the end)
  for (uint32_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1));
  }
  return c;
}

static const esp_partition_t *stp_part(void) {
  return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "fwimg");
}

static bool stp_hdr_ok(const stp_hdr_t *h, uint32_t room) {
  return !memcmp(h->magic, STP_MAGIC, 8) && h->z_size && h->z_size <= room - sizeof *h &&
         h->raw_size > STP_HEAD_KEEP && h->raw_size <= 0xF0000u;
}

// Inflates z (n bytes) and checks it is the program the header describes: its size, its CRC, an app description
// of the store project with that SHA. ota: written there too (0: check only). NULL, or what is wrong.
static const char *stp_inflate(const stp_hdr_t *h, const uint8_t *z, esp_ota_handle_t ota) {
  tinfl_decompressor *d = heap_caps_malloc(sizeof *d, MALLOC_CAP_8BIT);
  uint8_t *win = heap_caps_malloc(STP_DICT, MALLOC_CAP_8BIT);
  uint8_t *head = heap_caps_malloc(STP_HEAD_KEEP, MALLOC_CAP_8BIT);
  const char *why = NULL;
  if (!d || !win || !head) { why = "No memory"; goto out; }
  tinfl_init(d);
  uint32_t in = 0, out = 0, crc = 0xFFFFFFFFu, at = 0;
  for (;;) {
    size_t in_n = h->z_size - in, out_n = STP_DICT - at;
    tinfl_status st = tinfl_decompress(d, z + in, &in_n, win, win + at, &out_n,
                                       in + in_n < h->z_size ? TINFL_FLAG_HAS_MORE_INPUT : 0);
    in += in_n;
    if (out_n) {
      if (out + out_n > h->raw_size) { why = "Program too long"; goto out; }
      if (out < STP_HEAD_KEEP) memcpy(head + out, win + at, out + out_n < STP_HEAD_KEEP ? out_n : STP_HEAD_KEEP - out);
      crc = stp_crc(crc, win + at, out_n);
      if (ota && esp_ota_write(ota, win + at, out_n) != ESP_OK) { why = "Write failed"; goto out; }
      out += out_n;
      at = (at + out_n) & (STP_DICT - 1);
    }
    if (st == TINFL_STATUS_DONE) break;
    if (st < 0 || (st == TINFL_STATUS_NEEDS_MORE_INPUT && in >= h->z_size)) { why = "Damaged program"; goto out; }
  }
  if (out != h->raw_size || ~crc != h->raw_crc) { why = "Damaged program"; goto out; }
  const esp_app_desc_t *a = (const esp_app_desc_t *)(head + 0x20);
  if (a->magic_word != ESP_APP_DESC_MAGIC_WORD || strncmp(a->project_name, STP_PROJECT, sizeof a->project_name) ||
      memcmp(a->app_elf_sha256, h->elf_sha, sizeof h->elf_sha))
    why = "Not the store program";
out:
  free(d);
  free(win);
  free(head);
  return why;
}

// The package in fwimg, its header read into h; false if there is none.
static bool stp_installed(stp_hdr_t *h) {
  const esp_partition_t *p = stp_part();
  return p && esp_partition_read(p, 0, h, sizeof *h) == ESP_OK && stp_hdr_ok(h, p->size);
}

// chip_update found a store package (its first block in s_b): the rest, checked, then kept in fwimg.
// Returns the status to show, sent with code ok ? 0 : 2.
static const char *store_receive(uint32_t size, uint32_t crc, uint32_t first, bool *ok) {
  *ok = false;
  const esp_partition_t *p = stp_part();
  stp_hdr_t h, old;
  memcpy(&h, s_b, sizeof h);
  if (!p) return "No fwimg partition";
  if (size < sizeof h || !stp_hdr_ok(&h, p->size) || sizeof h + h.z_size != size) return "Store package damaged";
  // fwimg: empty, or a store package already (else the devkit's restore image: not ours to erase)
  bool have = stp_installed(&old);
  if (!have) {
    for (uint32_t o = 0; o < 4096; o += 256) {
      uint8_t t[256];
      if (esp_partition_read(p, o, t, sizeof t) != ESP_OK) return "fwimg unreadable";
      for (unsigned i = 0; i < sizeof t; i++)
        if (t[i] != 0xFF) return "fwimg holds an image: erase it by USB";
    }
  }
  if (have && !memcmp(old.elf_sha, h.elf_sha, sizeof h.elf_sha)) {
    log_t("Store program %.32s: already kept", old.version);
    *ok = true;
    return "Store up to date";
  }
  log_t("New store program: %.32s, %lu bytes (%lu deflated)", h.version, (unsigned long)h.raw_size,
        (unsigned long)h.z_size);
  int shown = 0;
  send_status(1, "Receiving 0%");
  for (uint32_t off = first; off < size; off += UPD_BLOCK) {
    uint32_t len = size - off < UPD_BLOCK ? size - off : UPD_BLOCK;
    if (!upd_fetch(off, len)) return "Transfer failed";
    int pct = (int)((uint64_t)(off + len) * 100 / size);
    if (pct / 10 != shown / 10) {
      char t[24];
      shown = pct;
      snprintf(t, sizeof t, "Receiving %d%%", pct);
      send_status(1, t);
    }
  }
  if (crc32_ieee(s_b, size) != crc || crc32_ieee(s_b + sizeof h, h.z_size) != h.z_crc) return "CRC error: try again";
  send_status(1, "Checking...");
  const char *why = stp_inflate(&h, s_b + sizeof h, 0);
  if (why) return why;
  send_status(1, "Keeping it...");
  // the header's magic last: a power cut before it leaves no package, not half of one
  uint32_t span = (size + 4095u) & ~4095u;
  if (esp_partition_erase_range(p, 0, span) != ESP_OK ||
      esp_partition_write(p, 8, s_b + 8, size - 8) != ESP_OK ||
      esp_partition_write(p, 0, s_b, 8) != ESP_OK)
    return "Write failed";
  for (uint32_t o = 0; o < size; o += 4096) {           // read back
    uint8_t t[256];
    for (uint32_t k = 0; k < 4096 && o + k < size; k += sizeof t) {
      uint32_t n = size - o - k < sizeof t ? size - o - k : sizeof t;
      if (esp_partition_read(p, o + k, t, n) != ESP_OK || memcmp(t, s_b + o + k, n)) return "Write failed";
    }
  }
  log_t("Store program kept in fwimg");
  *ok = true;
  return "Store program installed";
}

// ---------------------------------------------------------------- back from the store
// NVS "stret": set just before the launcher's STORE starts the store program (do_store). The store hands the chip
// back by restarting, and the launcher it was serving is still on the FM-1: at that next start (a restart, not a
// power-on) the launcher that comes on USB is served at once (watch_firmware), with no ROM read (launcher_check):
// the FM-1 ran it all along. Cleared at that start, whatever comes of it; a power-on in between (the FM-1 switched
// off in the store) takes the usual path. (s_store_back: library_impl.c, with the declarations.)
static void store_back_check(bool power_on) {
  uint8_t v = 0;
  if (!s_nvs_ok || nvs_get_u8(s_nvs, "stret", &v) != ESP_OK || !v) return;
  nvs_set_u8(s_nvs, "stret", 0);
  nvs_commit(s_nvs);
  s_store_back = !power_on;
}

// Starts the store program: written into the other app partition if it is not there yet, then a restart on it.
// zbuf: room for the deflated program (1 MiB: s_b). Returns only on failure, with what is wrong.
static const char *store_start(uint8_t *zbuf) {
  stp_hdr_t h;
  if (!stp_installed(&h)) return "No store program: install store_update.fwsc";
  const esp_partition_t *run = esp_ota_get_running_partition(), *dst = esp_ota_get_next_update_partition(NULL);
  if (!run || !dst || h.raw_size > dst->size) return "No app partition for the store";
  // This firmware must be the one the bootloader comes back to: confirmed (not a chip update on trial), with an
  // otadata entry (a chip flashed by esptool has none yet: one is made, confirmed at once).
  esp_ota_img_states_t st;
  esp_err_t e = esp_ota_get_state_partition(run, &st);
  if (e == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) return "Chip update on trial: open the library first";
  if (e != ESP_OK || st != ESP_OTA_IMG_VALID) {
    if (esp_ota_set_boot_partition(run) != ESP_OK || esp_ota_mark_app_valid_cancel_rollback() != ESP_OK ||
        esp_ota_get_state_partition(run, &st) != ESP_OK || st != ESP_OTA_IMG_VALID)
      return "Cannot confirm this firmware";
    log_t("This firmware now has a confirmed otadata entry");
  }
  esp_app_desc_t d;
  bool there = esp_ota_get_partition_description(dst, &d) == ESP_OK &&
               !memcmp(d.app_elf_sha256, h.elf_sha, sizeof h.elf_sha);
  if (!there || esp_ota_set_boot_partition(dst) != ESP_OK) {
    log_t("Writing the store program %.32s into %s", h.version, dst->label);
    if (esp_partition_read(stp_part(), sizeof h, zbuf, h.z_size) != ESP_OK ||
        crc32_ieee(zbuf, h.z_size) != h.z_crc)
      return "Store damaged: reinstall it";
    esp_ota_handle_t ota;
    if (esp_ota_begin(dst, h.raw_size, &ota) != ESP_OK) return "Write failed";
    const char *why = stp_inflate(&h, zbuf, ota);
    if (why) {
      esp_ota_abort(ota);
      return why;
    }
    if (esp_ota_end(ota) != ESP_OK || esp_ota_set_boot_partition(dst) != ESP_OK) return "Store program refused";
  }
  log_t("Starting the store program (%s, on trial: any restart comes back here)", dst->label);
  dlog("Store: start");
  dlog_save();
  fflush(stdout);
  vTaskDelay(pdMS_TO_TICKS(50));
  esp_restart();
  return "Restart failed";
}

// STORE (protocol v6): the launcher's STORE pages. The current firmware is kept first (finish_current: the store
// may change the slots), then the store program takes the chip, "stret" set for its return. The launcher hears
// "Opening the store..." and sees its USB host go; the store program then answers it. A store that cannot start
// leaves the link as it was: the launcher hears why.
static void do_store(void) {
  stp_hdr_t h;
  if (!stp_installed(&h)) { send_status(2, "No store: install store_update.fwsc"); return; }
  finish_current(true);
  send_status(1, "Opening the store...");
  nvs_set_u8(s_nvs, "stret", 1);
  nvs_commit(s_nvs);
  dlog("Store asked");
  const char *why = store_start(s_b);          // (returns only on failure)
  nvs_set_u8(s_nvs, "stret", 0);
  nvs_commit(s_nvs);
  log_t("Store: %s", why);
  dlog("Store: %.30s", why);
  dlog_save();
  send_status(2, why);
}
