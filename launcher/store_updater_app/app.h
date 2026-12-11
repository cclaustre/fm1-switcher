/* SPDX-License-Identifier: MPL-2.0 */
/* The store updater (the chip updater with another image, ../updater_app/app.c): carries the store program for the internal chip (the USB host on the FM-1's USB lines) and hands it
 * over when the chip asks. SysEx protocol: ../PROTOCOL.md ("Chip update"). Based on fm1-base's template. */
#pragma once
#include <stdint.h>
#include "plat.h"

#define APP_NAME "STORE UPDATE"
#define APP_SPLASH_RGB RGB(242, 160, 72)
#define APP_BLOCK 256u
#define APP_SYSEX                        /* app_sysex: the chip's frames */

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
