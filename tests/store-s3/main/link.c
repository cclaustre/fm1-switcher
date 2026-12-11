// The store program's link to the launcher (link.h). Adapted from the main firmware's own USB host and USB-MIDI
// code (../../usbkey-s3/main: main.c host_start, dev_open, xfer_sync; library_impl.c midi_claim, midi_in_cb,
// midi_send), without the parts for the FM-1's ROM.
#include "link.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "usb/usb_host.h"

#define QN 16                    // frames waiting
#define XFER_MS 1000             // a frame out: the device takes it within this, or it is dropped

static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;
static volatile int s_new_addr = -1;
static volatile bool s_gone;
static int s_itf = -1;
static uint8_t s_ep_in, s_ep_out;
static usb_transfer_t *s_tin, *s_tout;
static volatile bool s_in_active, s_out_done;

static uint8_t s_q[QN][LINK_FRAME_MAX];
static uint8_t s_qlen[QN];
static uint8_t s_qhead, s_qtail;
static uint8_t s_fr[LINK_FRAME_MAX];
static int s_frn = -1;           // -1: outside a SysEx

static int64_t now_us(void) { return esp_timer_get_time(); }

static void client_event_cb(const usb_host_client_event_msg_t *msg, void *arg) {
  (void)arg;
  if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) s_new_addr = msg->new_dev.address;
  else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) s_gone = true;
}

static void host_lib_task(void *arg) {
  (void)arg;
  for (;;) {
    uint32_t flags = 0;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
  }
}

bool link_start(void) {
  usb_host_config_t hc = {.skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1};
  if (usb_host_install(&hc) != ESP_OK) return false;
  xTaskCreatePinnedToCore(host_lib_task, "usbh_lib", 4096, NULL, 5, NULL, 0);
  usb_host_client_config_t cc = {
    .is_synchronous = false,
    .max_num_event_msg = 5,
    .async = {.client_event_callback = client_event_cb, .callback_arg = NULL},
  };
  return usb_host_client_register(&cc, &s_client) == ESP_OK &&
         usb_host_transfer_alloc(64, 0, &s_tin) == ESP_OK && usb_host_transfer_alloc(64, 0, &s_tout) == ESP_OK;
}

static void sx_byte(uint8_t b) {
  if (b == 0xF0) s_frn = 0;
  if (s_frn < 0) return;
  if (s_frn < LINK_FRAME_MAX) s_fr[s_frn++] = b;
  else s_frn = LINK_FRAME_MAX + 1;            // (too long: dropped at its end)
  if (b == 0xF7) {
    uint8_t next = (uint8_t)((s_qhead + 1) % QN);
    if (next != s_qtail && s_frn <= LINK_FRAME_MAX) {
      memcpy(s_q[s_qhead], s_fr, s_frn);
      s_qlen[s_qhead] = (uint8_t)s_frn;
      s_qhead = next;
    }
    s_frn = -1;
  }
}

static void in_cb(usb_transfer_t *t) {
  s_in_active = false;
  if (t->status != USB_TRANSFER_STATUS_COMPLETED) return;
  for (int i = 0; i + 3 < t->actual_num_bytes; i += 4) {
    const uint8_t *p = &t->data_buffer[i];
    int cin = p[0] & 0x0F, n = cin == 0x4 || cin == 0x7 ? 3 : cin == 0x6 ? 2 : cin == 0x5 ? 1 : 0;
    for (int k = 0; k < n; k++) sx_byte(p[1 + k]);
  }
  if (!s_gone) {
    t->num_bytes = 64;
    if (usb_host_transfer_submit(t) == ESP_OK) s_in_active = true;
  }
}

static void out_cb(usb_transfer_t *t) {
  (void)t;
  s_out_done = true;
}

// A USB string descriptor as printable ASCII.
static void str_ascii(const usb_str_desc_t *d, char *out, int max) {
  int k = 0;
  if (d)
    for (int i = 0; i < (d->bLength - 2) / 2 && k < max - 1; i++)
      if (d->wData[i] >= 0x20 && d->wData[i] < 0x7F) out[k++] = (char)d->wData[i];
  out[k] = 0;
}

void link_close(void) {
  if (!s_dev) return;
  if (s_itf >= 0) {
    if (s_in_active && !s_gone) {
      usb_host_endpoint_halt(s_dev, s_ep_in);
      usb_host_endpoint_flush(s_dev, s_ep_in);
    }
    int64_t end = now_us() + 500000;
    while (s_in_active && now_us() < end) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
    usb_host_interface_release(s_client, s_dev, (uint8_t)s_itf);
    s_itf = -1;
  }
  usb_host_device_close(s_client, s_dev);
  s_dev = NULL;
}

bool link_open(int ms, char *product, int max) {
  product[0] = 0;
  int64_t end = now_us() + (int64_t)ms * 1000;
  while (s_new_addr < 0 && now_us() < end) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(20));
  if (s_new_addr < 0) return false;
  uint8_t addr = (uint8_t)s_new_addr;
  s_new_addr = -1;
  s_gone = false;
  if (usb_host_device_open(s_client, addr, &s_dev) != ESP_OK) {
    s_dev = NULL;
    return false;
  }
  usb_device_info_t info = {0};
  usb_host_device_info(s_dev, &info);
  str_ascii(info.str_desc_product, product, max);
  // the USB-MIDI streaming interface (class 1, subclass 3) and its bulk pair
  const usb_config_desc_t *cfg = NULL;
  int itf = -1, alt = 0;
  s_ep_in = s_ep_out = 0;
  if (usb_host_get_active_config_descriptor(s_dev, &cfg) == ESP_OK && cfg) {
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
        if (p[off + 2] & 0x80) { if (!s_ep_in) s_ep_in = p[off + 2]; }
        else if (!s_ep_out) s_ep_out = p[off + 2];
      }
      off += len;
    }
  }
  if (itf < 0 || !s_ep_in || !s_ep_out || usb_host_interface_claim(s_client, s_dev, itf, alt) != ESP_OK) {
    link_close();
    return false;
  }
  s_itf = itf;
  s_qhead = s_qtail = 0;
  s_frn = -1;
  s_tin->device_handle = s_dev;
  s_tin->bEndpointAddress = s_ep_in;
  s_tin->callback = in_cb;
  s_tin->num_bytes = 64;
  s_tin->timeout_ms = 0;
  if (usb_host_transfer_submit(s_tin) != ESP_OK) {
    link_close();
    return false;
  }
  s_in_active = true;
  return true;
}

int link_poll(uint8_t *f, int ms) {
  usb_host_client_handle_events(s_client, pdMS_TO_TICKS(ms));
  while (s_qtail != s_qhead) {
    int n = s_qlen[s_qtail];
    memcpy(f, s_q[s_qtail], n);
    s_qtail = (uint8_t)((s_qtail + 1) % QN);
    if (n >= 6 && f[n - 1] == 0xF7 && f[1] == 0x7D && f[2] == 0x46 && f[3] == 0x4C) return n;
  }
  return s_gone ? -1 : 0;
}

// One OUT transfer of len bytes, waited for (the events run meanwhile, IN reads included).
static bool out_sync(int len) {
  s_tout->device_handle = s_dev;
  s_tout->bEndpointAddress = s_ep_out;
  s_tout->callback = out_cb;
  s_tout->num_bytes = len;
  s_tout->timeout_ms = XFER_MS;
  s_out_done = false;
  if (usb_host_transfer_submit(s_tout) != ESP_OK) return false;
  int64_t end = now_us() + (int64_t)XFER_MS * 1000;
  while (!s_out_done) {
    usb_host_client_handle_events(s_client, pdMS_TO_TICKS(1));
    if (!s_out_done && now_us() > end) {
      usb_host_endpoint_halt(s_dev, s_ep_out);
      usb_host_endpoint_flush(s_dev, s_ep_out);
      int64_t d2 = now_us() + 200000;
      while (!s_out_done && now_us() < d2) usb_host_client_handle_events(s_client, pdMS_TO_TICKS(5));
      usb_host_endpoint_clear(s_dev, s_ep_out);
      return false;
    }
  }
  if (s_tout->status != USB_TRANSFER_STATUS_COMPLETED) {
    if (s_tout->status != USB_TRANSFER_STATUS_NO_DEVICE) {   // (a failed transfer leaves the endpoint halted)
      usb_host_endpoint_halt(s_dev, s_ep_out);
      usb_host_endpoint_flush(s_dev, s_ep_out);
      usb_host_endpoint_clear(s_dev, s_ep_out);
    }
    return false;
  }
  return true;
}

// The frame as USB-MIDI SysEx packets (CIN 4: 3 bytes going on; 5 / 6 / 7: the last 1 / 2 / 3), in as many
// 64-byte transfers as it takes.
bool link_send(const uint8_t *f, int n) {
  if (!s_dev || s_gone) return false;
  uint8_t *o = s_tout->data_buffer;
  int i = 0;
  while (i < n) {
    int k = 0;
    while (i < n && k + 4 <= 64) {
      int rem = n - i, take = rem > 3 ? 3 : rem;
      o[k] = rem > 3 ? 0x04 : rem == 1 ? 0x05 : rem == 2 ? 0x06 : 0x07;
      for (int j = 0; j < 3; j++) o[k + 1 + j] = j < take ? f[i + j] : 0;
      k += 4;
      i += take;
    }
    if (!out_sync(k)) return false;
  }
  return true;
}
