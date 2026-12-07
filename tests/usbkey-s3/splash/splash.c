/* SPDX-License-Identifier: MPL-2.0 */
/* The copy screen: a still image on the FM-1's ST7789 while its flash is rewritten through the ROM.
 *
 * The devkit uploads this image to RAM through the ROM's WRITE_MEMORY, then calls it with the ROM's JUMP, once per
 * step, before it uploads JieLi's flash loader (which overwrites this RAM). Each call reads its command from the
 * mailbox (which the devkit writes before the call), does it, and returns to the ROM. The panel's delays (150 ms
 * after the reset, 120 ms after sleep-out) are the devkit's, between two calls: no timer is needed here.
 *
 * The panel wiring and its commands are felucca-bsp's (boards/fm1/fm1_lcd_hw.h, fm1_lcd.h; MPL-2.0): SPI1 on PC9 CLK,
 * PC10 DO, PC7 CS, PC8 D/C, backlight PA2 active low. If SPI1 does not answer in ROM mode (its clock may be off), the
 * same bytes go out by bit-banging the pins.
 *
 * The image (2026-12-06): Switcher's mark, its picked bar in the firmware's colour (mailbox.accent), then the title,
 * the firmware's name and the note, in Barlow Semi Condensed, smoothed. The art is splash_art.inc (brand/brand.py).
 * Nothing zeroes .bss (only .mailbox and .text are uploaded): every variable there is written before it is read.
 * splash_preview.c builds the drawing on a PC (SPLASH_HOST) and saves the image.
 *
 * Commands (mailbox.cmd):
 *   1  pins, backlight off, SPI1 (or bit-bang), SWRESET
 *   2  SLPOUT
 *   3  RGB565, top-left origin, IPS inversion, normal mode
 *   4  draw rows [arg0, arg1) of the image
 *   5  display on, backlight on
 * mailbox.result = 0x600D0000 | cmd, | 0x100 when bit-banging. */
#include <stdint.h>

#ifdef SPLASH_HOST
#define AT(s)
#else
#define AT(s) __attribute__((section(s), used))
#endif

#define REG(a) (*(volatile uint32_t *)(a))
#define PC_OUT REG(0x50080u)
#define PC_DIR REG(0x50088u)
#define IOMAP_CON1 REG(0x51020u)
#define SPI_CON REG(0x11D00u)
#define SPI_BAUD REG(0x11D04u)
#define SPI_BUF REG(0x11D08u)
#define SPI_ADR REG(0x11D0Cu)
#define SPI_CNT REG(0x11D10u)
#define PA_OUT REG(0x50000u)
#define PA_DIR REG(0x50008u)
#define BL (1u << 2)
#define CS (1u << 7)
#define DC (1u << 8)
#define CLK (1u << 9)
#define DO (1u << 10)

#define W 240u
#define STRIP 8u

typedef struct {
    uint32_t magic;          /* 'FLSP' */
    uint32_t cmd;
    uint32_t arg0, arg1;
    uint32_t result;
    uint32_t bitbang;        /* kept between calls */
    uint16_t bg, accent, fg, dim;
    char title[16];          /* the large line */
    char name[20];           /* the accent colour */
    char note[20];           /* dim */
} mailbox_t;

AT(".mailbox") volatile mailbox_t mailbox = {0x50534C46u};

static uint8_t strip[W * STRIP * 2u] __attribute__((aligned(4)));
static uint32_t strip_y, strip_h;            /* the rows strip holds */
static uint8_t one[4] __attribute__((aligned(4)));

/* ---------------------------------------------------------------- transport */
#ifdef SPLASH_HOST
#include <string.h>
static uint8_t host_fb[W * W * 2u];          /* the panel */

static void send(const uint8_t *p, uint32_t n, int data)
{
    if (data && p == strip)
        memcpy(&host_fb[strip_y * W * 2u], p, n);
}
#else
static int spi_wait(void)
{
    uint32_t n;
    for (n = 0; n < 400000u && !(SPI_CON & 0x8000u); n++)
        ;
    SPI_CON |= 0x4000u;
    return n < 400000u ? 0 : -1;
}

static void bb_byte(uint8_t b)
{
    uint32_t i;
    for (i = 0; i < 8u; i++) {
        if (b & 0x80u)
            PC_OUT |= DO;
        else
            PC_OUT &= ~DO;
        PC_OUT |= CLK;
        b = (uint8_t)(b << 1);
        PC_OUT &= ~CLK;
    }
}

/* n bytes from RAM p, D/C high (data) or low (command) */
static void send(const uint8_t *p, uint32_t n, int data)
{
    if (data)
        PC_OUT |= DC;
    else
        PC_OUT &= ~DC;
    PC_OUT &= ~CS;
    if (mailbox.bitbang) {
        uint32_t i;
        for (i = 0; i < n; i++)
            bb_byte(p[i]);
    } else if (n == 1u && !data) {
        SPI_CON |= 0x4000u;
        SPI_BUF = p[0];
        if (spi_wait())
            mailbox.bitbang = 1;     /* SPI1 silent: bit-bang from now on (this byte again) */
    } else {
        SPI_CON |= 0x4000u;
        SPI_ADR = (uint32_t)(uintptr_t)p;
        SPI_CNT = n;
        if (spi_wait())
            mailbox.bitbang = 1;
    }
    PC_OUT |= CS;
}
#endif

static void command(uint8_t c, const uint8_t *data, uint32_t n)
{
    uint32_t i;
    one[0] = c;
    send(one, 1, 0);
    for (i = 0; i < n && i < 4u; i++)
        one[i] = data[i];
    if (n)
        send(one, n, 1);
}

static void pins_init(int bitbang)
{
    PA_OUT |= BL;                                /* backlight off until the image is drawn */
    PA_DIR &= ~BL;
    PC_OUT |= CS;
    PC_OUT &= ~(DC | CLK | DO);
    PC_DIR &= ~(CS | DC | CLK | DO);
    if (bitbang) {
        SPI_CON &= ~1u;                          /* SPI1 off, */
        IOMAP_CON1 &= ~0x10u;                    /* the pins back to GPIO */
    } else {
        IOMAP_CON1 |= 0x10u;                     /* SPI1 on PC9 / PC10 */
        SPI_CON = 0x4021u;
        SPI_BAUD = 4u;
    }
}

/* ---------------------------------------------------------------- the image */
typedef struct {
    uint8_t adv, w, h;
    int8_t x, y;             /* the ink's top left, from the pen at the line's ascender */
    uint16_t off;            /* its first pixel in the font's pixels */
} glyph_t;

#include "splash_art.inc"

typedef struct {
    const glyph_t *g;
    const uint8_t *px;
    const char *map;         /* the characters of g, in order; 0: g holds ' ' to '~' */
    uint32_t track;          /* pixels between two characters */
} font_t;

static const font_t TITLE = {title_g, title_px, title_chars, 2};
static const font_t TEXT = {text_g, text_px, 0, 0};

/* where things go (rows: the line's ascender) */
#define MARK_X 74
#define MARK_Y 26
#define TITLE_Y 100
#define NAME_Y 146
#define NOTE_Y 192

/* pixel (x, y) of the strip, colour c over what is there at alpha a (0..15) */
static void plot(int32_t x, int32_t y, uint16_t c, uint32_t a)
{
    uint8_t *p;
    uint32_t d, k, r, g, b;
    if (!a || x < 0 || x >= (int32_t)W || y < (int32_t)strip_y || y >= (int32_t)(strip_y + strip_h))
        return;
    p = &strip[((uint32_t)y - strip_y) * W * 2u + (uint32_t)x * 2u];
    if (a < 15u) {
        d = (uint32_t)p[0] << 8 | p[1];
        k = a + (a >> 3);                        /* 0..16 */
        r = (((uint32_t)c >> 11) * k + (d >> 11) * (16u - k)) >> 4;
        g = ((((uint32_t)c >> 5) & 63u) * k + ((d >> 5) & 63u) * (16u - k)) >> 4;
        b = (((uint32_t)c & 31u) * k + (d & 31u) * (16u - k)) >> 4;
        c = (uint16_t)(r << 11 | g << 5 | b);
    }
    p[0] = (uint8_t)(c >> 8);                    /* the panel takes MSB first */
    p[1] = (uint8_t)c;
}

/* a 4-bit alpha mask (pixel off on of px), w x h, at (x0, y0), colour c: its rows in the strip */
static void blit(const uint8_t *px, uint32_t off, int32_t x0, int32_t y0, uint32_t w, uint32_t h, uint16_t c)
{
    int32_t y = y0 > (int32_t)strip_y ? y0 : (int32_t)strip_y, y1 = y0 + (int32_t)h;
    uint32_t x, i;
    if (y1 > (int32_t)(strip_y + strip_h))
        y1 = (int32_t)(strip_y + strip_h);
    for (; y < y1; y++)
        for (x = 0; x < w; x++) {
            i = off + (uint32_t)(y - y0) * w + x;
            plot(x0 + (int32_t)x, y, c, i & 1u ? px[i >> 1] & 15u : px[i >> 1] >> 4u);
        }
}

static const glyph_t *glyph(const font_t *f, char c)
{
    uint32_t i;
    if (!f->map)
        return c >= ' ' && c <= '~' ? &f->g[c - ' '] : &f->g[0];
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 32);
    for (i = 0; f->map[i]; i++)
        if (f->map[i] == c)
            return &f->g[i];
    return &f->g[0];                             /* (map[0] is the space) */
}

/* one line of text, centred, at row y (its ascender), colour c: cut when wider than the screen */
static void text(const font_t *f, const volatile char *s, uint32_t max, int32_t y, uint16_t c)
{
    char t[20];
    uint32_t n = 0, w = 0, i;
    int32_t x;
    while (n < max && n < sizeof t && s[n]) {
        t[n] = s[n];
        n++;
    }
    for (i = 0; i < n; i++) {
        uint32_t a = glyph(f, t[i])->adv + (i ? f->track : 0u);
        if (w + a > W - 16u) {
            n = i;
            break;
        }
        w += a;
    }
    x = (int32_t)(W - w) / 2;
    for (i = 0; i < n; i++) {
        const glyph_t *g = glyph(f, t[i]);
        if (g->w)
            blit(f->px, g->off, x + g->x, y + g->y, g->w, g->h, c);
        x += (int32_t)(g->adv + f->track);
    }
}

static void art(void)
{
    uint32_t i;
    for (i = 0; i < 5u; i++)
        blit(mark_bar, 0, MARK_X + (i == MARK_PICK ? MARK_BAR_OUT : 0), MARK_Y + (int32_t)(i * (MARK_BAR_H + MARK_BAR_GAP)),
             MARK_BAR_W, MARK_BAR_H, i == MARK_PICK ? mailbox.accent : mark_rgb[i]);
    blit(mark_ring, 0, MARK_X + MARK_BAR_OUT - MARK_RING_M, MARK_Y + MARK_PICK * (MARK_BAR_H + MARK_BAR_GAP) - MARK_RING_M,
         MARK_BAR_W + 2 * MARK_RING_M, MARK_BAR_H + 2 * MARK_RING_M, mailbox.fg);
    text(&TITLE, mailbox.title, sizeof mailbox.title, TITLE_Y, mailbox.fg);
    text(&TEXT, mailbox.name, sizeof mailbox.name, NAME_Y, mailbox.accent);
    text(&TEXT, mailbox.note, sizeof mailbox.note, NOTE_Y, mailbox.dim);
}

static void draw_rows(uint32_t y0, uint32_t y1)
{
    uint8_t a[4];
    uint32_t y, i;
    if (y1 > W)
        y1 = W;
    if (y0 >= y1)
        return;
    a[0] = 0; a[1] = 0; a[2] = 0; a[3] = (uint8_t)(W - 1u);
    command(0x2A, a, 4);
    a[1] = (uint8_t)y0; a[3] = (uint8_t)(y1 - 1u);
    command(0x2B, a, 4);
    command(0x2C, 0, 0);
    for (y = y0; y < y1; y += STRIP) {
        strip_y = y;
        strip_h = y1 - y < STRIP ? y1 - y : STRIP;
        for (i = 0; i < strip_h * W; i++) {
            strip[i * 2u] = (uint8_t)(mailbox.bg >> 8);
            strip[i * 2u + 1u] = (uint8_t)mailbox.bg;
        }
        art();
        send(strip, strip_h * W * 2u, 1);
    }
}

/* ---------------------------------------------------------------- entry */
AT(".text.entry") void splash_entry(void)
{
    static const uint8_t colmod = 0x55, madctl = 0x00;
    uint32_t cmd = mailbox.cmd;
    switch (cmd) {
    case 1:
        mailbox.bitbang = 0;
        pins_init(0);
        command(0x01, 0, 0);                    /* SWRESET */
        if (mailbox.bitbang) {                  /* SPI1 silent: the pins by hand, SWRESET again */
            pins_init(1);
            command(0x01, 0, 0);
        }
        break;
    case 2:
        command(0x11, 0, 0);                    /* SLPOUT */
        break;
    case 3:
        command(0x3A, &colmod, 1);              /* RGB565 */
        command(0x36, &madctl, 1);              /* top-left, RGB */
        command(0x21, 0, 0);                    /* IPS inversion */
        command(0x13, 0, 0);                    /* normal mode */
        break;
    case 4:
        draw_rows(mailbox.arg0, mailbox.arg1);
        break;
    case 5:
        command(0x29, 0, 0);                    /* display on */
        PA_OUT &= ~BL;                          /* backlight on */
        break;
    default:
        break;
    }
    mailbox.result = 0x600D0000u | cmd | (mailbox.bitbang ? 0x100u : 0u);
}
