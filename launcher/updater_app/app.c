/* SPDX-License-Identifier: MPL-2.0 */
/* The chip updater. It carries a firmware for the internal chip (chip_image.inc, written by ../make_updater.ps1 from
 * the chip's build) and hands it over when the chip asks:
 *   1. it sends OFFER (size, CRC-32, build date) every second until the chip answers;
 *   2. the chip asks blocks (READ offset length); each goes out as DATA frames of 112 bytes;
 *   3. the chip's STATUS frames are shown: progress, "Chip updated: restarting", "Chip up to date"...
 * Nothing to press. Installed from a computer like any firmware; the chip then opens the library by itself.
 * SysEx protocol: ../PROTOCOL.md ("Chip update"). Part of fm1-base's unity build (gfx.c in scope). */

/* The store updater (../store_updater_app) is this file with its own image and words: UPD_IMAGE_INC (a path from
 * this folder), UPD_TITLE, UPD_LINE. */
#ifndef UPD_IMAGE_INC
#define UPD_IMAGE_INC "chip_image.inc"
#endif
#ifndef UPD_TITLE
#define UPD_TITLE "CHIP UPDATE"
#define UPD_LINE "A new firmware for the internal chip"
#endif
#include UPD_IMAGE_INC          /* CHIP_IMG[], CHIP_IMG_SIZE, CHIP_IMG_CRC, CHIP_IMG_LABEL */

/* frames: F0 7D 46 4C cmd ... F7 */
#define SX_ID0 0x7Du
#define SX_ID1 0x46u
#define SX_ID2 0x4Cu
enum { CMD_STATUS = 0x43, CMD_UPD_OFFER = 0x20, CMD_UPD_DATA = 0x21, CMD_UPD_READ = 0x50 };
#define UPD_PROTO 1u
#define UPD_CHUNK 112u                   /* bytes in one DATA frame: 16 groups of 7, 128 once encoded */
#define UPD_BLOCK_MAX 4096u              /* the most the chip may ask at once */
#define SEND_MS 30u                      /* DATA sent per frame of the main loop, at most this long */

#define C_BG RGB(10, 10, 14)
#define C_OK RGB(90, 220, 140)
#define C_WARN RGB(250, 200, 70)
#define C_ERR RGB(250, 90, 70)
#define C_BAR RGB(242, 160, 72)

static struct {
    uint8_t linked;                      /* the chip answered (READ or STATUS) on this USB session */
    uint32_t session;
    uint32_t offer_at;
    uint8_t sending;                     /* a block under way: [pos, end) still to send */
    uint32_t pos, end;
    uint32_t top;                        /* the highest byte sent: the progress */
} upd;

static struct {
    char status[40];
    uint16_t status_color;
    uint32_t pct;                        /* the progress drawn */
    uint8_t redraw;
} ui;

/* ---------------------------------------------------------------- text --- */
static void str_copy(char *d, const char *s, uint32_t max)
{
    uint32_t i;
    for (i = 0; i < max && s && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

static void str_cat(char *d, const char *s)
{
    while (*d)
        d++;
    while (*s)
        *d++ = *s++;
    *d = 0;
}

static void uint_text(uint32_t v, char *b)
{
    char t[12];
    int n = 0;
    do
        t[n++] = (char)('0' + v % 10u);
    while ((v /= 10u) && n < 11);
    while (n)
        *b++ = t[--n];
    *b = 0;
}

static void hex8(uint32_t v, char *b)
{
    static const char H[] = "0123456789ABCDEF";
    int i;
    for (i = 0; i < 8; i++)
        b[i] = H[(v >> (28 - 4 * i)) & 15u];
    b[8] = 0;
}

static void set_status(const char *s, uint16_t color)
{
    str_copy(ui.status, s, sizeof ui.status - 1u);
    ui.status_color = color;
    ui.redraw = 1;
}

void app_say(const char *a, const char *b)
{
    char t[48];
    t[0] = 0;
    str_cat(t, a ? a : "");
    if (b && b[0]) {
        str_cat(t, " ");
        str_cat(t, b);
    }
    set_status(t, C_WHITE);
}

/* 32 bits <-> 5 bytes of 7 bits (low first); 14 bits <- 2 bytes (high first) */
static void put35(uint8_t *d, uint32_t v)
{
    int i;
    for (i = 0; i < 5; i++)
        d[i] = (uint8_t)((v >> (7 * i)) & 0x7Fu);
}
static uint32_t u35(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 7 | (uint32_t)p[2] << 14 | (uint32_t)p[3] << 21 | (uint32_t)p[4] << 28;
}
static uint32_t u14(const uint8_t *p) { return (uint32_t)p[0] << 7 | p[1]; }

/* ---------------------------------------------------------------- SysEx --- */
static void send_offer(void)
{
    uint8_t f[64];
    uint32_t k = 0, i;
    f[k++] = 0xF0u;
    f[k++] = SX_ID0;
    f[k++] = SX_ID1;
    f[k++] = SX_ID2;
    f[k++] = CMD_UPD_OFFER;
    f[k++] = UPD_PROTO;
    put35(f + k, CHIP_IMG_SIZE);
    k += 5u;
    put35(f + k, CHIP_IMG_CRC);
    k += 5u;
    for (i = 0; CHIP_IMG_LABEL[i] && k < sizeof f - 1u; i++)
        f[k++] = (uint8_t)CHIP_IMG_LABEL[i] & 0x7Fu;
    f[k++] = 0xF7u;
    plat_sysex_send(f, k);
}

/* one DATA frame: the bytes at upd.pos (UPD_CHUNK at most); 0 = sent */
static int send_chunk(void)
{
    uint8_t f[16u + UPD_CHUNK / 7u * 8u];
    uint32_t n = upd.end - upd.pos, k = 0, i, j, sum = 0;
    const uint8_t *src = &CHIP_IMG[upd.pos];
    if (n > UPD_CHUNK)
        n = UPD_CHUNK;
    f[k++] = 0xF0u;
    f[k++] = SX_ID0;
    f[k++] = SX_ID1;
    f[k++] = SX_ID2;
    f[k++] = CMD_UPD_DATA;
    put35(f + k, upd.pos);
    k += 5u;
    for (i = 0; i < n; i++)
        sum += src[i];
    f[k++] = (uint8_t)(sum & 0x7Fu);
    for (i = 0; i < n; i += 7u) {        /* groups of 7: their top bits first, then the low 7 bits */
        uint8_t top = 0;
        for (j = 0; j < 7u && i + j < n; j++)
            top |= (uint8_t)((src[i + j] >> 7) << j);
        f[k++] = top;
        for (j = 0; j < 7u && i + j < n; j++)
            f[k++] = src[i + j] & 0x7Fu;
    }
    f[k++] = 0xF7u;
    if (plat_sysex_send(f, k) != 0)
        return -1;
    upd.pos += n;
    if (upd.pos > upd.top)
        upd.top = upd.pos;
    return 0;
}

static void link_up(void)
{
    if (!upd.linked) {
        upd.linked = 1;
        upd.session = plat_usb_session();
        ui.redraw = 1;
    }
}

/* a frame from the host (the bytes between F0 and F7): 1 if it is ours */
int app_sysex(const uint8_t *p, uint32_t n)
{
    if (n < 4u || p[0] != SX_ID0 || p[1] != SX_ID1 || p[2] != SX_ID2)
        return 0;
    switch (p[3]) {
    case CMD_UPD_READ:                   /* offset(5), length(2) */
        if (n < 11u)
            break;
        link_up();
        {
            uint32_t off = u35(p + 4), len = u14(p + 9);
            if (off >= CHIP_IMG_SIZE || !len || len > UPD_BLOCK_MAX)
                break;
            upd.pos = off;
            upd.end = off + len > CHIP_IMG_SIZE ? CHIP_IMG_SIZE : off + len;
            upd.sending = 1;
        }
        break;
    case CMD_STATUS:                     /* code, text */
        if (n < 5u)
            break;
        link_up();
        {
            char t[40];
            uint32_t i, k = 0;
            for (i = 5; i < n && k < sizeof t - 1u; i++)
                if (p[i] >= 0x20u && p[i] < 0x7Fu)
                    t[k++] = (char)p[i];
            t[k] = 0;
            set_status(t[0] ? t : (p[4] == 2u ? "Error" : "OK"), p[4] == 2u ? C_ERR : p[4] == 1u ? C_WARN : C_OK);
        }
        break;
    default:
        break;
    }
    return 1;
}

/* ---------------------------------------------------------------- sound, input --- */
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    uint32_t i;
    (void)master_q12;
    for (i = 0; i < 2u * n; i++)         /* no sound */
        lr[i] = 0;
}

void app_panic(void) {}

void app_init(void)
{
    upd.linked = 0;
    upd.sending = 0;
    upd.top = 0;
}

static void input(void)
{
    plat_glow(1);
    plat_leds(plat_buttons(), 0);        /* nothing to press: the keys only light while held */
}

void app_input_only(void) { input(); }

/* ---------------------------------------------------------------- drawing --- */
static void info_row(int32_t y, const char *label, const char *value)
{
    cv_text(20, y, &FONT_XS, label, C_GRAY);
    cv_text(220 - text_w(&FONT_S, value), y - 1, &FONT_S, value, C_WHITE);
}

static void draw(void)
{
    char t[24];
    uint32_t pct = upd.top * 100u / CHIP_IMG_SIZE;           /* (the image: 1 MiB at most, no overflow) */

    cv_begin(240, 34, C_BG);
    cv_text(10, 2, &FONT_B, UPD_TITLE, C_WHITE);
    cv_rect(230, 7, 6, 6, upd.linked ? C_OK : C_ERR);          /* the chip: a light */
    cv_text(10, 18, &FONT_XS, UPD_LINE, C_GRAY);
    cv_rect(0, 33, 240, 1, C_LINE);
    cv_blit(0, 0);

    cv_begin(240, 144, C_BG);
    info_row(10, "BUILT", CHIP_IMG_LABEL);
    uint_text((CHIP_IMG_SIZE + 1023u) / 1024u, t);
    str_cat(t, " KB");
    info_row(30, "SIZE", t);
    hex8(CHIP_IMG_CRC, t);
    info_row(50, "CRC-32", t);
    cv_rect(20, 84, 200, 14, C_LINE);                           /* the progress bar */
    cv_rect(21, 85, (int32_t)(198u * pct / 100u), 12, C_BAR);
    uint_text(pct, t);
    str_cat(t, " % sent");
    cv_text(20, 104, &FONT_XS, upd.linked ? t : "Waiting for the chip...", upd.linked ? C_GRAY : C_DIM);
    cv_blit(0, 36);

    cv_begin(240, 60, C_BG);
    cv_rect(0, 0, 240, 1, C_LINE);
    cv_text(10, 5, &FONT_S, ui.status, ui.status_color ? ui.status_color : C_GRAY);
    cv_text(10, 30, &FONT_XS, "Keep the FM-1 on. Nothing to press:", C_DIM);
    cv_text(10, 43, &FONT_XS, "the chip opens the library when done.", C_DIM);
    cv_blit(0, 180);
    ui.pct = pct;
}

void app_ui_init(void)
{
    lcd_fill(0, 0, 240, 240, C_BG);
    set_status("", C_GRAY);
    ui.redraw = 1;
}

void app_frame(void)
{
    uint32_t now = plat_ms(), t0;
    input();
    /* a new USB host (the chip restarted): offer again */
    if (upd.linked && plat_usb_session() != upd.session) {
        upd.linked = 0;
        upd.sending = 0;
        ui.redraw = 1;
    }
    /* OFFER every second until the chip answers, only one at a time in the queue */
    if (!upd.linked && now - upd.offer_at >= 1000u && plat_sysex_queued() == 0u) {
        upd.offer_at = now;
        send_offer();
    }
    /* the block asked: as much as SEND_MS allows, the rest at the next frame */
    t0 = plat_ms();
    while (upd.sending && plat_ms() - t0 < SEND_MS) {
        if (upd.pos >= upd.end || send_chunk() != 0)
            upd.sending = 0;             /* done, or the chip stopped reading (it asks again) */
    }
    if (upd.top * 100u / CHIP_IMG_SIZE != ui.pct)    /* (not every frame: drawing slows the sending) */
        ui.redraw = 1;
    if (ui.redraw) {
        ui.redraw = 0;
        draw();
    }
}
