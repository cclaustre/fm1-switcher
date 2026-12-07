/* SPDX-License-Identifier: MPL-2.0 */
/* The copy screen on a PC: splash.c's drawing, the panel's pixels saved as a PPM.
 *   zig cc -O1 -o splash_preview.exe splash_preview.c
 *   splash_preview TITLE NAME ACCENT_RGB565_HEX OUT.ppm
 * The colours are the devkit's (main.c rom_splash). */
#define SPLASH_HOST
#include "splash.c"

#include <stdio.h>
#include <stdlib.h>

#define RGB565(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

int main(int argc, char **argv)
{
    uint32_t y, i;
    FILE *f;
    if (argc != 5) {
        fprintf(stderr, "usage: splash_preview TITLE NAME ACCENT_HEX OUT.ppm\n");
        return 2;
    }
    mailbox.bg = RGB565(10, 10, 14);
    mailbox.accent = (uint16_t)strtoul(argv[3], 0, 16);
    mailbox.fg = 0xFFFF;
    mailbox.dim = RGB565(250, 200, 70);
    snprintf((char *)mailbox.title, sizeof mailbox.title, "%s", argv[1]);
    strncpy((char *)mailbox.name, argv[2], sizeof mailbox.name);   /* as main.c: 20 characters, no NUL needed */
    snprintf((char *)mailbox.note, sizeof mailbox.note, "%s", "DO NOT POWER OFF");
    for (y = 0; y < W; y += 40)                  /* as the devkit calls it */
        draw_rows(y, y + 40);
    f = fopen(argv[4], "wb");
    if (!f)
        return 1;
    fprintf(f, "P6\n%u %u\n255\n", W, W);
    for (i = 0; i < W * W; i++) {
        uint32_t c = (uint32_t)host_fb[i * 2] << 8 | host_fb[i * 2 + 1];
        fputc((int)((c >> 11) * 255 / 31), f);
        fputc((int)(((c >> 5) & 63) * 255 / 63), f);
        fputc((int)((c & 31) * 255 / 31), f);
    }
    fclose(f);
    return 0;
}
