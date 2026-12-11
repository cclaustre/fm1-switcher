// SPDX-License-Identifier: MPL-2.0 AND MIT
// FM-1 flash tool for ESP32-S3 (ESP-IDF 6.1)
//
// Licence: MPL-2.0, except the JieLi protocol code of section 5 (jl_crc16 to
// cmd_exec, wait_inquiry, rom_mem_write's arguments) and the USB timings
// INQUIRY_TRIES / INQUIRY_RETRY_MS / XFER_TIMEOUT_MS / FIRST_CBW_DELAY_MS,
// taken from FM-1-transporter (MIT) and, through it, from jl-uboot-tool (MIT).
// Their notices are in section 5 and in ../THIRD_PARTY_NOTICES.md.
//
// Puts the FM-1 SoC (JieLi AC791N / WL82) into ROM download mode "UBOOT1.00"
// without any help from its firmware, uploads our flash helper to its RAM, reads the
// whole 1 MiB flash, lets the FM-1 boot its firmware again, then sends the
// dump to the PC over the console (tools/fm1_dump.py).
//
// WRITES happen only when all of these hold:
//   - the "fwimg" partition of the devkit holds a 1 MiB image (esptool),
//   - the image's boot area 0x0-0x3FFF equals the FM-1's own (so it is an
//     image of this kind of unit),
//   - the PC answers 'W' to the printed plan (fm1_dump.py --write).
// Then only the 4 KiB sectors that differ, inside 0x4000-0xFEFFF, are erased,
// written and read back. Boot area and factory sector are never written.
//
// Sequence (from smk37-pro-backup usbkey-pico/main.py, FM-1-transporter
// recovery.c / jieli_uboot.c / pio_host.c, kagaimiq's jielie docs and
// jl-uboot-tool):
//   1. KEY:    0x16EF, 16 bits MSB first, D+ = clock, D- = data, ~50 kHz,
//              open-drain with 2.2k pull-ups, repeated until ACK.
//   2. ACK:    the ROM pulls both lines low for ~1-2 ms.
//   3. PULSE:  the ROM pulls D+ high. Send 4 us low pulses on D+ every 1 ms
//              until the ROM drops D+ (>= 1 s), max 6 s.
//   4. HOST:   USB host on the native PHY. The ROM re-attaches as 4C4A:8057.
//   5. DUMP:   Mass Storage Bulk-Only commands with the ROM's CDBs:
//              WRITE_MEMORY(flashhelper) -> JUMP per helper command (INFO,
//              READ x 2 passes, PROGRAM, RESET), data through READ_MEMORY /
//              WRITE_MEMORY.
//   6. SEND:   hex lines to the PC, CRC-32 of the whole image.
//
// Wiring (see README.md):
//   GPIO20 = D+ (native USB D+), GPIO19 = D- (native USB D-), GND = GND.
//   Pull-up pins -> 2.2k -> D+ / D-  (switchable pull-ups + sense):
//     XIAO ESP32S3 Plus (default): D0 = GPIO1 -> D+, D1 = GPIO2 -> D-;
//     devkit (-DBOARD_DEVKIT=1):   GPIO17 -> D+, GPIO18 -> D-.
//   FM-1 VBUS NOT connected (only through the divider to PIN_VBUS).

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "soc/soc.h"
#include "soc/usb_serial_jtag_reg.h"
#include "usb/usb_host.h"

// ---------------------------------------------------------------- config
// The board: the final XIAO ESP32S3 Plus by default, the bench devkit with
// -DBOARD_DEVKIT=1. D+ / D- are GPIO20 / GPIO19 on both (the S3's only USB
// PHY; on the XIAO, the D+ / D- pads under the board, shared with its USB-C).
// XIAO pins from Seeed's "XIAO ESP32-S3 Plus" pin map: D0 GPIO1, D1 GPIO2,
// D3 GPIO4, D6 GPIO43 (TX), D7 GPIO44 (RX). GPIO17/18 are not on its pins.
#ifndef BOARD_DEVKIT
#define BOARD_DEVKIT 0
#endif
#define PIN_DM     GPIO_NUM_19  // native USB D-
#define PIN_DP     GPIO_NUM_20  // native USB D+
#if BOARD_DEVKIT
#define BOARD_NAME "devkit"
#define PIN_PU_DP  GPIO_NUM_17  // 2.2k to D+ (pull-up / sense)
#define PIN_PU_DM  GPIO_NUM_18  // 2.2k to D- (pull-up / sense)
#else
#define BOARD_NAME "XIAO ESP32S3 Plus"
#define PIN_PU_DP  GPIO_NUM_1   // D0: 2.2k to D+ (pull-up / sense)
#define PIN_PU_DM  GPIO_NUM_2   // D1: 2.2k to D- (pull-up / sense)
#endif

#define USB_KEY     0x16EF
#define HALF_US     10      // 50 kHz clock
#define GAP_US      150     // released lines between packets
#define ACK_MIN_US  300
#define ACK_MAX_US  5000    // longer low = unit off / clamped

#define CAL_DONE_MIN_US    1000000LL  // ignore D+ drops before 1 s
#define PULSE_MAX_US       6000000LL  // fallback end of pulse phase
#define PULSE_LOW_SAMPLES  3          // 3 x 100 us low = real drop
#define HOST_WAIT_MS       8000

#define UBOOT_VID  0x4C4A
#define UBOOT_PID  0x8057

#define FIRST_CBW_DELAY_MS 1500   // FM-1-transporter waits this long after mount
#define INQUIRY_TRIES      30
#define INQUIRY_RETRY_MS   300
#define XFER_TIMEOUT_MS    2000

// JieLi WL82 UBOOT1.00 (ROM) commands. The flash work is our helper's (5a').
#define CMD_WRITE_MEMORY       0xFB06   // ROM: RAM write (the copy screen, the helper, its buffer)
#define CMD_JUMP               0xFB08   // ROM: calls code in RAM
#define CMD_READ_MEMORY        0xFD07   // ROM: RAM read (results, the helper's buffer)

// Only this range is ever erased or written: boot (header, SPL, isd_config)
// below and the factory sector above are left alone.
#define WRITE_MIN      0x4000u
#define WRITE_END      0xFF000u
#define SECTOR_SIZE    0x1000u

#define BLOCK_SIZE     0x10000u
#define NSEC           ((WRITE_END - WRITE_MIN) / SECTOR_SIZE)
#define ERASE_BLOCK_TIMEOUT_MS 6000   // a helper ERASE64

#define JL_IO_SIZE     512      // the ROM's WRITE_MEMORY / READ_MEMORY: bytes per command
#define XFER_BUF_SIZE  4096     // the USB transfer buffers
#define FLASH_SIZE     (1024u * 1024u)
#define EXPECTED_KEY   0x980F   // the FM-1's flash cipher key (the slot store's SFC key)
#define LINE_BYTES     64
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_t0;

// ---------------------------------------------------------------- helpers
static int64_t now_us(void) { return esp_timer_get_time(); }

static void log_t(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_t(const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  printf("[%8.1f ms] %s\n", (now_us() - s_t0) / 1000.0, buf);
}

// A line for the launcher's LOG view (library_impl.c).
static void dlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Detach the USB-Serial-JTAG controller from GPIO19/20 (it enables a D+
// pull-up at boot). The console runs on UART0, so nothing is lost.
static void release_usb_serial_jtag_pads(void) {
  uint32_t v = REG_READ(USB_SERIAL_JTAG_CONF0_REG);
  v |= USB_SERIAL_JTAG_PAD_PULL_OVERRIDE;
  v &= ~(USB_SERIAL_JTAG_DP_PULLUP | USB_SERIAL_JTAG_DP_PULLDOWN |
         USB_SERIAL_JTAG_DM_PULLUP | USB_SERIAL_JTAG_DM_PULLDOWN);
  v &= ~USB_SERIAL_JTAG_USB_PAD_ENABLE;
  REG_WRITE(USB_SERIAL_JTAG_CONF0_REG, v);
}

static void pullups_on(void) {
  gpio_set_level(PIN_PU_DP, 1);
  gpio_set_level(PIN_PU_DM, 1);
  gpio_set_direction(PIN_PU_DP, GPIO_MODE_OUTPUT);
  gpio_set_direction(PIN_PU_DM, GPIO_MODE_OUTPUT);
}

// Pull-up pins become high-impedance inputs: they then sense the lines
// through the 2.2k resistors without loading them.
static void pullups_off_sense(void) {
  gpio_set_direction(PIN_PU_DP, GPIO_MODE_INPUT);
  gpio_set_direction(PIN_PU_DM, GPIO_MODE_INPUT);
}

static void setup_pins(void) {
  release_usb_serial_jtag_pads();

  gpio_config_t io = {
    .pin_bit_mask = (1ULL << PIN_DP) | (1ULL << PIN_DM),
    .mode = GPIO_MODE_INPUT_OUTPUT_OD,
    .pull_up_en = GPIO_PULLUP_DISABLE,
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&io));
  gpio_set_level(PIN_DP, 1);  // released
  gpio_set_level(PIN_DM, 1);  // released

  gpio_config_t pu = {
    .pin_bit_mask = (1ULL << PIN_PU_DP) | (1ULL << PIN_PU_DM),
    .mode = GPIO_MODE_INPUT,
    .pull_up_en = GPIO_PULLUP_DISABLE,
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&pu));
}

// ---------------------------------------------------------------- 1. KEY
static void send_key_packet(void) {
  for (int i = 15; i >= 0; i--) {
    gpio_set_level(PIN_DP, 0);                    // clock low
    gpio_set_level(PIN_DM, (USB_KEY >> i) & 1);   // data
    esp_rom_delay_us(HALF_US);
    gpio_set_level(PIN_DP, 1);                    // rising edge: ROM latches D-
    esp_rom_delay_us(HALF_US);
    gpio_set_level(PIN_DM, 1);                    // release data
  }
}

// 1 = ACK, 0 = nothing, -1 = both lines stuck low (unit off or clamped).
// alive: the lines were seen high after the previous packet. Low lines that
// were not high before are the FM-1 still off or powering up: that is not an
// ACK, and the key goes on at once (no 5 ms wait), because the ROM only
// listens for a short while after power-on (FM-1-transporter does the same).
static int check_ack(bool alive) {
  esp_rom_delay_us(GAP_US / 2);
  if (gpio_get_level(PIN_DP) || gpio_get_level(PIN_DM)) {
    esp_rom_delay_us(GAP_US / 2);
    return 0;
  }
  if (!alive) return -1;
  int64_t t = now_us();
  while (!gpio_get_level(PIN_DP) && !gpio_get_level(PIN_DM)) {
    if (now_us() - t > ACK_MAX_US) return -1;
  }
  int64_t low_us = (now_us() - t) + GAP_US / 2;
  return (low_us >= ACK_MIN_US) ? 1 : 0;
}

static uint32_t s_packets, s_false_acks;

// Sends the key until an ACK. Prints nothing between the ACK and the return:
// pulse_phase must look at D+ within the ROM's ~2 ms. Re-entered at once
// after a false ACK, so the banner is printed only the first time.
static bool key_phase(int64_t deadline) {
  static bool banner;
  pullups_on();
  gpio_set_level(PIN_DP, 1);
  gpio_set_level(PIN_DM, 1);

  if (!banner) {
    banner = true;
    printf("\n>>> Sending key 0x16EF. SWITCH THE FM-1 ON NOW. <<<\n");
    printf("    (FM-1 off to start with; devkit RST button = start over)\n");
  }

  static uint32_t stuck, high;
  static int64_t last_log;
  if (!last_log) last_log = now_us();
  bool alive = false;   // after a false ACK the lines must be seen high again
  for (;;) {
    taskENTER_CRITICAL(&s_mux);
    send_key_packet();
    taskEXIT_CRITICAL(&s_mux);
    s_packets++;

    int r = check_ack(alive);
    if (r == 1) return true;
    if (r < 0) stuck++; else high++;
    alive = (r == 0);
    if (now_us() > deadline) return false;

    if (now_us() - last_log > 2000000) {
      last_log = now_us();
      printf("    ... %lu packets, lines high %lu / stuck low %lu, false ACK %lu%s\n",
             (unsigned long)s_packets, (unsigned long)high, (unsigned long)stuck,
             (unsigned long)s_false_acks, stuck > high ? "  (FM-1 off?)" : "");
      stuck = high = 0;
    }
    if (s_packets % 64 == 0) vTaskDelay(1);
  }
}

// ---------------------------------------------------------------- 2/3. PULSE
static void pulses_start(void) {
  ledc_timer_config_t t = {
    .speed_mode = LEDC_LOW_SPEED_MODE,
    .duty_resolution = LEDC_TIMER_14_BIT,
    .timer_num = LEDC_TIMER_0,
    .freq_hz = 1000,                 // one pulse every 1 ms
    .clk_cfg = LEDC_USE_APB_CLK,     // 80 MHz / 16384 / 1000: exact divider
  };
  ESP_ERROR_CHECK(ledc_timer_config(&t));

  ledc_channel_config_t c = {
    .gpio_num = PIN_DP,
    .speed_mode = LEDC_LOW_SPEED_MODE,
    .channel = LEDC_CHANNEL_0,
    .timer_sel = LEDC_TIMER_0,
    .duty = 66,                      // 66 / 16384 ms = 4.03 us
    .hpoint = 0,
    .flags.output_invert = 1,        // short LOW pulse, line released otherwise
  };
  ESP_ERROR_CHECK(ledc_channel_config(&c));
  gpio_od_enable(PIN_DP);            // never drive D+ high: the ROM pull-up does
}

static void pulses_stop(void) {
  ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
  gpio_output_disable(PIN_DP);
  gpio_output_disable(PIN_DM);
}

// Returns false on a false ACK: no ROM pull-up on D+ within 20 ms (the ROM
// pulls it up ~2 ms after a real ACK). False ACKs come from the FM-1 power
// switch: both lines drop for a moment at power-off and at power-on. The
// caller goes straight back to sending the key: the ROM only listens for a
// short while after power-on, so a long wait here (500 ms was tried) makes
// the real key miss its window and the firmware boots.
static bool pulse_phase(void) {
  // Release everything; the ROM enables its own pull-downs/pull-up now.
  gpio_set_level(PIN_DP, 1);
  gpio_set_level(PIN_DM, 1);
  pullups_off_sense();

  int64_t ts = now_us();
  while (!gpio_get_level(PIN_PU_DP) && now_us() - ts < 20000) { }
  if (!gpio_get_level(PIN_PU_DP)) {
    s_false_acks++;   // logged by key_phase: no printf here, it would cost time
    return false;
  }
  log_t("ACK after %lu packets (%lu false ACK before)", (unsigned long)s_packets,
        (unsigned long)s_false_acks);
  log_t("D+ high: ROM pull-up present, calibrating");

  pulses_start();
  log_t("4 us pulses every 1 ms on D+");

  int64_t p0 = now_us();
  int low = 0;
  for (uint32_t n = 1;; n++) {
    // Yield ~1 ms every ~10 ms so the idle task feeds the task watchdog (5 s).
    if (n % 100 == 0) vTaskDelay(1);
    else esp_rom_delay_us(100);
    int64_t el = now_us() - p0;
    if (gpio_get_level(PIN_PU_DP)) {
      low = 0;
    } else if (++low == PULSE_LOW_SAMPLES) {
      if (el >= CAL_DONE_MIN_US) {
        log_t("D+ released after %.1f ms: calibration done", el / 1000.0);
        return true;
      }
      log_t("short D+ drop before 1 s, ignored");
    }
    if (el >= PULSE_MAX_US) {
      log_t("6 s without a D+ drop: starting the host anyway");
      return true;
    }
  }
}

// ---------------------------------------------------------------- 4. HOST
static volatile int s_new_dev_addr = -1;
static volatile bool s_dev_gone;
static bool s_helper_up;                   // the flash helper is in the open ROM's RAM (helper_upload)
static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;
static uint8_t s_ep_in = 0x81, s_ep_out = 0x01;
static usb_transfer_t *s_tin, *s_tout, *s_tctl;

static int s_xfer_ms = XFER_TIMEOUT_MS;     // longer around a 64 KiB erase
static volatile bool s_xfer_done;

static void client_event_cb(const usb_host_client_event_msg_t *msg, void *arg) {
  (void)arg;
  if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
    s_new_dev_addr = msg->new_dev.address;
  } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
    s_dev_gone = true;
  }
}

static void host_lib_task(void *arg) {
  (void)arg;
  for (;;) {
    uint32_t flags = 0;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
  }
}

// Runs client events for ms milliseconds (keeps the host stack alive).
static void host_wait_ms(int ms) {
  int64_t end = now_us() + (int64_t)ms * 1000;
  while (now_us() < end) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
}

static void print_str_desc(const char *label, const usb_str_desc_t *d) {
  printf("    %-13s: ", label);
  if (!d) { printf("(none)\n"); return; }
  int n = (d->bLength - 2) / 2;
  for (int i = 0; i < n; i++) {
    uint16_t c = d->wData[i];
    putchar(c < 128 ? (char)c : '?');
  }
  putchar('\n');
}

static int s_claimed_itf = -1;          // interface claimed on s_dev (-1 none)
static char s_dev_product[32];          // the open device's USB product string
static char s_dev_maker[32];            // ... its manufacturer string
static uint16_t s_dev_bcd;              // ... its bcdDevice (the firmware's version, as it says)

// A USB string descriptor as printable ASCII; accented Latin-1 letters lose
// their accent ("Hügelton" -> "Hugelton"), other characters are dropped.
static void str_desc_ascii(const usb_str_desc_t *d, char *out, int max) {
  // 0xC0..0xFF: the base letter of each Latin-1 character ('.' = none)
  static const char BASE[] = "AAAAAAACEEEEIIII" "DNOOOOO.OUUUUY.s" "aaaaaaaceeeeiiii" "dnooooo.ouuuuy.y";
  int k = 0;
  if (d) {
    int n = (d->bLength - 2) / 2;
    for (int i = 0; i < n && k < max - 1; i++) {
      uint16_t c = d->wData[i];
      if (c >= 0x20 && c < 0x7F) out[k++] = (char)c;
      else if (c >= 0xC0 && c <= 0xFF && BASE[c - 0xC0] != '.') out[k++] = BASE[c - 0xC0];
    }
  }
  out[k] = 0;
}

// Opens the device at addr as s_dev and prints it. *is_rom: it is the ROM's
// UBOOT1.00 (4C4A:8057).
static bool dev_open(uint8_t addr, bool *is_rom) {
  if (usb_host_device_open(s_client, addr, &s_dev) != ESP_OK) {
    printf("    ERROR: usb_host_device_open\n");
    s_dev = NULL;
    return false;
  }
  const usb_device_desc_t *dd = NULL;
  usb_host_get_device_descriptor(s_dev, &dd);
  usb_device_info_t info = {0};
  usb_host_device_info(s_dev, &info);

  printf("    VID:PID      : %04X:%04X\n", dd->idVendor, dd->idProduct);
  printf("    bcdDevice    : %04X\n", dd->bcdDevice);
  print_str_desc("manufacturer", info.str_desc_manufacturer);
  print_str_desc("product", info.str_desc_product);
  str_desc_ascii(info.str_desc_product, s_dev_product, sizeof s_dev_product);
  str_desc_ascii(info.str_desc_manufacturer, s_dev_maker, sizeof s_dev_maker);
  s_dev_bcd = dd->bcdDevice;
  *is_rom = dd->idVendor == UBOOT_VID && dd->idProduct == UBOOT_PID;
  return true;
}

// Releases the claimed interface (its endpoints flushed first) and closes s_dev.
static void dev_close(void) {
  if (!s_dev) return;
  if (s_claimed_itf >= 0) {
    usb_host_interface_release(s_client, s_dev, (uint8_t)s_claimed_itf);
    s_claimed_itf = -1;
  }
  usb_host_device_close(s_client, s_dev);
  s_dev = NULL;
  s_helper_up = false;
}

// Waits up to ms for a newly enumerated device; returns its address or -1.
static int wait_new_dev(int ms) {
  int64_t end = now_us() + (int64_t)ms * 1000;
  while (now_us() < end) {
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(20));
    if (s_new_dev_addr >= 0) {
      int a = s_new_dev_addr;
      s_new_dev_addr = -1;
      s_dev_gone = false;
      return a;
    }
  }
  return -1;
}

// Finds the ROM's Mass Storage bulk pair on s_dev and claims it.
static bool rom_claim(void) {
  int itf = -1;
  const usb_config_desc_t *cfg = NULL;
  if (usb_host_get_active_config_descriptor(s_dev, &cfg) == ESP_OK && cfg) {
    const uint8_t *p = (const uint8_t *)cfg;
    int total = cfg->wTotalLength, off = 0;
    bool in_msc = false;
    while (off + 2 <= total) {
      uint8_t len = p[off], type = p[off + 1];
      if (len == 0) break;
      if (type == 0x04 && len >= 9) {
        in_msc = p[off + 5] == 0x08;
        if (in_msc && itf < 0) itf = p[off + 2];
      } else if (type == 0x05 && len >= 7 && in_msc && (p[off + 3] & 3) == 2) {
        if (p[off + 2] & 0x80) s_ep_in = p[off + 2];
        else s_ep_out = p[off + 2];
      }
      off += len;
    }
  }
  if (itf < 0) {
    printf("    ERROR: no Mass Storage interface\n");
    return false;
  }
  if (usb_host_interface_claim(s_client, s_dev, itf, 0) != ESP_OK) {
    printf("    ERROR: usb_host_interface_claim\n");
    return false;
  }
  s_claimed_itf = itf;
  printf("    Mass Storage: interface %d, bulk OUT %02X IN %02X\n", itf, s_ep_out, s_ep_in);
  printf("\n=== Mode ROM UBOOT1.00 (4C4A:8057) OK ===\n\n");
  return true;
}

// Opens the next device to enumerate within ms and claims it if it is the ROM.
static bool open_rom(int ms) {
  int addr = wait_new_dev(ms);
  if (addr < 0) {
    log_t("FAILED: no device enumerated within %d s", ms / 1000);
    return false;
  }
  log_t("Device enumerated:");
  bool rom = false;
  if (!dev_open((uint8_t)addr, &rom)) return false;
  if (!rom) {
    printf("\n=== NOT the ROM mode 4C4A:8057: the FM-1 booted normally ===\n");
    dev_close();
    return false;
  }
  return rom_claim();
}

static void host_start(void) {
  static bool started;              // mode K: host_phase, then library_watch
  if (started) return;
  started = true;
  usb_host_config_t hc = {
    .skip_phy_setup = false,
    .intr_flags = ESP_INTR_FLAG_LEVEL1,
  };
  ESP_ERROR_CHECK(usb_host_install(&hc));
  xTaskCreatePinnedToCore(host_lib_task, "usbh_lib", 4096, NULL, 5, NULL, 0);

  usb_host_client_config_t cc = {
    .is_synchronous = false,
    .max_num_event_msg = 5,
    .async = {
      .client_event_callback = client_event_cb,
      .callback_arg = NULL,
    },
  };
  ESP_ERROR_CHECK(usb_host_client_register(&cc, &s_client));
  ESP_ERROR_CHECK(usb_host_transfer_alloc(XFER_BUF_SIZE, 0, &s_tin));
  ESP_ERROR_CHECK(usb_host_transfer_alloc(XFER_BUF_SIZE, 0, &s_tout));
  ESP_ERROR_CHECK(usb_host_transfer_alloc(64, 0, &s_tctl));
}

// After the key and the pulses: the USB host takes the pins and opens the ROM.
static bool host_phase(void) {
  pulses_stop();
  gpio_set_pull_mode(PIN_DP, GPIO_FLOATING);
  gpio_set_pull_mode(PIN_DM, GPIO_FLOATING);
  host_start();
  log_t("USB host ready, waiting for the ROM to attach");
  return open_rom(HOST_WAIT_MS);
}

// ---------------------------------------------------------------- USB transfers
static void xfer_cb(usb_transfer_t *t) {
  (void)t;
  s_xfer_done = true;
}

static const char *xfer_status_name(usb_transfer_status_t s) {
  switch (s) {
    case USB_TRANSFER_STATUS_COMPLETED: return "OK";
    case USB_TRANSFER_STATUS_ERROR: return "ERROR";
    case USB_TRANSFER_STATUS_TIMED_OUT: return "TIMED_OUT";
    case USB_TRANSFER_STATUS_CANCELED: return "CANCELED";
    case USB_TRANSFER_STATUS_STALL: return "STALL";
    case USB_TRANSFER_STATUS_OVERFLOW: return "OVERFLOW";
    case USB_TRANSFER_STATUS_SKIPPED: return "SKIPPED";
    case USB_TRANSFER_STATUS_NO_DEVICE: return "NO_DEVICE";
    default: return "?";
  }
}

// Submits t and waits for it. IN lengths are rounded up to the 64-byte
// packet size (a short packet ends the transfer). Returns bytes received.
static bool xfer_sync(usb_transfer_t *t, uint8_t ep, int len, int *actual) {
  t->device_handle = s_dev;
  t->bEndpointAddress = ep;
  t->callback = xfer_cb;
  t->context = NULL;
  t->timeout_ms = s_xfer_ms;
  t->num_bytes = (ep & 0x80) ? ((len + 63) & ~63) : len;
  s_xfer_done = false;

  esp_err_t e = (ep == 0) ? usb_host_transfer_submit_control(s_client, t)
                          : usb_host_transfer_submit(t);
  if (e != ESP_OK) {
    printf("    USB: submit EP %02X: %s\n", ep, esp_err_to_name(e));
    return false;
  }

  int64_t deadline = now_us() + (int64_t)s_xfer_ms * 1000;
  while (!s_xfer_done) {
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(1));
    if (!s_xfer_done && now_us() > deadline) {
      printf("    USB: EP %02X timeout\n", ep);
      if (ep != 0) {
        usb_host_endpoint_halt(s_dev, ep);
        usb_host_endpoint_flush(s_dev, ep);
      }
      int64_t d2 = now_us() + 200000;
      while (!s_xfer_done && now_us() < d2) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
      if (ep != 0) usb_host_endpoint_clear(s_dev, ep);
      return false;
    }
  }
  if (t->status != USB_TRANSFER_STATUS_COMPLETED) {
    printf("    USB: EP %02X status %s\n", ep, xfer_status_name(t->status));
    // A failed transfer leaves the host endpoint halted: every later submit
    // would fail too. Flush and clear it so the next try can go out.
    if (ep != 0 && t->status != USB_TRANSFER_STATUS_NO_DEVICE) {
      usb_host_endpoint_halt(s_dev, ep);
      usb_host_endpoint_flush(s_dev, ep);
      usb_host_endpoint_clear(s_dev, ep);
    }
    return false;
  }
  if (actual) *actual = t->actual_num_bytes;
  return true;
}

// Mass Storage class request GET MAX LUN (done before the first CBW, like
// the hosts the ROM has been seen working with).
static void get_max_lun(void) {
  usb_setup_packet_t *sp = (usb_setup_packet_t *)s_tctl->data_buffer;
  sp->bmRequestType = 0xA1;
  sp->bRequest = 0xFE;
  sp->wValue = 0;
  sp->wIndex = 0;
  sp->wLength = 1;
  s_tctl->device_handle = s_dev;
  s_tctl->bEndpointAddress = 0;
  s_tctl->callback = xfer_cb;
  s_tctl->num_bytes = sizeof(usb_setup_packet_t) + 1;
  s_tctl->timeout_ms = XFER_TIMEOUT_MS;
  s_xfer_done = false;
  if (usb_host_transfer_submit_control(s_client, s_tctl) != ESP_OK) {
    printf("    GET MAX LUN: submit failed\n");
    return;
  }
  int64_t deadline = now_us() + (int64_t)XFER_TIMEOUT_MS * 1000;
  while (!s_xfer_done && now_us() < deadline) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(1));
  if (s_xfer_done && s_tctl->status == USB_TRANSFER_STATUS_COMPLETED) {
    log_t("GET MAX LUN: %u", s_tctl->data_buffer[sizeof(usb_setup_packet_t)]);
  } else {
    log_t("GET MAX LUN: no answer (harmless)");
  }
}

// A control request without data stage (OUT). True when the device ACKed it.
static bool ctrl_nodata(uint8_t type, uint8_t req, uint16_t value, uint16_t index) {
  usb_setup_packet_t *sp = (usb_setup_packet_t *)s_tctl->data_buffer;
  sp->bmRequestType = type;
  sp->bRequest = req;
  sp->wValue = value;
  sp->wIndex = index;
  sp->wLength = 0;
  s_tctl->device_handle = s_dev;
  s_tctl->bEndpointAddress = 0;
  s_tctl->callback = xfer_cb;
  s_tctl->num_bytes = sizeof(usb_setup_packet_t);
  s_tctl->timeout_ms = XFER_TIMEOUT_MS;
  s_xfer_done = false;
  if (usb_host_transfer_submit_control(s_client, s_tctl) != ESP_OK) return false;
  int64_t deadline = now_us() + (int64_t)XFER_TIMEOUT_MS * 1000;
  while (!s_xfer_done && now_us() < deadline) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(1));
  return s_xfer_done && s_tctl->status == USB_TRANSFER_STATUS_COMPLETED;
}

// Bulk-Only reset recovery (Mass Storage reset, then CLEAR_FEATURE(HALT) on
// both bulk endpoints, device and host side): the next CBW starts clean.
static void bot_recover(void) {
  bool r = ctrl_nodata(0x21, 0xFF, 0, (uint16_t)(s_claimed_itf < 0 ? 0 : s_claimed_itf));
  bool a = ctrl_nodata(0x02, 0x01, 0, s_ep_in);
  bool b = ctrl_nodata(0x02, 0x01, 0, s_ep_out);
  uint8_t eps[2] = {s_ep_in, s_ep_out};
  for (int i = 0; i < 2; i++) {
    usb_host_endpoint_halt(s_dev, eps[i]);
    usb_host_endpoint_flush(s_dev, eps[i]);
    usb_host_endpoint_clear(s_dev, eps[i]);
  }
  printf("    BOT: recovery (reset %s, clear IN %s, clear OUT %s)\n", r ? "ok" : "no", a ? "ok" : "no",
         b ? "ok" : "no");
}

static uint32_t s_tag = 1;

// One Bulk-Only Transport command. len == 0: no data stage.
static bool bot_cmd(const uint8_t *cdb, uint8_t cdb_len, bool in, uint8_t *buf, int len, int *got) {
  uint8_t *c = s_tout->data_buffer;
  uint32_t tag = s_tag++;
  memset(c, 0, 31);
  c[0] = 'U'; c[1] = 'S'; c[2] = 'B'; c[3] = 'C';
  memcpy(&c[4], &tag, 4);
  c[8] = (uint8_t)len; c[9] = (uint8_t)(len >> 8); c[10] = (uint8_t)(len >> 16); c[11] = (uint8_t)(len >> 24);
  c[12] = (in && len) ? 0x80 : 0x00;
  c[13] = 0;
  c[14] = cdb_len;
  memcpy(&c[15], cdb, cdb_len);
  if (!xfer_sync(s_tout, s_ep_out, 31, NULL)) {
    printf("    BOT: CBW refused\n");
    if (!s_dev_gone) bot_recover();
    return false;
  }

  if (len) {
    int n = 0;
    if (in) {
      if (!xfer_sync(s_tin, s_ep_in, len, &n)) { if (!s_dev_gone) bot_recover(); return false; }
      if (n > len) n = len;
      memcpy(buf, s_tin->data_buffer, n);
    } else {
      memcpy(s_tout->data_buffer, buf, len);
      if (!xfer_sync(s_tout, s_ep_out, len, &n)) { if (!s_dev_gone) bot_recover(); return false; }
    }
    if (got) *got = n;
  }

  // The CSW: a transfer error here (seen once on the bench) is retried, the
  // device still holds its status; after three misses, reset recovery.
  int n = 0;
  bool csw = false;
  for (int r = 0; r < 3 && !csw && !s_dev_gone; r++) csw = xfer_sync(s_tin, s_ep_in, 13, &n);
  if (!csw) {
    printf("    BOT: no CSW\n");
    if (!s_dev_gone) bot_recover();
    return false;
  }
  const uint8_t *s = s_tin->data_buffer;
  uint32_t stag;
  memcpy(&stag, &s[4], 4);
  if (n < 13 || s[0] != 'U' || s[1] != 'S' || s[2] != 'B' || s[3] != 'S' || stag != tag) {
    printf("    BOT: bad CSW (%d bytes)\n", n);
    return false;
  }
  if (s[12] != 0) {
    printf("    BOT: CSW status %u\n", s[12]);
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- 5. JieLi protocol
// jl_crc16, jl_crc_cipher, put_be32, make_cdb, cmd_exec and wait_inquiry below,
// and the WRITE_MEMORY arguments in rom_mem_write, come from FM-1-transporter
// (https://github.com/kurogedelic/FM-1-transporter, src/jieli_uboot.c and
// src/pio_host.c), which ported the CRC and the cipher from jl-uboot-tool
// (https://github.com/kagaimiq/jl-uboot-tool, crc.py and cipher.py):
//
//   Copyright (c) 2026 kurogedelic
//   Copyright (c) 2023 Andrey Grigoryev (kagaimiq)
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to deal
//   in the Software without restriction, including without limitation the rights
//   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all
//   copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//   SOFTWARE.
static uint8_t s_resp[16];
// CRC-16/XMODEM with caller-supplied init.
static uint16_t jl_crc16(const uint8_t *d, uint32_t len, uint16_t crc) {
  for (uint32_t i = 0; i < len; i++) {
    crc ^= (uint16_t)d[i] << 8;
    for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
  }
  return crc;
}

// jl_crc_cipher with key 0xFFFFFFFF: the ROM deciphers every memory write with it, and ciphers its reads.
static void jl_crc_cipher(uint8_t *buf, uint32_t len) {
  static const uint8_t magic[16] = {
    0xC3, 0xCF, 0xC0, 0xE8, 0xCE, 0xD2, 0xB0, 0xAE,
    0xC4, 0xE3, 0xA3, 0xAC, 0xD3, 0xF1, 0xC1, 0xD6,
  };
  static const uint8_t key_hi[2] = {0xFF, 0xFF};
  uint16_t crc = jl_crc16(key_hi, 2, 0xFFFF);
  for (uint32_t i = 0; i < len; i++) {
    crc = jl_crc16(&magic[i % 16], 1, crc);
    buf[i] ^= (uint8_t)crc;
  }
}

static void put_be32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

// CDB = cmd (u16 BE) + args, padded with 0xFF to 16 bytes.
static void make_cdb(uint8_t cdb[16], uint16_t cmd, const uint8_t *args, uint8_t nargs) {
  memset(cdb, 0xFF, 16);
  cdb[0] = (uint8_t)(cmd >> 8);
  cdb[1] = (uint8_t)cmd;
  if (nargs) memcpy(&cdb[2], args, nargs);
}

// Command with a 16-byte answer whose first two bytes echo the command.
static bool cmd_exec(uint16_t cmd, const uint8_t *args, uint8_t nargs) {
  uint8_t cdb[16];
  int got = 0;
  make_cdb(cdb, cmd, args, nargs);
  if (!bot_cmd(cdb, 16, true, s_resp, sizeof s_resp, &got)) {
    printf("    JL: command %04X failed\n", cmd);
    return false;
  }
  uint16_t echo = (uint16_t)(s_resp[0] << 8 | s_resp[1]);
  if (echo != cmd) {
    printf("    JL: command %04X, answer %04X\n", cmd, echo);
    return false;
  }
  return true;
}

static bool wait_inquiry(void) {
  static const uint8_t inquiry[6] = {0x12, 0, 0, 0, 36, 0};
  uint8_t d[36];
  for (int i = 1; i <= INQUIRY_TRIES; i++) {
    int got = 0;
    if (bot_cmd(inquiry, sizeof inquiry, true, d, sizeof d, &got) && got >= 36) {
      char vendor[9], product[17];
      memcpy(vendor, &d[8], 8); vendor[8] = 0;
      memcpy(product, &d[16], 16); product[16] = 0;
      log_t("INQUIRY OK (try %d): \"%s\" \"%s\"", i, vendor, product);
      dlog("ROM answers (try %d)", i);
      return true;
    }
    if (s_dev_gone) return false;
    host_wait_ms(INQUIRY_RETRY_MS);
  }
  return false;
}

// ---------------------------------------------------------------- 5a. COPY SCREEN
// A still image on the FM-1's screen while the ROM rewrites its flash: splash/splash.c, run from RAM through the
// ROM (WRITE_MEMORY + JUMP, called like a function) before the flash helper goes to the same RAM. See splash.c for the
// mailbox and its commands. Any failure here only costs the image: the copy goes on.
extern const uint8_t splash_start[] asm("_binary_splash_bin_start");
extern const uint8_t splash_end[]   asm("_binary_splash_bin_end");
#define SPLASH_ADDR  0x01C02000u     // the mailbox (splash.ld)
#define SPLASH_ENTRY 0x01C02100u     // splash_entry (splash.ld)

static struct {
  bool on;
  char title[16], name[21], note[20];   // name: 20 characters (the mailbox's, no NUL needed there) + NUL
  uint16_t accent;
} s_splash;

#define RGB565(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

// A firmware's colour from its fingerprint: the same formula as the launcher's (launcher_app/app.c accent()).
static uint16_t fw_accent(uint32_t crc) {
  uint32_t h = (crc ^ (crc >> 13)) % 360u, x, r, g, b;
  const uint32_t v = 245u, m = 80u;
  uint32_t c = v - m, sector = h / 60u, f = h % 60u;
  x = c * (sector & 1u ? 60u - f : f) / 60u;
  switch (sector) {
    case 0: r = c; g = x; b = 0; break;
    case 1: r = x; g = c; b = 0; break;
    case 2: r = 0; g = c; b = x; break;
    case 3: r = 0; g = x; b = c; break;
    case 4: r = x; g = 0; b = c; break;
    default: r = c; g = 0; b = x; break;
  }
  return RGB565(r + m, g + m, b + m);
}

// The image for the next ROM session (title: up to 12 characters).
static void splash_set(const char *title, const char *name, uint32_t crc) {
  s_splash.on = true;
  snprintf(s_splash.title, sizeof s_splash.title, "%s", title);
  snprintf(s_splash.name, sizeof s_splash.name, "%s", name && name[0] ? name : "FM-1");
  snprintf(s_splash.note, sizeof s_splash.note, "%s", "DO NOT POWER OFF");
  s_splash.accent = fw_accent(crc);
}

static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

// ROM stage: n bytes to RAM (512 at most, or 4 KiB once big_probe saw it work); the ROM deciphers every memory write
// (jl_crc_cipher, per transfer).
static bool rom_mem_write(uint32_t addr, const uint8_t *data, uint16_t n) {
  static uint8_t block[XFER_BUF_SIZE];
  if (n > sizeof block) return false;
  memcpy(block, data, n);
  jl_crc_cipher(block, n);
  uint8_t args[9];
  put_be32(args, addr);
  args[4] = (uint8_t)(n >> 8);
  args[5] = (uint8_t)n;
  args[6] = 0x00;
  uint16_t crc = jl_crc16(block, n, 0);
  args[7] = (uint8_t)crc;
  args[8] = (uint8_t)(crc >> 8);
  uint8_t cdb[16];
  make_cdb(cdb, CMD_WRITE_MEMORY, args, sizeof args);
  return bot_cmd(cdb, 16, false, block, n, NULL);
}

// ROM stage: n bytes from RAM (512 at most, or 4 KiB once big_probe saw it work), deciphered.
static bool rom_mem_read(uint32_t addr, uint16_t n, uint8_t *out) {
  uint8_t args[6], cdb[16];
  int got = 0;
  put_be32(args, addr);
  args[4] = (uint8_t)(n >> 8);
  args[5] = (uint8_t)n;
  make_cdb(cdb, CMD_READ_MEMORY, args, sizeof args);
  if (!bot_cmd(cdb, 16, true, out, n, &got) || got != n) return false;
  jl_crc_cipher(out, n);
  return true;
}

// One step of the copy screen: the command into the mailbox, then a call to its entry.
static bool splash_call(uint32_t cmd, uint32_t a0, uint32_t a1) {
  uint8_t m[12], args[6];
  put_le32(m, cmd);
  put_le32(m + 4, a0);
  put_le32(m + 8, a1);
  if (!rom_mem_write(SPLASH_ADDR + 4, m, sizeof m)) return false;
  put_be32(args, SPLASH_ENTRY);
  args[4] = 0;
  args[5] = 0;
  return cmd_exec(CMD_JUMP, args, sizeof args);
}

static void rom_splash(void) {
  if (!s_splash.on) return;
  s_splash.on = false;
  uint32_t size = (uint32_t)(splash_end - splash_start);
  int64_t t = now_us();
  for (uint32_t off = 0; off < size; off += JL_IO_SIZE) {
    uint16_t n = (uint16_t)(size - off < JL_IO_SIZE ? size - off : JL_IO_SIZE);
    if (!rom_mem_write(SPLASH_ADDR + off, &splash_start[off], n)) { log_t("Copy screen: upload failed"); return; }
  }
  uint8_t mb[88] = {0};
  put_le32(mb, 0x50534C46u);                         // 'FLSP'
  put_le16(mb + 24, RGB565(10, 10, 14));             // bg
  put_le16(mb + 26, s_splash.accent);
  put_le16(mb + 28, 0xFFFF);                         // fg
  put_le16(mb + 30, RGB565(250, 200, 70));           // the note: the launcher's amber (app.c C_WARN)
  memcpy(mb + 32, s_splash.title, sizeof s_splash.title);
  memcpy(mb + 48, s_splash.name, 20);                // (a 20-character name fills it: splash.c stops at 20)
  memcpy(mb + 68, s_splash.note, sizeof s_splash.note);
  if (!rom_mem_write(SPLASH_ADDR, mb, sizeof mb)) { log_t("Copy screen: mailbox failed"); return; }

  bool ok = splash_call(1, 0, 0);                    // pins, SPI1, SWRESET
  if (ok) host_wait_ms(150);
  ok = ok && splash_call(2, 0, 0);                   // SLPOUT
  if (ok) host_wait_ms(120);
  ok = ok && splash_call(3, 0, 0);                   // pixel format, orientation, inversion
  for (uint32_t y = 0; ok && y < 240; y += 40) ok = splash_call(4, y, y + 40);
  ok = ok && splash_call(5, 0, 0);                   // display and backlight on
  uint8_t res[8] = {0};
  bool r = ok && rom_mem_read(SPLASH_ADDR + 16, sizeof res, res);
  uint32_t result = (uint32_t)res[0] | res[1] << 8 | res[2] << 16 | (uint32_t)res[3] << 24;
  log_t("Copy screen: %s in %.0f ms, result %08lX%s", ok ? "shown" : "FAILED", (now_us() - t) / 1000.0,
        (unsigned long)(r ? result : 0), r && (result & 0x100u) ? " (bit-banged: SPI1 silent in ROM mode)" : "");
}

// ---------------------------------------------------------------- 5a'. OUR FLASH HELPER
// flashhelper/flashhelper.c: our own flash loader, so no JieLi code ships in this firmware. Same scheme as the copy
// screen: uploaded to RAM through the ROM, called through JUMP once per command, data through its 4 KiB buffer
// (READ_MEMORY / WRITE_MEMORY). On the FM-1 (2026-12-06): its reads matched JieLi's wl82loader's (the whole 1 MiB),
// then LOADs were written by it alone; wl82loader was dropped after that.
extern const uint8_t helper_start[] asm("_binary_flashhelper_bin_start");
extern const uint8_t helper_end[]   asm("_binary_flashhelper_bin_end");
#define HELPER_ADDR      0x01C02000u  // the mailbox (flashhelper.ld)
#define HELPER_ENTRY     0x01C02100u  // helper_entry
#define HELPER_BUF       0x01C03000u  // its 4 KiB buffer
#define HELPER_BUF_SIZE  4096u
#define HELPER_MAGIC     0x50484C46u  // 'FLHP'
enum { FH_INFO = 1, FH_READ = 2, FH_PROGRAM = 3, FH_RESET = 4, FH_NOP = 5, FH_ERASE64 = 6, FH_SPIN = 7, FH_CLOCK = 8 };
#define FH_ERASED        0x100u       // PROGRAM arg1: the sector's block was just erased (ERASE64)
static uint32_t s_flash_id;
static bool all_ff(const uint8_t *d, uint32_t n);
static uint32_t crc32_ieee(const uint8_t *d, uint32_t len);

static bool helper_upload(void) {
  uint32_t size = (uint32_t)(helper_end - helper_start);
  for (uint32_t off = 0; off < size; off += JL_IO_SIZE) {
    uint16_t n = (uint16_t)(size - off < JL_IO_SIZE ? size - off : JL_IO_SIZE);
    if (!rom_mem_write(HELPER_ADDR + off, &helper_start[off], n)) { log_t("Flash helper: upload failed"); return false; }
  }
  uint8_t m[4];
  if (!rom_mem_read(HELPER_ADDR, 4, m) || (uint32_t)(m[0] | m[1] << 8 | m[2] << 16 | (uint32_t)m[3] << 24) != HELPER_MAGIC) {
    log_t("Flash helper: not found in RAM after the upload");
    return false;
  }
  log_t("Flash helper in RAM (%lu bytes)", (unsigned long)size);
  s_helper_up = true;
  return true;
}

// One helper command: mailbox, call, result. mb (HELPER_MB words: magic, cmd, arg0, arg1, result, value, value2, diag,
// diag2, diag3, calls, diag4, diag5, diag6, diag7, clk_sys, clk_hsb, clk_mux, fast) when not NULL. s_helper_step says
// how far the last call got (for the LOG when the helper fails).
#define HELPER_MB 19
#define FH_FAST 0x80000000u     // cmd: on the helper's fast clock (READ, PROGRAM, ERASE64, SPIN only)
static char s_helper_step;      // 'W' mailbox write failed, 'J' JUMP failed, 'R' mailbox read failed, 0 answered
static uint32_t s_helper_res;   // the last result word read
static bool s_fast;             // this session's helper calls run on the fast clock (helper_calibrate: try_fast)
static bool s_clk_known;        // s_clk_rom holds the clock as the ROM runs it, this session (FH_CLOCK)
static uint32_t s_clk_rom[3];   // CLK_SYS_CON, CLK_HSB_CON, CLK_MUX_CON
static uint8_t io_state_get(const char *key);       // (library_impl.c: NVS "mrbig", "mwbig", FCLK_KEY)
static void io_state_set(const char *key, uint8_t v);
enum { IO_UNKNOWN = 0, IO_BIG = 1, IO_SMALL = 2, IO_TRYING = 3 };
// The fast clock's NVS state. One key per helper set-up (its SPI0 BAUD on the fast clock): a new set-up is tried
// afresh, under the hang guard (big_probe). "fclk" was BAUD 7 (worked, 2026-12-07). The BAUD 3 build reused "fclk",
// already IO_BIG. On the FM-1 the fast READ at BAUD 3 gave other bytes than the slow one ("fclk6": "differs, off"):
// the session then stopped before any write and left the FM-1 on the copy screen (rom_begin now boots its firmware).
// The fast clock stays off on that FM-1 (NVS): at BAUD 7 it read right but no faster, at BAUD 3 it reads wrong.
#define FCLK_KEY "fclk6"
// This session uses the fast clock: FCLK_KEY stays IO_TRYING until the session ends with every fast call answered
// (rom_end: IO_BIG again). A fast call that hangs the FM-1 (power cut while it is frozen) leaves it IO_TRYING: the
// next session turns the fast clock off for good. A fast call that fails or misbehaves turns it off for good at once.
static bool s_fclk_held;
static void fast_off(const char *why) {
  s_fast = false;
  if (!s_fclk_held) return;        // (the probe itself: big_probe notes it)
  s_fclk_held = false;
  io_state_set(FCLK_KEY, IO_SMALL);
  dlog("Fast clock off: %s", why);   // (33 characters at most: why 17)
}
static void fast_session_end(void) {
  if (!s_fclk_held) return;
  s_fclk_held = false;
  io_state_set(FCLK_KEY, IO_BIG);  // (every fast call answered: else fast_off already noted IO_SMALL)
}
static bool helper_call(uint32_t cmd, uint32_t a0, uint32_t a1, uint32_t *mb) {
  uint8_t m[12], args[6], r[4 * HELPER_MB];
  bool fast = s_fast && (cmd == FH_READ || cmd == FH_PROGRAM || cmd == FH_ERASE64 || cmd == FH_SPIN);
  put_le32(m, cmd | (fast ? FH_FAST : 0));
  put_le32(m + 4, a0);
  put_le32(m + 8, a1);
  s_helper_step = 'W';
  if (!rom_mem_write(HELPER_ADDR + 4, m, sizeof m)) { if (fast) fast_off("no mailbox"); return false; }
  put_be32(args, HELPER_ENTRY);
  args[4] = 0;
  args[5] = 0;
  s_helper_step = 'J';
  if (!cmd_exec(CMD_JUMP, args, sizeof args)) { if (fast) fast_off("no answer"); return false; }
  s_helper_step = 'R';
  if (!rom_mem_read(HELPER_ADDR, sizeof r, r)) { if (fast) fast_off("no mailbox read"); return false; }
  s_helper_step = 0;
  uint32_t w[HELPER_MB];
  for (int i = 0; i < HELPER_MB; i++)
    w[i] = (uint32_t)r[4 * i] | r[4 * i + 1] << 8 | r[4 * i + 2] << 16 | (uint32_t)r[4 * i + 3] << 24;
  if (mb) memcpy(mb, w, sizeof w);
  s_helper_res = w[4];
  if (w[4] != (0x600D0000u | cmd)) {
    log_t("Flash helper: command %lu at %06lX: result %08lX", (unsigned long)cmd, (unsigned long)a0, (unsigned long)w[4]);
    if (fast) fast_off("bad result");
    return false;
  }
  // Every call leaves the clock as the ROM runs it. If not (never seen): no more fast clock; the work goes on as
  // before (each sector still read back and checked), rather than stop a write halfway.
  if (s_clk_known && (w[15] != s_clk_rom[0] || w[16] != s_clk_rom[1] || w[17] != s_clk_rom[2])) {
    log_t("Flash helper: the clock was left at SYS %08lX HSB %08lX MUX %08lX, not as the ROM runs it (%08lX %08lX "
          "%08lX): fast clock off", (unsigned long)w[15], (unsigned long)w[16], (unsigned long)w[17],
          (unsigned long)s_clk_rom[0], (unsigned long)s_clk_rom[1], (unsigned long)s_clk_rom[2]);
    fast_off("not restored");
  } else if (fast && w[18] != 1) {
    log_t("Flash helper: the fast clock refused (the clock not in the ROM's known state): off");
    fast_off("refused");
  }
  return true;
}

// The flash ID and the SPI state. The chip key is not read: the boot area check (flash_sync, write_phase) is what
// guards the writes.
static uint32_t s_helper_mb[HELPER_MB];   // INFO's mailbox, for the LOG when the helper fails
static bool helper_info(void) {
  uint32_t *mb = s_helper_mb;
  memset(s_helper_mb, 0, sizeof s_helper_mb);
  bool ok = helper_call(FH_INFO, 0, 0, mb);
  s_flash_id = mb[5];
  if (!ok) return false;
  log_t("Flash helper: flash ID 0x%06lX, SR %04lX, SFC_CON %08lX, SPI0_CON %08lX, SPI0_BAUD %08lX",
        (unsigned long)mb[5], (unsigned long)mb[6], (unsigned long)mb[7], (unsigned long)mb[8], (unsigned long)mb[9]);
  if (mb[5] != 0x856014 && mb[5] != 0xB36014) {
    log_t("Flash helper: unknown flash ID (0x856014 or 0xB36014 expected)");
    return false;
  }
  return true;
}

// Bytes per READ_MEMORY of the helper's buffer: 512, or its 4 KiB at once once the ROM was seen to give the same bytes
// that way (helper_calibrate).
static uint16_t s_mr_size = JL_IO_SIZE;

// len bytes (any length) from the flash, 4 KiB per helper call, s_mr_size bytes per READ_MEMORY.
static bool helper_read(uint32_t addr, uint32_t len, uint8_t *buf) {
  for (uint32_t off = 0; off < len; off += HELPER_BUF_SIZE) {
    uint32_t n = len - off < HELPER_BUF_SIZE ? len - off : HELPER_BUF_SIZE;
    if (!helper_call(FH_READ, addr + off, n, NULL)) return false;
    for (uint32_t k = 0; k < n; k += s_mr_size) {
      uint16_t m = (uint16_t)(n - k < s_mr_size ? n - k : s_mr_size);
      if (!rom_mem_read(HELPER_BUF + k, m, &buf[off + k])) return false;
    }
  }
  return true;
}

static struct {                 // the last write, for the log
  uint32_t sectors, blocks, blank, redone;
  int64_t t_erase, t_prog, t_check;
  int64_t t_first;              // (in t_prog) each block's first program
  int64_t t_up, t_run;          // (in t_prog) the data to the helper's buffer; the PROGRAM calls
  uint32_t pg, se, be;          // the helper's status polls: page programs, sector erases, block erases
  uint32_t kept;                // sectors that differ but were left as they are (the launcher's padding)
} s_ws;

// What one helper call, a 4 KiB READ, its 4 KiB through READ_MEMORY and one status poll cost (ms, ms, ms, us), measured
// at each ROM session's start: with s_ws, where a write's time goes. s_cal_nop < 0: not measured.
static float s_cal_nop = -1, s_cal_rd, s_cal_mr, s_cal_poll;
static float s_cal_mr4 = -1;    // the same 4 KiB in one READ_MEMORY (ms); < 0: not tried this session
static float s_cal_mw4 = -1;    // 4 KiB in one WRITE_MEMORY (ms); < 0: not tried this session
static uint16_t s_mw_size = JL_IO_SIZE;  // bytes per WRITE_MEMORY into the helper's buffer: 512, or 4 KiB (big_probe)

// A faster way, tried at each session before anything is written: one 4 KiB transfer through the ROM instead of 8 x
// 512 bytes (MR, MW: 8 x 1.8 ms; the wl82loader's commands carried 4 KiB and more), or the helper on the fast clock
// (Clk). try_it makes it once and says whether the bytes came out the same (ms: its time). Every try, the first and
// the checks at each later session, is noted in NVS (key) before it is made (IO_TRYING): a ROM that hung on it is
// never asked again (IO_SMALL). Once it worked (IO_BIG), it is checked again at each session; a difference or a
// failure turns it off for good and returns false: the ROM may be in a bad state, so nothing is written in this
// session. Only RAM and flash reads, never a write. on: use it in this session. hold (the fast clock): when on, key
// stays IO_TRYING for the whole session (s_fclk_held, fast_session_end).
static bool big_probe(const char *key, const char *tag, bool (*try_it)(bool *got, float *ms), float *ms, bool *on,
                      bool hold) {
  uint8_t st = io_state_get(key);
  *on = false;
  if (st == IO_TRYING) {
    io_state_set(key, IO_SMALL);
    log_t("%s: the last try (or session on it) never ended: off for good", tag);
    dlog("%s: try hung, off", tag);
    return true;                   // (a fresh session: the ROM was not asked anything unusual)
  }
  if (st == IO_SMALL) return true;
  io_state_set(key, IO_TRYING);
  bool got = false;
  bool same = try_it(&got, ms);
  if (s_dev_gone) return false;    // (IO_TRYING stays: the next session gives up on it)
  log_t("%s tried: %s (%.1f ms)", tag, same ? "same bytes, used" : got ? "DIFFERENT bytes, not used" :
        "failed, not used", *ms);
  if (!same) {
    io_state_set(key, IO_SMALL);
    dlog("%s: %s, off", tag, got ? "differs" : "refused");
    return false;
  }
  *on = true;
  if (st == IO_UNKNOWN) dlog("%s: on, %.1f ms", tag, *ms);
  if (hold) s_fclk_held = true;
  else io_state_set(key, IO_BIG);
  return true;
}

// the helper's buffer as just read 512 bytes at a time (helper_calibrate)
static uint8_t s_cal_buf[HELPER_BUF_SIZE];

// READ_MEMORY: the same 4 KiB in one transfer.
static bool try_mr(bool *got, float *ms) {
  static uint8_t b4[HELPER_BUF_SIZE];
  int64_t t = now_us();
  *got = rom_mem_read(HELPER_BUF, HELPER_BUF_SIZE, b4);
  *ms = (now_us() - t) / 1000.0f;
  return *got && memcmp(s_cal_buf, b4, HELPER_BUF_SIZE) == 0;
}

// WRITE_MEMORY: a 4 KiB pattern (unlike what the buffer holds: derived from it) in one transfer, read back 512 bytes
// at a time.
static bool try_mw(bool *got, float *ms) {
  static uint8_t p[HELPER_BUF_SIZE], r[HELPER_BUF_SIZE];
  for (uint32_t i = 0; i < HELPER_BUF_SIZE; i++) p[i] = (uint8_t)(~s_cal_buf[i] ^ (i * 151u + (i >> 8) * 37u));
  int64_t t = now_us();
  *got = rom_mem_write(HELPER_BUF, p, HELPER_BUF_SIZE);
  *ms = (now_us() - t) / 1000.0f;
  for (uint32_t k = 0; *got && k < HELPER_BUF_SIZE; k += JL_IO_SIZE)
    if (!rom_mem_read(HELPER_BUF + k, JL_IO_SIZE, &r[k])) return false;
  return *got && memcmp(p, r, HELPER_BUF_SIZE) == 0;
}

// The fast clock (flashhelper.c FAST_SYS: 320 MHz from the ROM's own PLL0, only inside a helper call, the ROM's clock
// back before it returns): the 4 KiB at WRITE_MIN read again by a fast READ, then the same as read on the ROM's clock
// (s_cal_buf); the call ran fast and left the clock as the ROM runs it. ms: that READ. Then a fast SPIN, for the LOG.
static float s_cal_rdf = -1, s_cal_pollf = -1;
static bool s_fast_differs;     // try_fast's only fault: the fast READ gave other bytes (all else as expected)
static bool try_fast(bool *got, float *ms) {
  static uint8_t f[HELPER_BUF_SIZE];
  uint32_t mb[HELPER_MB];
  s_fast_differs = false;
  if (!s_clk_known) return false;
  s_fast = true;
  int64_t t = now_us();
  *got = helper_call(FH_READ, WRITE_MIN, HELPER_BUF_SIZE, mb);
  *ms = (now_us() - t) / 1000.0f;
  bool ran = *got && s_fast && mb[18] == 1;  // (helper_call turns s_fast off if the clock was not left as found)
  s_fast = false;
  if (!ran) return false;
  for (uint32_t k = 0; k < HELPER_BUF_SIZE; k += s_mr_size)
    if (!rom_mem_read(HELPER_BUF + k, s_mr_size, &f[k])) return false;
  if (memcmp(f, s_cal_buf, HELPER_BUF_SIZE) != 0) {
    uint32_t bad = 0;
    for (uint32_t i = 0; i < HELPER_BUF_SIZE; i++) bad += f[i] != s_cal_buf[i];
    log_t("Fast clock: the fast READ differs in %lu of %u bytes", (unsigned long)bad, HELPER_BUF_SIZE);
    dlog("Fast RD: %lu bytes differ", (unsigned long)bad);
    s_fast_differs = true;
    return false;
  }
  enum { SPINS = 10000 };
  s_fast = true;
  int64_t t1 = now_us();
  bool sp = helper_call(FH_SPIN, SPINS, 0, mb) && s_fast && mb[18] == 1;
  int64_t t2 = now_us();
  s_fast = false;
  if (!sp) return false;
  s_cal_rdf = *ms;
  s_cal_pollf = ((t2 - t1) / 1000.0f - s_cal_nop) * 1000.0f / SPINS;
  return true;
}

// false: a faster way just failed (big_probe): no write in this session.
static bool helper_calibrate(void) {
  uint8_t *b = s_cal_buf;
  enum { SPINS = 10000 };
  s_mr_size = s_mw_size = JL_IO_SIZE;   // (until big_probe checks the faster ways in this session)
  fast_session_end();              // (a session of this boot that never reached rom_end: its fast calls all answered)
  s_fast = s_clk_known = false;
  s_cal_mr4 = s_cal_mw4 = s_cal_rdf = s_cal_pollf = -1;
  int64_t t0 = now_us();
  bool ok = helper_call(FH_NOP, 0, 0, NULL);
  int64_t t1 = now_us();
  ok = ok && helper_call(FH_READ, WRITE_MIN, HELPER_BUF_SIZE, NULL);
  int64_t t2 = now_us();
  for (uint32_t k = 0; ok && k < HELPER_BUF_SIZE; k += JL_IO_SIZE) ok = rom_mem_read(HELPER_BUF + k, JL_IO_SIZE, &b[k]);
  int64_t t3 = now_us();
  ok = ok && helper_call(FH_SPIN, SPINS, 0, NULL);
  int64_t t4 = now_us();
  s_cal_nop = -1;
  if (!ok) return true;            // (the 512-byte transfers stay)
  s_cal_nop = (t1 - t0) / 1000.0f;
  s_cal_rd = (t2 - t1) / 1000.0f;
  s_cal_mr = (t3 - t2) / 1000.0f;
  s_cal_poll = ((t4 - t3) - (t1 - t0)) / (float)SPINS;
  log_t("Flash helper: a call %.1f ms, a 4 KiB READ %.1f ms, its READ_MEMORY %.1f ms, a status poll %.2f us",
        s_cal_nop, s_cal_rd, s_cal_mr, s_cal_poll);
  // The clock the ROM runs (read only): every helper and ROM time above is CPU-bound (measured 2026-12-07: SYS 80,
  // MUX 1C1, HSB 0, PLL1 off, PLL0 480 MHz, ~24 MHz CPU). Each session: kept in s_clk_rom (each call is checked
  // against it). Once per chip start, in the FX log: the registers (fm1_clock.h: stock 360 MHz = sys 06, mux bit 8,
  // PLL1 0940022B 0750310C, HSB 00010200) and a 200000-turn delay loop, timed here (minus a call) and by TIMER4 if it
  // runs (24 per us).
  static bool clk_shown;
  uint32_t ck[HELPER_MB];
  int64_t t5 = now_us();
  if (helper_call(FH_CLOCK, 0, 0, ck)) {
    s_clk_rom[0] = ck[5];          // (FH_CLOCK: value, diag5, value2)
    s_clk_rom[1] = ck[12];
    s_clk_rom[2] = ck[6];
    s_clk_known = ck[15] == ck[5] && ck[16] == ck[12] && ck[17] == ck[6];   // (and as left by the call: the same)
  }
  if (s_clk_known && !clk_shown) {
    float loop_ms = (now_us() - t5) / 1000.0f - s_cal_nop;
    clk_shown = true;
    log_t("Clock in ROM mode: SYS %08lX MUX %08lX HSB %08lX PLL1 %08lX %08lX PLL0 %08lX %08lX; delay loop %.2f ms, "
          "TIMER4 %lu ticks (from %08lX)", (unsigned long)ck[5], (unsigned long)ck[6], (unsigned long)ck[12],
          (unsigned long)ck[7], (unsigned long)ck[8], (unsigned long)ck[9], (unsigned long)ck[11],
          loop_ms, (unsigned long)ck[13], (unsigned long)ck[14]);
    dlog("Clk s%lX m%lX h%lX", (unsigned long)ck[5], (unsigned long)ck[6], (unsigned long)ck[12]);
    dlog("P1 %08lX %08lX", (unsigned long)ck[7], (unsigned long)ck[8]);
    dlog("P0 %08lX %08lX", (unsigned long)ck[9], (unsigned long)ck[11]);
    dlog("Loop %.2f ms T4 %lu", loop_ms, (unsigned long)ck[13]);
  }
  bool on;
  if (!big_probe("mrbig", "MR 4K", try_mr, &s_cal_mr4, &on, false)) return false;
  s_mr_size = on ? HELPER_BUF_SIZE : JL_IO_SIZE;
  if (!big_probe("mwbig", "MW 4K", try_mw, &s_cal_mw4, &on, false)) return false;
  s_mw_size = on ? HELPER_BUF_SIZE : JL_IO_SIZE;
  float ms;
  if (!s_clk_known) {                // (FH_CLOCK did not answer as expected: the ROM's clock stays, nothing noted)
    log_t("Fast clock: not tried (the ROM's clock not read)");
    return true;
  }
  // A fast try that gave other bytes (2026-12-07, BAUD 3) only says the fast clock reads wrong: the ROM's transfers
  // and the ROM's clock are as before (s_fast_differs: every transfer went through, the call ran fast and left the
  // clock as found), so the session goes on without it. Any other failure still ends the session.
  if (!big_probe(FCLK_KEY, "Fast clock", try_fast, &ms, &on, true)) {
    if (s_dev_gone || !s_fast_differs) return false;
    log_t("Fast clock: off for good; this session goes on, on the ROM's clock");
    return true;
  }
  s_fast = on;
  if (on) log_t("Fast clock: a 4 KiB READ %.1f ms (%.1f on the ROM's clock), a status poll %.2f us", s_cal_rdf,
                s_cal_rd, s_cal_pollf);
  return true;
}

// One sector (4 KiB): its non-blank 512-byte chunks to the helper's buffer (the helper fills the others with FF),
// then erase (unless erased: its block was), program and read-back in the helper, which compares what it reads back
// with the buffer and returns its CRC-32: it must be the data's. Nothing is read back over USB.
static bool helper_program(uint32_t addr, const uint8_t *data, bool erased) {
  uint32_t blank = 0, used = 0, mb[HELPER_MB];
  int64_t t = now_us();
  for (uint32_t k = 0; k < SECTOR_SIZE / JL_IO_SIZE; k++)
    if (all_ff(&data[k * JL_IO_SIZE], JL_IO_SIZE)) blank |= 1u << k;
    else used++;
  if (s_mw_size == SECTOR_SIZE && used >= 3) {     // the whole sector in one WRITE_MEMORY (big_probe)
    blank = 0;
    if (!rom_mem_write(HELPER_BUF, data, SECTOR_SIZE)) return false;
  } else {
    for (uint32_t k = 0; k < SECTOR_SIZE / JL_IO_SIZE; k++)
      if (!(blank >> k & 1u) && !rom_mem_write(HELPER_BUF + k * JL_IO_SIZE, &data[k * JL_IO_SIZE], JL_IO_SIZE))
        return false;
  }
  s_ws.t_up += now_us() - t;
  t = now_us();
  bool ok = helper_call(FH_PROGRAM, addr, blank | (erased ? FH_ERASED : 0), mb);
  s_ws.t_run += now_us() - t;
  if (!ok) return false;
  s_ws.se += mb[7];
  s_ws.pg += mb[6];
  uint32_t want = crc32_ieee(data, SECTOR_SIZE);
  if (mb[5] == want) return true;
  log_t("Flash helper: sector %06lX read back with CRC %08lX, %08lX expected", (unsigned long)addr,
        (unsigned long)mb[5], (unsigned long)want);
  return false;
}

// The helper did not do its work in this session: what it said, for the LOG.
static void helper_failed(const char *why) {
  dlog("Helper %s failed", why);
  dlog("ID %06lX r%08lX %c", (unsigned long)s_helper_mb[5], (unsigned long)s_helper_res,   // (INFO's, the last
       s_helper_step ? s_helper_step : '-');                                             // result, the USB step)
}

// len bytes (any length) at addr, 4 KiB per helper call, three tries each.
static bool flash_read_any(uint32_t addr, uint32_t len, uint8_t *buf) {
  for (uint32_t off = 0; off < len; off += HELPER_BUF_SIZE) {
    uint32_t n = len - off < HELPER_BUF_SIZE ? len - off : HELPER_BUF_SIZE;
    bool ok = false;
    for (int r = 0; r < 3 && !ok; r++) {
      ok = helper_read(addr + off, n, &buf[off]);
      if (s_dev_gone) return false;
    }
    if (!ok) {
      printf("    helper: read %06lX+%lu failed\n", (unsigned long)(addr + off), (unsigned long)n);
      return false;
    }
  }
  return true;
}
static bool read_pass(uint8_t *dst, int pass) {
  int64_t t = now_us();
  for (uint32_t a = 0; a < FLASH_SIZE; a += 0x40000) {
    if (!flash_read_any(a, 0x40000, &dst[a])) return false;
    log_t("  pass %d: %4lu KiB", pass, (unsigned long)((a + 0x40000) / 1024));
  }
  double s = (now_us() - t) / 1e6;
  log_t("Pass %d done in %.1f s (%.0f KiB/s)", pass, s, FLASH_SIZE / 1024.0 / s);
  return true;
}

// The FM-1 leaves ROM mode: the helper's RESET restarts it on its firmware. Without the helper in RAM (it did not
// start), nothing is sent: the ROM restarts the FM-1 by itself after a while, or a power-cycle does.
static void run_app(void) {
  if (!s_helper_up) {
    log_t("No flash helper in RAM: the FM-1 stays in ROM mode until it restarts by itself or is switched off and on");
    return;
  }
  log_t("Helper RESET: the FM-1 restarts and boots its firmware");
  helper_call(FH_RESET, 0, 0, NULL);        // (the chip resets before answering: no result)
  int64_t end = now_us() + 1500000;
  while (!s_dev_gone && now_us() < end) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(10));
  if (s_dev_gone) return;
  log_t("The FM-1 stays in ROM mode: switch it off and on");   // (the helper answered FH_ERR_TIMEOUT)
  dlog("No restart: power-cycle");
}
// ---------------------------------------------------------------- 5b. WRITE
// Only [WRITE_MIN, WRITE_END) is ever erased or written: the boot area below 0x4000 and the
// factory sector from 0xFF000 are left alone, whatever the image holds (the helper refuses them
// too). Every sector written is read back by the helper and compared with what it was sent, and
// the CRC-32 of what it read back is checked here against the data. A 64 KiB block whose 16
// sectors all change is erased at once (ERASE64); blank 512-byte chunks are not sent.
static bool all_ff(const uint8_t *d, uint32_t n) {
  for (uint32_t i = 0; i < n; i++)
    if (d[i] != 0xFF) return false;
  return true;
}

static bool in_write_area(uint32_t addr, uint32_t len) {
  if (addr >= WRITE_MIN && addr + len <= WRITE_END && !(addr % SECTOR_SIZE)) return true;
  log_t("REFUSED: write at 0x%06lX+%lu outside the allowed area", (unsigned long)addr, (unsigned long)len);
  return false;
}

// Erases, writes and reads back one 4 KiB sector (all in the helper: helper_program).
static bool flash_write_sector(uint32_t addr, const uint8_t *data) {
  if (!in_write_area(addr, SECTOR_SIZE)) return false;
  int64_t t = now_us();
  bool ok = helper_program(addr, data, false);
  s_ws.t_prog += now_us() - t;
  if (!ok) printf("    helper: program %06lX failed (result %08lX)\n", (unsigned long)addr, (unsigned long)s_helper_res);
  return ok;
}

// Four tries.
static bool write_sector_retry(uint32_t addr, const uint8_t *data) {
  for (int r = 0; r < 4; r++) {
    if (flash_write_sector(addr, data)) return true;
    if (s_dev_gone) break;
  }
  log_t("WRITE FAILED at sector 0x%06lX", (unsigned long)addr);
  return false;
}
// A 64 KiB block whose 16 sectors all change: ERASE64, then the 16 sectors programmed and checked by the helper with
// no erase each; one that fails is done again alone (write_sector_retry, with its own erase). 1: done; 0: the erase
// failed (do the sectors one by one: each is erased); -1: failed.
static int write_block(uint32_t addr, const uint8_t *img) {
  if (!in_write_area(addr, BLOCK_SIZE) || (addr % BLOCK_SIZE)) return 0;
  uint32_t mb[HELPER_MB];
  int64_t t = now_us();
  s_xfer_ms = ERASE_BLOCK_TIMEOUT_MS;
  bool ok = helper_call(FH_ERASE64, addr, 0, mb);
  s_xfer_ms = XFER_TIMEOUT_MS;
  s_ws.t_erase += now_us() - t;
  if (s_dev_gone) return -1;
  if (!ok) {
    log_t("Flash helper: 64 KiB erase at %06lX failed: 4 KiB erases for this block", (unsigned long)addr);
    return 0;
  }
  s_ws.blocks++;
  s_ws.be += mb[7];
  for (uint32_t k = 0; k < BLOCK_SIZE / SECTOR_SIZE; k++) {
    uint32_t s = addr + k * SECTOR_SIZE;
    if (all_ff(&img[s], SECTOR_SIZE)) s_ws.blank++;
    int64_t tp = now_us();
    ok = helper_program(s, &img[s], true);
    s_ws.t_prog += now_us() - tp;
    if (!k) s_ws.t_first += now_us() - tp;
    if (s_dev_gone) return -1;
    if (ok) continue;
    s_ws.redone++;
    if (!write_sector_retry(s, &img[s])) return -1;
  }
  return 1;
}

// Writes the sectors marked in plan (index i = sector WRITE_MIN + i * 4 KiB), n of them.
static bool exec_plan(const uint8_t *plan, uint32_t n, const uint8_t *img) {
  uint32_t done = 0, shown = 0;
  for (uint32_t i = 0; i < NSEC;) {
    uint32_t a = WRITE_MIN + i * SECTOR_SIZE;
    const uint32_t per = BLOCK_SIZE / SECTOR_SIZE;
    bool whole = !(a % BLOCK_SIZE) && a + BLOCK_SIZE <= WRITE_END;
    for (uint32_t k = 0; whole && k < per; k++) whole = plan[i + k];
    int r = whole ? write_block(a, img) : 0;
    if (r < 0) {
      log_t("(%lu/%lu sectors written)", (unsigned long)done, (unsigned long)n);
      return false;
    }
    uint32_t did = per;
    if (r == 0) {                   // one sector (block refused, or not a whole block)
      if (!plan[i]) { i++; continue; }
      if (!write_sector_retry(a, &img[a])) {
        log_t("(%lu/%lu sectors written)", (unsigned long)done, (unsigned long)n);
        return false;
      }
      did = 1;
    }
    i += did;
    done += did;
    s_ws.sectors += did;
    if (done - shown >= 16 || done == n) {
      shown = done;
      log_t("  %lu/%lu sectors", (unsigned long)done, (unsigned long)n);
    }
  }
  return true;
}

static void ws_log(int64_t t) {
  log_t("Write done in %.1f s: %lu sectors (%lu in 64 KiB blocks, %lu blank, %lu done again), "
        "erase %.1f s, program %.1f s, reads %.1f s; every sector written read back and checked",
        (now_us() - t) / 1e6, (unsigned long)s_ws.sectors, (unsigned long)s_ws.blocks * 16,
        (unsigned long)s_ws.blank, (unsigned long)s_ws.redone, s_ws.t_erase / 1e6, s_ws.t_prog / 1e6,
        s_ws.t_check / 1e6);
}

// Makes the FM-1's flash hold img in [WRITE_MIN, WRITE_END), but in the skip sectors; cur then holds what the
// flash holds.
// guess false: cur is what the FM-1 holds, read in full. guess true: cur is only what this
// chip last wrote or read there (the FM-1 ran a firmware since). The sectors where cur and img
// differ are then written without being read first (each is read back once written), and only
// the others are read, to be sure they match: a wrong guess costs time, never a wrong sector.
// The boot area is read in either case and must match img (never written).
// skip (NULL: none): sectors (index as plan) left as they are, neither read nor written: cur keeps what it holds
// there (the launcher's padding: library_impl.c lan_pad_scan).
static bool flash_sync(uint8_t *cur, const uint8_t *img, bool guess, const uint8_t *skip) {
  static uint8_t plan[NSEC];
  memset(&s_ws, 0, sizeof s_ws);
  int64_t t = now_us();
  if (guess && !flash_read_any(0, WRITE_MIN, cur)) return false;
  if (memcmp(cur, img, WRITE_MIN) != 0) {
    log_t("REFUSED: the image's boot area (0x0-0x3FFF) differs from the FM-1's. Nothing written.");
    return false;
  }
  uint32_t kept = 0;
  for (uint32_t i = 0; i < NSEC; i++) {
    uint32_t s = WRITE_MIN + i * SECTOR_SIZE;
    plan[i] = !(skip && skip[i]) && memcmp(&cur[s], &img[s], SECTOR_SIZE) != 0;
    kept += skip && skip[i] && memcmp(&cur[s], &img[s], SECTOR_SIZE) != 0;
  }
  uint32_t checked = 0;
  if (guess) {
    for (uint32_t i = 0; i < NSEC;) {
      if (plan[i] || (skip && skip[i])) { i++; continue; }
      uint32_t j = i;
      while (j < NSEC && !plan[j] && !(skip && skip[j])) j++;
      uint32_t s = WRITE_MIN + i * SECTOR_SIZE;
      if (!flash_read_any(s, (j - i) * SECTOR_SIZE, &cur[s])) return false;
      for (uint32_t k = i; k < j; k++) {
        uint32_t sk = WRITE_MIN + k * SECTOR_SIZE;
        plan[k] = memcmp(&cur[sk], &img[sk], SECTOR_SIZE) != 0;
      }
      checked += j - i;
      i = j;
    }
  }
  uint32_t n = 0;
  for (uint32_t i = 0; i < NSEC; i++) n += plan[i];
  s_ws.t_check = now_us() - t;
  s_ws.kept = kept;
  log_t("PLAN: %lu sectors to write%s (%lu others read: %.1f s; %lu of padding left as they are)", (unsigned long)n,
        guess ? ", not read first" : "", (unsigned long)checked, s_ws.t_check / 1e6, (unsigned long)kept);
  if (n && !exec_plan(plan, n, img)) return false;
  for (uint32_t i = 0; i < NSEC; i++)    // (cur: what the FM-1 now holds)
    if (!(skip && skip[i])) memcpy(&cur[WRITE_MIN + i * SECTOR_SIZE], &img[WRITE_MIN + i * SECTOR_SIZE], SECTOR_SIZE);
  ws_log(t);
  return true;
}

// Waits up to ms for one console byte, with a helper NOP every second (JieLi's
// loader reset the chip after ~3 s without a command; kept for the ROM). Returns
// the byte or -1.
static int wait_console_key(int ms) {
  int64_t end = now_us() + (int64_t)ms * 1000, last = now_us();
  while (now_us() < end) {
    uint8_t c;
    if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &c, 1, pdMS_TO_TICKS(100)) == 1) return c;
    if (now_us() - last > 1000000) {
      last = now_us();
      helper_call(FH_NOP, 0, 0, NULL);
    }
  }
  return -1;
}

// Compares the current flash (cur) with the image (img) and, after a 'W'
// from the PC, rewrites the sectors that differ. Returns false if a write
// failed (the FM-1 may then not boot until the next attempt; the ROM mode
// is in mask ROM and always comes back).
// ask: wait for the PC's 'W' (bench restore mode, mode D). The library uses flash_sync.
static bool write_phase(const uint8_t *cur, const uint8_t *img, bool ask) {
  if (memcmp(cur, img, WRITE_MIN) != 0) {
    log_t("IMAGE REFUSED: its boot area (0x0-0x3FFF) differs from the FM-1's. Nothing written.");
    return true;
  }
  static uint32_t plan[(WRITE_END - WRITE_MIN) / SECTOR_SIZE];
  uint32_t n = 0;
  for (uint32_t s = WRITE_MIN; s < WRITE_END; s += SECTOR_SIZE) {
    if (memcmp(&cur[s], &img[s], SECTOR_SIZE) != 0) plan[n++] = s;
  }
  bool factory_same = memcmp(&cur[WRITE_END], &img[WRITE_END], FLASH_SIZE - WRITE_END) == 0;
  log_t("PLAN: %lu sectors of 4 KiB to rewrite (area 0x%05X-0x%05X); boot identical; factory %s (never written)",
        (unsigned long)n, WRITE_MIN, WRITE_END - 1, factory_same ? "identical" : "DIFFERENT");
  for (uint32_t i = 0; i < n;) {
    uint32_t j = i;
    while (j + 1 < n && plan[j + 1] == plan[j] + SECTOR_SIZE) j++;
    printf("    %06lX-%06lX (%lu KiB)\n", (unsigned long)plan[i],
           (unsigned long)(plan[j] + SECTOR_SIZE - 1), (unsigned long)((j - i + 1) * 4));
    i = j + 1;
  }
  if (n == 0) {
    log_t("Nothing to write: the FM-1 already holds the image");
    return true;
  }
  if (ask) {
    printf("PLAN_READY\n");
    fflush(stdout);
    int c = wait_console_key(30000);
    if (c != 'W') {
      log_t("No 'W' confirmation from the PC: nothing written");
      return true;
    }
  }

  log_t("WRITING %lu sectors...", (unsigned long)n);
  static uint8_t marks[NSEC];
  for (uint32_t i = 0; i < NSEC; i++) {
    uint32_t s = WRITE_MIN + i * SECTOR_SIZE;
    marks[i] = memcmp(&cur[s], &img[s], SECTOR_SIZE) != 0;
  }
  memset(&s_ws, 0, sizeof s_ws);
  int64_t t = now_us();
  if (!exec_plan(marks, n, img)) {
    log_t("WRITE FAILED. Try again.");
    return false;
  }
  ws_log(t);
  return true;
}

// ---------------------------------------------------------------- 6. SEND
static uint32_t crc32_ieee(const uint8_t *d, uint32_t len) {
  uint32_t c = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < len; i++) {
    c ^= d[i];
    for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1));
  }
  return ~c;
}

// Line format: "D <addr hex6> <64 bytes hex> <sum8 hex2>"
static void send_dump(const uint8_t *d, uint32_t size, uint32_t crc) {
  static const char hx[] = "0123456789ABCDEF";
  char line[8 + LINE_BYTES * 2 + 8];
  printf("DUMP_BEGIN %08lX %08lX\n", (unsigned long)size, (unsigned long)crc);
  fflush(stdout);
  for (uint32_t off = 0; off < size; off += LINE_BYTES) {
    int n = snprintf(line, sizeof line, "D %06lX ", (unsigned long)off);
    uint8_t sum = 0;
    for (int i = 0; i < LINE_BYTES; i++) {
      uint8_t b = d[off + i];
      sum += b;
      line[n++] = hx[b >> 4];
      line[n++] = hx[b & 15];
    }
    line[n++] = ' ';
    line[n++] = hx[sum >> 4];
    line[n++] = hx[sum & 15];
    line[n++] = '\n';
    fwrite(line, 1, n, stdout);
    if ((off / LINE_BYTES) % 32 == 31) {
      fflush(stdout);
      vTaskDelay(1);   // the UART write busy-waits: let the idle task run
    }
  }
  printf("DUMP_END\n");
  fflush(stdout);
}

// Loads the image from the "fwimg" partition (written by esptool). Returns
// NULL if the partition is missing or erased.
static uint8_t *load_image(void) {
  const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "fwimg");
  if (!p || p->size < FLASH_SIZE) {
    log_t("No fwimg partition: read only");
    return NULL;
  }
  uint8_t *img = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
  if (!img || esp_partition_read(p, 0, img, FLASH_SIZE) != ESP_OK) {
    log_t("ERROR: reading the fwimg partition");
    return NULL;
  }
  uint32_t ff = 0;
  for (uint32_t i = 0; i < 64; i++) ff += img[i] == 0xFF;
  if (ff == 64) {
    log_t("fwimg partition empty: read only");
    return NULL;
  }
  log_t("fwimg image loaded: CRC-32 %08lX", (unsigned long)crc32_ieee(img, FLASH_SIZE));
  return img;
}

// The wait before the first ROM command. FM-1-transporter waits FIRST_CBW_DELAY_MS;
// the library tries shorter (library_impl.c: rom_open_begin, back to this one if
// the ROM then never answers).
static int s_cbw_ms = FIRST_CBW_DELAY_MS;
static bool s_inq_failed;      // the last rom_begin: INQUIRY never accepted

// The ROM is open and claimed: INQUIRY, copy screen, flash helper. False on any
// failure; once the helper is in RAM, its RESET then boots the FM-1's firmware (the
// ROM was seen to stay on the copy screen otherwise, 2026-12-07). Before that, the
// ROM is trusted to reboot the FM-1 by itself.
static bool rom_begin(void) {
  log_t("Waiting %d ms before the first command", s_cbw_ms);
  host_wait_ms(s_cbw_ms);
  get_max_lun();
  s_inq_failed = false;
  if (!wait_inquiry()) { log_t("FAILED: INQUIRY never accepted"); s_inq_failed = true; return false; }
  rom_splash();                // the still image first: the helper then takes its RAM
  dlog("Screen shown (ROM wait %d ms)", s_cbw_ms);
  if (!helper_upload() || !helper_info()) {
    helper_failed(!s_helper_up ? "upload" : s_flash_id ? "start" : "start, no ID");
    log_t("FAILED: no flash access");
    run_app();                   // (the helper's RESET when it is in RAM: a core reset, no flash access)
    return false;
  }
  if (!helper_calibrate()) {
    log_t("FAILED: a faster way through the ROM went wrong: nothing written in this session (it stays off): the FM-1 "
          "boots its firmware");
    dlog("Probe failed: FM-1 restarts");
    // The ROM does not restart the FM-1 by itself here (2026-12-07: twice frozen on the copy screen after this): the
    // helper's RESET boots its firmware, untouched in this session.
    run_app();
    return false;
  }
  return true;
}

// Ends a ROM session: the helper's RESET (the FM-1 boots its firmware), then close.
static void rom_end(bool run) {
  fast_session_end();
  if (run) run_app();
  dev_close();
}

static void dump_phase(void) {
  uint8_t *a = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
  uint8_t *b = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
  if (!a || !b) {
    printf("ERROR: no PSRAM\n");
    return;
  }
  uint8_t *img = load_image();
  if (!rom_begin()) return;

  bool ok = read_pass(a, 1);
  if (ok && img) ok = write_phase(a, img, true);
  // Pass 2 reads the flash as it is now (after the write, if any).
  if (ok) ok = read_pass(b, 2);
  if (ok && img) {
    bool same = memcmp(b, img, WRITE_END) == 0;
    log_t("VERIFY 0x0-0x%05X against the image: %s", WRITE_END - 1, same ? "IDENTICAL" : "different");
  }
  if (!ok) log_t("FAILED (the FM-1 restarts by itself in ~3 s)");
  rom_end(ok);
  if (!ok) return;

  // Quiet the USB stack before streaming: a log line would break nothing
  // (the PC checks every line) but keeps the stream clean.
  esp_log_level_set("*", ESP_LOG_WARN);

  uint32_t ca = crc32_ieee(a, FLASH_SIZE), cb = crc32_ieee(b, FLASH_SIZE);
  uint32_t diff = 0;
  for (uint32_t s = 0; s < FLASH_SIZE; s += 4096) diff += memcmp(&a[s], &b[s], 4096) != 0;
  log_t("CRC-32 pass 1 %08lX, pass 2 %08lX: %s", (unsigned long)ca, (unsigned long)cb,
        diff ? "different" : "identical");
  if (diff) log_t("%lu sectors of 4 KiB differ between the two passes%s", (unsigned long)diff,
                  img ? " (expected after a write)" : " (WARNING: unstable read)");

  // The PC gets the flash as it is now (pass 2).
  printf("\nSending the dump to the PC (fm1_dump.py)...\n");
  send_dump(b, FLASH_SIZE, cb);
  printf("Sent. 'R' on the console = send again. Power-cycle the FM-1 if its screen stays black.\n");

  for (;;) {
    uint8_t c;
    if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &c, 1, pdMS_TO_TICKS(100)) == 1 && c == 'R') {
      send_dump(b, FLASH_SIZE, cb);
    }
  }
}

// ---------------------------------------------------------------- PC on the FM-1's USB-C
// In the FM-1, the devkit sits on the SoC's D+/D- in parallel with the USB-C port. When a computer is plugged in,
// its VBUS (5 V, through a divider R1 10k / R2 15k, or any pair with R2 / (R1 + R2) ~ 0.6) shows on PIN_VBUS: the
// devkit then leaves the lines alone (no USB host, no key, no pull-ups) until it is gone, so the computer and the
// FM-1 talk as if the devkit were not there. Its own boot is the exception: the ROM turns on its USB-Serial-JTAG,
// whose D+ pull-up sits on the bus for about 2 s before vbus_passive releases it, long enough for the computer to
// enumerate the devkit (seen as COM14 on the XIAO, 2026-12-03) instead of the FM-1. The release alone is invisible
// to the computer, since the FM-1's own D+ pull-up keeps the line high: vbus_passive then pulls D+ low for SE0_MS
// (a disconnect, and a bus reset for the FM-1), and the computer sees the FM-1 alone attach.
#define PIN_VBUS GPIO_NUM_4     // (XIAO: D3)
#define SE0_MS   50             // D+ held low after the release: > 2.5 us disconnect, > 10 ms bus reset

static void vbus_init(void) {
  gpio_config_t v = {.pin_bit_mask = 1ULL << PIN_VBUS, .mode = GPIO_MODE_INPUT,
                     .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_ENABLE,
                     .intr_type = GPIO_INTR_DISABLE};   // (unwired: read low, no computer)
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

static void last_forget(void);   // (library_impl.c: a computer may install a fresh copy of the last firmware)

// A computer is (or was just) on the USB-C: restart, and the start stays off the lines (vbus_passive).
static void pc_check(void) {
  if (!vbus_present()) return;
  last_forget();
  log_t("A computer is on the FM-1's USB-C: the devkit leaves the USB lines (restart)");
  fflush(stdout);
  vTaskDelay(pdMS_TO_TICKS(50));
  esp_restart();
}

// At start: while a computer is there, every pin on the bus stays an input without pulls.
static void vbus_passive(void) {
  if (!vbus_present()) return;
  last_forget();
  release_usb_serial_jtag_pads();
  // Disconnect seen by the computer (see SE0_MS). D- is already low (the computer's 15k pull-down, and the FM-1
  // pulls up D+ only). Weakest drive: the 1.5k pull-up needs ~2.2 mA, and a SOF from the computer before its hub
  // notices the disconnect only meets a weak driver.
  gpio_config_t se0 = {.pin_bit_mask = 1ULL << PIN_DP, .mode = GPIO_MODE_OUTPUT,
                       .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
                       .intr_type = GPIO_INTR_DISABLE};
  gpio_set_level(PIN_DP, 0);
  gpio_config(&se0);
  gpio_set_drive_capability(PIN_DP, GPIO_DRIVE_CAP_0);
  gpio_set_level(PIN_DP, 0);
  vTaskDelay(pdMS_TO_TICKS(SE0_MS));
  gpio_config_t io = {.pin_bit_mask = (1ULL << PIN_DP) | (1ULL << PIN_DM) | (1ULL << PIN_PU_DP) | (1ULL << PIN_PU_DM),
                      .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_DISABLE,
                      .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE};
  gpio_config(&io);
  printf("A computer is on the FM-1's USB-C: the devkit stays off the USB lines until it is unplugged.\n");
  fflush(stdout);
  int64_t gone_since = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(100));
    if (vbus_present()) { gone_since = 0; continue; }
    if (!gone_since) gone_since = esp_timer_get_time();
    if (esp_timer_get_time() - gone_since > 1000000) break;      // 1 s without VBUS
  }
  printf("Computer unplugged: restarting.\n");
  fflush(stdout);
  esp_restart();
}

// The library mode and the launcher capture (USB-MIDI host, slots).
#include "library_impl.c"

// ---------------------------------------------------------------- mode T
// How late after the FM-1's power-on does its ROM still take the key? The final
// MCU is powered with the FM-1 (same switch), so it can only start the key once
// it has booted. The devkit (powered by its COM port) sees the power-on as the
// lines going high (switched off, the FM-1 holds them low), waits a set delay,
// then sends the key for 3 s.
static bool key_try(int ms) {
  pullups_on();
  gpio_set_level(PIN_DP, 1);
  gpio_set_level(PIN_DM, 1);
  int64_t end = now_us() + (int64_t)ms * 1000;
  bool alive = false;
  uint32_t n = 0;
  while (now_us() < end) {
    taskENTER_CRITICAL(&s_mux);
    send_key_packet();
    taskEXIT_CRITICAL(&s_mux);
    int r = check_ack(alive);
    if (r == 1) {                                  // real only if the ROM pulls D+ up within 20 ms
      gpio_set_level(PIN_DP, 1);
      gpio_set_level(PIN_DM, 1);
      pullups_off_sense();
      int64_t ts = now_us();
      while (!gpio_get_level(PIN_PU_DP) && now_us() - ts < 20000) { }
      if (gpio_get_level(PIN_PU_DP)) return true;
      pullups_on();
      alive = false;
      continue;
    }
    alive = (r == 0);
    if (++n % 64 == 0) vTaskDelay(1);
  }
  return false;
}

static void timing_test(void) {
  static const int delays_ms[] = {50, 150, 250, 400, 600, 900, 1300};
  const unsigned nd = sizeof delays_ms / sizeof delays_ms[0];
  bool ok[sizeof delays_ms / sizeof delays_ms[0]];
  printf("Timing test: how late after the FM-1's power-on its ROM still takes the key.\n");
  for (unsigned i = 0; i < nd; i++) {
    pullups_on();
    gpio_set_level(PIN_DP, 1);
    gpio_set_level(PIN_DM, 1);
    printf("\n[%u/%u] Switch the FM-1 OFF.\n", i + 1, nd);
    fflush(stdout);
    int64_t low_since = 0, asked = now_us();
    for (;;) {                                     // off: both lines low for 300 ms
      bool low = !gpio_get_level(PIN_DP) && !gpio_get_level(PIN_DM);
      if (!low) low_since = 0;
      else if (!low_since) low_since = now_us();
      else if (now_us() - low_since > 300000) break;
      if (asked && now_us() - asked > 20000000) {
        printf("    (the lines stay high: is the FM-1 really off?)\n");
        fflush(stdout);
        asked = 0;
      }
      vTaskDelay(1);
    }
    printf("    Off. Switch it ON (the key starts %d ms after power-on).\n", delays_ms[i]);
    fflush(stdout);
    uint32_t spin = 0;
    while (!gpio_get_level(PIN_DP) && !gpio_get_level(PIN_DM)) {
      if (++spin % 2000 == 0) vTaskDelay(1);
      else esp_rom_delay_us(10);
    }
    int64_t t_on = now_us();
    while (now_us() - t_on < (int64_t)delays_ms[i] * 1000) { }
    ok[i] = key_try(3000);
    gpio_set_level(PIN_DP, 1);
    gpio_set_level(PIN_DM, 1);
    pullups_off_sense();
    printf("    key from %d ms after power-on: %s\n", delays_ms[i],
           ok[i] ? "ACK, the ROM took it" : "no ACK");
  }
  printf("\nSummary (delay after power-on -> ROM key):\n");
  for (unsigned i = 0; i < nd; i++) printf("  %5d ms  %s\n", delays_ms[i], ok[i] ? "ACK" : "no ACK");
  printf("Switch the FM-1 off and on to leave the ROM.\n");
}

// ---------------------------------------------------------------- main
void app_main(void) {
  // UART driver on the console: reliable reads of the PC's mode, 'W' and 'R'.
  ESP_ERROR_CHECK(uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 1024, 0, 0, NULL, 0));
  uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);

  printf("\nFM-1 flash tool (ESP32-S3)\n");
  // First, before anything slow: the power-on count and an armed fallback. The
  // final MCU starts with the FM-1, and the ROM only takes the key for a short
  // while after power-on (mode T measures how long).
  bool key_now = boot_early();
  uint8_t mode = 'B', c;
  bool typed = false;          // a mode typed on the console: a bench session
  if (key_now) {
    mode = 'K';
    printf("Fallback armed: library through the ROM key\n");
  } else if (s_store_back) {
    printf("Back from the store program: library\n");   // (no prompt: the launcher waits for its chip)
  } else {
    printf("Board %s. Wiring: GPIO20=D+  GPIO19=D-  GND=GND  GPIO%d-2k2-D+  GPIO%d-2k2-D-  GPIO%d=VBUS divider\n",
           BOARD_NAME, (int)PIN_PU_DP, (int)PIN_PU_DM, (int)PIN_VBUS);
    printf("MODE? B=library (default), K=library through the ROM key, L=capture the launcher, D=dump/restore,"
           " T=key timing test, S=start the store program\n");
    fflush(stdout);
    if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &c, 1, pdMS_TO_TICKS(1500)) == 1 &&
        (c == 'B' || c == 'K' || c == 'L' || c == 'D' || c == 'T' || c == 'S')) {
      mode = c;
      typed = true;
    }
  }
  // Deep sleep once idle: the final chip, started by the FM-1's switch, with
  // nobody at its console. A bench session stays awake for the next power-on.
  s_sleep_ok = IDLE_SLEEP && !typed;
  printf("Idle sleep: %s\n", s_sleep_ok ? "on (after the gesture window, until the next power-on)"
                                        : (typed ? "off (mode typed on the console)" : "off (IDLE_SLEEP 0)"));
  // Mode S (bench): the store program at once, as the launcher's STORE does (storeprog_impl.c). With no launcher on
  // USB it hands the chip back within 20 s.
  if (mode == 'S') {
    uint8_t *z = heap_caps_malloc(FLASH_SIZE, MALLOC_CAP_SPIRAM);
    printf("Store: %s\n\n== END ==\n", z ? store_start(z) : "no PSRAM");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  // Mode K reads the library once the ROM is open: the key comes first.
  if ((mode == 'B' || mode == 'L') && !lib_init(mode)) {
    printf("\n== END ==\n");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  printf("Mode %c: %s\n", mode,
         mode == 'D' ? "dump / restore (writes only after a 'W' from the PC)" :
         mode == 'L' ? "launcher capture (the FM-1 must run the launcher)" :
         mode == 'K' ? "library through the ROM key at the FM-1's power-on" :
         mode == 'T' ? "key timing test" :
                       "library: normal start, gesture at power-on");

  vbus_init();
  if (mode == 'B' || mode == 'K') vbus_passive();   // (never returns while a computer is on the USB-C)
  setup_pins();
  s_t0 = now_us();

  if (mode == 'B') {
    library_watch();          // never returns
  }
  if (mode == 'T') {
    timing_test();
    printf("\n== END ==\n");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
  }
  // Mode K gives up after KEY_WAIT_MS (the FM-1 kept its firmware: the key's
  // packets must not go on for ever on a running firmware's USB lines).
  // At a power-on the FM-1 started with the chip: its ROM takes the key within
  // about a second or not at all, so the key stops after KEY_POWERON_MS and the
  // gesture window is not lost for long. After a restart (arm_key_and_restart),
  // the key waits for the FM-1 to be switched off and on.
  int64_t deadline = mode != 'K' ? INT64_MAX
                   : now_us() + (int64_t)(s_power_on ? KEY_POWERON_MS : KEY_WAIT_MS) * 1000;
  bool acked;
  if (mode == 'K') s_boots[0].t_key = (uint16_t)rtc_ms();
  do {
    acked = key_phase(deadline);
    if (acked && mode == 'K') s_boots[0].t_ack = (uint16_t)rtc_ms();   // (cheap: the ROM waits for no one)
  } while (acked && !pulse_phase());
  if (mode == 'K') {
    key_disarm();                  // used or given up: the next power-on is a normal one
    s_boots[0].key = acked ? 1 : 2;
    if (!acked) s_boots[0].t_ack = 0;
    boots_save();                  // (after the pulses: they must follow the ACK within ms)
    if (acked) dlog("ROM key: ACK");
    else dlog("ROM key: no ACK in %d s", (s_power_on ? KEY_POWERON_MS : KEY_WAIT_MS) / 1000);
  }
  if (!acked) {
    printf("\nNo ROM key ACK within %d s: back to the normal start.\n",
           (s_power_on ? KEY_POWERON_MS : KEY_WAIT_MS) / 1000);
    fflush(stdout);
    dlog_save();
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
  }
  if (host_phase()) {
    if (mode == 'D') dump_phase();
    else if (mode == 'L') capture_launcher();
    else if (!lib_init(mode)) rom_end(true);
    else {
      library_key();
      library_watch();        // then the real behaviour
    }
  }

  printf("\nDone. Switch the FM-1 off, then press RST on the devkit to start over.\n== END ==\n");
  for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}
