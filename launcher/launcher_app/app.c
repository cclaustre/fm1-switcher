/* SPDX-License-Identifier: MPL-2.0 */
/* The launcher: the firmware library kept by the internal chip, in two views that SEL toggles.
 *   LIST   every slot, one row each, a colour chip per firmware
 *   PAGE   one slot at a time, as a card: number, name, size, fingerprint, save order
 * Controls:
 *   SELECT or PRESET (encoders), OCT- / OCT+   previous / next slot
 *   SEL                                        list <-> page
 *   PLAY                                       load the slot (it must hold a firmware)
 *   SAVE                                       store the current firmware in the slot (press twice unless the slot
 *                                              is known to be empty)
 *   REC                                        clear the slot (press twice)
 *   HOME                                       go back to the current firmware without storing anything
 *   EDIT                                       rename the slot (a firmware may give itself another's name):
 *                                              encoders the letter, OCT- / OCT+ the position, REC deletes,
 *                                              PLAY inserts a space, SAVE keeps the name, EDIT or HOME cancels
 *   SEQ (list view)                            move the slot: encoders or OCT- / OCT+ swap it with its
 *                                              neighbour, one place at a time; SEQ ends
 *   FX                                         the chip's log (its last starts, what it did and when): encoders
 *                                              scroll, OCT- / OCT+ by page; FX, SEL or HOME closes it
 *   ENV                                        rate the slot: no star, 1, 2, 3, then none again (sent to the chip
 *                                              RATE_SEND_MS after the last press; kept with the firmware)
 *   ARP                                        what the library shows: every slot in slot order; every slot, the
 *                                              best rated first; only those with 1, 2 or 3 stars or more. The order
 *                                              is made when ARP is pressed: a slot rated meanwhile keeps its place
 *   GLO                                        sort the slots themselves by rating, the best first, the empty ones
 *                                              last (press twice)
 *   LFO                                        the STORE: the chip hands over to its store program (WiFi, the
 *                                              catalogue of firmwares, installs into free slots); HOME there comes
 *                                              back here (store_link.c, store_page.c)
 * The library opens on the current firmware's slot (the one it was loaded from or saved to), else on the first
 * empty slot.
 * A firmware's colour comes from its fingerprint: the same firmware has the same colour everywhere.
 * SysEx protocol: ../PROTOCOL.md. Part of fm1-base's unity build (gfx.c and announce.c in scope). */

#define MAX_SLOTS 32u
#define NAME_MAX 20u
#define ROWS 7                           /* rows shown in the list */
#define CONFIRM_MS 3000u

/* frames: F0 7D 46 4C cmd ... F7 */
#define SX_ID0 0x7Du
#define SX_ID1 0x46u
#define SX_ID2 0x4Cu
enum { CMD_HELLO = 0x01, CMD_LIST = 0x02, CMD_LOG = 0x03, CMD_LOAD = 0x10, CMD_SAVE = 0x11, CMD_ERASE = 0x12,
       CMD_RENAME = 0x13, CMD_SWAP = 0x14, CMD_RATE = 0x15, CMD_SORT = 0x16, CMD_STORE = 0x17,
       CMD_INFO = 0x41, CMD_SLOT = 0x42, CMD_STATUS = 0x43, CMD_SPACE = 0x44, CMD_SLOTX = 0x45, CMD_LOGLINE = 0x46 };
#define LOG_LINES 96u                    /* the chip's log, as shown (long lines wrapped) */
#define LOG_LEN 44u
#define LOG_ROWS 9                       /* lines on the screen */
#define LOG_W 226                        /* pixels a line may take */
#define SWAP_WAIT_MS 2000u               /* a SWAP's answer: the next one waits for it, at most this long */
#define PROTO_VERSION 6u
#define SLOT_CURRENT 0x7Fu               /* LOAD 7F: the "current" firmware */
#define RATING_MAX 3u                    /* stars */
#define RATE_SEND_MS 700u                /* a rating goes to the chip this long after its last press */
#define ASK_WAIT_MS 3000u                /* RATE / SORT: the chip's answer, at most this long (an older chip has none) */
#define ASK_WORK_MS 20000u               /* ... once the chip said it is working on it */
/* ARP: what the library shows, in what order */
enum { SHOW_ALL, SHOW_BEST, SHOW_1, SHOW_2, SHOW_3, SHOW_N };

/* the interface's fixed colours (the rest: each firmware's own) */
#define C_BG RGB(10, 10, 14)
#define C_CARD RGB(22, 22, 30)
#define C_ROW RGB(32, 32, 42)
#define C_OK RGB(90, 220, 140)
#define C_WARN RGB(250, 200, 70)
#define C_ERR RGB(250, 90, 70)

static struct {
    uint8_t linked;                      /* INFO received: the chip answers */
    uint8_t listed;                      /* LIST already asked on this link */
    uint8_t nslots;
    uint8_t has_current;
    uint32_t cur_crc;
    uint32_t cur_kb;
    uint16_t cur_ver;
    char current[NAME_MAX + 1];
    char cur_maker[NAME_MAX + 1];
    uint8_t used[MAX_SLOTS];
    uint8_t known[MAX_SLOTS];            /* SLOT received for this slot */
    uint8_t is_cur[MAX_SLOTS];           /* the same code as the current firmware */
    uint8_t is_last[MAX_SLOTS];          /* (v4) and the slot it was last loaded from or saved to */
    uint32_t crc[MAX_SLOTS];
    uint16_t kb[MAX_SLOTS];
    uint16_t seq[MAX_SLOTS];
    uint16_t ver[MAX_SLOTS];             /* the firmware's bcdDevice (0: unknown) */
    char name[MAX_SLOTS][NAME_MAX + 1];
    char maker[MAX_SLOTS][NAME_MAX + 1];
    uint16_t stored[MAX_SLOTS];          /* KiB the slot takes in the chip (SLOTX, v4; 0: unknown) */
    uint8_t rating[MAX_SLOTS];           /* (v5) 0 (none) to RATING_MAX stars */
    uint32_t free_kb, total_kb;          /* the chip's room for slots (SPACE, v4; 0: unknown) */
    uint8_t busy;                        /* STATUS 1 received: the chip is working */
    uint32_t session;                    /* plat_usb_session when the link came up */
    uint32_t hello_at;
} chip;

static struct {
    int32_t sel, top;
    uint8_t view;                        /* 0 list, 1 page */
    uint32_t btn;
    char status[44];                     /* (STATUS: 40 letters at most) */
    uint16_t status_color;
    uint32_t confirm_until;
    int32_t confirm_btn;                 /* the button waiting for its second press (-1 none) */
    uint8_t redraw;
    uint8_t edit;                        /* renaming the selected slot */
    int32_t ecur;                        /* the letter being changed */
    char ename[NAME_MAX + 1];            /* the new name, NAME_MAX letters (spaces at the end dropped) */
    uint8_t move;                        /* moving the selected slot (list view): it trades places as it goes */
    uint8_t move_wait;                   /* a SWAP sent, its STATUS not back yet */
    uint32_t move_until;
    uint8_t placed;                      /* the selection was put on the current firmware for this link */
    uint8_t log;                         /* showing the chip's log (FX) */
    int32_t ltop;                        /* its first line on the screen */
    uint8_t show;                        /* SHOW_*: what the library shows (ARP) */
    int32_t vis[MAX_SLOTS], nvis;        /* the slots shown, in their order (view_build) */
    int32_t rate_slot;                   /* a rating changed here, not sent yet (-1 none) */
    uint32_t rate_at;                    /* when it goes */
    uint8_t ask;                         /* RATE or SORT sent, its STATUS not back yet (0 none) */
    int32_t ask_slot;                    /* (RATE) the slot rated */
    uint32_t ask_until;
    uint8_t follow;                      /* after a SORT: the selection goes where this firmware went */
    uint32_t follow_crc;
    uint16_t follow_seq;
    int32_t later;                       /* PLAY, SAVE, REC or HOME pressed while the chip worked: done once it
                                          * is free (-1 none) */
    int32_t later_slot;                  /* the slot selected then */
} ui = {.confirm_btn = -1, .view = 1, .rate_slot = -1, .later = -1};

static struct {
    uint32_t n;
    char line[LOG_LINES][LOG_LEN];
} chiplog;

/* the letters of a name, in the order the encoders go through them */
static const char LETTERS[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.+&'!#()/";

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

static void two_digits(uint32_t v, char *b)
{
    b[0] = (char)('0' + v / 10u % 10u);
    b[1] = (char)('0' + v % 10u);
    b[2] = 0;
}

static void hex8(uint32_t v, char *b)
{
    static const char H[] = "0123456789ABCDEF";
    int i;
    for (i = 0; i < 8; i++)
        b[i] = H[(v >> (28 - 4 * i)) & 15u];
    b[8] = 0;
}

/* a name from the chip: printable ASCII only, NAME_MAX at most; it ends at a 00 byte (or the frame's end).
 * Returns the bytes taken, the 00 included */
static uint32_t name_from(char *d, const uint8_t *p, uint32_t n)
{
    uint32_t i, k = 0;
    for (i = 0; i < n && p[i]; i++)
        if (p[i] >= 0x20u && p[i] < 0x7Fu && k < NAME_MAX)
            d[k++] = (char)p[i];
    d[k] = 0;
    return i < n ? i + 1u : i;
}

/* a name, then a 00 byte, then a maker (protocol v3) */
static void names_from(char *name, char *maker, const uint8_t *p, uint32_t n)
{
    uint32_t used = name_from(name, p, n);
    name_from(maker, p + used, n - used);
}

/* a bcdDevice as "3.A1" ("-" when unknown) */
static void version_text(uint32_t v, char *b)
{
    static const char H[] = "0123456789ABCDEF";
    int k = 0;
    if (!v) {
        b[0] = '-';
        b[1] = 0;
        return;
    }
    if (v >> 12)
        b[k++] = H[v >> 12 & 15u];
    b[k++] = H[v >> 8 & 15u];
    b[k++] = '.';
    b[k++] = H[v >> 4 & 15u];
    b[k++] = H[v & 15u];
    b[k] = 0;
}

/* 5 bytes of 7 bits -> 32 bits (low first); 2 / 3 bytes of 7 bits -> 14 / 16 bits (high first) */
static uint32_t u35(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 7 | (uint32_t)p[2] << 14 | (uint32_t)p[3] << 21 | (uint32_t)p[4] << 28;
}
static uint32_t u14(const uint8_t *p) { return (uint32_t)p[0] << 7 | p[1]; }
static uint32_t u16_3(const uint8_t *p) { return (uint32_t)(p[0] & 3u) << 14 | u14(p + 1); }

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

/* ---------------------------------------------------------------- colours --- */
/* a firmware's colour: a hue taken from its fingerprint, saturated and bright */
static uint16_t accent(uint32_t crc)
{
    uint32_t h = (crc ^ (crc >> 13)) % 360u, x, r, g, b;
    const uint32_t v = 245u, m = 80u;    /* value and floor: never dull nor too dark */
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
    return RGB(r + m, g + m, b + m);
}

static uint16_t slot_color(int32_t s) { return chip.used[s] ? accent(chip.crc[s]) : C_DIM; }

/* ---------------------------------------------------------------- SysEx --- */
static int send_cmd(uint8_t cmd, const uint8_t *data, uint32_t n)
{
    uint8_t f[80];                       /* the longest: the store's JOIN, a network + a password of 63 letters */
    uint32_t i, k = 0;
    if (n > sizeof f - 6u)
        return -1;
    f[k++] = 0xF0u;
    f[k++] = SX_ID0;
    f[k++] = SX_ID1;
    f[k++] = SX_ID2;
    f[k++] = cmd;
    for (i = 0; i < n; i++)
        f[k++] = data[i] & 0x7Fu;
    f[k++] = 0xF7u;
    return plat_sysex_send(f, k);
}

static void chip_reset(void)
{
    uint32_t i;
    chip.linked = chip.listed = 0;
    chip.nslots = 0;
    chip.has_current = 0;
    chip.current[0] = 0;
    chip.busy = 0;
    chip.free_kb = chip.total_kb = 0;
    for (i = 0; i < MAX_SLOTS; i++) {
        chip.used[i] = chip.known[i] = chip.is_cur[i] = chip.is_last[i] = 0;
        chip.stored[i] = 0;
        chip.rating[i] = 0;
        chip.name[i][0] = 0;
    }
    ui.nvis = 0;
    ui.rate_slot = -1;
    ui.ask = 0;
    ui.follow = 0;
    ui.later = -1;
    ui.sel = ui.top = 0;
    ui.edit = 0;
    ui.move = ui.move_wait = 0;
    ui.placed = 0;
    ui.log = 0;
    ui.redraw = 1;
}

/* a line of the chip's log, wrapped at a space to fit the screen (the rest indented) */
static void log_add(const char *s)
{
    char t[LOG_LEN];
    uint32_t k, n, i, sp;
    int first = 1;
    while (*s && chiplog.n < LOG_LINES) {
        k = 0;
        if (!first) {
            t[k++] = ' ';
            t[k++] = ' ';
        }
        str_copy(t + k, s, LOG_LEN - 1u - k);
        for (n = k; t[n]; n++)
            ;
        if (text_w(&FONT_XS, t) > LOG_W) {
            while (n > k + 1u && text_w(&FONT_XS, t) > LOG_W)
                t[--n] = 0;
            for (sp = 0, i = k + 1u; i < n; i++)  /* the last space that fits: the cut */
                if (t[i] == ' ')
                    sp = i;
            if (sp)
                t[n = sp] = 0;
        } else if (s[n - k]) {                    /* longer than a line's buffer: cut at its last space too */
            for (sp = 0, i = k + 1u; i < n; i++)
                if (t[i] == ' ')
                    sp = i;
            if (sp)
                t[n = sp] = 0;
        }
        str_copy(chiplog.line[chiplog.n++], t, LOG_LEN - 1u);
        s += n - k;
        while (*s == ' ')
            s++;
        first = 0;
    }
}

/* the stars a show needs (SHOW_BEST: none, every slot) */
static uint32_t show_min(void) { return ui.show >= SHOW_1 ? (uint32_t)(ui.show - SHOW_1 + 1) : 0u; }

/* the slots shown (ARP), in their order: every one in slot order; or the used ones by rating, the best first (the
 * same rating: in slot order), then the empty ones; or only the used ones with show_min() stars or more. Made when
 * the show changes, when the list first comes in and after a SORT: a slot rated meanwhile keeps its place */
static void view_build(void)
{
    int32_t i, r, lo = (int32_t)show_min();
    ui.nvis = 0;
    if (ui.show == SHOW_ALL) {
        for (i = 0; i < chip.nslots; i++)
            ui.vis[ui.nvis++] = i;
        return;
    }
    for (r = (int32_t)RATING_MAX; r >= lo; r--)
        for (i = 0; i < chip.nslots; i++)
            if (chip.used[i] && chip.rating[i] == r)
                ui.vis[ui.nvis++] = i;
    if (ui.show == SHOW_BEST)
        for (i = 0; i < chip.nslots; i++)
            if (!chip.used[i])
                ui.vis[ui.nvis++] = i;
}

/* slot s's place among those shown, -1: not shown */
static int32_t view_pos(int32_t s)
{
    int32_t i;
    for (i = 0; i < ui.nvis; i++)
        if (ui.vis[i] == s)
            return i;
    return -1;
}

/* the selection on slot s, scrolled into the list's rows */
static void sel_to(int32_t s)
{
    int32_t p = view_pos(s);
    ui.sel = s;
    if (p < 0)
        p = 0;
    if (p < ui.top)
        ui.top = p;
    if (p >= ui.top + ROWS)
        ui.top = p - ROWS + 1;
    ui.redraw = 1;
}

/* the show rebuilt: the selection stays on its slot when it is still shown, else goes to the first one shown */
static void view_refresh(void)
{
    view_build();
    if (ui.top > ui.nvis - ROWS)
        ui.top = ui.nvis - ROWS;
    if (ui.top < 0)
        ui.top = 0;
    sel_to(view_pos(ui.sel) >= 0 || !ui.nvis ? ui.sel : ui.vis[0]);
}

/* once the whole list is in: the selection on the current firmware's slot (the one it was loaded from or saved
 * to, else the first with its code), else on the first empty slot (SAVE stores it there), else left on 1 */
static void place_sel(void)
{
    int32_t i, k = -1;
    for (i = 0; i < chip.nslots && k < 0; i++)
        if (chip.used[i] && chip.is_last[i])
            k = i;
    for (i = 0; i < chip.nslots && k < 0; i++)
        if (chip.used[i] && chip.is_cur[i])
            k = i;
    for (i = 0; i < chip.nslots && k < 0 && chip.has_current; i++)
        if (chip.known[i] && !chip.used[i])
            k = i;
    if (k >= 0)
        sel_to(k);
}

/* slots a and b trade places here as the chip does (its SLOT frames then confirm them) */
static void swap_local(int32_t a, int32_t b)
{
#define SWAPV(arr) do { __typeof__(arr[0]) t_ = arr[a]; arr[a] = arr[b]; arr[b] = t_; } while (0)
    char t[NAME_MAX + 1];
    SWAPV(chip.used);
    SWAPV(chip.known);
    SWAPV(chip.is_cur);
    SWAPV(chip.is_last);
    SWAPV(chip.crc);
    SWAPV(chip.kb);
    SWAPV(chip.seq);
    SWAPV(chip.ver);
    SWAPV(chip.stored);
    SWAPV(chip.rating);
#undef SWAPV
    str_copy(t, chip.name[a], NAME_MAX);
    str_copy(chip.name[a], chip.name[b], NAME_MAX);
    str_copy(chip.name[b], t, NAME_MAX);
    str_copy(t, chip.maker[a], NAME_MAX);
    str_copy(chip.maker[a], chip.maker[b], NAME_MAX);
    str_copy(chip.maker[b], t, NAME_MAX);
}

/* after a SORT: the show made again, the selection on the firmware it was on (found by its code and save order) */
static void sort_done(void)
{
    int32_t i;
    view_build();
    for (i = 0; ui.follow && i < chip.nslots; i++)
        if (chip.used[i] && chip.crc[i] == ui.follow_crc && chip.seq[i] == ui.follow_seq) {
            ui.sel = i;
            break;
        }
    ui.follow = 0;
    view_refresh();
}

/* the STORE pages (LFO): their state and frames here, their controls and drawing with the rest (store_page.c) */
#include "store_link.c"
static void store_input(void);
static void store_frame(uint32_t now);
static void store_draw(void);

/* a frame from the host (the bytes between F0 and F7): 1 if it is ours */
int app_sysex(const uint8_t *p, uint32_t n)
{
    uint32_t s;
    if (n < 4u || p[0] != SX_ID0 || p[1] != SX_ID1 || p[2] != SX_ID2)
        return 0;
    if (store_sysex(p, n))               /* (the store program's frames) */
        return 1;
    switch (p[3]) {
    case CMD_INFO:                       /* slots, current present, crc(5), KB(2), version(3), name, 00, maker */
        if (n < 16u)
            break;
        if (store_shown())               /* (the main firmware again: the store is over) */
            store_left();
        chip.linked = 1;
        chip.session = plat_usb_session();
        chip.nslots = (uint8_t)(p[4] > MAX_SLOTS ? MAX_SLOTS : p[4]);
        chip.has_current = (uint8_t)(p[5] ? 1 : 0);
        chip.cur_crc = u35(p + 6);
        chip.cur_kb = u14(p + 11);
        chip.cur_ver = (uint16_t)u16_3(p + 13);
        names_from(chip.current, chip.cur_maker, p + 16, n - 16u);
        if (ui.sel >= chip.nslots)
            ui.sel = 0;
        if (ui.show == SHOW_ALL)         /* (the other shows wait for the ratings: the list) */
            view_build();
        if (!chip.listed) {
            chip.listed = 1;
            set_status("Chip connected", C_OK);
            send_cmd(CMD_LIST, 0, 0);
        }
        ui.redraw = 1;
        break;
    case CMD_SLOT:                       /* slot, state, flags, crc(5), KB(2), order(2), version(3), name, 00, maker */
        if (n < 19u || p[4] >= MAX_SLOTS)
            break;
        s = p[4];
        chip.known[s] = 1;
        chip.used[s] = (uint8_t)(p[5] ? 1 : 0);
        chip.is_cur[s] = (uint8_t)(p[6] & 1u);
        chip.is_last[s] = (uint8_t)((p[6] >> 1) & 1u);
        chip.crc[s] = u35(p + 7);
        chip.kb[s] = (uint16_t)u14(p + 12);
        chip.seq[s] = (uint16_t)u14(p + 14);
        chip.ver[s] = (uint16_t)u16_3(p + 16);
        names_from(chip.name[s], chip.maker[s], p + 19, n - 19u);
        if (!chip.used[s])
            chip.stored[s] = 0;
        if ((int32_t)s != ui.rate_slot)  /* (v5; a rating changed here and not sent yet stays as it is) */
            chip.rating[s] = (uint8_t)(chip.used[s] ? (p[6] >> 2) & 3u : 0u);
        ui.redraw = 1;
        break;
    case CMD_SLOTX:                      /* (v4) slot, KiB taken in the chip (2), format */
        if (n < 8u || p[4] >= MAX_SLOTS)
            break;
        chip.stored[p[4]] = (uint16_t)u14(p + 5);
        ui.redraw = 1;
        break;
    case CMD_SPACE:                      /* (v4) free KiB (2), total KiB (2) */
        if (n < 8u)
            break;
        chip.free_kb = u14(p + 4);
        chip.total_kb = u14(p + 6);
        if (!ui.placed) {                /* (SPACE ends the first list: every SLOT is in) */
            ui.placed = 1;
            view_build();
            place_sel();
            view_refresh();              /* (that slot not shown: the first one shown) */
        }
        ui.redraw = 1;
        break;
    case CMD_STATUS:                     /* code, text */
        if (n < 5u)
            break;
        {
            char t[44];
            text_from(t, p + 5, n - 5u, 40);
            if (st.on) {                 /* the store program's */
                store_status(p[4], t);
                break;
            }
            if (st.opening && p[4] == 2u)    /* the chip could not hand over: the library stays */
                st.opening = 0;
            chip.busy = (uint8_t)(p[4] == 1u);
            ui.move_wait = 0;            /* (a SWAP's answer: the next may go) */
            if (p[4] == 2u)              /* (the work failed: a press kept for after it is dropped) */
                ui.later = -1;
            /* (a rating's "Rated..." once the selection left that slot: old news, not shown) */
            if (!(ui.ask == CMD_RATE && p[4] == 0u && ui.sel != ui.ask_slot))
                set_status(t[0] ? t : (p[4] == 2u ? "Error" : "OK"),
                           p[4] == 2u ? C_ERR : p[4] == 1u ? C_WARN : C_OK);
            if (ui.ask && p[4] == 1u) {  /* (working on it: it may take longer) */
                ui.ask_until = plat_ms() + ASK_WORK_MS;
            } else if (ui.ask) {
                if (ui.ask == CMD_SORT)  /* the slots moved: the show made again, the selection on its firmware */
                    sort_done();
                ui.ask = 0;
            }
        }
        break;
    case CMD_LOGLINE:                    /* (v4) line, text: line 0 starts the log over */
        if (n < 5u)
            break;
        {
            char t[64];
            uint32_t i, k = 0;
            for (i = 5; i < n && k < sizeof t - 1u; i++)
                if (p[i] >= 0x20u && p[i] < 0x7Fu)
                    t[k++] = (char)p[i];
            t[k] = 0;
            if (p[4] == 0u)
                chiplog.n = 0;
            log_add(k ? t : " ");
            if (ui.log)
                ui.redraw = 1;
        }
        break;
    default:
        break;
    }
    return 1;
}

/* ---------------------------------------------------------------- sound --- */
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    uint32_t i;
    (void)master_q12;
    for (i = 0; i < 2u * n; i++)         /* no sound */
        lr[i] = 0;
}

void app_panic(void) {}

void app_init(void) { chip_reset(); }

/* ---------------------------------------------------------------- controls --- */
/* the selection d places on among the slots shown (round at the ends) */
static void move_sel(int32_t d)
{
    int32_t n = ui.nvis, p;
    if (!n || !d)
        return;
    p = view_pos(ui.sel);
    if (p < 0)
        p = 0;
    p = (p + d) % n;
    if (p < 0)
        p += n;
    sel_to(ui.vis[p]);
    ui.confirm_btn = -1;
    if (ui.later >= 0) {                 /* a press kept for after the chip's work: it was for the slot left */
        ui.later = -1;
        set_status("Cancelled", C_GRAY);
    } else if (!chip.busy)               /* the status was about the slot left (a question too); the chip's */
        set_status("", C_GRAY);          /* progress stays while it works */
}

/* the selected slot is among those shown (a show may hold none) */
static int sel_shown(void) { return view_pos(ui.sel) >= 0; }

/* ---------------------------------------------------------------- ratings --- */
/* a rating changed here goes to the chip now (before any other command: the chip takes them in order) */
static void rate_flush(void)
{
    uint8_t f[2];
    if (ui.rate_slot < 0)
        return;
    f[0] = (uint8_t)ui.rate_slot;
    f[1] = chip.rating[ui.rate_slot];
    ui.rate_slot = -1;
    if (send_cmd(CMD_RATE, f, 2) == 0) {
        ui.ask = CMD_RATE;
        ui.ask_slot = f[0];
        ui.ask_until = plat_ms() + ASK_WAIT_MS;
    }
}

/* ENV: the selected slot's next rating (none, 1, 2, 3, none...), sent once the presses stop */
static void rate_next(void)
{
    int32_t s = ui.sel;
    static const char *const SAY[RATING_MAX + 1u] = {"No rating", "1 star", "2 stars", "3 stars"};
    if (!chip.known[s] || !chip.used[s]) {
        set_status("Nothing to rate", C_ERR);
        return;
    }
    if (ui.rate_slot >= 0 && ui.rate_slot != s)
        rate_flush();
    chip.rating[s] = (uint8_t)((chip.rating[s] + 1u) % (RATING_MAX + 1u));
    ui.rate_slot = s;
    ui.rate_at = plat_ms() + RATE_SEND_MS;
    ui.confirm_btn = -1;
    set_status(SAY[chip.rating[s]], C_WARN);
}

/* ARP: the next show */
static void show_next(void)
{
    static const char *const SAY[SHOW_N] = {"Showing all slots", "Best rated first", "1 star or more",
                                            "2 stars or more", "3 stars only"};
    ui.show = (uint8_t)((ui.show + 1u) % SHOW_N);
    ui.confirm_btn = -1;
    view_refresh();
    set_status(SAY[ui.show], C_GRAY);
}

/* GLO, pressed twice: the slots themselves sorted by rating in the chip (SORT) */
static void sort_slots(void)
{
    rate_flush();
    ui.follow = (uint8_t)(chip.used[ui.sel] ? 1 : 0);
    ui.follow_crc = chip.crc[ui.sel];
    ui.follow_seq = chip.seq[ui.sel];
    if (send_cmd(CMD_SORT, 0, 0) != 0)
        return;
    ui.ask = CMD_SORT;
    ui.ask_until = plat_ms() + ASK_WAIT_MS;
    set_status("Sorting...", C_WARN);
}

/* ---------------------------------------------------------------- move (list view) --- */
static void move_end(const char *why)
{
    ui.move = 0;
    set_status(why, C_GRAY);
    ui.redraw = 1;
}

/* the slot being moved, one place up (d < 0) or down: it trades places with its neighbour, in the chip by SWAP;
 * one at a time (the chip's answer first), no wrap at the ends */
static void move_step(int32_t d)
{
    uint8_t f[2];
    int32_t to;
    if (!d || ui.move_wait)
        return;
    to = ui.sel + (d < 0 ? -1 : 1);
    if (to < 0 || to >= chip.nslots)
        return;
    rate_flush();
    f[0] = (uint8_t)ui.sel;
    f[1] = (uint8_t)to;
    if (send_cmd(CMD_SWAP, f, 2) != 0)
        return;
    swap_local(ui.sel, to);
    sel_to(to);
    ui.move_wait = 1;
    ui.move_until = plat_ms() + SWAP_WAIT_MS;
}

/* 1 when button b was already pressed once within CONFIRM_MS: the action may go */
static int confirmed(int32_t b, const char *question)
{
    uint32_t now = plat_ms();
    if (ui.confirm_btn == b && now < ui.confirm_until) {
        ui.confirm_btn = -1;
        return 1;
    }
    ui.confirm_btn = b;
    ui.confirm_until = now + CONFIRM_MS;
    set_status(question, C_WARN);
    return 0;
}

/* ---------------------------------------------------------------- rename --- */
static void edit_start(void)
{
    uint32_t i;
    int32_t s = ui.sel;
    for (i = 0; i < NAME_MAX; i++)
        ui.ename[i] = ' ';
    ui.ename[NAME_MAX] = 0;
    for (i = 0; i < NAME_MAX && chip.name[s][i]; i++)
        ui.ename[i] = chip.name[s][i];
    ui.ecur = 0;
    ui.edit = 1;
    ui.confirm_btn = -1;
    set_status("Rename: SAVE keeps it", C_WARN);
}

static void edit_letter(int32_t d)
{
    int32_t n = (int32_t)sizeof LETTERS - 1, k = 0;
    while (k < n && LETTERS[k] != ui.ename[ui.ecur])
        k++;
    if (k == n)
        k = 0;
    k = (k + d) % n;
    if (k < 0)
        k += n;
    ui.ename[ui.ecur] = LETTERS[k];
    ui.redraw = 1;
}

static void edit_press(int32_t b)
{
    int32_t i;
    if (b == B_OCTDN || b == B_OCTUP) {
        ui.ecur += b == B_OCTUP ? 1 : -1;
        if (ui.ecur < 0)
            ui.ecur = 0;
        if (ui.ecur > (int32_t)NAME_MAX - 1)
            ui.ecur = (int32_t)NAME_MAX - 1;
    } else if (b == B_REC) {             /* delete: the rest moves left */
        for (i = ui.ecur; i < (int32_t)NAME_MAX - 1; i++)
            ui.ename[i] = ui.ename[i + 1];
        ui.ename[NAME_MAX - 1u] = ' ';
    } else if (b == B_PLAY) {            /* insert a space: the rest moves right */
        for (i = (int32_t)NAME_MAX - 1; i > ui.ecur; i--)
            ui.ename[i] = ui.ename[i - 1];
        ui.ename[ui.ecur] = ' ';
    } else if (b == B_SAVE) {
        uint8_t d[1 + NAME_MAX];
        uint32_t n = NAME_MAX, k;
        while (n && ui.ename[n - 1u] == ' ')
            n--;
        if (!n) {
            set_status("The name is empty", C_ERR);
            return;
        }
        d[0] = (uint8_t)ui.sel;
        for (k = 0; k < n; k++)
            d[1 + k] = (uint8_t)ui.ename[k];
        ui.edit = 0;
        if (send_cmd(CMD_RENAME, d, 1u + n) == 0)
            set_status("Renaming...", C_WARN);
    } else if (b == B_EDIT || b == B_HOME || b == B_SEL) {
        ui.edit = 0;
        set_status("Cancelled", C_GRAY);
    }
    ui.redraw = 1;
}

/* ---------------------------------------------------------------- the chip's log (FX) --- */
static void log_scroll(int32_t d)
{
    int32_t max = (int32_t)chiplog.n - LOG_ROWS;
    ui.ltop += d;
    if (ui.ltop > max)
        ui.ltop = max;
    if (ui.ltop < 0)
        ui.ltop = 0;
    ui.redraw = 1;
}

static void log_open(void)
{
    if (!chip.linked) {
        set_status("No chip", C_ERR);
        return;
    }
    if (chip.busy) {
        set_status("Please wait...", C_WARN);
        return;
    }
    chiplog.n = 0;
    ui.ltop = 0;
    ui.confirm_btn = -1;
    if (send_cmd(CMD_LOG, 0, 0) != 0)
        return;
    ui.log = 1;
    set_status("Chip log", C_GRAY);
}

static void press(int32_t b)
{
    uint8_t s = (uint8_t)ui.sel;
    if (ui.edit) {
        edit_press(b);
        return;
    }
    if (ui.log) {                        /* the log: FX, SEL or HOME closes it */
        if (b == B_FX || b == B_SEL || b == B_HOME) {
            ui.log = 0;
            set_status("", C_GRAY);
        }
        return;
    }
    if (b == B_FX && !ui.move) {
        log_open();
        return;
    }
    if (ui.move) {                       /* moving: SEQ (or SEL, HOME, EDIT) ends it, the rest waits */
        if (b == B_SEQ || b == B_SEL || b == B_HOME || b == B_EDIT)
            move_end("Done");
        return;
    }
    if (b == B_SEL) {                    /* the view: always allowed */
        ui.view ^= 1u;
        ui.redraw = 1;
        return;
    }
    if (b == B_ARP) {                    /* what is shown: always allowed */
        show_next();
        return;
    }
    if (!chip.linked) {
        set_status("No chip", C_ERR);
        return;
    }
    if (chip.busy) {
        /* the chip works (keeping the current firmware at the library's opening: seconds): PLAY, SAVE, REC and
         * HOME are kept and done once it is free (app_frame); until 2026-12-10 they were dropped, and the
         * "Ready" that followed looked like the end of a SAVE never sent */
        static const char *const NAMES[NB] = {[B_PLAY] = "PLAY", [B_SAVE] = "SAVE", [B_REC] = "REC",
                                              [B_HOME] = "HOME"};
        if (b < NB && NAMES[b]) {
            char t[32];
            t[0] = 0;
            str_cat(t, NAMES[b]);
            str_cat(t, " once the chip is free");
            ui.later = b;
            ui.later_slot = ui.sel;
            set_status(t, C_WARN);
        } else
            set_status("Please wait...", C_WARN);
        return;
    }
    if (b == B_LFO) {                    /* the store */
        rate_flush();
        store_open();
        return;
    }
    if (b == B_GLO) {                    /* the slots sorted by rating, in the chip */
        if (confirmed(b, "Sort by rating? Press GLO again"))
            sort_slots();
        return;
    }
    if (b != B_HOME && !sel_shown()) {   /* (a show with no slot in it: nothing selected) */
        set_status("None shown: ARP changes it", C_ERR);
        return;
    }
    if (b == B_ENV) {
        rate_next();
        return;
    }
    rate_flush();                        /* (a rating not sent yet goes first) */
    if (b == B_HOME) {                   /* back to the current firmware, nothing stored */
        uint8_t cur = SLOT_CURRENT;
        if (!chip.has_current) {
            set_status("No current firmware", C_ERR);
            return;
        }
        if (send_cmd(CMD_LOAD, &cur, 1) == 0)
            set_status("Back to current...", C_WARN);
    } else if (b == B_PLAY) {
        if (!chip.known[s]) {            /* its details never arrived: it may hold a firmware */
            set_status("Slot not read yet", C_ERR);
            return;
        }
        if (!chip.used[s]) {
            set_status("Empty slot", C_ERR);
            return;
        }
        if (send_cmd(CMD_LOAD, &s, 1) == 0)
            set_status("Loading...", C_WARN);
    } else if (b == B_SAVE) {
        if (!chip.has_current) {
            set_status("No current firmware", C_ERR);
            return;
        }
        /* only a slot known to be empty is written at once: a used one, or one whose details never arrived
         * (shown "..."), asks first */
        if ((chip.used[s] || !chip.known[s]) && !confirmed(b, "Replace? Press SAVE again"))
            return;
        if (send_cmd(CMD_SAVE, &s, 1) == 0)
            set_status("Saving...", C_WARN);
    } else if (b == B_REC) {
        if (chip.known[s] && !chip.used[s]) {
            set_status("Already empty", C_GRAY);
            return;
        }
        if (!confirmed(b, "Clear? Press REC again"))
            return;
        if (send_cmd(CMD_ERASE, &s, 1) == 0)
            set_status("Clearing...", C_WARN);
    } else if (b == B_EDIT) {
        if (!chip.known[s] || !chip.used[s]) {
            set_status("Nothing to rename", C_ERR);
            return;
        }
        edit_start();
    } else if (b == B_SEQ) {             /* move the slot (list view, every slot shown in slot order) */
        if (ui.view) {
            set_status("Moving: in the list (SEL)", C_GRAY);
            return;
        }
        if (ui.show != SHOW_ALL) {
            set_status("Moving: all slots (ARP)", C_GRAY);
            return;
        }
        if (!chip.known[s]) {
            set_status("Slot not read yet", C_ERR);
            return;
        }
        ui.move = 1;
        ui.move_wait = 0;
        ui.confirm_btn = -1;
        set_status("Move: turn or OCT, SEQ ends", C_WARN);
        ui.redraw = 1;
    }
}

static void input(void)
{
    uint32_t btn, k, lit = 0;
    int32_t e;
    if (store_shown()) {                 /* the store's pages: their own controls */
        store_input();
        return;
    }
    btn = plat_buttons();
    e = plat_enc(EN_SELECT) + plat_enc(EN_PRESET);
    if (ui.edit && (!chip.linked || chip.busy))  /* the link went down: no rename */
        ui.edit = 0;
    if (ui.move && (!chip.linked || chip.busy || ui.view))
        ui.move = 0;
    if (ui.move_wait && plat_ms() >= ui.move_until) {   /* no answer to a SWAP: the list asked again */
        ui.move_wait = 0;
        if (chip.linked)
            send_cmd(CMD_LIST, 0, 0);
    }
    if (ui.log) {
        if (e)
            log_scroll(e);
    } else if (ui.edit) {
        if (e)
            edit_letter(e);
    } else if (ui.move) {
        move_step(e);
    } else {
        move_sel(e);
    }
    for (k = 0; k < NB; k++) {
        uint32_t bit = 1u << k;
        if (!(btn & bit) || (ui.btn & bit))
            continue;
        if (ui.log && (k == B_OCTDN || k == B_OCTUP))
            log_scroll(k == B_OCTDN ? -LOG_ROWS : LOG_ROWS);
        else if (ui.edit && (k == B_OCTDN || k == B_OCTUP))
            press((int32_t)k);
        else if (ui.move && (k == B_OCTDN || k == B_OCTUP))
            move_step(k == B_OCTDN ? -1 : 1);
        else if (k == B_OCTDN)
            move_sel(-1);
        else if (k == B_OCTUP)
            move_sel(1);
        else if (k == B_PLAY || k == B_SAVE || k == B_REC || k == B_HOME || k == B_SEL || k == B_EDIT ||
                 k == B_SEQ || k == B_FX || k == B_ENV || k == B_ARP || k == B_GLO || k == B_LFO)
            press((int32_t)k);
    }
    ui.btn = btn;
    if (ui.confirm_btn >= 0 && plat_ms() >= ui.confirm_until) {
        ui.confirm_btn = -1;
        set_status("Cancelled", C_GRAY);
    }
    /* the buttons that do something now, lit */
    lit = 1u << B_SEL;
    if (ui.log) {
        lit = 1u << B_FX | 1u << B_SEL | 1u << B_HOME | 1u << B_OCTDN | 1u << B_OCTUP;
    } else if (ui.edit) {
        lit = 1u << B_SAVE | 1u << B_REC | 1u << B_PLAY | 1u << B_EDIT | 1u << B_HOME;
    } else if (ui.move) {
        lit = 1u << B_SEQ | 1u << B_OCTDN | 1u << B_OCTUP;
    } else {
        lit |= 1u << B_ARP;
        if (chip.linked && !chip.busy) {
            int shown = sel_shown();
            if (shown && chip.used[ui.sel])
                lit |= 1u << B_PLAY | 1u << B_REC | 1u << B_EDIT | 1u << B_ENV;
            if (shown && chip.has_current)
                lit |= 1u << B_SAVE;
            if (chip.has_current)
                lit |= 1u << B_HOME;
            if (!ui.view && ui.show == SHOW_ALL && chip.known[ui.sel])
                lit |= 1u << B_SEQ;
            lit |= 1u << B_FX | 1u << B_GLO | 1u << B_LFO;
        }
    }
    plat_glow(1);
    plat_leds(lit | btn, 0);
}

void app_input_only(void) { input(); }

/* ---------------------------------------------------------------- boot screen --- */
#include "splash_img.inc"                /* splash_pal, splash_rle: brand/brand.py */

/* Switcher's boot screen (brand/splash.png), drawn in bands of the canvas's height */
void app_splash(void)
{
    uint32_t i = 0, run = 0, band = CV_MAX / 240u, h, y0 = 0, x = 0, y = 0;
    uint16_t c = 0;
    if (band > 240u)
        band = 240u;
    h = band;
    cv_begin(240, h, splash_pal[0]);
    while (y < 240u) {
        if (!run) {
            if (i + 1u >= sizeof splash_rle)
                break;
            run = splash_rle[i] + 1u;
            c = splash_pal[splash_rle[i + 1u] & 31u];
            i += 2u;
        }
        cv_pset((int32_t)x, (int32_t)(y - y0), c);
        run--;
        if (++x == 240u) {
            x = 0;
            if (++y - y0 == h) {                     /* a band done: to the screen, then the next */
                cv_blit(0, y0);
                y0 = y;
                h = 240u - y0 < band ? 240u - y0 : band;
                if (h)
                    cv_begin(240, h, splash_pal[0]);
            }
        }
    }
}

/* ---------------------------------------------------------------- drawing --- */
/* a rectangle with rounded corners (radius 3) on the background bg */
static void round_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c, uint16_t bg)
{
    static const uint8_t CUT[3] = {2, 1, 1};   /* pixels taken off each corner, row by row */
    int32_t i, k;
    cv_rect(x, y, w, h, c);
    for (i = 0; i < 3; i++)
        for (k = 0; k < CUT[i]; k++) {
            cv_pset(x + k, y + i, bg);
            cv_pset(x + w - 1 - k, y + i, bg);
            cv_pset(x + k, y + h - 1 - i, bg);
            cv_pset(x + w - 1 - k, y + h - 1 - i, bg);
        }
}

/* RGB565 a over b, k/16 of a */
static uint16_t mix(uint16_t a, uint16_t b, uint32_t k)
{
    uint32_t r = ((uint32_t)(a >> 11) * k + (uint32_t)(b >> 11) * (16u - k)) / 16u;
    uint32_t g = ((uint32_t)(a >> 5 & 63u) * k + (uint32_t)(b >> 5 & 63u) * (16u - k)) / 16u;
    uint32_t bl = ((uint32_t)(a & 31u) * k + (uint32_t)(b & 31u) * (16u - k)) / 16u;
    return (uint16_t)(r << 11 | g << 5 | bl);
}

#define STAR_MAX 14                      /* the largest star drawn (pixels) */
/* how much of each pixel a five-pointed star (point up) covers in a d x d box, 0..16 (4 x 4 samples), kept for
 * the two last sizes asked */
static const uint8_t *star_cover(int32_t d)
{
    /* its ten corners for a radius of 1000, outer and inner, from the top point clockwise */
    static const int16_t P[10][2] = {{0, -1000}, {225, -309}, {951, -309}, {363, 118}, {588, 809},
                                     {0, 382}, {-588, 809}, {-363, 118}, {-951, -309}, {-225, -309}};
    static struct {
        int32_t d;
        uint8_t k[STAR_MAX * STAR_MAX];
    } c[2];
    static uint32_t next;
    int32_t px, py, sx, sy, i, j, w;
    for (w = 0; w < 2; w++)
        if (c[w].d == d)
            return c[w].k;
    w = (int32_t)(next++ & 1u);
    c[w].d = d;
    for (py = 0; py < d; py++)
        for (px = 0; px < d; px++) {
            uint32_t k = 0;
            for (sy = 0; sy < 4; sy++)
                for (sx = 0; sx < 4; sx++) {
                    /* the sample in the star's units: the box spans -1000..1000, the star's height (-1000..809)
                     * centred in it */
                    int32_t qx = (px * 8 + sx * 2 + 1 - 4 * d) * 250 / d;
                    int32_t qy = (py * 8 + sy * 2 + 1 - 4 * d) * 250 / d - 95;
                    int in = 0;
                    for (i = 0, j = 9; i < 10; j = i++)
                        if ((P[i][1] > qy) != (P[j][1] > qy) &&
                            qx < P[i][0] + (P[j][0] - P[i][0]) * (qy - P[i][1]) / (P[j][1] - P[i][1]))
                            in ^= 1;
                    k += (uint32_t)in;
                }
            c[w].k[py * d + px] = (uint8_t)k;
        }
    return c[w].k;
}

/* n stars of total (the rest dim, total 0: n only), d pixels each, 2 apart, from (x, y) on bg; returns the width */
static int32_t stars(int32_t x, int32_t y, int32_t d, uint32_t n, uint32_t total, uint16_t bg)
{
    const uint8_t *k;
    uint32_t i, m = total ? total : n;
    int32_t px, py;
    if (d > STAR_MAX)
        d = STAR_MAX;
    k = star_cover(d);
    for (i = 0; i < m; i++) {
        uint16_t c = i < n ? C_WARN : C_LINE;
        for (py = 0; py < d; py++)
            for (px = 0; px < d; px++) {
                uint32_t a = k[py * d + px];
                if (a)
                    cv_pset(x + (int32_t)i * (d + 2) + px, y + py, a >= 16u ? c : mix(c, bg, a));
            }
    }
    return m ? (int32_t)m * (d + 2) - 2 : 0;
}

/* a filled tag (black text on the colour); returns its width */
static int32_t badge(int32_t x, int32_t y, const char *s, uint16_t c, uint16_t bg)
{
    int32_t w = text_w(&FONT_XS, s) + 10;
    round_rect(x, y, w, 15, c, bg);
    cv_text(x + 5, y, &FONT_XS, s, C_BLACK);
    return w;
}

/* a text cut to width w (with dots) */
static void text_fit(int32_t x, int32_t y, const felucca_font_t *f, const char *s, uint16_t c, int32_t w)
{
    char t[48];
    uint32_t n;
    str_copy(t, s, sizeof t - 1u);
    if (text_w(f, t) <= w) {
        cv_text(x, y, f, t, c);
        return;
    }
    for (n = 0; t[n]; n++)
        ;
    while (n > 1u) {
        t[--n] = 0;
        t[n - 1u] = '.';
        if (text_w(f, t) <= w)
            break;
    }
    cv_text(x, y, f, t, c);
}

/* the slots are drawn once the whole first list is in and the selection is on the current firmware's slot
 * (drawn earlier, the selection showed on slot 1, then jumped) */
static int list_shown(void)
{
    return chip.linked && ui.placed;
}

/* the battery, in the stock firmware's 0-3 bars, from the FM-1's own reading (ADC channel 3, its divider:
 * plat_battery_raw; the thresholds and the 4 counts of hysteresis are fm1-base's plat_battery). Not plat_battery
 * itself: it says 4 (USB power) whenever a USB host has configured the FM-1, and here that host is the chip, which
 * gives no power (its 5 V pin is not wired: the FM-1 runs on its cell). -1: not read yet */
#define BATT_X 217                     /* the icon's left edge, header line 2 (19 wide with its tip: its right edge
                                        * under the chip's light) */
static int8_t bat_level = -1;

static void battery_poll(void)
{
    static const int16_t AT[3] = {531, 561, 591};
    int32_t raw = plat_battery_raw();
    int8_t b = bat_level;
    if (!raw)
        return;
    if (b < 0)
        b = (int8_t)((raw >= AT[0]) + (raw >= AT[1]) + (raw >= AT[2]));
    while (b < 3 && raw >= AT[b] + 4)
        b++;
    while (b > 0 && raw < AT[b - 1] - 4)
        b--;
    if (b != bat_level) {
        bat_level = b;
        ui.redraw = 1;
    }
}

/* the battery icon: a cell with its tip and up to 3 bars (green, the last one yellow; empty: a red outline; not read
 * yet: dim) */
static void draw_battery(int32_t x, int32_t y)
{
    int32_t i;
    uint16_t o = bat_level < 0 ? C_LINE : bat_level == 0 ? C_ERR : C_GRAY;
    cv_rect(x, y, 18, 1, o);
    cv_rect(x, y + 8, 18, 1, o);
    cv_rect(x, y, 1, 9, o);
    cv_rect(x + 17, y, 1, 9, o);
    cv_rect(x + 18, y + 2, 1, 5, o);
    for (i = 0; i < bat_level; i++)
        cv_rect(x + 2 + i * 5, y + 2, 4, 5, bat_level == 1 ? C_WARN : C_OK);
}

/* the header: title, position, the current firmware, the chip's state, the battery */
static void draw_header(void)
{
    char t[40], n[8];
    cv_begin(240, 34, C_BG);
    {
        const char *title = ui.log ? "CHIP LOG" : ui.view ? "LIBRARY" : "LIST";
        int32_t x = 10 + text_w(&FONT_B, title) + 8;
        cv_text(10, 2, &FONT_B, title, C_WHITE);
        if (!ui.log && ui.show == SHOW_BEST)                    /* the show (ARP) by the title */
            cv_text(x, 3, &FONT_XS, "BY RATING", C_WARN);
        else if (!ui.log && ui.show != SHOW_ALL) {
            x += stars(x, 5, 10, show_min(), 0, C_BG) + 2;
            if (show_min() < RATING_MAX)
                cv_text(x, 3, &FONT_XS, "+", C_WARN);
        }
    }
    if (ui.log && chiplog.n) {                                  /* the log: its last line shown / lines */
        uint32_t last = (uint32_t)ui.ltop + LOG_ROWS;
        t[0] = 0;
        uint_text(last < chiplog.n ? last : chiplog.n, n);
        str_cat(t, n);
        str_cat(t, " / ");
        uint_text(chiplog.n, n);
        str_cat(t, n);
        cv_text(222 - text_w(&FONT_B, t), 2, &FONT_B, t, C_GRAY);
    } else if (!ui.log && list_shown() && ui.nvis && sel_shown()) {   /* the place among those shown */
        t[0] = 0;
        uint_text((uint32_t)view_pos(ui.sel) + 1u, n);
        str_cat(t, n);
        str_cat(t, " / ");
        uint_text((uint32_t)ui.nvis, n);
        str_cat(t, n);
        cv_text(222 - text_w(&FONT_B, t), 2, &FONT_B, t, slot_color(ui.sel));
    }
    cv_rect(230, 7, 6, 6, chip.linked ? C_OK : C_ERR);          /* the chip: a light */
    t[0] = 0;
    str_cat(t, "Current: ");
    str_cat(t, chip.has_current ? (chip.current[0] ? chip.current : "(no name)") : "-");
    if (chip.has_current)
        cv_rect(10, 23, 4, 8, accent(chip.cur_crc));
    if (chip.linked && chip.total_kb) {                         /* the room left in the chip, as "7.4 MB free" */
        char f[24];
        uint32_t tenths = chip.free_kb * 10u / 1024u;
        int32_t w;
        uint_text(tenths / 10u, f);
        n[0] = '.';
        n[1] = (char)('0' + tenths % 10u);
        n[2] = 0;
        str_cat(f, n);
        str_cat(f, " MB free");
        w = text_w(&FONT_XS, f);
        cv_text(BATT_X - 5 - w, 18, &FONT_XS, f, C_GRAY);
        text_fit(chip.has_current ? 18 : 10, 18, &FONT_XS, t, C_GRAY, BATT_X - 23 - w - 8);
    } else {
        text_fit(chip.has_current ? 18 : 10, 18, &FONT_XS, t, C_GRAY, BATT_X - 23);
    }
    draw_battery(BATT_X, 21);
    cv_rect(0, 33, 240, 1, C_LINE);
    cv_blit(0, 0);
}

/* the list view */
static void draw_list(void)
{
    int32_t r;
    char t[8];
    cv_begin(240, 144, C_BG);
    if (!list_shown()) {
        cv_text(16, 56, &FONT_S, chip.linked ? "Reading the library..." : "Waiting for the chip...", C_DIM);
        cv_blit(0, 36);
        return;
    }
    if (!ui.nvis) {
        cv_text(16, 48, &FONT_S, "No firmware with that", C_DIM);
        cv_text(16, 68, &FONT_S, "rating: ARP shows more", C_DIM);
        cv_blit(0, 36);
        return;
    }
    if (ui.top > ui.nvis - ROWS)                                 /* (the show grew shorter) */
        ui.top = ui.nvis - ROWS;
    if (ui.top < 0)
        ui.top = 0;
    for (r = 0; r < ROWS && ui.top + r < ui.nvis; r++) {
        int32_t s = ui.vis[ui.top + r], y = 2 + r * 20, nw = 130;
        int sel = s == ui.sel;
        uint16_t c = slot_color(s);
        if (sel && ui.move) {                                    /* the slot being moved: outlined */
            round_rect(4, y, 232, 19, C_WARN, C_BG);
            round_rect(5, y + 1, 230, 17, C_ROW, C_WARN);
        } else if (sel) {
            round_rect(4, y, 232, 19, C_ROW, C_BG);
        }
        cv_rect(8, y + 4, sel ? 4 : 3, 11, c);                  /* the firmware's chip */
        two_digits((uint32_t)s + 1u, t);
        cv_text(18, y + 1, &FONT_S, t, sel ? C_WHITE : C_GRAY);
        if (chip.used[s] && chip.rating[s]) {                   /* the stars, right of the name */
            int32_t w = (int32_t)chip.rating[s] * 11 - 2;
            stars(176 - w, y + 5, 9, chip.rating[s], 0, sel ? C_ROW : C_BG);
            nw = 176 - w - 6 - 44;
        }
        if (!chip.known[s])
            cv_text(44, y + 1, &FONT_S, "...", C_DIM);
        else if (!chip.used[s])
            cv_text(44, y + 1, &FONT_S, "empty", C_DIM);
        else
            text_fit(44, y + 1, &FONT_S, chip.name[s], sel ? C_WHITE : C_AMB, nw);
        if (sel && ui.move)
            badge(186, y + 2, "MOVE", C_WARN, C_ROW);
        else if (chip.used[s] && chip.is_cur[s])
            badge(180, y + 2, "ACTIVE", c, sel ? C_ROW : C_BG);
        else if (chip.used[s] && sel) {
            char k[12];
            uint_text(chip.kb[s], k);
            str_cat(k, " KB");
            cv_text(228 - text_w(&FONT_XS, k), y + 2, &FONT_XS, k, C_GRAY);
        }
    }
    cv_blit(0, 36);
}

/* one information row of the card: label on the left, value on the right */
static void info_row(int32_t y, const char *label, const char *value, uint16_t c)
{
    cv_text(26, y, &FONT_XS, label, C_GRAY);
    cv_text(214 - text_w(&FONT_S, value), y - 1, &FONT_S, value, c);
}

/* the rename card: the name, the letter being changed underlined */
static void draw_rename(void)
{
    char t[NAME_MAX + 1];
    int32_t s = ui.sel, x, w, i;
    uint16_t c = slot_color(s);
    cv_begin(240, 144, C_BG);
    round_rect(10, 2, 220, 138, c, C_BG);
    round_rect(12, 4, 216, 134, C_CARD, c);
    cv_rect(12, 4, 216, 3, c);
    two_digits((uint32_t)s + 1u, t);
    cv_text(22, 12, &FONT_L, t, c);
    badge(156, 14, "RENAME", C_WARN, C_CARD);
    for (i = 0; i < (int32_t)NAME_MAX; i++)                     /* the letters before the cursor: its x */
        t[i] = ui.ename[i];
    t[NAME_MAX] = 0;
    t[ui.ecur] = 0;
    x = 26 + text_w(&FONT_S, t);
    t[0] = ui.ename[ui.ecur] == ' ' ? '_' : ui.ename[ui.ecur];
    t[1] = 0;
    w = text_w(&FONT_S, t);
    cv_rect(x - 1, 50, w + 2, 18, C_ROW);                       /* the letter being changed: a box */
    for (i = 0; i < (int32_t)NAME_MAX; i++)
        t[i] = ui.ename[i];
    t[NAME_MAX] = 0;
    cv_text(26, 52, &FONT_S, t, C_WHITE);
    cv_rect(x, 69, w, 2, C_WARN);                               /* and underlined */
    cv_text(26, 84, &FONT_XS, "Encoders: letter   OCT- / OCT+: move", C_GRAY);
    cv_text(26, 99, &FONT_XS, "REC: delete   PLAY: insert a space", C_GRAY);
    cv_text(26, 114, &FONT_XS, "SAVE: keep   EDIT / HOME: cancel", C_GRAY);
    cv_blit(0, 36);
}

/* the page view: one card per slot */
static void draw_page(void)
{
    char t[24];
    int32_t s = ui.sel;
    uint16_t c;
    cv_begin(240, 144, C_BG);
    if (!list_shown()) {
        cv_text(16, 56, &FONT_S, chip.linked ? "Reading the library..." : "Waiting for the chip...", C_DIM);
        cv_blit(0, 36);
        return;
    }
    if (!ui.nvis) {
        cv_text(16, 48, &FONT_S, "No firmware with that", C_DIM);
        cv_text(16, 68, &FONT_S, "rating: ARP shows more", C_DIM);
        cv_blit(0, 36);
        return;
    }
    c = slot_color(s);
    round_rect(10, 2, 220, 138, c, C_BG);                       /* the outline */
    round_rect(12, 4, 216, 134, C_CARD, c);                     /* the card */
    cv_rect(12, 4, 216, 3, c);                                  /* the top band */
    two_digits((uint32_t)s + 1u, t);
    cv_text(22, 12, &FONT_L, t, c);                             /* the big number */
    if (!chip.known[s]) {
        cv_text(70, 22, &FONT_S, "...", C_DIM);
    } else if (!chip.used[s]) {
        badge(168, 14, "EMPTY", C_DIM, C_CARD);
        cv_text(26, 58, &FONT_M, "Empty", C_GRAY);
        cv_text(26, 92, &FONT_XS, "SAVE: store the current", C_GRAY);
        cv_text(26, 108, &FONT_XS, "firmware here", C_GRAY);
    } else {
        t[0] = '#';                                             /* the save order, small, by the number */
        uint_text(chip.seq[s], t + 1);
        cv_text(64, 26, &FONT_XS, t, C_GRAY);
        if (chip.is_cur[s])
            badge(164, 14, "ACTIVE", c, C_CARD);
        stars(214 - (int32_t)RATING_MAX * 14 + 2, 32, 12, chip.rating[s], RATING_MAX, C_CARD);   /* (ENV) */
        text_fit(26, 46, &FONT_M, chip.name[s], C_WHITE, 192);   /* the name the firmware gives itself */
        text_fit(26, 70, &FONT_XS, chip.maker[s][0] ? chip.maker[s] : "unknown maker", C_GRAY, 192);
        cv_rect(26, 87, 188, 1, C_LINE);
        version_text(chip.ver[s], t);
        info_row(92, "VERSION", t, C_WHITE);
        uint_text(chip.kb[s], t);
        if (chip.stored[s]) {                                   /* (v4) what it takes in the chip */
            char k[8];
            str_cat(t, " / ");
            uint_text(chip.stored[s], k);
            str_cat(t, k);
            str_cat(t, " KB");
            info_row(107, "SIZE / STORED", t, C_WHITE);
        } else {
            str_cat(t, " KB");
            info_row(107, "SIZE", t, C_WHITE);
        }
        hex8(chip.crc[s], t);
        info_row(122, "FINGERPRINT", t, c);
    }
    cv_blit(0, 36);
}

/* the chip's log: LOG_ROWS lines from ui.ltop */
static void draw_log(void)
{
    int32_t r;
    cv_begin(240, 144, C_BG);
    if (!chiplog.n)
        cv_text(10, 56, &FONT_S, "No log yet (chip too old?)", C_DIM);
    for (r = 0; r < LOG_ROWS && ui.ltop + r < (int32_t)chiplog.n; r++) {
        const char *s = chiplog.line[ui.ltop + r];
        int head = s[0] != ' ' && s[0] != '-' && (s[0] < '0' || s[0] > '9');   /* "This start (s):"... */
        cv_text(7, 2 + r * 15, &FONT_XS, s, head ? C_AMB : C_WHITE);
    }
    cv_blit(0, 36);
}

/* the footer: the status, the page dots (page view), the help */
static void draw_footer(void)
{
    int32_t i, n = ui.nvis, x0;
    cv_begin(240, 60, C_BG);
    cv_rect(0, 0, 240, 1, C_LINE);
    text_fit(10, 5, &FONT_S, ui.status, ui.status_color ? ui.status_color : C_GRAY, 222);
    if (ui.view && chip.linked && n && !ui.edit && !ui.log) {   /* the dots: one per slot shown (7 px apart past 18;
                                                                 * not in the log opened from the page: its help is there) */
        int32_t step = n > 18 ? 7 : 12, dot = n > 18 ? 5 : 6;
        x0 = 120 - (n * step - (step - dot)) / 2;
        for (i = 0; i < n; i++) {
            int32_t s = ui.vis[i];
            uint16_t c = chip.used[s] ? accent(chip.crc[s]) : C_LINE;
            if (s == ui.sel)
                round_rect(x0 + i * step - 2, 26, dot + 4, 10, c, C_BG);
            else
                cv_rect(x0 + i * step, 28, dot, 6, chip.used[s] ? c : C_DIM);
        }
    }
    if (ui.log) {
        cv_text(10, 28, &FONT_XS, "Encoders: scroll  OCT- / OCT+: page", C_DIM);
        cv_text(10, 43, &FONT_XS, "FX / SEL: back", C_DIM);
    } else if (ui.move) {
        cv_text(10, 28, &FONT_XS, "Encoders or OCT- / OCT+: move it", C_DIM);
        cv_text(10, 43, &FONT_XS, "SEQ: done", C_DIM);
    } else if (!ui.view && !ui.edit) {                          /* (no dots in the list: three lines of help) */
        cv_text(10, 21, &FONT_XS, "SEL page  PLAY load  SAVE store  REC clear", C_DIM);
        cv_text(10, 33, &FONT_XS, "EDIT name  SEQ move  FX chip log  LFO store", C_DIM);
        cv_text(10, 45, &FONT_XS, "ENV rate  ARP show  GLO sort by rating", C_DIM);
    } else {
        cv_text(10, 43, &FONT_XS, ui.edit ? "" : "SEL list  PLAY load  SAVE store  EDIT name", C_DIM);
    }
    cv_blit(0, 180);
}

#include "store_page.c"

static void draw(void)
{
    if (store_shown()) {
        store_draw();
        return;
    }
    draw_header();
    if (ui.log)
        draw_log();
    else if (ui.edit)
        draw_rename();
    else if (ui.view)
        draw_page();
    else
        draw_list();
    draw_footer();
}

void app_ui_init(void)
{
    lcd_fill(0, 0, 240, 240, C_BG);
    set_status("", C_GRAY);
    ui.redraw = 1;
}

void app_frame(void)
{
    uint32_t now = plat_ms();
    input();
    battery_poll();
    /* the chip: HELLO every second until it answers, only one at a time in the queue (else they pile up before
     * the host listens); a new USB host = start over */
    if (chip.linked && plat_usb_session() != chip.session)
        chip_reset();
    if (store_shown())                   /* the store: its link, its timers */
        store_frame(now);
    /* (the store program answers HELLO too: with S_INFO, its pages) */
    if (!chip.linked && !st.on && now - chip.hello_at >= 1000u && plat_sysex_queued() == 0u) {
        uint8_t v = PROTO_VERSION;
        chip.hello_at = now;
        send_cmd(CMD_HELLO, &v, 1);
    }
    /* a rating, once its presses stop (not while the chip works or a SWAP waits: it goes after) */
    if (ui.rate_slot >= 0 && (int32_t)(now - ui.rate_at) >= 0 && chip.linked && !chip.busy && !ui.move_wait)
        rate_flush();
    /* a press kept while the chip worked: done now it is free (its question, if it asks one, comes now too) */
    if (ui.later >= 0 && chip.linked && !chip.busy && !ui.move_wait && !ui.ask && !ui.edit && !ui.log &&
        !ui.move) {
        int32_t b = ui.later;
        ui.later = -1;
        if (b == B_HOME || ui.sel == ui.later_slot)
            press(b);
    }
    /* RATE or SORT with no answer: a chip older than them (it ignores them); the list asked again shows the truth */
    if (ui.ask && (int32_t)(now - ui.ask_until) >= 0) {
        ui.ask = 0;
        ui.follow = 0;
        set_status("No answer: update the chip?", C_ERR);
        if (chip.linked)
            send_cmd(CMD_LIST, 0, 0);
    }
    if (ui.redraw) {
        ui.redraw = 0;
        draw();
    }
}
