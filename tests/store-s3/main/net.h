// WiFi for the store (wifi-store branch): a station that is on only while the
// launcher's catalogue or WiFi page is open, and HTTPS downloads into memory.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define NET_SSID_MAX 32
#define NET_PASS_MAX 64
#define NET_SCAN_MAX 20

typedef struct {
  char ssid[NET_SSID_MAX + 1];
  int8_t rssi;
  bool open;            // no password
} net_ap_t;

enum { NET_OK = 0, NET_E_WIFI = -1, NET_E_AUTH = -2, NET_E_NOAP = -3, NET_E_TIMEOUT = -4,
       NET_E_HTTP = -5, NET_E_FULL = -6, NET_E_MEM = -7, NET_E_NORADIO = -8 };

// Below this, the strongest network heard hints at an antenna missing (or far networks only).
#define NET_WEAK_DBM (-80)

// Radio on, station mode, not connected yet. NET_E_NORADIO: the chip has no WiFi.
int net_start(void);
// The networks in range (a passive scan: nothing sent), strongest first; returns how many (<= max), or < 0.
int net_scan(net_ap_t *aps, int max);
// Joins ssid (pass "" for an open network); waits up to timeout_ms for an address.
int net_connect(const char *ssid, const char *pass, int timeout_ms);
// Radio off, memory given back. Safe to call when it is already off.
void net_stop(void);
bool net_up(void);

// Progress of a download: bytes so far, total (0: unknown). Return false to stop.
typedef bool (*net_progress_t)(void *ctx, uint32_t got, uint32_t total);
// GET url (https, redirects followed) into buf (cap bytes); *len: bytes read.
// NET_E_FULL when the body is larger than cap.
int net_get(const char *url, uint8_t *buf, uint32_t cap, uint32_t *len, net_progress_t cb, void *ctx);
const char *net_text(int e);

// Mode N on the console (bench.c): the network path, with no FM-1.
void net_bench(void);
