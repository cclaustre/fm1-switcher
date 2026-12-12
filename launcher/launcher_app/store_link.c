/* SPDX-License-Identifier: MPL-2.0 */
/* The STORE pages, part 1: their state and the store program's frames (included by app.c, before app_sysex).
 * LFO in the library sends STORE: the chip's main firmware hands over to its store program, which has the WiFi
 * (tests/store-s3). The USB link drops and comes back with the store program on it: it answers HELLO with S_INFO.
 * Leaving (HOME) sends S_EXIT: the chip goes back to its main firmware, which answers HELLO with INFO, the library.
 * SysEx: ../PROTOCOL.md, "The store". Part 2 (controls, drawing): store_page.c. */

enum { S_STATE = 0x30, S_SCAN = 0x31, S_JOIN = 0x32, S_VIEW = 0x33, S_ROWS = 0x34, S_CARD = 0x35, S_INSTALL = 0x36,
       S_EXIT = 0x37, S_FORGET = 0x38, S_CATS = 0x39, S_RELOAD = 0x3A,
       S_INFO = 0x60, S_AP = 0x61, S_COUNT = 0x62, S_ROW = 0x63, S_CARDI = 0x64, S_DESC = 0x65, S_FILE = 0x66,
       S_CAT = 0x67 };
enum { W_NONE, W_JOINING, W_UP, W_FAILED };          /* S_INFO: the WiFi */
enum { K_NONE, K_LOADING, K_READY, K_FAILED };       /* S_INFO: the catalogue */
enum { SP_WAIT, SP_WIFI, SP_TEXT, SP_LIST, SP_CARD }; /* the page shown */
enum { SORT_POPULAR, SORT_NEWEST, SORT_AZ, SORT_N };
enum { T_PASS = 1, T_FILTER = 2 };                   /* what a text being typed is for */
#define CAT_ALL 0x7Fu
#define CAT_LIB 0x7Eu                    /* (S_VIEW) what the library holds, the updates first */
#define OPEN_MS 40000u                   /* STORE: the store program answers within this */
#define ROWS_RETRY_MS 1500u              /* rows asked and not all in: asked again */
#define AP_MAX 20u
#define SROWS 7                          /* catalogue rows on the screen */
#define WROWS 6                          /* networks on the screen */
#define TEXT_MAX 63u                     /* a WiFi password at most */
#define FILTER_MAX 20u
#define MARK_MAX 16u
#define CATS_MAX 16u
#define FILES_MAX 8u
#define DESC_MAX 480u
#define FILE_FIRST 0x7Fu                 /* S_INSTALL: the first file the chip can install */
/* S_ROW / S_CARDI flags */
#define RF_LIB 0x01u                     /* a slot holds that firmware */
#define RF_PC 0x02u                      /* no file the chip can install: install it from a computer */
#define RF_PRE 0x04u                     /* a pre-release */
#define RF_MULTI 0x08u                   /* several files */
#define RF_QUEUED 0x10u                  /* waiting to be installed */
#define RF_UPDATE 0x20u                  /* (with RF_LIB) another build than the catalogue's: an install updates that slot */
#define C_UPD RGB(110, 170, 255)         /* the UPDATE badge */

typedef struct {
    int32_t pos;                         /* its place in the view (-1: not here) */
    uint16_t fw;                         /* its entry in the catalogue */
    uint32_t stars;
    uint8_t flags;
    char name[31], author[25];
} srow_t;

static struct {
    uint8_t on;                          /* the store program answers on this USB session (S_INFO came) */
    uint8_t opening;                     /* STORE sent: the chip hands over (until S_INFO, an error or OPEN_MS) */
    uint32_t open_until;
    uint32_t session;                    /* plat_usb_session when S_INFO came */
    uint8_t wifi, cat, saved, ncats, free_slots, queue;
    uint16_t nfw;
    char ssid[33];
    uint8_t page;
    uint8_t busy;                        /* STATUS 1 from the store: it works on something */
    /* networks (S_AP) */
    uint8_t nap, ap_done, scanned;
    char ap[AP_MAX][33];
    uint8_t ap_rssi[AP_MAX], ap_open[AP_MAX], ap_saved[AP_MAX];   /* (ap_saved: its password kept by the chip) */
    int32_t ap_sel, ap_top;
    int32_t join_ap;                     /* the network the password is for */
    char pass_for[33];                   /* ... its name */
    /* a text being typed: a password (T_PASS) or the filter (T_FILTER) */
    uint8_t text_for, layer, hide;
    char text[TEXT_MAX + 1];
    int32_t tlen, tcur;
    uint32_t keys;                       /* the keys held at the last frame (a press: a key new in it) */
    /* the view */
    uint8_t sort, catf, viewing, need_view;
    char filter[FILTER_MAX + 1];
    int32_t nview, sel, top;
    srow_t row[SROWS];
    uint32_t rows_at;                    /* when rows were last asked */
    char cats[CATS_MAX][17];
    /* marked for installing (ENV) */
    uint16_t mark[MARK_MAX];
    uint8_t nmark;
    /* installs asked, to the store one a frame */
    uint16_t pend[MARK_MAX];
    uint8_t npend;
    /* the card */
    int32_t card_fw;                     /* the entry asked (-1 none) */
    uint8_t card_in;                     /* its S_CARDI came */
    uint32_t c_stars;
    uint8_t c_flags, c_nfiles, c_file, c_first;
    char c_name[31], c_author[31], c_ver[21], c_date[11], c_lic[21];
    char c_desc[DESC_MAX + 1];
    int32_t dtop;                        /* the description's first line shown */
    char f_label[FILES_MAX][31];
    uint16_t f_kb[FILES_MAX];
    uint8_t f_ok[FILES_MAX];
} st = {.card_fw = -1, .catf = CAT_ALL};

static int store_shown(void) { return st.on || st.opening; }

/* a text from the store (printable ASCII, max letters), to its 00 or the frame's end; returns the bytes taken */
static uint32_t text_from(char *d, const uint8_t *p, uint32_t n, uint32_t max)
{
    uint32_t i, k = 0;
    for (i = 0; i < n && p[i]; i++)
        if (p[i] >= 0x20u && p[i] < 0x7Fu && k < max)
            d[k++] = (char)p[i];
    d[k] = 0;
    return i < n ? i + 1u : i;
}

static uint32_t u21(const uint8_t *p) { return (uint32_t)p[0] << 14 | (uint32_t)p[1] << 7 | p[2]; }

/* (str_eq: fm1-base's, bsp/chip/libc.c, in the unity build. The host simulator has no bsp/chip: the same here) */
#ifdef PLAT_HOST
static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}
#endif

/* ---------------------------------------------------------------- the rows --- */
static void rows_clear(void)
{
    int32_t i;
    for (i = 0; i < SROWS; i++)
        st.row[i].pos = -1;
}

/* the rows from st.top not in yet, asked (one S_ROWS: from the first missing to the last) */
static void rows_fill(void)
{
    int32_t i, a = -1, b = -1;
    uint8_t f[3];
    if (!st.on || st.nview <= 0 || st.viewing)
        return;
    for (i = 0; i < SROWS && st.top + i < st.nview; i++)
        if (st.row[i].pos != st.top + i) {
            if (a < 0)
                a = i;
            b = i;
        }
    if (a < 0)
        return;
    f[0] = (uint8_t)((st.top + a) >> 7 & 0x7F);
    f[1] = (uint8_t)((st.top + a) & 0x7F);
    f[2] = (uint8_t)(b - a + 1);
    if (send_cmd(S_ROWS, f, 3) == 0)
        st.rows_at = plat_ms();
}

/* the window moved to top: the rows still in it kept, the others asked */
static void rows_to(int32_t top)
{
    srow_t old[SROWS];
    int32_t i;
    for (i = 0; i < SROWS; i++)
        old[i] = st.row[i];
    rows_clear();
    for (i = 0; i < SROWS; i++)
        if (old[i].pos >= top && old[i].pos < top + SROWS)
            st.row[old[i].pos - top] = old[i];
    st.top = top;
    rows_fill();
}

/* the view asked again (sort, category, filter): the selection back to the first */
static void view_ask(void)
{
    uint8_t f[2 + FILTER_MAX];
    uint32_t k = 2, i;
    f[0] = st.sort;
    f[1] = st.catf;
    for (i = 0; st.filter[i] && k < sizeof f; i++)
        f[k++] = (uint8_t)st.filter[i];
    st.need_view = 0;
    rows_clear();
    st.sel = st.top = 0;
    if (send_cmd(S_VIEW, f, k) == 0)
        st.viewing = 1;
}

/* the row of the selection, NULL when it is not in yet */
static const srow_t *sel_row(void)
{
    int32_t i = st.sel - st.top;
    return i >= 0 && i < SROWS && st.row[i].pos == st.sel ? &st.row[i] : 0;
}

static void card_ask(int32_t fw)
{
    uint8_t f[2];
    uint32_t i;
    st.card_fw = fw;
    st.card_in = 0;
    st.c_desc[0] = 0;
    st.c_nfiles = 0;
    st.dtop = 0;
    for (i = 0; i < FILES_MAX; i++)
        st.f_label[i][0] = 0;
    f[0] = (uint8_t)(fw >> 7 & 0x7F);
    f[1] = (uint8_t)(fw & 0x7F);
    send_cmd(S_CARD, f, 2);
}

/* ---------------------------------------------------------------- opening and leaving --- */
/* LFO in the library: the chip hands over to its store program */
static void store_open(void)
{
    uint32_t i;
    if (send_cmd(CMD_STORE, 0, 0) != 0)
        return;
    st.opening = 1;
    st.open_until = plat_ms() + OPEN_MS;
    st.on = 0;
    st.page = SP_WAIT;
    st.busy = 1;
    st.wifi = W_NONE;
    st.cat = K_NONE;
    st.saved = 0;
    st.scanned = st.nap = st.ap_done = 0;
    st.ap_sel = st.ap_top = 0;
    st.viewing = st.need_view = 0;
    st.nview = 0;
    st.sel = st.top = 0;
    st.nmark = st.npend = 0;
    st.card_fw = -1;
    st.filter[0] = 0;
    st.catf = CAT_ALL;
    st.sort = SORT_POPULAR;
    st.ncats = 0;
    for (i = 0; i < CATS_MAX; i++)
        st.cats[i][0] = 0;
    rows_clear();
    st.keys = plat_keys();
    ui.confirm_btn = -1;
    set_status("Opening the store...", C_WARN);
}

/* the store program went (its restart, or the FM-1's USB): the library again */
static void store_left(void)
{
    uint32_t i;
    st.on = st.opening = 0;
    for (i = 0; i < sizeof st.text; i++)  /* (a password typed: not kept) */
        st.text[i] = 0;
    st.tlen = st.tcur = 0;
    ui.confirm_btn = -1;
    ui.redraw = 1;
}

/* the page that fits the store's state, when the one shown does not (S_INFO) */
static void page_fit(void)
{
    int want_wifi = st.wifi == W_FAILED || (st.wifi == W_NONE && !st.saved);
    if (st.page == SP_TEXT)
        return;
    if (want_wifi) {
        if (st.page != SP_WIFI)
            st.page = SP_WIFI;
        if (!st.scanned && send_cmd(S_SCAN, 0, 0) == 0) {
            st.scanned = 1;
            st.ap_done = 0;
        }
    } else if (st.wifi != W_UP) {        /* joining (or about to: a network saved) */
        if (st.page != SP_WIFI)
            st.page = SP_WAIT;
    } else if (st.cat == K_READY) {
        if (st.page == SP_WAIT)
            st.page = SP_LIST;
        if (st.ncats && !st.cats[0][0])
            send_cmd(S_CATS, 0, 0);
        if (st.need_view)
            view_ask();
    } else if (st.page == SP_LIST || st.page == SP_CARD) {
        st.page = SP_WAIT;
    }
}

/* ---------------------------------------------------------------- the store's frames --- */
/* the store's STATUS: code, text */
static void store_status(uint32_t code, const char *t)
{
    st.busy = (uint8_t)(code == 1u);
    set_status(t[0] ? t : (code == 2u ? "Error" : "OK"), code == 2u ? C_ERR : code == 1u ? C_WARN : C_OK);
}

/* a frame of the store program (S_*), 1 if it was one */
static int store_sysex(const uint8_t *p, uint32_t n)
{
    uint32_t i;
    switch (p[3]) {
    case S_INFO:                         /* wifi, catalogue, entries (2), free slots, queue, categories, saved, ssid */
        if (n < 12u)
            return 1;
        {
            uint8_t was = st.cat, q = st.queue, fs = st.free_slots, w = st.wifi;
            if (!st.on) {
                st.on = 1;
                st.busy = 0;
                ui.confirm_btn = -1;
            }
            st.opening = 0;
            st.session = plat_usb_session();
            st.wifi = p[4];
            st.cat = p[5];
            st.nfw = (uint16_t)u14(p + 6);
            st.free_slots = p[8];
            st.queue = p[9];
            st.ncats = (uint8_t)(p[10] > CATS_MAX ? CATS_MAX : p[10]);
            st.saved = p[11];
            text_from(st.ssid, p + 12, n - 12u, 32);
            if (st.wifi == W_UP && w != W_UP && st.text_for == T_PASS) {   /* joined: the password typed forgotten */
                for (i = 0; i < sizeof st.text; i++)
                    st.text[i] = 0;
                st.tlen = st.tcur = 0;
            }
            if (st.cat == K_READY && was != K_READY) {   /* a catalogue (again): its view asked */
                st.need_view = 1;
                st.nview = 0;
                st.viewing = 0;
                for (i = 0; i < CATS_MAX; i++)
                    st.cats[i][0] = 0;
                if (st.catf != CAT_ALL && st.catf != CAT_LIB && st.catf >= st.ncats)
                    st.catf = CAT_ALL;
            }
            page_fit();
            if ((q != st.queue || fs != st.free_slots) && st.cat == K_READY && !st.viewing) {
                if (st.catf == CAT_LIB && st.page == SP_LIST)
                    view_ask();              /* (what the library holds changed: its view made again) */
                else {
                    rows_clear();            /* (the badges changed: the rows asked again) */
                    rows_fill();
                }
                if (st.page == SP_CARD && st.card_fw >= 0)
                    card_ask(st.card_fw);
            }
        }
        break;
    case S_AP:                           /* index, -dBm, flags (1 open, 2 saved), ssid; index 7F: the end, how many */
        if (n < 6u)
            return 1;
        if (p[4] == 0x7Fu) {
            st.nap = (uint8_t)(p[5] > AP_MAX ? AP_MAX : p[5]);
            st.ap_done = 1;
            st.scanned = 1;                  /* (a list the chip made by itself: no scan asked again) */
            if (st.ap_sel >= st.nap)
                st.ap_sel = st.ap_top = 0;
        } else if (p[4] < AP_MAX && n >= 7u) {
            st.ap_rssi[p[4]] = p[5];
            st.ap_open[p[4]] = p[6] & 1u;
            st.ap_saved[p[4]] = p[6] >> 1 & 1u;
            text_from(st.ap[p[4]], p + 7, n - 7u, 32);
        }
        break;
    case S_COUNT:                        /* entries (2), sort, category */
        if (n < 8u)
            return 1;
        st.viewing = 0;
        st.nview = (int32_t)u14(p + 4);
        st.sel = st.top = 0;
        rows_clear();
        rows_fill();
        break;
    case S_ROW:                          /* place (2), entry (2), stars (3), flags, name, 00, author */
        if (n < 12u)
            return 1;
        {
            int32_t pos = (int32_t)u14(p + 4), k = pos - st.top;
            uint32_t used;
            if (k < 0 || k >= SROWS)
                return 1;
            st.row[k].pos = pos;
            st.row[k].fw = (uint16_t)u14(p + 6);
            st.row[k].stars = u21(p + 8);
            st.row[k].flags = p[11];
            used = text_from(st.row[k].name, p + 12, n - 12u, 30);
            text_from(st.row[k].author, p + 12 + used, n - 12u - used, 24);
        }
        break;
    case S_CARDI:                        /* entry (2), stars (3), flags, files, first file, name 00 author 00 version
                                          * 00 date 00 licence */
        if (n < 12u || (int32_t)u14(p + 4) != st.card_fw)
            return 1;
        {
            uint32_t k = 12;
            st.card_in = 1;
            st.c_stars = u21(p + 6);
            st.c_flags = p[9];
            st.c_nfiles = (uint8_t)(p[10] > FILES_MAX ? FILES_MAX : p[10]);
            st.c_first = p[11];
            st.c_file = (uint8_t)(p[11] < st.c_nfiles ? p[11] : 0);
            k += text_from(st.c_name, p + k, n > k ? n - k : 0, 30);
            k += text_from(st.c_author, p + k, n > k ? n - k : 0, 30);
            k += text_from(st.c_ver, p + k, n > k ? n - k : 0, 20);
            k += text_from(st.c_date, p + k, n > k ? n - k : 0, 10);
            text_from(st.c_lic, p + k, n > k ? n - k : 0, 20);
        }
        break;
    case S_DESC:                         /* entry (2), part, last, text (60 letters a part) */
        if (n < 8u || (int32_t)u14(p + 4) != st.card_fw)
            return 1;
        {
            uint32_t at = (uint32_t)p[6] * 60u, k;
            if (at + 60u > DESC_MAX)
                return 1;
            for (k = 0; k + 8u < n && k < 60u; k++)
                st.c_desc[at + k] = (char)(p[8 + k] >= 0x20u && p[8 + k] < 0x7Fu ? p[8 + k] : ' ');
            st.c_desc[at + k] = 0;
        }
        break;
    case S_FILE:                         /* entry (2), file, installable, KB (2), label */
        if (n < 10u || (int32_t)u14(p + 4) != st.card_fw || p[6] >= FILES_MAX)
            return 1;
        st.f_ok[p[6]] = p[7];
        st.f_kb[p[6]] = (uint16_t)u14(p + 8);
        text_from(st.f_label[p[6]], p + 10, n - 10u, 30);
        break;
    case S_CAT:                          /* index, name */
        if (n < 5u || p[4] >= CATS_MAX)
            return 1;
        text_from(st.cats[p[4]], p + 5, n - 5u, 16);
        break;
    default:
        return 0;
    }
    ui.redraw = 1;
    return 1;
}
