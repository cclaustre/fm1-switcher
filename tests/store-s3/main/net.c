// WiFi station and HTTPS downloads for the store (net.h).
#include "net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_event.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_chip_info.h"

#define BIT_UP     BIT0
#define BIT_FAIL   BIT1

static const char *TAG = "net";
static EventGroupHandle_t s_ev;
static esp_netif_t *s_netif;
static bool s_started, s_loop, s_netif_init;
static int s_fail;            // the last disconnect, as NET_E_...

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  (void)arg;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    const wifi_event_sta_disconnected_t *d = data;
    switch (d->reason) {
      case WIFI_REASON_AUTH_FAIL:
      case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
      case WIFI_REASON_HANDSHAKE_TIMEOUT:
      case WIFI_REASON_MIC_FAILURE:
        s_fail = NET_E_AUTH;
        break;
      case WIFI_REASON_NO_AP_FOUND:
        s_fail = NET_E_NOAP;
        break;
      default:
        s_fail = NET_E_WIFI;
    }
    xEventGroupClearBits(s_ev, BIT_UP);
    xEventGroupSetBits(s_ev, BIT_FAIL);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    xEventGroupSetBits(s_ev, BIT_UP);
  }
}

int net_start(void) {
  if (s_started)
    return NET_OK;
  esp_chip_info_t ci;
  esp_chip_info(&ci);
  if (!(ci.features & CHIP_FEATURE_WIFI_BGN))   // (every ESP32-S3 has it: a guard for another chip)
    return NET_E_NORADIO;
  if (!s_ev && !(s_ev = xEventGroupCreate()))
    return NET_E_MEM;
  if (!s_netif_init) {
    if (esp_netif_init() != ESP_OK)
      return NET_E_WIFI;
    s_netif_init = true;
  }
  if (!s_loop) {
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE)
      return NET_E_WIFI;
    s_loop = true;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
  }
  if (!s_netif)
    s_netif = esp_netif_create_default_wifi_sta();
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  if (esp_wifi_init(&cfg) != ESP_OK)
    return NET_E_WIFI;
  esp_wifi_set_storage(WIFI_STORAGE_RAM);     // the chip keeps the network in its own NVS keys
  if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
    esp_wifi_deinit();
    return NET_E_WIFI;
  }
  xEventGroupClearBits(s_ev, BIT_UP | BIT_FAIL);
  s_started = true;
  return NET_OK;
}

int net_scan(net_ap_t *aps, int max) {
  if (!s_started)
    return NET_E_WIFI;
  // Passive: the chip only listens for the networks' beacons (most send one every ~100 ms), it sends no probe.
  // So nothing goes out before a network is heard: with no antenna on, none usually is (Espressif advises
  // against transmitting without one). 13 channels x 240 ms: ~3 s.
  wifi_scan_config_t sc = {.show_hidden = false, .scan_type = WIFI_SCAN_TYPE_PASSIVE, .scan_time.passive = 240};
  if (esp_wifi_scan_start(&sc, true) != ESP_OK)
    return NET_E_WIFI;
  uint16_t n = NET_SCAN_MAX;
  wifi_ap_record_t rec[NET_SCAN_MAX];
  if (esp_wifi_scan_get_ap_records(&n, rec) != ESP_OK)
    return NET_E_WIFI;
  int k = 0;
  for (int i = 0; i < n && k < max; i++) {     // (sorted by signal, strongest first)
    if (!rec[i].ssid[0])
      continue;
    bool dup = false;
    for (int j = 0; j < k; j++)
      dup |= !strcmp(aps[j].ssid, (const char *)rec[i].ssid);
    if (dup)                                  // (a network seen through several access points)
      continue;
    snprintf(aps[k].ssid, sizeof aps[k].ssid, "%s", (const char *)rec[i].ssid);
    aps[k].rssi = rec[i].rssi;
    aps[k].open = rec[i].authmode == WIFI_AUTH_OPEN;
    k++;
  }
  return k;
}

int net_connect(const char *ssid, const char *pass, int timeout_ms) {
  if (!s_started)
    return NET_E_WIFI;
  wifi_config_t wc = {0};
  snprintf((char *)wc.sta.ssid, sizeof wc.sta.ssid, "%s", ssid);
  snprintf((char *)wc.sta.password, sizeof wc.sta.password, "%s", pass ? pass : "");
  wc.sta.threshold.authmode = pass && pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
  wc.sta.pmf_cfg.capable = true;
  esp_wifi_disconnect();
  xEventGroupClearBits(s_ev, BIT_UP | BIT_FAIL);
  s_fail = NET_E_TIMEOUT;
  if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK || esp_wifi_connect() != ESP_OK)
    return NET_E_WIFI;
  EventBits_t b = xEventGroupWaitBits(s_ev, BIT_UP | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
  if (b & BIT_UP)
    return NET_OK;
  esp_wifi_disconnect();
  return (b & BIT_FAIL) ? s_fail : NET_E_TIMEOUT;
}

bool net_up(void) { return s_started && (xEventGroupGetBits(s_ev) & BIT_UP); }

void net_stop(void) {
  if (!s_started)
    return;
  esp_wifi_disconnect();
  esp_wifi_stop();
  esp_wifi_deinit();                          // (its buffers go back to the heap)
  xEventGroupClearBits(s_ev, BIT_UP | BIT_FAIL);
  s_started = false;
}

// ---------------------------------------------------------------- downloads
// A small HTTP/1.1 GET over esp-tls (esp_http_client and its parser cost ~23 KB of
// flash): one request per connection, redirects followed (a GitHub release asset
// is served from another host), a body with Content-Length, chunked, or up to close.
#define HDR_MAX  8192         // GitHub's redirect headers are about 3 KB (a signed URL)
#define URL_MAX  2048
#define REDIRECTS 5

typedef struct {
  esp_tls_t *tls;
  uint8_t *in;                // what was read past the headers
  int in_len, in_pos;
} conn_t;

static int rd(conn_t *c, uint8_t *p, int n) {
  if (c->in_pos < c->in_len) {
    int k = c->in_len - c->in_pos < n ? c->in_len - c->in_pos : n;
    memcpy(p, c->in + c->in_pos, k);
    c->in_pos += k;
    return k;
  }
  for (;;) {
    int r = esp_tls_conn_read(c->tls, p, n);
    if (r == ESP_TLS_ERR_SSL_WANT_READ || r == ESP_TLS_ERR_SSL_WANT_WRITE) continue;
    return r;                 // > 0: bytes, 0: closed, < 0: error
  }
}

// One byte line of a chunked body ("1a2f\r\n"), as a number; -1 on error.
static long chunk_len(conn_t *c) {
  char l[24];
  int n = 0;
  for (;;) {
    uint8_t ch;
    if (rd(c, &ch, 1) != 1) return -1;
    if (ch == '\n') break;
    if (n < (int)sizeof l - 1) l[n++] = (char)ch;
  }
  l[n] = 0;
  if (!n || (n == 1 && l[0] == '\r')) return -2;   // the CRLF after a chunk's data
  return strtol(l, NULL, 16);
}

// The value of header name in hdr (NUL-terminated), copied into out; false if absent.
static bool header(const char *hdr, const char *name, char *out, size_t max) {
  size_t nl = strlen(name);
  for (const char *p = strchr(hdr, '\n'); p; p = strchr(p, '\n')) {
    p++;
    if (!strncasecmp(p, name, nl) && p[nl] == ':') {
      p += nl + 1;
      while (*p == ' ' || *p == '\t') p++;
      size_t k = 0;
      while (p[k] && p[k] != '\r' && p[k] != '\n') k++;
      if (k >= max) return false;
      memcpy(out, p, k);
      out[k] = 0;
      return true;
    }
  }
  return false;
}

typedef struct {
  uint8_t *buf;
  uint32_t cap, len, total;
  net_progress_t cb;
  void *ctx;
} dl_t;

static int put(dl_t *d, const uint8_t *p, uint32_t n) {
  if (d->len + n > d->cap) return NET_E_FULL;
  memcpy(d->buf + d->len, p, n);
  d->len += n;
  if (d->cb && !d->cb(d->ctx, d->len, d->total)) return NET_E_TIMEOUT;
  return NET_OK;
}

// One request; *code: the HTTP status; for a redirect, url gets the new address.
static int get_once(char *url, char *hdr, dl_t *d, int *code) {
  *code = 0;
  if (strncmp(url, "https://", 8)) return NET_E_HTTP;
  const char *host = url + 8, *path = strchr(host, '/');
  int hl = path ? (int)(path - host) : (int)strlen(host);
  if (!path) path = "/";
  esp_tls_cfg_t cfg = {.crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 15000};
  esp_tls_t *tls = esp_tls_init();
  if (!tls) return NET_E_MEM;
  conn_t c = {.tls = tls};
  int ret = NET_E_HTTP;
  if (esp_tls_conn_new_sync(host, hl, 443, &cfg, tls) != 1) {
    ESP_LOGW(TAG, "TLS to %.*s failed", hl, host);
    goto out;
  }
  int n = snprintf(hdr, HDR_MAX, "GET %s HTTP/1.1\r\nHost: %.*s\r\nUser-Agent: fm1-switcher\r\n"
                   "Accept-Encoding: identity\r\nConnection: close\r\n\r\n", path, hl, host);
  if (n >= HDR_MAX) goto out;
  for (int o = 0; o < n;) {
    int w = esp_tls_conn_write(tls, hdr + o, n - o);
    if (w == ESP_TLS_ERR_SSL_WANT_READ || w == ESP_TLS_ERR_SSL_WANT_WRITE) continue;
    if (w <= 0) goto out;
    o += w;
  }
  // the headers, up to the blank line; what follows them stays in hdr for the body
  int got = 0;
  char *end = NULL;
  while (!end) {
    if (got >= HDR_MAX - 1) goto out;
    int r = rd(&c, (uint8_t *)hdr + got, HDR_MAX - 1 - got);
    if (r <= 0) goto out;
    got += r;
    hdr[got] = 0;
    end = strstr(hdr, "\r\n\r\n");
  }
  *end = 0;
  c.in = (uint8_t *)end + 4;
  c.in_len = got - (int)((char *)c.in - hdr);
  if (strncmp(hdr, "HTTP/1.", 7) || hdr[8] != ' ') goto out;      // "HTTP/1.1 200 OK"
  *code = atoi(hdr + 9);
  char v[32];
  if (*code >= 300 && *code < 400) {
    char *loc = malloc(URL_MAX);
    if (!loc) { ret = NET_E_MEM; goto out; }
    if (header(hdr, "Location", loc, URL_MAX)) {
      if (loc[0] == '/') snprintf(url + 8 + hl, URL_MAX - 8 - hl, "%s", loc);   // same host
      else snprintf(url, URL_MAX, "%s", loc);
      ret = NET_OK;
    }
    free(loc);
    goto out;
  }
  if (*code != 200) goto out;
  bool chunked = header(hdr, "Transfer-Encoding", v, sizeof v) && strstr(v, "chunked");
  long cl = header(hdr, "Content-Length", v, sizeof v) ? strtol(v, NULL, 10) : -1;
  d->total = cl > 0 ? (uint32_t)cl : 0;
  if (cl > (long)d->cap) { ret = NET_E_FULL; goto out; }
  uint8_t *tmp = (uint8_t *)hdr;              // (the headers are no longer needed)
  if (chunked) {
    for (;;) {
      long k = chunk_len(&c);
      if (k == -2) continue;
      if (k < 0) goto out;
      if (k == 0) break;
      while (k > 0) {
        int r = rd(&c, tmp, k < HDR_MAX ? (int)k : HDR_MAX);
        if (r <= 0) goto out;
        if ((ret = put(d, tmp, (uint32_t)r)) != NET_OK) goto out;
        ret = NET_E_HTTP;
        k -= r;
      }
    }
  } else {
    for (;;) {
      if (cl >= 0 && d->len >= (uint32_t)cl) break;
      int r = rd(&c, tmp, HDR_MAX);
      if (r == 0 && cl < 0) break;            // (no length: the body ends with the connection)
      if (r <= 0) goto out;
      if ((ret = put(d, tmp, (uint32_t)r)) != NET_OK) goto out;
      ret = NET_E_HTTP;
    }
  }
  ret = NET_OK;
out:
  esp_tls_conn_destroy(tls);
  return ret;
}

int net_get(const char *url, uint8_t *buf, uint32_t cap, uint32_t *len, net_progress_t cb, void *ctx) {
  *len = 0;
  if (!net_up()) return NET_E_WIFI;
  char *u = malloc(URL_MAX), *hdr = malloc(HDR_MAX);
  int e = NET_E_MEM;
  if (!u || !hdr) goto done;
  snprintf(u, URL_MAX, "%s", url);
  for (int i = 0; i <= REDIRECTS; i++) {
    dl_t d = {.buf = buf, .cap = cap, .cb = cb, .ctx = ctx};
    int code;
    e = get_once(u, hdr, &d, &code);
    if (e != NET_OK) break;
    if (code == 200) { *len = d.len; break; }
    e = NET_E_HTTP;                           // (a redirect: u is the next address)
    if (code < 300 || code >= 400) { ESP_LOGW(TAG, "GET %s: HTTP %d", url, code); break; }
  }
done:
  free(u);
  free(hdr);
  return e;
}
const char *net_text(int e) {
  switch (e) {
    case NET_OK: return "OK";
    case NET_E_AUTH: return "Wrong password";
    case NET_E_NOAP: return "Network not found";
    case NET_E_TIMEOUT: return "No answer";
    case NET_E_HTTP: return "Download failed";
    case NET_E_FULL: return "File too large";
    case NET_E_MEM: return "Out of memory";
    case NET_E_NORADIO: return "this chip has none";
    default: return "WiFi error";
  }
}
