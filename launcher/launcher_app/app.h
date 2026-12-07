/* SPDX-License-Identifier: MPL-2.0 */
/* The launcher: the internal chip's firmware library, on the FM-1's own screen and keys.
 * It talks to the chip (the USB host) in SysEx: ../PROTOCOL.md. Based on fm1-base's template. */
#pragma once
#include <stdint.h>
#include "plat.h"

#define APP_NAME "SWITCHER"
#define APP_SPLASH_RGB RGB(72, 160, 242)   /* (fm1-base's crash and safe-mode screens) */
#define APP_SPLASH                         /* app_splash: Switcher's boot screen (../../brand) */
#define APP_BLOCK 256u
#define APP_SYSEX                        /* app_sysex: the chip's frames */
#define APP_BATTERY_RAW                  /* plat_battery_raw: the battery's own reading (app.c battery_poll) */

/* the store: only the panel calibration (the platform's) */
enum { OBJ_PANEL, OBJ_NOBJ };
#define APP_STORE_MAP {0xDC000u}

void app_init(void);
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12);
void app_panic(void);
void app_ui_init(void);
void app_frame(void);
void app_input_only(void);
void app_say(const char *a, const char *b);
int app_sysex(const uint8_t *p, uint32_t n);
void app_splash(void);
