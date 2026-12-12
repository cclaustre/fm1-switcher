/* SPDX-License-Identifier: MPL-2.0 */
/* The STORE pages, part 2: controls and drawing (included by app.c, after its drawing helpers). Part 1, the state
 * and the store program's frames: store_link.c.
 *   WAIT     the chip hands over, a network is joined, the catalogue loads
 *   WIFI     the networks around (SAVED: the chip keeps its password, 8 networks at most): PLAY joins the one
 *            selected (its password first, typed on the keys, unless it is saved), SAVE types a new password for
 *            it, ARP scans again, REC forgets the one selected; SEL, FX or HOME back to the catalogue (HOME, not
 *            connected: leaves the store)
 *   TEXT     a password or the filter, typed on the keys (the screen shows which key types what; G5, the last key,
 *            changes the letters: lower case, upper case, digits and signs); encoders change the letter at the
 *            cursor, OCT- / OCT+ move it, REC deletes, SEL hides the text, SAVE or PLAY ends, HOME or EDIT cancels
 *   LIST     the catalogue: encoders move, OCT- / OCT+ by a page, SEL its card, PLAY installs it (or those marked),
 *            ENV marks it, REC unmarks all, ARP the order, GLO the category, EDIT the filter, FX the WiFi
 *   CARD     one firmware: what it is, its files; encoders previous / next, OCT- / OCT+ scroll the text, ARP the
 *            next file, PLAY installs, ENV marks, SEL or HOME back to the list
 * HOME leaves the store (press twice) from WAIT, LIST, and WIFI when not connected: the chip goes back to its
 * library. */

/* the keys' letters: F3 .. F#5 (26 keys), in three sets that G5 (the last key) goes through */
static const char *const KEYSET[3] = {"abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ",
                                      "0123456789 -_.@!#$%&*+=?/:"};
static const char *const KEYSET_NAME[3] = {"abc", "ABC", "123"};
#define KEY_SET 26                       /* G5: the next set */
#define KEYS_ALL ((1u << NKEYS) - 1u)
static const char *const SORT_NAME[SORT_N] = {"Popular", "Newest", "A-Z"};

/* ---------------------------------------------------------------- controls --- */
static int marked(uint32_t fw)
{
    uint32_t i;
    for (i = 0; i < st.nmark; i++)
        if (st.mark[i] == fw)
            return 1;
    return 0;
}

static void mark_toggle(uint32_t fw, uint8_t flags)
{
    uint32_t i;
    for (i = 0; i < st.nmark; i++)
        if (st.mark[i] == fw) {
            st.mark[i] = st.mark[--st.nmark];
            set_status("Unmarked", C_GRAY);
            return;
        }
    if (flags & RF_PC) {
        set_status("Needs a computer", C_ERR);
        return;
    }
    if (st.nmark >= MARK_MAX) {
        set_status("16 marked at most", C_ERR);
        return;
    }
    st.mark[st.nmark++] = (uint16_t)fw;
    set_status("Marked: PLAY installs them", C_WARN);
}

/* installs asked: to the store one a frame (store_frame) */
static void install_add(uint32_t fw)
{
    uint32_t i;
    for (i = 0; i < st.npend; i++)
        if (st.pend[i] == fw)
            return;
    if (st.npend < MARK_MAX)
        st.pend[st.npend++] = (uint16_t)fw;
}

static void install_file(uint32_t fw, uint32_t file)
{
    uint8_t f[3];
    f[0] = (uint8_t)(fw >> 7 & 0x7F);
    f[1] = (uint8_t)(fw & 0x7F);
    f[2] = (uint8_t)file;
    send_cmd(S_INSTALL, f, 3);
}

static void sel_move(int32_t d)
{
    int32_t s = st.sel + d;
    if (st.nview <= 0 || st.viewing)
        return;
    if (s < 0)
        s = 0;
    if (s > st.nview - 1)
        s = st.nview - 1;
    if (s == st.sel)
        return;
    st.sel = s;
    if (s < st.top)
        rows_to(s);
    else if (s >= st.top + SROWS)
        rows_to(s - SROWS + 1);
    ui.redraw = 1;
}

static void ap_move(int32_t d)
{
    int32_t s = st.ap_sel + d;
    if (!st.nap)
        return;
    if (s < 0)
        s = 0;
    if (s > (int32_t)st.nap - 1)
        s = (int32_t)st.nap - 1;
    st.ap_sel = s;
    if (s < st.ap_top)
        st.ap_top = s;
    if (s >= st.ap_top + WROWS)
        st.ap_top = s - WROWS + 1;
    ui.redraw = 1;
}

/* a text to type, from start (which may be st.text itself) */
static void text_start(uint8_t what, const char *start)
{
    char from[TEXT_MAX + 1];
    uint32_t i;
    str_copy(from, start, what == T_FILTER ? FILTER_MAX : TEXT_MAX);
    st.text_for = what;
    st.layer = 0;
    st.hide = 0;
    for (i = 0; i < sizeof st.text; i++)
        st.text[i] = 0;
    str_copy(st.text, from, what == T_FILTER ? FILTER_MAX : TEXT_MAX);
    for (i = 0; i < sizeof from; i++)
        from[i] = 0;
    for (st.tlen = 0; st.text[st.tlen]; st.tlen++)
        ;
    st.tcur = st.tlen;
    st.page = SP_TEXT;
    ui.confirm_btn = -1;
    set_status(what == T_PASS ? "Type the password" : "Type a name or a maker", C_WARN);
}

static int32_t text_max(void) { return st.text_for == T_FILTER ? (int32_t)FILTER_MAX : (int32_t)TEXT_MAX; }

static void text_insert(char c)
{
    int32_t i;
    if (st.tlen >= text_max()) {
        set_status("No more room", C_ERR);
        return;
    }
    for (i = st.tlen; i > st.tcur; i--)
        st.text[i] = st.text[i - 1];
    st.text[st.tcur++] = c;
    st.text[++st.tlen] = 0;
}

/* encoders: the letter at the cursor (at the end: a new one) through the printable ones */
static void text_turn(int32_t d)
{
    int32_t c;
    if (st.tcur >= st.tlen) {
        if (st.tlen >= text_max())
            return;
        st.text[st.tlen++] = KEYSET[st.layer][0];
        st.text[st.tlen] = 0;
        d = d > 0 ? d - 1 : d + 1;
    }
    c = (int32_t)st.text[st.tcur] - 0x20 + d;
    c %= 95;
    if (c < 0)
        c += 95;
    st.text[st.tcur] = (char)(0x20 + c);
}

/* the text ends: the password goes to the store, or the filter makes the view again */
static void text_done(void)
{
    if (st.text_for == T_PASS) {
        static uint8_t f[1 + TEXT_MAX];
        int32_t i;
        uint32_t k;
        if (st.join_ap < 0 || st.join_ap >= (int32_t)st.nap) {
            st.page = SP_WIFI;
            set_status("Scan again", C_ERR);
            return;
        }
        if (st.tlen < 8) {
            set_status("8 letters at least", C_ERR);
            return;
        }
        f[0] = (uint8_t)st.join_ap;
        for (i = 0; i < st.tlen; i++)
            f[1 + i] = (uint8_t)st.text[i];
        i = send_cmd(S_JOIN, f, 1u + (uint32_t)st.tlen);
        for (k = 0; k < sizeof f; k++)   /* (the password: no copy left here; f static, so not skipped) */
            f[k] = 0;
        if (i != 0) {
            set_status("Not sent: try again", C_ERR);
            return;
        }
        st.page = SP_WAIT;
        set_status("Joining...", C_WARN);
    } else {
        int32_t n = st.tlen;
        while (n && st.text[n - 1] == ' ')
            n--;
        st.text[n] = 0;
        str_copy(st.filter, st.text, FILTER_MAX);
        st.page = SP_LIST;
        view_ask();
        set_status(st.filter[0] ? "Filtered" : "Filter cleared", C_GRAY);
    }
}

static void text_press(int32_t b)
{
    int32_t i;
    if (b == B_OCTDN && st.tcur > 0)
        st.tcur--;
    else if (b == B_OCTUP && st.tcur < st.tlen)
        st.tcur++;
    else if (b == B_REC) {               /* the letter before the cursor (at the start: the one under it) */
        int32_t at = st.tcur > 0 ? st.tcur - 1 : 0;
        if (st.tlen > at) {
            for (i = at; i < st.tlen; i++)
                st.text[i] = st.text[i + 1];
            st.tlen--;
            st.tcur = at;
        }
    } else if (b == B_SEL)
        st.hide ^= 1u;
    else if (b == B_SAVE || b == B_PLAY)
        text_done();
    else if (b == B_HOME || b == B_EDIT) {
        st.page = st.text_for == T_PASS ? SP_WIFI : SP_LIST;
        set_status("Cancelled", C_GRAY);
    }
    ui.redraw = 1;
}

static void text_keys(uint32_t down)
{
    uint32_t k;
    for (k = 0; k < NKEYS; k++) {
        if (!(down & 1u << k))
            continue;
        if (k == KEY_SET)
            st.layer = (uint8_t)((st.layer + 1u) % 3u);
        else
            text_insert(KEYSET[st.layer][k]);
        ui.redraw = 1;
    }
}

/* leave the store: the chip goes back to its library */
static void store_exit(void)
{
    if (!confirmed(B_HOME, st.queue || st.npend ? "Installs stop. HOME again" : "Leave? Press HOME again"))
        return;
    st.npend = 0;
    if (send_cmd(S_EXIT, 0, 0) == 0)
        set_status("Leaving...", C_WARN);
}

/* back from the WiFi page, as from the card: to the list, or to the catalogue's page while it loads or failed
 * (ARP there tries again); 0 when not connected (no other page then) */
static int wifi_back(void)
{
    if (st.wifi != W_UP)
        return 0;
    st.page = st.cat == K_READY ? SP_LIST : SP_WAIT;
    set_status("", C_GRAY);
    return 1;
}

/* (until 2026-12-12 only SEL went back, and only with a catalogue; FX forgot a network: now REC) */
static void wifi_press(int32_t b)
{
    if (b == B_ARP) {
        if (send_cmd(S_SCAN, 0, 0) == 0) {
            st.ap_done = 0;
            st.scanned = 1;
            set_status("Scanning...", C_WARN);
        }
    } else if (b == B_PLAY || b == B_SAVE) {
        if (!st.ap_done || st.ap_sel >= (int32_t)st.nap) {
            set_status("No network selected", C_ERR);
            return;
        }
        st.join_ap = st.ap_sel;
        /* an open network, or PLAY on one saved: no password typed (SAVE: type it, a new one) */
        if (st.ap_open[st.ap_sel] || (b == B_PLAY && st.ap_saved[st.ap_sel])) {
            uint8_t f[1];
            f[0] = (uint8_t)st.ap_sel;
            if (send_cmd(S_JOIN, f, 1) == 0) {
                st.page = SP_WAIT;
                set_status("Joining...", C_WARN);
            }
        } else {                         /* (the password last typed kept, for that same network: a typo mended) */
            int same = st.text_for == T_PASS && str_eq(st.pass_for, st.ap[st.ap_sel]);
            str_copy(st.pass_for, st.ap[st.ap_sel], 32);
            text_start(T_PASS, same ? st.text : "");
        }
    } else if (b == B_REC) {             /* the network selected forgotten */
        if (!st.ap_done || st.ap_sel >= (int32_t)st.nap || !st.ap_saved[st.ap_sel]) {
            set_status("That network is not saved", C_GRAY);
            return;
        }
        if (confirmed(b, "Forget it? Press REC again")) {
            uint8_t f[1];
            f[0] = (uint8_t)st.ap_sel;
            send_cmd(S_FORGET, f, 1);
        }
    } else if (b == B_SEL || b == B_FX) {
        if (!wifi_back())
            set_status("Not connected: pick a network", C_GRAY);
    } else if (b == B_HOME) {
        if (!wifi_back())
            store_exit();
    }
    ui.redraw = 1;
}

/* PLAY in the list or on the card: the marked ones, else this one (press twice) */
static void install_press(uint32_t fw, uint8_t flags, const char *name, int32_t file)
{
    char t[48];
    /* (no check of free_slots here, an estimate since 2026-12-12: the store decides from the exact size, and says
     * "Library full" at once when no slot is empty. Until then, 0 free stopped PLAY, an update too.) */
    if (st.nmark && st.page == SP_LIST) {
        uint32_t i;
        char n[8];
        t[0] = 0;
        str_cat(t, "Install ");
        uint_text(st.nmark, n);
        str_cat(t, n);
        str_cat(t, " marked? PLAY again");
        if (!confirmed(B_PLAY, t))
            return;
        for (i = 0; i < st.nmark; i++)
            install_add(st.mark[i]);
        st.nmark = 0;
        set_status("Installing...", C_WARN);
        return;
    }
    if (file < 0 && (flags & RF_PC)) {
        set_status("Needs a computer", C_ERR);
        return;
    }
    if (flags & RF_QUEUED) {
        set_status("Already waiting", C_GRAY);
        return;
    }
    t[0] = 0;
    str_cat(t, flags & RF_UPDATE ? "Update? " : flags & RF_LIB ? "Again? " : "Install? ");
    {
        char n[24];
        str_copy(n, name, 14);
        str_cat(t, n);
    }
    str_cat(t, " PLAY");
    if (!confirmed(B_PLAY, t))
        return;
    if (file >= 0)
        install_file(fw, (uint32_t)file);
    else
        install_add(fw);
    set_status("Installing...", C_WARN);
}

static void list_press(int32_t b)
{
    const srow_t *r = sel_row();
    if (b == B_OCTDN || b == B_OCTUP) {
        sel_move(b == B_OCTUP ? SROWS : -SROWS);
    } else if (b == B_ARP) {
        st.sort = (uint8_t)((st.sort + 1u) % SORT_N);
        view_ask();
        set_status(SORT_NAME[st.sort], C_GRAY);
    } else if (b == B_GLO) {
        /* All, the categories, then what the library holds (CAT_LIB), then All again */
        st.catf = st.catf == CAT_ALL ? (st.ncats ? 0u : CAT_LIB)
                  : st.catf == CAT_LIB ? CAT_ALL
                  : st.catf + 1u >= st.ncats ? CAT_LIB : (uint8_t)(st.catf + 1u);
        view_ask();
        set_status(st.catf == CAT_ALL ? "All categories" : st.catf == CAT_LIB ? "In the library, updates first"
                   : st.cats[st.catf], C_GRAY);
    } else if (b == B_EDIT) {
        text_start(T_FILTER, st.filter);
    } else if (b == B_FX) {
        st.page = SP_WIFI;
        if (!st.ap_done && !st.scanned && send_cmd(S_SCAN, 0, 0) == 0)
            st.scanned = 1;
        set_status(st.wifi == W_UP ? "WiFi: on" : "WiFi", C_GRAY);
    } else if (b == B_REC) {
        if (st.nmark) {
            st.nmark = 0;
            set_status("Marks cleared", C_GRAY);
        }
    } else if (b == B_HOME) {
        store_exit();
    } else if (b != B_SEL && b != B_ENV && b != B_PLAY) {
        return;
    } else if (!r) {
        set_status("Please wait...", C_GRAY);
    } else if (b == B_SEL) {
        st.page = SP_CARD;
        card_ask(r->fw);
    } else if (b == B_ENV) {
        mark_toggle(r->fw, r->flags);
    } else if (b == B_PLAY) {
        install_press(r->fw, r->flags, r->name, -1);
    }
    ui.redraw = 1;
}

static void card_press(int32_t b)
{
    if (b == B_OCTDN || b == B_OCTUP) {
        st.dtop += b == B_OCTUP ? 1 : -1;
        if (st.dtop < 0)
            st.dtop = 0;
    } else if (b == B_SEL || b == B_HOME) {
        st.page = SP_LIST;
        set_status("", C_GRAY);
    } else if (b != B_ARP && b != B_ENV && b != B_PLAY) {
        return;
    } else if (!st.card_in) {
        set_status("Please wait...", C_GRAY);
    } else if (b == B_ARP) {
        if (st.c_nfiles > 1u)
            st.c_file = (uint8_t)((st.c_file + 1u) % st.c_nfiles);
    } else if (b == B_ENV) {
        mark_toggle((uint32_t)st.card_fw, st.c_flags);
    } else if (b == B_PLAY) {
        if (!st.f_label[st.c_file][0]) {
            set_status("Please wait...", C_GRAY);
            return;
        }
        if (!st.f_ok[st.c_file]) {
            set_status("This file needs a computer", C_ERR);
            return;
        }
        install_press((uint32_t)st.card_fw, st.c_flags, st.c_name, st.c_file);
    }
    ui.redraw = 1;
}

static void store_press(int32_t b)
{
    if (!st.on)                          /* (opening: nothing to do yet) */
        return;
    switch (st.page) {
    case SP_TEXT:
        text_press(b);
        break;
    case SP_WIFI:
        wifi_press(b);
        break;
    case SP_LIST:
        list_press(b);
        break;
    case SP_CARD:
        card_press(b);
        break;
    default:                             /* WAIT */
        if (b == B_HOME)
            store_exit();
        else if (b == B_FX) {
            st.page = SP_WIFI;
            if (!st.scanned && send_cmd(S_SCAN, 0, 0) == 0)
                st.scanned = 1;
        } else if (b == B_ARP && st.wifi == W_UP && st.cat == K_FAILED) {
            if (send_cmd(S_RELOAD, 0, 0) == 0)
                set_status("Loading the catalog...", C_WARN);
        }
        ui.redraw = 1;
        break;
    }
}

/* the buttons that do something on this page */
static uint32_t store_lit(void)
{
    uint32_t oct = 1u << B_OCTDN | 1u << B_OCTUP;
    if (!st.on)
        return 0;
    switch (st.page) {
    case SP_TEXT:
        return oct | 1u << B_REC | 1u << B_SEL | 1u << B_SAVE | 1u << B_PLAY | 1u << B_HOME | 1u << B_EDIT;
    case SP_WIFI:
        return 1u << B_ARP | 1u << B_HOME | (st.nap ? 1u << B_PLAY | 1u << B_SAVE : 0u) |
               (st.ap_done && st.ap_sel < (int32_t)st.nap && st.ap_saved[st.ap_sel] ? 1u << B_REC : 0u) |
               (st.wifi == W_UP ? 1u << B_SEL | 1u << B_FX : 0u);
    case SP_LIST:
        return oct | 1u << B_SEL | 1u << B_PLAY | 1u << B_ENV | 1u << B_ARP | 1u << B_GLO |
               1u << B_EDIT | 1u << B_FX | 1u << B_HOME | (st.nmark ? 1u << B_REC : 0u);
    case SP_CARD:
        return oct | 1u << B_SEL | 1u << B_HOME | 1u << B_PLAY | 1u << B_ENV | (st.c_nfiles > 1u ? 1u << B_ARP : 0u);
    default:
        return 1u << B_HOME | 1u << B_FX | (st.wifi == W_UP && st.cat == K_FAILED ? 1u << B_ARP : 0u);
    }
}

static void store_input(void)
{
    uint32_t btn = plat_buttons(), keys = plat_keys(), down = keys & ~st.keys, k;
    int32_t e = plat_enc(EN_SELECT) + plat_enc(EN_PRESET);
    st.keys = keys;
    if (st.on && e) {
        if (st.page == SP_TEXT)
            text_turn(e);
        else if (st.page == SP_WIFI)
            ap_move(e);
        else if (st.page == SP_LIST || st.page == SP_CARD)
            sel_move(e);
        ui.redraw = 1;
    }
    if (st.on && st.page == SP_TEXT && down)
        text_keys(down);
    for (k = 0; k < NB; k++) {
        uint32_t bit = 1u << k;
        if ((btn & bit) && !(ui.btn & bit))
            store_press((int32_t)k);
    }
    ui.btn = btn;
    if (ui.confirm_btn >= 0 && plat_ms() >= ui.confirm_until) {
        ui.confirm_btn = -1;
        set_status("Cancelled", C_GRAY);
    }
    plat_glow(1);
    plat_leds(store_lit() | btn, st.on && st.page == SP_TEXT ? KEYS_ALL : 0u);
}

/* every frame while the store is shown */
static void store_frame(uint32_t now)
{
    if (st.on && plat_usb_session() != st.session) {   /* the store program went: the library again */
        store_left();
        set_status("Back to the library...", C_WARN);
        return;
    }
    if (st.opening && (int32_t)(now - st.open_until) >= 0) {
        st.opening = 0;
        set_status("The store did not answer", C_ERR);
        ui.redraw = 1;
        return;
    }
    if (!st.on)
        return;
    if (st.npend && plat_sysex_queued() == 0u) {        /* an install asked: one a frame */
        install_file(st.pend[0], FILE_FIRST);
        st.npend--;
        {
            uint32_t i;
            for (i = 0; i < st.npend; i++)
                st.pend[i] = st.pend[i + 1];
        }
    }
    if ((st.page == SP_LIST || st.page == SP_CARD) && !st.viewing && st.nview > 0 &&
        now - st.rows_at >= ROWS_RETRY_MS) {
        int32_t i;
        for (i = 0; i < SROWS && st.top + i < st.nview; i++)
            if (st.row[i].pos != st.top + i) {
                rows_fill();                             /* (a row lost: asked again) */
                break;
            }
        if (i == SROWS || st.top + i >= st.nview)
            st.rows_at = now;
    }
    if (st.page == SP_CARD) {                            /* the card follows the selection */
        const srow_t *r = sel_row();
        if (r && (int32_t)r->fw != st.card_fw)
            card_ask(r->fw);
    }
}

/* ---------------------------------------------------------------- drawing --- */
static void store_header(void)
{
    static const char *const TITLE[] = {"STORE", "WIFI", "", "CATALOG", "CATALOG"};
    char t[72], n[8];
    const char *title = st.page == SP_TEXT ? (st.text_for == T_PASS ? "PASSWORD" : "FILTER") : TITLE[st.page];
    cv_begin(240, 34, C_BG);
    cv_text(10, 2, &FONT_B, title, C_WHITE);
    t[0] = 0;
    if (st.page == SP_LIST && st.nview > 0) {
        uint_text((uint32_t)st.sel + 1u, n);
        str_cat(t, n);
        str_cat(t, " / ");
        uint_text((uint32_t)st.nview, n);
        str_cat(t, n);
    } else if (st.page == SP_WIFI && st.nap) {
        uint_text((uint32_t)st.ap_sel + 1u, n);
        str_cat(t, n);
        str_cat(t, " / ");
        uint_text(st.nap, n);
        str_cat(t, n);
    }
    if (t[0])
        cv_text(222 - text_w(&FONT_B, t), 2, &FONT_B, t, C_GRAY);
    cv_rect(230, 7, 6, 6, st.wifi == W_UP ? C_OK : st.on ? C_WARN : C_ERR);   /* the WiFi: a light */
    t[0] = 0;
    if (st.page == SP_LIST || st.page == SP_CARD) {      /* the order, the category, the filter */
        str_cat(t, SORT_NAME[st.sort]);
        str_cat(t, "  ");
        str_cat(t, st.catf == CAT_ALL ? "All" : st.catf == CAT_LIB ? "Library" : st.cats[st.catf]);
        if (st.filter[0]) {
            str_cat(t, "  \"");
            str_cat(t, st.filter);
            str_cat(t, "\"");
        }
    } else if (st.wifi == W_UP) {
        str_cat(t, "On: ");
        str_cat(t, st.ssid);
    } else if (st.saved && st.ssid[0]) {
        str_cat(t, "Saved: ");
        str_cat(t, st.ssid);
    }
    if (st.on) {
        char f[16];
        uint_text(st.free_slots, f);
        str_cat(f, " free");
        cv_text(BATT_X - 5 - text_w(&FONT_XS, f), 18, &FONT_XS, f, C_GRAY);
        text_fit(10, 18, &FONT_XS, t, C_GRAY, BATT_X - 23 - text_w(&FONT_XS, f));
    }
    draw_battery(BATT_X, 21);
    cv_rect(0, 33, 240, 1, C_LINE);
    cv_blit(0, 0);
}

static void draw_wait(void)
{
    const char *a, *b = "";
    if (!st.on) {
        a = "Opening the store...";
        b = "The chip restarts";
    } else if (st.wifi == W_JOINING) {
        a = "Joining the network...";
        b = st.ssid;
    } else if (st.wifi != W_UP) {
        a = "Looking for networks...";
        b = "FX: the WiFi page";
    } else if (st.cat == K_FAILED) {
        a = "No catalog";
        b = "ARP: try again";
    } else {
        a = "Loading the catalog...";
    }
    cv_text(16, 48, &FONT_S, a, C_WHITE);
    text_fit(16, 70, &FONT_XS, b, C_GRAY, 208);
}

/* signal bars (1 to 4) from -dBm */
static void draw_signal(int32_t x, int32_t y, uint32_t dbm, uint16_t bg)
{
    int32_t i, n = dbm <= 55u ? 4 : dbm <= 65u ? 3 : dbm <= 75u ? 2 : 1;
    (void)bg;
    for (i = 0; i < 4; i++)
        cv_rect(x + i * 4, y + 9 - i * 3, 3, 3 + i * 3, i < n ? C_OK : C_LINE);
}

static void draw_wifi(void)
{
    int32_t r;
    if (!st.ap_done) {
        cv_text(16, 56, &FONT_S, "Scanning...", C_DIM);
        return;
    }
    if (!st.nap) {
        cv_text(16, 48, &FONT_S, "No network found", C_DIM);
        cv_text(16, 70, &FONT_XS, "ARP: scan again", C_GRAY);
        return;
    }
    for (r = 0; r < WROWS && st.ap_top + r < (int32_t)st.nap; r++) {
        int32_t i = st.ap_top + r, y = 2 + r * 22, w = 150;
        int sel = i == st.ap_sel;
        uint16_t bg = sel ? C_ROW : C_BG;
        if (sel)
            round_rect(4, y, 232, 20, C_ROW, C_BG);
        if (st.wifi == W_UP && st.ssid[0] && str_eq(st.ap[i], st.ssid)) {
            badge(150, y + 3, "ON", C_OK, bg);
            w = 130;
        } else if (st.ap_saved[i]) {
            badge(150, y + 3, "SAVED", C_GRAY, bg);
            w = 130;
        }
        text_fit(12, y + 2, &FONT_S, st.ap[i][0] ? st.ap[i] : "(hidden)", sel ? C_WHITE : C_AMB, w);
        if (!st.ap_open[i])
            cv_text(196, y + 4, &FONT_XS, "*", C_GRAY);
        draw_signal(208, y + 4, st.ap_rssi[i], bg);
    }
}

/* the text, the cursor boxed, kept in view; then the keys and their letters */
static void draw_text(void)
{
    char t[TEXT_MAX + 2];
    int32_t from = 0, i, x, w, k, wi;
    text_fit(10, 2, &FONT_XS, st.text_for == T_PASS ? st.ap[st.join_ap < 0 ? 0 : st.join_ap] : "Name or maker",
             C_GRAY, 220);
    for (i = 0; i < st.tlen; i++)
        t[i] = st.hide ? '*' : st.text[i];
    t[st.tlen] = 0;
    for (;;) {                          /* the first letter shown: the cursor within 196 pixels */
        char c[TEXT_MAX + 2];
        for (i = from; i <= st.tcur && i < st.tlen; i++)
            c[i - from] = t[i];
        c[i - from] = 0;
        if (from >= st.tcur || text_w(&FONT_S, c) + 10 <= 196)
            break;
        from++;
    }
    round_rect(8, 16, 224, 26, C_ROW, C_BG);
    {
        char c[TEXT_MAX + 2];
        for (i = from; i < st.tcur; i++)
            c[i - from] = t[i];
        c[i - from] = 0;
        x = 16 + text_w(&FONT_S, c);
        c[0] = st.tcur < st.tlen ? (t[st.tcur] == ' ' ? '_' : t[st.tcur]) : ' ';
        c[1] = 0;
        w = text_w(&FONT_S, c);
        if (w < 6)
            w = 6;
        cv_rect(x - 1, 19, w + 2, 20, C_LINE);
        cv_rect(x, 39, w, 2, C_WARN);
    }
    text_fit(16, 20, &FONT_S, t + from, C_WHITE, 208);
    /* the sets */
    for (i = 0, x = 10; i < 3; i++) {
        uint16_t c = i == st.layer ? C_WARN : C_DIM;
        cv_text(x, 48, &FONT_XS, KEYSET_NAME[i], c);
        x += text_w(&FONT_XS, KEYSET_NAME[i]) + 10;
    }
    {
        char n[8];
        uint_text((uint32_t)st.tlen, n);
        str_cat(n, st.text_for == T_PASS ? " / 63" : " / 20");
        cv_text(230 - text_w(&FONT_XS, n), 48, &FONT_XS, n, C_GRAY);
    }
    /* the keyboard: 16 white keys 15 pixels wide, the black ones on the lines between */
    for (k = 0, wi = 0; k < NKEYS; k++) {
        static const uint8_t BLACK[NKEYS] = {0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 1, 0,
                                             0, 1, 0};
        char c[3];
        int held = (st.keys >> k) & 1u;
        if (k == KEY_SET) {
            c[0] = KEYSET_NAME[(st.layer + 1u) % 3u][0];
            c[1] = 0;
        } else {
            c[0] = KEYSET[st.layer][k] == ' ' ? '_' : KEYSET[st.layer][k];
            c[1] = 0;
        }
        if (BLACK[k]) {
            int32_t cx = wi * 15;
            cv_rect(cx - 6, 64, 12, 26, held ? C_WARN : C_ROW);
            cv_text(cx - text_w(&FONT_XS, c) / 2, 70, &FONT_XS, c, held ? C_BLACK : C_WHITE);
        } else {
            int32_t x0 = wi * 15;
            cv_rect(x0 + 1, 94, 13, 44, held ? C_WARN : k == KEY_SET ? C_LINE : C_GRAY);
            cv_text(x0 + 8 - text_w(&FONT_XS, c) / 2, 118, &FONT_XS, c, C_BLACK);
            wi++;
        }
    }
}

static void draw_slist(void)
{
    int32_t r;
    if (st.viewing) {
        cv_text(16, 56, &FONT_S, "Sorting...", C_DIM);
        return;
    }
    if (st.nview <= 0) {
        cv_text(16, 48, &FONT_S, "Nothing found", C_DIM);
        cv_text(16, 70, &FONT_XS, "EDIT: the filter  GLO: the category", C_GRAY);
        return;
    }
    for (r = 0; r < SROWS && st.top + r < st.nview; r++) {
        const srow_t *w = &st.row[r];
        int32_t y = 2 + r * 20, nw = 150;
        int sel = st.top + r == st.sel;
        uint16_t bg = sel ? C_ROW : C_BG;
        if (sel)
            round_rect(4, y, 232, 19, C_ROW, C_BG);
        if (w->pos != st.top + r) {
            cv_text(16, y + 1, &FONT_S, "...", C_DIM);
            continue;
        }
        if (marked(w->fw))
            cv_rect(7, y + 4, 4, 11, C_WARN);
        if (w->flags & RF_QUEUED)
            badge(176, y + 2, "WAITING", C_WARN, bg), nw = 156;
        else if (w->flags & RF_UPDATE) {         /* (its right end where HAVE's is) */
            int32_t x = 190 + text_w(&FONT_XS, "HAVE") - text_w(&FONT_XS, "UPDATE");
            badge(x, y + 2, "UPDATE", C_UPD, bg);
            nw = x - 20;
        } else if (w->flags & RF_LIB)
            badge(190, y + 2, "HAVE", C_OK, bg), nw = 170;
        else if (w->flags & RF_PC)
            badge(204, y + 2, "PC", C_DIM, bg), nw = 184;
        else if (w->stars) {
            char s[12];
            int32_t sw;
            uint_text(w->stars, s);
            sw = text_w(&FONT_XS, s);
            cv_text(228 - sw, y + 2, &FONT_XS, s, C_GRAY);
            stars(228 - sw - 11, y + 5, 9, 1, 0, bg);
            nw = 228 - sw - 11 - 4 - 16;
        }
        text_fit(16, y + 1, &FONT_S, w->name, sel ? C_WHITE : C_AMB, nw);
    }
}

/* the description's line from *at (words kept whole), into out; 0 at the end */
static int desc_line(const char *s, uint32_t *at, char *out, int32_t width)
{
    uint32_t i = *at, k = 0, last = 0, lastk = 0;
    while (s[i] == ' ')
        i++;
    if (!s[i])
        return 0;
    for (; s[i] && k < 60u; i++) {
        out[k++] = s[i];
        out[k] = 0;
        if (text_w(&FONT_XS, out) > width) {
            k--;
            if (lastk) {                 /* back to the last space */
                k = lastk;
                i = last;
            }
            break;
        }
        if (s[i] == ' ') {
            last = i + 1u;
            lastk = k - 1u;
        }
    }
    out[k] = 0;
    *at = i;
    return 1;
}

static void draw_card(void)
{
    uint16_t c = accent((uint32_t)st.card_fw * 2654435761u);
    char t[72];
    uint32_t at = 0;
    int32_t line = 0, lines = 0, y = 62;
    round_rect(6, 2, 228, 138, c, C_BG);
    round_rect(8, 4, 224, 134, C_CARD, c);
    cv_rect(8, 4, 224, 3, c);
    if (!st.card_in) {
        cv_text(20, 50, &FONT_S, "...", C_DIM);
        return;
    }
    text_fit(18, 10, &FONT_M, st.c_name, C_WHITE, 200);
    text_fit(18, 34, &FONT_XS, st.c_author[0] ? st.c_author : "unknown maker", C_GRAY, 130);
    if (st.c_stars) {
        char s[12];
        int32_t sw;
        uint_text(st.c_stars, s);
        sw = text_w(&FONT_XS, s);
        cv_text(222 - sw, 34, &FONT_XS, s, C_GRAY);
        stars(222 - sw - 12, 37, 9, 1, 0, C_CARD);
    }
    t[0] = 0;                            /* version, date, licence */
    str_cat(t, st.c_ver[0] ? st.c_ver : "-");
    str_cat(t, "  ");
    str_cat(t, st.c_date);
    str_cat(t, "  ");
    str_cat(t, st.c_lic);
    {                                    /* the badges, on the right of that line */
        int32_t x = 222;
        const int upd = (st.c_flags & RF_UPDATE) != 0;
        const char *const B[3] = {"PRE", upd ? "UPDATE" : "HAVE", "MARKED"};
        const int on[3] = {(st.c_flags & RF_PRE) != 0, (st.c_flags & RF_LIB) != 0, marked((uint32_t)st.card_fw)};
        int i;
        for (i = 0; i < 3; i++)
            if (on[i]) {
                int32_t w = text_w(&FONT_XS, B[i]) + 10;
                badge(x - w, 45, B[i], i == 1 ? (upd ? C_UPD : C_OK) : C_WARN, C_CARD);
                x -= w + 3;
            }
        text_fit(18, 47, &FONT_XS, t, C_DIM, x - 22);
    }
    while (desc_line(st.c_desc, &at, t, 198))     /* the description: its lines, then 4 from dtop */
        lines++;
    if (st.dtop > lines - 4)             /* (OCT+ past the end) */
        st.dtop = lines > 4 ? lines - 4 : 0;
    at = 0;
    while (desc_line(st.c_desc, &at, t, 198)) {
        if (line >= st.dtop && line < st.dtop + 4) {
            cv_text(18, y, &FONT_XS, t, C_WHITE);
            y += 12;
        }
        line++;
    }
    if (st.dtop + 4 < lines)             /* more below */
        cv_text(220, 98, &FONT_XS, "+", C_WARN);
    cv_rect(18, 112, 204, 1, C_LINE);
    if (st.c_nfiles) {
        uint8_t f = st.c_file;
        char kb[12];
        t[0] = 0;
        if (st.c_nfiles > 1u) {
            char n[8];
            uint_text(f + 1u, n);
            str_cat(t, n);
            str_cat(t, "/");
            uint_text(st.c_nfiles, n);
            str_cat(t, n);
            str_cat(t, " ");
        }
        str_cat(t, st.f_label[f][0] ? st.f_label[f] : "...");
        uint_text(st.f_kb[f], kb);
        str_cat(kb, " KB");
        text_fit(18, 118, &FONT_XS, t, st.f_ok[f] ? C_WHITE : C_DIM, 150);
        if (st.f_label[f][0])
            cv_text(222 - text_w(&FONT_XS, st.f_ok[f] ? kb : "PC only"), 118, &FONT_XS, st.f_ok[f] ? kb : "PC only",
                    st.f_ok[f] ? C_GRAY : C_ERR);
    } else {
        cv_text(18, 118, &FONT_XS, "No file", C_DIM);
    }
}

static void store_footer(void)
{
    static const char *const HELP[5][3] = {
        {"HOME library  FX WiFi", "", ""},
        {"PLAY join  SAVE new password  ARP scan", "REC forget the network (SAVED)", "SEL / FX / HOME back"},
        {"Keys type  G5 abc/ABC/123  REC delete", "Encoders letter  OCT move  SEL hide", "SAVE done  HOME cancel"},
        {"SEL card  PLAY install  ENV mark", "ARP order  GLO category  EDIT filter", "FX WiFi  REC unmark  HOME library"},
        {"PLAY install  ENV mark  ARP next file", "Encoders next  OCT scroll", "SEL / HOME the list"}};
    int32_t i;
    cv_begin(240, 60, C_BG);
    cv_rect(0, 0, 240, 1, C_LINE);
    text_fit(10, 5, &FONT_S, ui.status, ui.status_color ? ui.status_color : C_GRAY, 222);
    if (st.on)
        for (i = 0; i < 3; i++)
            cv_text(10, 21 + i * 12, &FONT_XS, HELP[st.page][i], C_DIM);
    cv_blit(0, 180);
}

static void store_draw(void)
{
    store_header();
    cv_begin(240, 144, C_BG);
    if (!st.on || st.page == SP_WAIT)
        draw_wait();
    else if (st.page == SP_WIFI)
        draw_wifi();
    else if (st.page == SP_TEXT)
        draw_text();
    else if (st.page == SP_LIST)
        draw_slist();
    else
        draw_card();
    cv_blit(0, 36);
    store_footer();
}
