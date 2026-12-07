/* SPDX-License-Identifier: MPL-2.0 */
/* The flash helper: our own replacement for JieLi's wl82loader, so the chip firmware ships no JieLi blob.
 *
 * Same scheme as the copy screen (../splash): the chip uploads this image to the FM-1's RAM with the ROM's
 * WRITE_MEMORY, then calls it with the ROM's JUMP, once per command; each call reads its command from the mailbox,
 * does it, and returns to the ROM. Data goes through the 4 KiB buffer: the chip reads it with the ROM's READ_MEMORY
 * (after READ) or fills it with WRITE_MEMORY (before PROGRAM). Nothing here uses the ROM's own code.
 *
 * The SPI NOR access is felucca-bsp's chip/fm1_flash.h (MPL-2.0; Leo Kuroshita / Hugelton Instruments, Kerem Kilic,
 * Julius Vitkauskas, hdavid; written against the public JieLi AC79 SDK, Apache-2.0): SFC (XIP) off, the flash pins to
 * SPI0 and PD0 (CS#), one byte at a time, the SFC state restored after. Differences, for the ROM's context:
 *   - no TIMER4 (the ROM may not run it): every wait is a bounded loop count;
 *   - no cache invalidation (the ROM runs from mask ROM, not from XIP), no CPU1 gate (CPU1 is not running);
 *   - IOMAP_CON0 and PD0 restored as found (the ROM's state is unknown);
 *   - a part still busy at the bound is reported (FH_ERR_TIMEOUT), never reset: the chip tries again or gives up.
 * Writes only inside [0x4000, 0xFF000): the boot area and the factory sector, never, whatever the chip asks.
 *
 * Written 2026-12-02. On the FM-1 (2026-12-06): reads identical to wl82loader's, then LOADs written by it alone.
 * ERASE64, the CRC and the blank chunks (2026-12-06, later): not yet on the FM-1.
 *
 * Commands (mailbox.cmd), result in mailbox.result (0x600D0000 | cmd, or 0xBAD00000 | err << 8 | cmd):
 *   1 INFO     value = JEDEC ID, value2 = SR1 | SR2 << 8, diag = SFC_CON, diag2 = SPI0_CON, diag3 = SPI0_BAUD,
 *              diag4 = IOMAP_CON0, diag5 = PORTD_DIR << 16 | PORTD_OUT, diag6 = PORTD_DIE << 16 | PORTD_PU (low
 *              halves), diag7 = IOMAP_CON1, all as found
 *   2 READ     arg0 = flash offset, arg1 = length (<= 4096): into the buffer
 *   3 PROGRAM  arg0 = a 4 KiB sector: erase it, program it from the buffer, read it back and compare; value = the
 *              CRC-32 (IEEE) of what was read back, for the chip to check against its own data. arg1: bits 0-7, the
 *              buffer's 512-byte chunks the chip did not send (blank: filled with FF here); FH_ERASED, the sector is
 *              in a block ERASE64 just erased (no sector erase). Blank 256-byte pages are not programmed
 *   4 RESET    the chip restarts (PWR_CON core reset, as fm1_flash.h fl_reset_busy): no return, no answer. Still
 *              running after a while: FH_ERR_TIMEOUT (the reset did not happen)
 *   5 NOP      a sign of life (the result only)
 *   6 ERASE64  arg0 = a 64 KiB block, wholly inside the write area: erased at once (the 16 sectors then take
 *              PROGRAM with FH_ERASED)
 *   7 SPIN     arg0 = n status reads (RDSR), nothing else: the chip times it, for the cost of one poll
 *   8 CLOCK    read only: value = CLK_SYS_CON, value2 = CLK_MUX_CON, diag/diag2 = PLL1 CON0/1, diag3/diag4 = PLL0
 *              CON0/1, diag5 = CLK_HSB_CON; then delay(CLOCK_LOOPS): diag6 = TIMER4 ticks (24 MHz) over it, diag7 =
 *              TIMER4 before (the chip also times the call: the CPU's speed in the ROM's mode)
 * FH_FAST (bit 31 of cmd) with READ, PROGRAM, ERASE64 or SPIN: run it on the fast clock (see FAST_SYS), back to the
 * ROM's clock before returning. Every call returns the clock as it leaves it (clk_sys, clk_hsb, clk_mux) and whether it
 * ran fast (fast), for the chip to check.
 * For the log: PROGRAM puts the status polls of its erase in diag and of its page programs in value2; ERASE64 those of
 * its erase in diag. */
#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(a))
#define SFC_CON REG32(0x40200u)                 /* bit31 busy; [11:8] read mode */
#define SPI0_CON REG32(0x11C00u)                /* b15 PND, b14 PCLR, b12 DIR=rx, b3 */
#define SPI0_BAUD REG32(0x11C04u)
#define SPI0_BUF REG32(0x11C08u)
#define IOMAP_CON0 REG32(0x5101Cu)              /* b5: SPI0's port, 0 = 'A' (PORTD), 1 = 'B' (PORTC) (SDK spi.h) */
#define IOMAP_CON1 REG32(0x51020u)              /* b1: cleared by the SDK's SPI0 set-up */
#define PORTD_OUT REG32(0x500C0u)               /* PD0 = flash CS# */
#define PORTD_DIR REG32(0x500C8u)               /* 0 = output */
#define PORTD_DIE REG32(0x500CCu)               /* 1 = digital input on */
#define PORTD_PU REG32(0x500D0u)
/* The flash on SPI0 port A (AC79 SDK include_lib/driver/cpu/wl82/asm/spi.h, SPI0_PLATFORM_DATA_BEGIN, Apache-2.0):
 * PD0 CS#, PD1 DI (the flash's DO), PD2 WP#, PD3 HOLD#, PD4 CLK, PD5 DO (the flash's DI). A firmware finds them set
 * up by the boot; in the ROM's download mode they are all inputs (seen 2026-12-06: PORTD_DIR 0xFFFF, the flash read
 * as FF), so enter() sets them up and leave() puts them back as found. */
#define PD_CS 0x01u
#define PD_DI 0x02u
#define PD_WP 0x04u
#define PD_HOLD 0x08u
#define PD_CLK 0x10u
#define PD_DO 0x20u
#define PD_ALL 0x3Fu
#define ROM_BAUD 3u                             /* Fspi = its clock / (BAUD + 1); the ROM leaves 0 */
#define PWR_CON REG32(0x10000u)
/* the system clock (felucca-bsp chip/fm1_clock.h, read off FM-1s: 360 MHz under M-VAVE's bootloader, PLL1 * 2/3) */
#define CLK_HSB_CON REG32(0x10008u)
#define CLK_MUX_CON REG32(0x1000Cu)
#define CLK_SYS_CON REG32(0x10014u)
#define CLK_PLL1_CON0 REG32(0x119A8u)
#define CLK_PLL1_CON1 REG32(0x119ACu)
#define CLK_PLL0_CON0 REG32(0x119A0u)
#define CLK_PLL0_CON1 REG32(0x119A4u)
#define CLK_T4_CNT REG32(0x10804u)              /* TIMER4, 24 MHz from the crystal, if the ROM runs it */
#define CLOCK_LOOPS 200000u
/* The fast clock (FH_FAST, 2026-12-07). In the ROM's mode (measured on the FM-1): CLK_SYS_CON 0x80, MUX 0x1C1, HSB 0,
 * PLL1 off, PLL0 running at 24 / 12 * 240 = 480 MHz (0x0940022B 0x3F5030EE: likely the ROM's USB clock), the CPU near
 * 24 MHz (4.4 delay turns per us). Only from exactly that state, the system clock goes to PLL0 * 2/3 = 320 MHz (source
 * 2, as m-bootloader runs the FM-1; HSB /2, LSB /3 as under M-VAVE's), the steps of fm1_clock.h (off the mux, on the
 * crystal, while it changes), and back to the state found before the call returns. No PLL is touched. */
#define ROM_SYS 0x80u
#define ROM_PLL0_CON0 0x0940022Bu
#define ROM_PLL0_MUL 0x0EEu                     /* CON1 [11:0]: multiplier - 2 */
#define FAST_SYS 2u                             /* PLL0 * 2/3 */
#define FAST_HSB 0x00010200u                    /* [17:16] HSB /2, [10:8] LSB /3 */
/* SPI0's clock does not follow the system clock (measured 2026-12-07 with BAUD 7 on the fast clock: a status poll,
 * 2 bytes, took 5.32 us = 3 MHz = 24 MHz / 8, the crystal's): the same BAUD as on the ROM's clock, 24 / 4 = 6 MHz,
 * the serial clock every read and write so far ran at */
#define FAST_BAUD ROM_BAUD
#define FH_FAST 0x80000000u                     /* in mailbox.cmd: run this command on the fast clock */

#define BUF_SIZE 4096u
#define WRITE_MIN 0x4000u
#define WRITE_END 0xFF000u
#define FLASH_END 0x100000u

enum { FH_INFO = 1, FH_READ = 2, FH_PROGRAM = 3, FH_RESET = 4, FH_NOP = 5, FH_ERASE64 = 6, FH_SPIN = 7, FH_CLOCK = 8 };
#define FH_ERASED 0x100u                        /* PROGRAM arg1: in a block just erased */
#define BLOCK_SIZE 0x10000u
enum { FH_ERR_RANGE = 1, FH_ERR_MODE = 2, FH_ERR_WEL = 3, FH_ERR_TIMEOUT = 4, FH_ERR_VERIFY = 5, FH_ERR_CMD = 6 };

typedef struct {
    uint32_t magic;                             /* 'FLHP' */
    uint32_t cmd, arg0, arg1;
    uint32_t result;
    uint32_t value, value2;
    uint32_t diag, diag2, diag3;
    uint32_t calls;
    uint32_t diag4, diag5;                      /* INFO: IOMAP_CON0, PORTD_DIR << 16 | PORTD_OUT (as found) */
    uint32_t diag6, diag7;                      /* INFO: PORTD_DIE << 16 | PORTD_PU, IOMAP_CON1 (as found) */
    uint32_t clk_sys, clk_hsb, clk_mux;         /* every call: the clock as left when it returns */
    uint32_t fast;                              /* 1: this call ran on the fast clock; 0: not (not asked, or the
                                                   clock not in the ROM's known state) */
} mailbox_t;

__attribute__((section(".mailbox"), used)) volatile mailbox_t mailbox = {0x50484C46u};
__attribute__((section(".buffer"), used, aligned(4))) uint8_t buffer[BUF_SIZE];

typedef struct {
    uint32_t sfc_con, spi_con, iomap, pd_out, pd_dir;
    uint32_t iomap1, pd_die, pd_pu, baud;
} saved_t;

/* ---------------------------------------------------------------- SPI0 (fm1_flash.h) */
static inline void csync(void) { __asm__ volatile("csync" ::: "memory"); }
static void delay(uint32_t n)
{
    volatile uint32_t i = n;
    while (i--)
        ;
}

static void cs(int high)
{
    PORTD_DIR &= ~1u;
    if (high)
        PORTD_OUT |= 1u;
    else
        PORTD_OUT &= ~1u;
    delay(10);
}

static void spi_wait(void)
{
    uint32_t n = 50000000u;
    csync();
    while (!(SPI0_CON & 0x8000u))
        if (--n == 0)
            break;
    SPI0_CON |= 0x4000u;
}

static void tx(uint8_t b)
{
    SPI0_CON |= 8u;
    SPI0_CON &= ~0x1000u;
    SPI0_BUF = b;
    spi_wait();
    SPI0_CON &= ~8u;
}

static uint8_t rx(void)
{
    uint8_t v;
    SPI0_CON |= 8u;
    SPI0_CON |= 0x1000u;
    SPI0_BUF = 0xFFu;
    spi_wait();
    v = (uint8_t)SPI0_BUF;
    SPI0_CON &= ~8u;
    return v;
}

static void addr(uint32_t a)
{
    tx((uint8_t)(a >> 16));
    tx((uint8_t)(a >> 8));
    tx((uint8_t)a);
}

static uint8_t rdsr(uint8_t c)
{
    uint8_t v;
    cs(0);
    tx(c);
    v = rx();
    cs(1);
    return v;
}

static void wren(void)
{
    cs(0);
    tx(0x06);
    cs(1);
}

/* the part idle (SR1 bit 0 clear) within n polls; polls counts them (for the log) */
static uint32_t polls;
static int wait_ready(uint32_t n)
{
    while (n--) {
        polls++;
        if (!(rdsr(0x05) & 1u))
            return 0;
    }
    return FH_ERR_TIMEOUT;
}

/* CRC-32 (IEEE, reflected), 4 bits at a time */
static const uint32_t crc_nib[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};

/* ---------------------------------------------------------------- the fast clock */
static uint32_t spi_baud = ROM_BAUD;            /* SPI0_BAUD for this call (enter) */
static uint32_t clk_sys0, clk_hsb0, clk_mux0;

static int clock_fast(void)
{
    clk_sys0 = CLK_SYS_CON;
    clk_hsb0 = CLK_HSB_CON;
    clk_mux0 = CLK_MUX_CON;
    if ((clk_sys0 & 0xFFu) != ROM_SYS || !(clk_mux0 & 0x100u) || CLK_PLL0_CON0 != ROM_PLL0_CON0 ||
        (CLK_PLL0_CON1 & 0xFFFu) != ROM_PLL0_MUL || (CLK_PLL1_CON0 & 3u) != 0u)
        return 0;                               /* not the state measured: stay as found */
    CLK_MUX_CON = clk_mux0 & ~0x100u;           /* on the crystal meanwhile */
    csync();
    delay(100);
    CLK_HSB_CON = (clk_hsb0 & ~0x30700u) | FAST_HSB;   /* the buses' dividers first */
    CLK_SYS_CON = (clk_sys0 & ~0xFFu) | FAST_SYS;
    csync();
    CLK_MUX_CON = clk_mux0;                     /* back onto the mux: 320 MHz */
    csync();
    delay(100);
    spi_baud = FAST_BAUD;
    return 1;
}

static void clock_back(void)
{
    CLK_MUX_CON = clk_mux0 & ~0x100u;
    csync();
    delay(100);
    CLK_SYS_CON = clk_sys0;                     /* the ROM's source, then its dividers */
    csync();
    CLK_HSB_CON = clk_hsb0;
    csync();
    CLK_MUX_CON = clk_mux0;
    csync();
    delay(100);
    spi_baud = ROM_BAUD;
}

static int enter(saved_t *s)
{
    uint32_t mode;
    s->sfc_con = SFC_CON;
    s->spi_con = SPI0_CON;
    s->iomap = IOMAP_CON0;
    s->pd_out = PORTD_OUT;
    s->pd_dir = PORTD_DIR;
    s->iomap1 = IOMAP_CON1;
    s->pd_die = PORTD_DIE;
    s->pd_pu = PORTD_PU;
    s->baud = SPI0_BAUD;
    mode = (s->sfc_con >> 8) & 0xFu;
    if (mode == 6u || mode == 7u)               /* continuous-read XIP: not handled (as fm1_flash.h) */
        return FH_ERR_MODE;
    csync();
    while ((int32_t)SFC_CON < 0)                /* SFC idle */
        ;
    SFC_CON = 0;                                /* XIP off */
    IOMAP_CON0 &= ~0x20u;                       /* SPI0 on port A (PORTD) */
    IOMAP_CON1 &= ~0x02u;                       /* (as the SDK's SPI0 set-up) */
    /* the pins: CS#, WP# and HOLD# high, CLK and DO driven, DI an input (1-bit SPI: the flash drives only DI) */
    PORTD_OUT |= PD_CS | PD_WP | PD_HOLD;
    PORTD_DIR &= ~(PD_CS | PD_WP | PD_HOLD | PD_CLK | PD_DO);
    PORTD_DIR |= PD_DI;
    PORTD_DIE |= PD_DI;
    PORTD_PU |= PD_DI;
    SPI0_CON = 0;
    if (s->baud < spi_baud)                     /* the ROM's 0: its full clock, slowed down (more on the fast clock) */
        SPI0_BAUD = spi_baud;
    SPI0_CON = 0x1029u;                         /* SDK default */
    csync();
    return 0;
}

static void leave(const saved_t *s)
{
    PORTD_OUT = (PORTD_OUT & ~PD_ALL) | (s->pd_out & PD_ALL);
    PORTD_DIR = (PORTD_DIR & ~PD_ALL) | (s->pd_dir & PD_ALL);
    PORTD_DIE = (PORTD_DIE & ~PD_ALL) | (s->pd_die & PD_ALL);
    PORTD_PU = (PORTD_PU & ~PD_ALL) | (s->pd_pu & PD_ALL);
    SPI0_CON = s->spi_con;
    SPI0_BAUD = s->baud;
    IOMAP_CON1 = s->iomap1;
    IOMAP_CON0 = s->iomap;
    csync();
    while ((int32_t)SFC_CON < 0)
        ;
    SFC_CON = s->sfc_con;
    csync();
}

/* ---------------------------------------------------------------- commands */
static int do_info(void)
{
    saved_t s;
    uint32_t id;
    int rc = enter(&s);
    mailbox.diag = s.sfc_con;
    mailbox.diag2 = s.spi_con;
    mailbox.diag3 = SPI0_BAUD;
    mailbox.diag4 = s.iomap;
    mailbox.diag5 = (s.pd_dir & 0xFFFFu) << 16 | (s.pd_out & 0xFFFFu);
    mailbox.diag6 = (s.pd_die & 0xFFFFu) << 16 | (s.pd_pu & 0xFFFFu);
    mailbox.diag7 = s.iomap1;
    if (rc)
        return rc;
    cs(0);
    tx(0x9F);
    id = (uint32_t)rx() << 16;
    id |= (uint32_t)rx() << 8;
    id |= rx();
    cs(1);
    mailbox.value = id;
    mailbox.value2 = rdsr(0x05) | (uint32_t)rdsr(0x35) << 8;
    leave(&s);
    return 0;
}

static int do_read(uint32_t off, uint32_t n)
{
    saved_t s;
    uint32_t i;
    int rc;
    if (n == 0 || n > BUF_SIZE || off >= FLASH_END || n > FLASH_END - off)
        return FH_ERR_RANGE;
    if ((rc = enter(&s)) != 0)
        return rc;
    cs(0);
    tx(0x0B);                                   /* fast read: address, one dummy byte */
    addr(off);
    tx(0xFF);
    for (i = 0; i < n; i++)
        buffer[i] = rx();
    cs(1);
    leave(&s);
    return 0;
}

/* the page (256 bytes) at p in the buffer is all FF */
static int blank_page(uint32_t p)
{
    uint32_t i;
    for (i = 0; i < 256u; i++)
        if (buffer[p + i] != 0xFFu)
            return 0;
    return 1;
}

/* the CRC-32 state after the buffer's n bytes from p */
static uint32_t crc_buf(uint32_t crc, uint32_t p, uint32_t n)
{
    while (n--) {
        crc ^= buffer[p++];
        crc = (crc >> 4) ^ crc_nib[crc & 15u];
        crc = (crc >> 4) ^ crc_nib[crc & 15u];
    }
    return crc;
}

/* erase the sector (unless its block was just erased), program its non-blank pages from the buffer, read it back:
 * compared with the buffer, and its CRC-32 in value. The CPU is slow in the ROM's mode: the CRC is computed while
 * the flash is busy (during the sector erase, else page by page during each page program), over the buffer, which
 * the read-back then equals byte for byte (else FH_ERR_VERIFY) */
static int do_program(uint32_t off, uint32_t flags)
{
    saved_t s;
    uint32_t p, i, crc = 0xFFFFFFFFu;
    int rc, crc_done = 0;
    if ((off & 0xFFFu) || off < WRITE_MIN || off >= WRITE_END)
        return FH_ERR_RANGE;
    for (p = 0; p < 8u; p++)                    /* the chunks the chip did not send: blank */
        if (flags >> p & 1u)
            for (i = 0; i < 512u; i++)
                buffer[p * 512u + i] = 0xFFu;
    if ((rc = enter(&s)) != 0)
        return rc;
    polls = 0;
    mailbox.diag = 0;
    if (!(flags & FH_ERASED)) {
        wren();
        if (!(rdsr(0x05) & 2u)) {
            rc = FH_ERR_WEL;
            goto out;
        }
        cs(0);
        tx(0x20);                               /* sector erase, 4 KiB */
        addr(off);
        cs(1);
        crc = crc_buf(crc, 0, BUF_SIZE);        /* (while it erases) */
        crc_done = 1;
        rc = wait_ready(2000000u);              /* (a NOR sector erase: 400 ms at most; a poll: a few us) */
        mailbox.diag = polls;
        if (rc)
            goto out;
    }
    polls = 0;
    for (p = 0; p < BUF_SIZE; p += 256u) {
        if (blank_page(p)) {                    /* erased already */
            if (!crc_done)
                crc = crc_buf(crc, p, 256u);
            continue;
        }
        wren();
        if (!(rdsr(0x05) & 2u)) {
            rc = FH_ERR_WEL;
            goto out;
        }
        cs(0);
        tx(0x02);                               /* page program */
        addr(off + p);
        for (i = 0; i < 256u; i++)
            tx(buffer[p + i]);
        cs(1);
        if (!crc_done)
            crc = crc_buf(crc, p, 256u);        /* (while it programs) */
        if ((rc = wait_ready(200000u)) != 0)    /* (a page: 3 ms at most) */
            goto out;
    }
    cs(0);
    tx(0x0B);
    addr(off);
    tx(0xFF);
    for (i = 0; i < BUF_SIZE; i++)
        if (rx() != buffer[i]) {
            rc = FH_ERR_VERIFY;
            break;
        }
    cs(1);
    mailbox.value = ~crc;
    mailbox.value2 = polls;
out:
    leave(&s);
    return rc;
}

/* erase a 64 KiB block at once (16 sector erases cost about 16 times as long) */
static int do_erase64(uint32_t off)
{
    saved_t s;
    int rc;
    if ((off & (BLOCK_SIZE - 1u)) || off < WRITE_MIN || off >= WRITE_END || BLOCK_SIZE > WRITE_END - off)
        return FH_ERR_RANGE;
    if ((rc = enter(&s)) != 0)
        return rc;
    wren();
    if (!(rdsr(0x05) & 2u)) {
        rc = FH_ERR_WEL;
        goto out;
    }
    cs(0);
    tx(0xD8);                                   /* block erase, 64 KiB */
    addr(off);
    cs(1);
    polls = 0;
    rc = wait_ready(6000000u);                  /* (a NOR block erase: 2 s at most) */
    mailbox.diag = polls;
out:
    leave(&s);
    return rc;
}

/* ---------------------------------------------------------------- entry */
__attribute__((section(".text.entry"), used)) void helper_entry(void)
{
    uint32_t cmd = mailbox.cmd & 0xFFu;
    int rc, fast = 0;
    mailbox.calls++;
    spi_baud = ROM_BAUD;
    if ((mailbox.cmd & FH_FAST) && (cmd == FH_READ || cmd == FH_PROGRAM || cmd == FH_ERASE64 || cmd == FH_SPIN))
        fast = clock_fast();
    switch (cmd) {
    case FH_INFO:
        rc = do_info();
        break;
    case FH_READ:
        rc = do_read(mailbox.arg0, mailbox.arg1);
        break;
    case FH_PROGRAM:
        rc = do_program(mailbox.arg0, mailbox.arg1);
        break;
    case FH_RESET:
        PWR_CON |= 1u << 4;                     /* core reset */
        delay(2000000u);                        /* (it takes effect at once; still here after this: it did not) */
        rc = FH_ERR_TIMEOUT;                    /* answered: the chip can still end the session another way */
        break;
    case FH_NOP:
        rc = 0;
        break;
    case FH_ERASE64:
        rc = do_erase64(mailbox.arg0);
        break;
    case FH_SPIN: {
        saved_t s;
        uint32_t n = mailbox.arg0;
        if ((rc = enter(&s)) != 0)
            break;
        while (n--)
            (void)rdsr(0x05);
        leave(&s);
        break;
    }
    case FH_CLOCK: {                            /* read only: the clock as the ROM runs it, and a timed loop */
        uint32_t t0;
        mailbox.value = CLK_SYS_CON;
        mailbox.value2 = CLK_MUX_CON;
        mailbox.diag = CLK_PLL1_CON0;
        mailbox.diag2 = CLK_PLL1_CON1;
        mailbox.diag3 = CLK_PLL0_CON0;
        mailbox.diag4 = CLK_PLL0_CON1;
        mailbox.diag5 = CLK_HSB_CON;
        t0 = CLK_T4_CNT;
        delay(CLOCK_LOOPS);
        mailbox.diag6 = CLK_T4_CNT - t0;        /* 0: TIMER4 not running (the chip times the call instead) */
        mailbox.diag7 = t0;
        rc = 0;
        break;
    }
    default:
        rc = FH_ERR_CMD;
        break;
    }
    if (fast)
        clock_back();
    mailbox.fast = (uint32_t)fast;
    mailbox.clk_sys = CLK_SYS_CON;
    mailbox.clk_hsb = CLK_HSB_CON;
    mailbox.clk_mux = CLK_MUX_CON;
    mailbox.result = rc ? 0xBAD00000u | (uint32_t)rc << 8 | cmd : 0x600D0000u | cmd;
}
