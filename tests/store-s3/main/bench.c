// Mode N (wifi-store branch): the network path on the bench, with no FM-1. Asks
// for a network on the console, lists the networks in range, fetches the store's
// catalogue and one firmware package, and prints their sizes and SHA-256.
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "net.h"

#define CATALOG_URL "https://raw.githubusercontent.com/cclaustre/fm1-switcher-catalog/catalog/catalog.json"
#define TEST_URL    "https://github.com/hugelton/Felucca/releases/download/v1.8.4/felucca-1.8.4.fwsc"
#define BUF_CAP     (2u * 1024 * 1024)

void net_bench(void);

static void read_line(const char *prompt, char *out, int max, bool hide) {
  int n = 0;
  uint8_t c;
  printf("%s", prompt);
  fflush(stdout);
  for (;;) {
    if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &c, 1, portMAX_DELAY) != 1)
      continue;
    if (c == '\r' || c == '\n') {
      if (!n && c == '\n')                    // (the '\n' after a '\r')
        continue;
      break;
    }
    if ((c == 8 || c == 127) && n) {
      n--;
      printf("\b \b");
    } else if (c >= 32 && c < 127 && n < max) {
      out[n++] = (char)c;
      putchar(hide ? '*' : c);
    }
    fflush(stdout);
  }
  out[n] = 0;
  printf("\n");
}

static bool progress(void *ctx, uint32_t got, uint32_t total) {
  uint32_t *last = ctx;
  if (got - *last >= 64 * 1024 || (total && got == total)) {
    printf("  %lu / %lu\n", (unsigned long)got, (unsigned long)total);
    *last = got;
  }
  return true;
}

static void get_and_hash(const char *what, const char *url, uint8_t *buf) {
  uint32_t len = 0, last = 0;
  int64_t t = esp_timer_get_time();
  int e = net_get(url, buf, BUF_CAP, &len, progress, &last);
  unsigned ms = (unsigned)((esp_timer_get_time() - t) / 1000);
  if (e != NET_OK) {
    printf("%s: %s\n", what, net_text(e));
    return;
  }
  uint8_t h[32];
  size_t hl = 0;
  psa_status_t ps = psa_hash_compute(PSA_ALG_SHA_256, buf, len, h, sizeof h, &hl);
  printf("%s: %lu B in %u ms (%u KB/s), SHA-256 ", what, (unsigned long)len, ms, (unsigned)(len / (ms ? ms : 1)) * 1000u / 1024u);
  if (ps == PSA_SUCCESS)
    for (int i = 0; i < 32; i++) printf("%02x", h[i]);
  else
    printf("error %d", (int)ps);
  printf("\n");
}

void net_bench(void) {
  esp_err_t e = nvs_flash_init();
  if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    printf("NVS not usable (%s): stopping, nothing erased\n", esp_err_to_name(e));
    return;
  }
  psa_crypto_init();
  uint8_t *buf = heap_caps_malloc(BUF_CAP, MALLOC_CAP_SPIRAM);
  if (!buf) {
    printf("No PSRAM buffer\n");
    return;
  }
  printf("Internal heap free: %u B, PSRAM free: %u B\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  int64_t t = esp_timer_get_time();
  int r = net_start();
  if (r != NET_OK) {
    printf("WiFi: %s\n", net_text(r));
    return;
  }
  printf("Radio on in %u ms\n", (unsigned)((esp_timer_get_time() - t) / 1000));
  net_ap_t aps[NET_SCAN_MAX];
  t = esp_timer_get_time();
  int n = net_scan(aps, NET_SCAN_MAX);
  printf("Scan: %d networks in %u ms\n", n, (unsigned)((esp_timer_get_time() - t) / 1000));
  for (int i = 0; i < n; i++) printf("  %4d dBm  %s%s\n", aps[i].rssi, aps[i].ssid, aps[i].open ? "  (open)" : "");
  char ssid[NET_SSID_MAX + 1], pass[NET_PASS_MAX + 1];
  read_line("SSID: ", ssid, NET_SSID_MAX, false);
  read_line("Password: ", pass, NET_PASS_MAX, true);
  t = esp_timer_get_time();
  r = net_connect(ssid, pass, 20000);
  memset(pass, 0, sizeof pass);
  if (r != NET_OK) {
    printf("Connect: %s\n", net_text(r));
    net_stop();
    return;
  }
  printf("Connected in %u ms. Internal heap free: %u B\n", (unsigned)((esp_timer_get_time() - t) / 1000),
         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  get_and_hash("Catalogue", CATALOG_URL, buf);
  get_and_hash("Felucca 1.8.4", TEST_URL, buf);
  printf("Internal heap free: %u B (lowest %u B)\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
         (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
  net_stop();
  printf("Radio off\n");
  heap_caps_free(buf);
}
