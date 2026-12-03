/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Adrien Tibi (Recursive Field Instruments), Kerem Kilic (Ellic Studio): the control transfers and
 * the host's start, from felucca-bsp's chip/usb_host.c. The storage (bulk only transport) and the roles: 2 TURN. */
/* USB0 as the host of one USB stick (full speed, straight on the port: no hub), included by fm1.c after usb.c.
 * Everything here runs in the main loop: while the port is a host usb.up is 0, so TIMER5's usb_poll leaves the SIE
 * alone. VBUS isn't driven: the stick needs its own power.
 *
 * The role is found, not remembered. The port starts as a device; a computer (or fm1buddy) that configures it keeps it
 * one, so it can always be seen and updated. With none in ROLE_DEVICE_MS it's a host, and with no stick in
 * ROLE_HOST_MS it's a device again, and so on. */
enum { S_DEVCTL = 15, S_TXTYPE = 24, S_TXINTERVAL = 25, S_RXTYPE = 26, S_RXINTERVAL = 27 };
#define ROLE_DEVICE_MS 3000u
#define ROLE_HOST_MS 4000u
#define UH_IO_MS 2000u /* one packet's longest wait: sticks pause to look after their flash */

static uint8_t uh_rx[64 + 4] __attribute__((aligned(4)));
static uint8_t uh_tx[64] __attribute__((aligned(4)));
static uint8_t uh_cfg[256];
static struct {
    uint8_t host, ready, tried, fault, in_ep, out_ep, iface, idle, seen;
    uint32_t since, poll_ms, tag, blocks, block_size;
    char name[25];
    int why;                     /* where the last failure was (a code the app may show) */
} uh;

static void uh_wait(uint32_t ms)
{
    uint32_t t = fm1_ms;
    while (fm1_ms - t < ms)
        fm1_wdt_feed();
}

/* CSR0 (host) until want_set bits are all set and want_clr are all clear: >= 0 the CSR0, < 0 a stall / error / timeout */
static int uh_csr0(uint32_t want_set, uint32_t want_clr)
{
    uint32_t t = fm1_ms, v;
    for (;;) {
        v = sie_rd(S_CSR0);
        if (v & 0x04u) {                                /* RxStall */
            sie_wr(S_CSR0, 0);
            return -2;
        }
        if (v & 0x10u) {                                /* Error: no answer */
            sie_wr(S_CSR0, 0);
            return -1;
        }
        if ((v & want_set) == want_set && !(v & want_clr))
            return (int)v;
        if (fm1_ms - t > 500u)
            return -3;
        fm1_wdt_feed();
    }
}

/* One control transfer to `addr`: SETUP, the IN data stage if any, the status stage. Bytes read, or < 0.
 * Only requests without an OUT data stage (every one used here). */
static int uh_ctl(uint8_t addr, uint8_t rt, uint8_t rq, uint16_t val, uint16_t idx, uint16_t len, uint8_t *out,
                  uint8_t mps)
{
    uint32_t got = 0, n, i;
    int r;
    sie_wr(S_FADDR, addr);
    sie_wr(S_INDEX, 0);
    ep0buf[0] = rt;
    ep0buf[1] = rq;
    ep0buf[2] = (uint8_t)val;
    ep0buf[3] = (uint8_t)(val >> 8);
    ep0buf[4] = (uint8_t)idx;
    ep0buf[5] = (uint8_t)(idx >> 8);
    ep0buf[6] = (uint8_t)len;
    ep0buf[7] = (uint8_t)(len >> 8);
    fm1_usb_ep0_send(ep0buf, 8);
    sie_wr(S_CSR0, 0x0Au);                              /* SetupPkt | TxPktRdy */
    r = uh_csr0(0, 0x02u);
    if (r < 0)
        return r;
    if (len && (rt & 0x80u)) {
        while (got < len) {
            sie_wr(S_CSR0, 0x20u);                      /* ReqPkt */
            r = uh_csr0(0x01u, 0);
            if (r < 0)
                return r;
            n = sie_rd(S_COUNT0);
            if (n > 64u)
                n = 64u;
            fm1_usb_rx_sync();
            for (i = 0; i < n && got + i < len; i++)
                out[got + i] = ep0buf[i];
            sie_wr(S_CSR0, 0);                          /* RxPktRdy done */
            got += n;
            if (n < mps)
                break;
        }
        if (got > len)
            got = len;
        sie_wr(S_CSR0, 0x42u);                          /* status: StatusPkt | TxPktRdy (zero-length OUT) */
        r = uh_csr0(0, 0x02u);
    } else {
        sie_wr(S_CSR0, 0x60u);                          /* status: StatusPkt | ReqPkt (zero-length IN) */
        r = uh_csr0(0x01u, 0);
        if (r >= 0)
            sie_wr(S_CSR0, 0);
    }
    return r < 0 ? r : (int)got;
}

/* ------------------------------------------------------- bulk packets --- */
static void uh_ep_start(void)
{
    sie_wr(S_INDEX, 1);
    fm1_usb_ep_rxbuf(1, uh_rx);
    sie_wr(S_RXMAXP, 0xFF);
    sie_wr(S_RXCSR1, 0x90);      /* clear the data toggle, flush */
    sie_wr(S_RXCSR2, 0);
    sie_wr(S_RXTYPE, 2u << 4 | uh.in_ep);
    sie_wr(S_RXINTERVAL, 0);
    fm1_usb_ep_txbuf(1, uh_tx);
    sie_wr(S_TXMAXP, 0xFF);
    sie_wr(S_TXCSR1, 0x48);      /* clear the data toggle, flush */
    sie_wr(S_TXCSR2, 0x20);      /* TX half of a two-way endpoint */
    sie_wr(S_TXTYPE, 2u << 4 | uh.out_ep);
    sie_wr(S_TXINTERVAL, 0);
    fm1_usb_ep_enable(1u << 1);
}

/* 0, -1 no answer, -2 stall, -3 too long */
static int uh_out(const uint8_t *p, uint32_t n)
{
    uint32_t t = fm1_ms, errors = 0;
    for (uint32_t i = 0; i < n; i++)
        uh_tx[i] = p[i];
    sie_wr(S_INDEX, 1);
    fm1_usb_ep_send(1, uh_tx, n);
    sie_wr(S_TXCSR1, 0x01u);
    for (;;) {
        uint32_t c = sie_rd(S_TXCSR1);
        if (c & 0x20u) {
            sie_wr(S_TXCSR1, 0x48);
            return -2;
        }
        if (c & 0x04u) {
            if (++errors > 8u)
                return -1;
            sie_wr(S_TXCSR1, 0x01u);   /* again, the same toggle */
        } else if (!(c & 0x03u)) {
            return 0;
        }
        if (fm1_ms - t > UH_IO_MS)
            return -3;
        fm1_wdt_feed();
    }
}

/* one packet into d (at most n bytes kept): its length, or < 0 */
static int uh_in(uint8_t *d, uint32_t n)
{
    uint32_t t = fm1_ms, errors = 0;
    sie_wr(S_RXCSR1, 0x20u);     /* ReqPkt */
    for (;;) {
        uint32_t c = sie_rd(S_RXCSR1);
        if (c & 0x40u) {
            sie_wr(S_RXCSR1, 0x90);
            return -2;
        }
        if (c & 0x0Cu) {
            if (++errors > 8u)
                return -1;
            sie_wr(S_RXCSR1, 0x20u);
        } else if (c & 0x01u) {
            uint32_t k = sie_rd(S_RXCOUNT1), i;
            if (k > 64u)
                k = 64u;
            fm1_usb_rx_sync();
            if (k == 64u && n >= 64u && !((uintptr_t)d & 3u)) {
                for (i = 0; i < 16u; i++)
                    ((uint32_t *)(void *)d)[i] = ((uint32_t *)(void *)uh_rx)[i];
            } else {
                for (i = 0; i < k && i < n; i++)
                    d[i] = uh_rx[i];
            }
            sie_wr(S_RXCSR1, 0x10u);   /* taken: released as felucca-bsp's host does */
            return (int)k;
        }
        if (fm1_ms - t > UH_IO_MS)
            return -3;
        fm1_wdt_feed();
    }
}

static void uh_clear_halt(uint8_t ep)
{
    uh_ctl(1, 0x02, 1, 0, ep, 0, 0, 64);
    uh_ep_start();               /* (only between transfers, and with both cleared: both toggles start again) */
}
static void uh_recover(void)     /* the bulk only transport's reset */
{
    uh_ctl(1, 0x21, 0xFF, 0, uh.iface, 0, 0, 64);
    uh_ctl(1, 0x02, 1, 0, 0x80u | uh.in_ep, 0, 0, 64);
    uh_clear_halt(uh.out_ep);
}

/* ------------------------------------------------------- SCSI commands --- */
/* a command with an IN data stage (or none): 0, > 0 the stick said it failed, < 0 the transport did */
static int uh_scsi(const uint8_t *cdb, uint32_t cl, uint8_t *d, uint32_t len)
{
    uint8_t w[31] = {'U', 'S', 'B', 'C'}, s[13];
    uint32_t got = 0, i;
    int r, stalled = 0;
    uh.tag++;
    for (i = 0; i < 4u; i++) {
        w[4 + i] = (uint8_t)(uh.tag >> (8u * i));
        w[8 + i] = (uint8_t)(len >> (8u * i));
    }
    w[12] = len ? 0x80 : 0;
    w[14] = (uint8_t)cl;
    for (i = 0; i < cl; i++)
        w[15 + i] = cdb[i];
    if ((r = uh_out(w, 31)) < 0) {
        uh.why = r * 10 - 1;
        return r;
    }
    while (got < len) {
        r = uh_in(d + got, len - got);
        if (r == -2) {
            stalled = 1;
            break;
        }
        if (r < 0) {
            uh.why = r * 10 - 2;
            return r;
        }
        got += (uint32_t)r;
        if (r < 64)
            break;
    }
    if (stalled) { /* (the IN pipe's toggle only: OUT's goes on) */
        uh_ctl(1, 0x02, 1, 0, 0x80u | uh.in_ep, 0, 0, 64);
        sie_wr(S_INDEX, 1);
        sie_wr(S_RXCSR1, 0x90);
    } else {
        sie_wr(S_INDEX, 1);
    }
    r = uh_in(s, 13);
    if (r != 13 || s[0] != 'U' || s[1] != 'S' || s[2] != 'B' || s[3] != 'S' || s[4] != w[4] || s[5] != w[5]) {
        uh.why = r < 0 ? r * 10 - 3 : -99;
        return -4;
    }
    if (s[12])
        return 1;
    return got < len ? 2 : 0;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int uh_stick(void)        /* configured: what is it, and is it ready */
{
    uint8_t b[36];
    static const uint8_t INQUIRY[6] = {0x12, 0, 0, 0, 36, 0}, READY[6], SENSE[6] = {3, 0, 0, 0, 18, 0},
                         CAPACITY[10] = {0x25};
    uint32_t i, n = 0;
    if (uh_scsi(INQUIRY, 6, b, 36) < 0)
        return 0;
    for (i = 8; i < 32u; i++)    /* the maker and the model */
        if (b[i] > ' ' && b[i] < 0x7Fu)
            uh.name[n++] = (char)b[i];
        else if (n && uh.name[n - 1] != ' ')
            uh.name[n++] = ' ';
    uh.name[n] = 0;
    for (i = 0; i < 30u; i++) {  /* up to 3 s to be ready */
        int r = uh_scsi(READY, 6, 0, 0);
        if (!r)
            break;
        if (r < 0)
            return 0;
        uh_scsi(SENSE, 6, b, 18);
        uh_wait(100);
    }
    if (uh_scsi(CAPACITY, 10, b, 8))
        return 0;
    uh.blocks = be32(b) + 1u;
    uh.block_size = be32(b + 4);
    uh.why = uh.block_size == 512u ? 0 : -90;
    return uh.block_size == 512u;
}

/* the first bulk only, SCSI storage interface with both endpoints */
static int uh_find(uint32_t n)
{
    uint32_t i = 0, in = 0, out = 0, here = 0;
    while (i + 2u <= n && uh_cfg[i] >= 2u && i + uh_cfg[i] <= n) {
        if (uh_cfg[i + 1] == 4u && uh_cfg[i] >= 9u) {
            here = !uh_cfg[i + 3] && uh_cfg[i + 5] == 8u && uh_cfg[i + 6] == 6u && uh_cfg[i + 7] == 0x50u;
            in = out = 0;
            uh.iface = uh_cfg[i + 2];
        } else if (here && uh_cfg[i + 1] == 5u && uh_cfg[i] >= 7u && (uh_cfg[i + 3] & 3u) == 2u) {
            if (uh_cfg[i + 2] & 0x80u)
                in = uh_cfg[i + 2] & 15u;
            else
                out = uh_cfg[i + 2] & 15u;
            if (in && out) {
                uh.in_ep = (uint8_t)in;
                uh.out_ep = (uint8_t)out;
                return 1;
            }
        }
        i += uh_cfg[i];
    }
    return 0;
}

static int uh_connect(void)
{
    uint8_t d8[8], mps;
    uint32_t total;
    if (sie_rd(S_DEVCTL) & 0x20u) {
        uh.why = -80;            /* low speed: a mouse or keyboard */
        return 0;
    }
    sie_wr(S_POWER, 0x08u);      /* bus reset */
    uh_wait(30);
    sie_wr(S_POWER, 0);
    uh_wait(30);
    uh.why = -81;
    if (uh_ctl(0, 0x80, 6, 0x0100, 0, 8, d8, 8) < 8)
        return 0;
    mps = d8[7] == 16u || d8[7] == 32u || d8[7] == 64u ? d8[7] : 8u;
    uh.why = -82;
    if (uh_ctl(0, 0x00, 5, 1, 0, 0, 0, mps) < 0)
        return 0;
    uh_wait(10);
    uh.why = -83;
    if (uh_ctl(1, 0x80, 6, 0x0200, 0, 9, uh_cfg, mps) < 9)
        return 0;
    total = (uint32_t)(uh_cfg[2] | uh_cfg[3] << 8);
    if (total > sizeof uh_cfg)
        total = sizeof uh_cfg;
    int r = uh_ctl(1, 0x80, 6, 0x0200, 0, (uint16_t)total, uh_cfg, mps);
    uh.why = -84;                /* not a stick (or on a hub) */
    if (r < 9 || !uh_find((uint32_t)r))
        return 0;
    uh.why = -85;
    if (uh_ctl(1, 0x00, 9, uh_cfg[5], 0, 0, 0, mps) < 0)
        return 0;
    uh_wait(20);
    uh_ep_start();
    return uh_stick();
}

/* --------------------------------------------------------------- roles --- */
static void uh_be_host(void)
{
    usb.up = 0;                  /* TIMER5 leaves the SIE to the main loop */
    RING_PUBLISH();
    usb.config = 0;
    usb.suspended = 0;
    mo_r = mo_w;
    usb.sx_on = 0;
    sx_collect = sx_ready = sx_busy = 0;
    so_r = so_w;
    usb.timeouts = 0;
    fm1_usb_off();
    fm1_usb_reset();
    uh_wait(25);
    fm1_usb_host_attach(ep0buf);
    uh_wait(25);
    sie_wr(S_INTRUSBE, 0);
    sie_wr(S_INTRTX1E, 0);
    sie_wr(S_INTRTX2E, 0);
    sie_wr(S_INTRRX1E, 0);
    sie_wr(S_INTRRX2E, 0);
    fm1_usb_ep_enable(0x1Fu);
    sie_wr(S_FADDR, 0);
    sie_wr(S_DEVCTL, 0x03u);     /* session + host request */
    uh.host = 1;
    uh.ready = uh.tried = uh.seen = uh.idle = uh.fault = 0;
    uh.since = fm1_ms;
}
static void uh_be_device(void)
{
    uh.host = uh.ready = 0;
    fm1_usb_off();
    uh_wait(50);
    usb_start();
    uh.since = fm1_ms;
}

static void usb_role_task(void)  /* the main loop, instead of usb_retry */
{
    uint32_t now = fm1_ms;
    if (usb.detached)
        return;
    if (!uh.host) {
        usb_retry(now);
        if (usb.config && !usb.suspended)
            uh.since = now;      /* a computer is there */
        else if (now - uh.since > ROLE_DEVICE_MS && !sx_busy)
            uh_be_host();
        return;
    }
    if (uh.fault) {
        uh_be_host();
        return;
    }
    if (now - uh.poll_ms < 20u)
        return;
    uh.poll_ms = now;
    if (!fm1_usb_line()) {
        uh.seen = 0;
        if (uh.idle < 50u)
            uh.idle++;
        if (uh.idle >= 25u) {    /* 500 ms with nothing on the line: unplugged */
            uh.ready = uh.tried = 0;
            if (now - uh.since > ROLE_HOST_MS)
                uh_be_device();
        }
        return;
    }
    uh.idle = 0;
    if (uh.ready) {
        uh.since = now;
        return;
    }
    if (uh.tried >= 3u) {        /* something that isn't a stick: let a computer have a turn */
        if (now - uh.since > ROLE_HOST_MS)
            uh_be_device();
        return;
    }
    if (++uh.seen < 5u)
        return;
    uh.seen = 0;
    uh.since = now;
    if (uh_connect())
        uh.ready = 1;
    else
        uh.tried++;
}

int usb_role(void) { return uh.host ? uh.ready ? USB_STICK : USB_LOOKING : usb.config && !usb.suspended ? USB_COMPUTER : USB_NONE; }
int stick_error(void) { return uh.why; }
const char *stick_name(void) { return uh.name; }
uint32_t stick_blocks(void) { return uh.ready ? uh.blocks : 0; }
int stick_read(uint32_t block, uint32_t n, void *d)
{
    uint8_t c[10] = {0x28, 0, (uint8_t)(block >> 24), (uint8_t)(block >> 16), (uint8_t)(block >> 8), (uint8_t)block, 0,
                     (uint8_t)(n >> 8), (uint8_t)n, 0};
    static const uint8_t SENSE[6] = {3, 0, 0, 0, 18, 0};
    uint8_t s[18];
    if (!uh.ready || !n || n > 128u || block >= uh.blocks || n > uh.blocks - block)
        return -1;
    for (int t = 0; t < 2; t++) {
        int r = uh_scsi(c, 10, d, n * 512u);
        if (!r)
            return 0;
        if (r > 0)
            uh_scsi(SENSE, 6, s, 18);
        else if (fm1_usb_line())
            uh_recover();
        else
            break;
    }
    uh.ready = 0;
    uh.fault = 1;                /* the main loop starts the port again */
    return -1;
}
