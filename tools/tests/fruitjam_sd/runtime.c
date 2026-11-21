// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The engine as the kernel builds it (fruitjam_sd.c, copied beside this file's fruitjam_sd_hw.h), with only the
 * board's fixed primitives replaced: a card model on the other side of the wire, the DMA and the PIO as mocks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fruitjam_sd.c"
uint32_t fj_test_capture[262]; /* FJ_HW_CAPTURE for host runs: two captures. */

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %s:%d: %s\n",__func__,__LINE__,#x); exit(1); } } while (0)
static unsigned tests;
static struct {
    uint64_t us;
    uint32_t sys_hz, now_step;
    bool output, cmd_bit, sampled, pio, dma, en, abort, claimed, prepared;
    bool resource_fail, silent8, no_card, ocr_busy, select_busy, fail_busy, fail_abort;
    unsigned txbits, rxbits, response_bits, starts, wire_commands, busy_polls;
    uint8_t tx[6], response[17], csd[17];
    bool status_x; uint32_t status_words[19]; uint8_t status_bytes[64];
    /* high speed: the card's speed (switched once its status is sent), the receiver's timing (period 0: the shipped one),
     * each period's eye of sample points, and single reads served from the sector the command names */
    bool card_hs, by_lba, flat, stuck_hs, tx_fast, tx_bad; int pending_hs; unsigned salt, tx_low, tx_high; unsigned rx_period, rx_sample, rx_applies, rx_next_period, rx_next_sample; uint8_t eye_lo[19], eye_hi[19];
    bool custom_csd;
    /* the PIO command machine - absent, garbling a capture, and the commands it took (their indices) */
    bool no_engine, pio_garble; unsigned pio_commands, pio_history[256];
    bool sending;       /* a read command answered and its data not yet clocked out or stopped: CMD13 reports data */
    unsigned history[2048], history_count;
    uint32_t arguments[2048];
    int corrupt_cmd, wrong_index, status_cmd, no_app_cmd, frame_cmd, silent_cmd;
    uint32_t injected_status, ocr, rca, echo8, cmd24_status;
    bool dat_out, wr_active, never_release;
    uint8_t dat_nib, wnib[1042];
    unsigned wcount, wclk, busy_clocks, crc_token;
    /* a CMD25 run: each frame the card took, and one it rejects (its index, ~0u none) */
    uint8_t frames[16][1042];
    unsigned nframes, reject_frame;
    unsigned moved, remaining, mode;
    uint32_t *destination;
    uint32_t packed[131];
    uint8_t expected[512];
    unsigned violations;
    uint8_t *shadow;                    /* when set, the decode's destination (the kernel's alias) */
    unsigned out_prepares, out_dones;
    /* a CMD18 stream: the card sends block after block from its argument until CMD12 */
    bool stream;
    uint32_t stream_arg;
    unsigned stream_next, arms, cpu_arms, chain_fires, bad_block, bad_end_block, stall_block, arms_at_prepare[64];
} m;
enum { GOOD, EMPTY_TIMEOUT, PARTIAL_TIMEOUT, PARTIAL_STOP, AHB_ERROR, BAD_LANE, BAD_END };

/* Independent bit recurrence: CRC7 shift register, not runtime byte algorithm. */
static uint8_t golden_crc7(const uint8_t *data, unsigned n)
{
    unsigned r = 0;
    for (unsigned bit = 0; bit < n * 8; ++bit) {
        unsigned feedback = ((data[bit / 8] >> (7 - bit % 8)) ^ (r >> 6)) & 1;
        r = ((r << 1) & 127) ^ (feedback ? 9 : 0);
    }
    return r;
}
/* Set specification-numbered register bits; independent of the byte decoder. */
static void csd_field(uint8_t response[17], unsigned high, unsigned width, uint32_t value)
{
    for (unsigned i = 0; i < width; ++i) {
        unsigned bit = high - i, byte = 1 + (127 - bit) / 8, mask = 1u << (bit % 8);
        response[byte] = (response[byte] & ~mask) | (((value >> (width - 1 - i)) & 1) ? mask : 0);
    }
}
static void csd_finish(uint8_t response[17])
{ response[16] = (golden_crc7(response + 1, 15) << 1) | 1; }
static void csd_build(uint8_t response[17], unsigned structure, uint32_t size, unsigned mult, unsigned read_len)
{
    memset(response, 0, 17); response[0] = 0x3f;
    csd_field(response, 127, 2, structure);
    csd_field(response, 119, 8, 0x0e); csd_field(response, 103, 8, 0x32);
    csd_field(response, 95, 12, 0x5b5); csd_field(response, 83, 4, read_len);
    if (structure == 0) {
        csd_field(response, 79, 1, 1); csd_field(response, 73, 12, size);
        csd_field(response, 49, 3, mult);
    } else csd_field(response, 69, 22, size);
    csd_finish(response);
}
static uint16_t golden_lane(const uint8_t *data, unsigned lane)
{
    uint16_t c = 0;
    for (unsigned byte = 0; byte < 512; ++byte) {
        unsigned bits[2] = { (data[byte] >> (lane + 4)) & 1, (data[byte] >> lane) & 1 };
        for (unsigned half = 0; half < 2; ++half) {
            bool top = c & 0x8000;
            c <<= 1;
            if (top != !!bits[half]) c ^= 0x1021;
        }
    }
    return c;
}
/* A block as the receiver pushes it: 1,040 nibbles in 130 words, then the end bit alone in bits 31:28. */
static void payload_into(unsigned seed, uint32_t packed[131], uint8_t expected[512])
{
    memset(packed, 0, 131 * sizeof(uint32_t));
    for (unsigned i = 0; i < 512; ++i) expected[i] = m.flat ? 0 : (uint8_t)((i * 73 + seed * 19) ^ (i >> 2));
    uint16_t lanes[4];
    for (unsigned lane = 0; lane < 4; ++lane) lanes[lane] = golden_lane(expected, lane);
    for (unsigned n = 0; n < 1040; ++n) {
        unsigned v;
        if (n < 1024) v = (expected[n / 2] >> ((n & 1) ? 0 : 4)) & 15;
        else {
            v = 0;
            for (unsigned lane = 0; lane < 4; ++lane) v |= ((lanes[lane] >> (1039 - n)) & 1) << lane;
        }
        packed[n / 8] |= v << (4 * (n % 8));
    }
    packed[130] = 15u << 28;
}
static void payload(unsigned seed) { payload_into(seed, m.packed, m.expected); }
/* CMD6's status as a card sends it: 200 mA, group 1 offering high speed (bits 15, 1, 0), `select` its function. */
static void status_build(unsigned select)
{
    memset(m.status_bytes, 0, sizeof(m.status_bytes));
    m.status_bytes[0] = 0x00; m.status_bytes[1] = 0xc8;          /* max current 200 mA */
    m.status_bytes[12] = 0x80; m.status_bytes[13] = 0x03;        /* group 1: default and high speed */
    m.status_bytes[16] = (uint8_t)select;                        /* group 1's function, selected or to be */
    m.status_bytes[17] = 0x01;                                   /* data structure version */
    memset(m.status_words, 0, sizeof(m.status_words));
    unsigned n;
    for (n = 0; n < 128; ++n) {
        unsigned v = n & 1 ? m.status_bytes[n / 2] & 15 : m.status_bytes[n / 2] >> 4;
        m.status_words[n / 8] |= (uint32_t)v << 4 * (n % 8);
    }
    for (unsigned lane = 0; lane < 4; ++lane) {
        uint16_t crc = 0;
        for (n = 0; n < 128; ++n) {
            unsigned v = (m.status_words[n / 8] >> 4 * (n % 8)) & 15, fb = ((crc >> 15) ^ (v >> lane)) & 1;
            crc = (uint16_t)(crc << 1) ^ (fb ? 0x1021 : 0);
        }
        for (n = 0; n < 16; ++n)
            m.status_words[(128 + n) / 8] |= (uint32_t)((crc >> (15 - n)) & 1) << (4 * ((128 + n) % 8) + lane);
    }
    m.status_words[18] = 15u << 28;                              /* the end bit alone */
}
static void reset(void)
{
    memset(&m, 0, sizeof(m));
    memset(&info, 0, sizeof(info));
    hw = (struct fj_sd_hw){ .sm = -1, .dma = -1 };
    init_deadline = 0; app_pending = false;
    memset(&hs, 0, sizeof(hs)); training = switch_sent = false;     /* the trial's statics: a fresh boot */
    m.sys_hz = 324000000; m.now_step = 10; m.ocr = 0xc0ff8000; m.rca = 0xabcd; m.echo8 = 0x1aa;
    status_build(1); m.pending_hs = -1;
    m.corrupt_cmd = m.wrong_index = m.status_cmd = m.no_app_cmd = m.frame_cmd = m.silent_cmd = -1;
    m.cmd24_status = 0x900; m.busy_clocks = 5; m.crc_token = 2; /* tran + ready; CRC OK token 010 */
    m.bad_block = m.bad_end_block = m.stall_block = m.reject_frame = ~0u;
    payload(1);
}
uint64_t fj_hw_now(void) { m.us += m.now_step; return m.us; }
uint8_t *fj_hw_out_prepare(uint8_t *out)
{
    if (m.out_prepares < 64) m.arms_at_prepare[m.out_prepares] = m.arms;
    ++m.out_prepares; return m.shadow ? m.shadow : out;
}
void fj_hw_out_done(void) { CHECK(m.out_dones < m.out_prepares); ++m.out_dones; }
uint32_t fj_hw_sys_hz(void) { return m.sys_hz; }
void fj_hw_delay2(void) { m.us += 2; }
void fj_hw_delay_data(void) { m.us += 1; }
void fj_hw_cmd_put(bool v) { m.cmd_bit = v; }
void fj_hw_cmd_output(bool output)
{
    m.output = output;
    if (output) { memset(m.tx, 0, sizeof(m.tx)); m.txbits = 0; m.wr_active = false; return; }
    CHECK(m.txbits == 48);
    CHECK(m.tx[5] == (golden_crc7(m.tx, 5) << 1 | 1));
    unsigned cmd = m.tx[0] & 63;
    uint32_t arg = (uint32_t)m.tx[1] << 24 | (uint32_t)m.tx[2] << 16 | (uint32_t)m.tx[3] << 8 | m.tx[4];
    if (cmd == 18) { m.stream = true; m.stream_arg = arg; m.stream_next = 0; }
    if (cmd == 12) m.stream = false;
    if (cmd == 17 && m.by_lba) payload_into(arg + m.salt, m.packed, m.expected);
    if (cmd == 0) m.card_hs = false;                     /* CMD0: back to default speed */
    CHECK(m.history_count < 2048);
    m.history[m.history_count] = cmd; m.arguments[m.history_count++] = arg;
    if (cmd == 6 && !(m.history_count >= 2 && m.history[m.history_count - 2] == 55)) {
        if ((arg & 15) != m.status_bytes[16]) status_build(arg & 15);
        if (arg >> 31) m.pending_hs = (arg & 15) == 1 || m.stuck_hs;   /* mode 1 switches once the status is sent */
    }
    ++m.wire_commands;
    memset(m.response, 0, sizeof(m.response));
    m.rxbits = 0; m.response_bits = (cmd == 2 || cmd == 9) ? 136 : 48;
    if (!cmd || m.no_card || (cmd == 8 && m.silent8) || (int)cmd == m.silent_cmd) m.response_bits = 0;
    if (cmd == 9) {
        if (m.custom_csd) memcpy(m.response, m.csd, 17);
        else if (m.silent8 || !(m.ocr & 0x40000000)) csd_build(m.response, 0, 4095, 7, 9);
        else csd_build(m.response, 1, 0x7fff, 0, 9);
        if (m.corrupt_cmd == 9) m.response[16] ^= 2;
        if (m.frame_cmd == 9 || m.wrong_index == 9) m.response[0] ^= 1;
        return;
    }
    uint32_t status = cmd == 8 ? m.echo8 : cmd == 41 ? (m.ocr_busy ? 0x00ff8000 : m.ocr) :
                      cmd == 3 ? m.rca << 16 : (cmd == 55 || (cmd == 6 && m.history_count >= 2 &&
                      m.history[m.history_count - 2] == 55)) ? 0x20 : (cmd == 24 || cmd == 25) ? m.cmd24_status : 0;
    if (cmd == 13 && m.sending) status |= 5u << 9;     /* CURRENT_STATE data */
    if ((int)cmd == m.status_cmd) status |= m.injected_status;
    if ((int)cmd == m.no_app_cmd) status &= ~0x20u;
    m.response[0] = (cmd == 2 || cmd == 41) ? 0x3f : cmd;
    if ((int)cmd == m.wrong_index) m.response[0] ^= 1;
    m.response[1] = status >> 24; m.response[2] = status >> 16;
    m.response[3] = status >> 8; m.response[4] = status;
    m.response[5] = cmd == 41 ? 0xff : (golden_crc7(m.response, 5) << 1) | 1;
    if ((int)cmd == m.corrupt_cmd) m.response[5] ^= 2;
    if ((int)cmd == m.frame_cmd) m.response[0] ^= 1;
    if ((cmd == 17 || cmd == 18) && m.response_bits) m.sending = true;
    if (cmd == 12) m.sending = false;
}
void fj_hw_clock(bool high)
{
    if (!high) return;
    CHECK(!m.pio);
    if (m.dat_out) { CHECK(m.wcount < 1042); m.wnib[m.wcount++] = m.dat_nib; return; }
    if (m.wr_active) ++m.wclk;
    if (m.output) {
        CHECK(m.txbits < 48);
        m.tx[m.txbits / 8] |= m.cmd_bit << (7 - m.txbits % 8); ++m.txbits;
    } else {
        unsigned bit = m.rxbits++;
        m.sampled = true;
        if (bit >= 3 && bit - 3 < m.response_bits)
            m.sampled = (m.response[(bit - 3) / 8] >> (7 - (bit - 3) % 8)) & 1;
    }
}
bool fj_hw_cmd_get(void) { return m.sampled; }
/* the command machine - the same card, a whole frame at a time; silent when the card would be */
int fj_hw_cmd_pio(struct fj_sd_hw *h, const uint8_t frame[6], uint8_t resp[6])
{
    (void)h;
    if (m.no_engine) return -1;
    CHECK(!m.output);
    if (m.pio_commands < 256) m.pio_history[m.pio_commands] = frame[0] & 63;
    ++m.pio_commands;
    memcpy(m.tx, frame, 6); m.txbits = 48;
    fj_hw_cmd_output(false);                            /* the card takes the frame */
    if (m.response_bits != 48) return 0;
    m.rxbits = 3 + 48;                                  /* the card's lead and its response: the clocks the bit-bang
                                                         * makes, as pio_test.py's command model holds the machine to */
    memcpy(resp, m.response, 6);
    if (m.pio_garble) resp[2] ^= 0x10;                  /* a bit captured wrong */
    return 1;
}
/* Card side of a CMD24 data block: start bit, CRC-status token, end bit, busy, release. */
static uint8_t card_dat(void)
{
    if (!m.wr_active) return m.select_busy ? 0xe : 0xf;
    unsigned c = m.wclk;
    if (c < 2) return 0xf;
    if (c == 2) return 0xe;
    if (c <= 5) {
        unsigned token = m.nframes - 1 == m.reject_frame ? 5u : m.crc_token;
        return 0xe | ((token >> (5 - c)) & 1);
    }
    if (c == 6) return 0xf;
    if (m.never_release || c < 7 + m.busy_clocks) return 0xe;
    return 0xf;
}
bool fj_hw_dat0_get(void) { return card_dat() & 1; }
uint8_t fj_hw_dat_get(void) { return card_dat(); }
void fj_hw_dat_put(uint8_t nibble) { CHECK(nibble < 16); m.dat_nib = nibble; }
void fj_hw_dat_output(bool output)
{
    if (output) { m.wcount = 0; m.wr_active = false; }      /* a frame begins: the card takes it afresh */
    m.dat_out = output;
    if (!output && m.wcount == 1042) {
        m.wr_active = true; m.wclk = 0;
        if (m.nframes < 16) memcpy(m.frames[m.nframes++], m.wnib, sizeof(m.wnib));
    }
}
void fj_hw_wire_init(void) { m.output = false; }
bool fj_hw_acquire(struct fj_sd_hw *h)
{
    if (m.resource_fail) return false;
    CHECK(!m.claimed); m.claimed = true; h->sm = 1; h->dma = 2; h->offset = 8;
    m.rx_period = m.rx_next_period; m.rx_sample = m.rx_next_sample;     /* acquire loads the held receiver */
    return true;
}
void fj_hw_stop(struct fj_sd_hw *h) { (void)h; m.pio = false; }
void fj_hw_prepare(struct fj_sd_hw *h) { (void)h; CHECK(!m.pio); m.prepared = true; m.status_x = false; }
void fj_hw_prepare_status(struct fj_sd_hw *h) { (void)h; CHECK(!m.pio); m.prepared = true; m.status_x = true; }
void fj_hw_rx_default(struct fj_sd_hw *h) { (void)h; m.rx_next_period = m.rx_next_sample = 0; }
bool fj_hw_rx_timing(struct fj_sd_hw *h, unsigned period, unsigned high, unsigned sample)
{
    (void)h;
    if (period > 18 || high < 2 || high + 2 > period || !sample || sample + 2 + (sample >= high) > period) return false;
    m.rx_next_period = period; m.rx_next_sample = sample; return true;
}
/* held timing reaches the SM only when applied */
void fj_hw_tx_default(struct fj_sd_hw *h) { (void)h; m.tx_fast = false; m.tx_low = m.tx_high = 0; }
bool fj_hw_tx_timing(struct fj_sd_hw *h, unsigned low, unsigned high)
{
    (void)h; if (low < 2 || high < 1) return false; m.tx_fast = true; m.tx_low = low; m.tx_high = high; return true;
}
void fj_hw_rx_apply(struct fj_sd_hw *h) { (void)h; CHECK(!m.pio); ++m.rx_applies; m.rx_period = m.rx_next_period; m.rx_sample = m.rx_next_sample; }
void fj_hw_start(struct fj_sd_hw *h)
{
    (void)h; CHECK(m.dma && m.en && m.prepared && !m.abort);
    CHECK(m.rxbits == 3 + 48); /* No clocks after CMD17's exact response end. */
    m.pio = true; ++m.starts;
    if (!m.stream) m.sending = false;                   /* a single block clocked out */
}
/* a default-speed card reads only through the shipped receiver; a high-speed one only through a build whose
 * sample point is inside the period's eye. Anything else delivers a damaged capture. */
static bool eye_ok(void)
{
    if (!m.card_hs) return m.rx_period == 0;
    return m.rx_period && m.rx_sample >= m.eye_lo[m.rx_period] && m.rx_sample <= m.eye_hi[m.rx_period];
}
bool fj_hw_dma_busy(struct fj_sd_hw *h)
{
    (void)h; CHECK(++m.busy_polls < 100000);
    if (m.abort) {
        CHECK(!m.en && !m.pio);
        if (m.fail_busy) return true;
        m.dma = false;
        if (!m.fail_abort) m.abort = false;
    }
    if (m.dma && m.pio && !m.moved && m.status_x) {      /* CMD6's 64-byte status */
        memcpy(m.destination, m.status_words, sizeof(m.status_words));
        if (!eye_ok()) m.destination[2] ^= 1u << 4;
        if (m.pending_hs >= 0) m.card_hs = m.pending_hs;
        m.pending_hs = -1;
        m.moved = 19; m.remaining = 0; m.dma = false;
        return false;
    }
    if (m.dma && m.pio && !m.moved && m.stream) {
        /* The next block of the stream, from the sector the command named plus the blocks already sent. */
        unsigned k = m.stream_next;
        uint8_t expected[512];
        if (k == m.stall_block) return true;          /* the card never starts this block */
        payload_into(m.stream_arg + k + m.salt, m.destination, expected);
        if (k == m.bad_block) m.destination[3] ^= 0x10;
        if (!eye_ok()) m.destination[40] ^= 1u << 9;
        if (k == m.bad_end_block) m.destination[130] &= ~(15u << 28);
        m.moved = 131; m.remaining = 0; m.dma = false; ++m.stream_next;
        return false;
    }
    if (m.dma && m.pio && !m.moved) {
        m.moved = m.mode == EMPTY_TIMEOUT ? 0 :
                  (m.mode == PARTIAL_TIMEOUT || m.mode == PARTIAL_STOP) ? 16 : 131;
        memcpy(m.destination, m.packed, m.moved * 4);
        if (m.mode == BAD_LANE) m.destination[0] ^= 1;
        if (m.moved == 131 && !eye_ok()) m.destination[64] ^= 1u << 2;
        if (m.mode == BAD_END) m.destination[130] &= ~(15u << 28);
        m.remaining -= m.moved;
        if (m.mode != EMPTY_TIMEOUT && m.mode != PARTIAL_TIMEOUT) m.dma = false;
    }
    return m.dma;
}
bool fj_hw_dma_aborting(struct fj_sd_hw *h) { (void)h; return m.abort; }
void fj_hw_dma_abort(struct fj_sd_hw *h) { (void)h; CHECK(!m.en); m.abort = true; }
void fj_hw_dma_disable(struct fj_sd_hw *h) { (void)h; m.en = false; }
static void arm_capture(struct fj_sd_hw *h, uint32_t *dest, unsigned words)
{
    /* A stream re-arms the retired channel with the receiver running; anything else arms it stopped. */
    (void)h; CHECK((m.status_x ? words == 19 : words == 131) && m.prepared && (!m.pio || m.stream) && !m.dma && !m.abort);
    CHECK(dest == fj_test_capture || dest == fj_test_capture + 131);
    m.destination = dest; m.remaining = words; m.moved = 0; m.en = m.dma = true; ++m.arms;
}
void fj_hw_dma_start(struct fj_sd_hw *h, uint32_t *dest, unsigned words)
{
    ++m.cpu_arms;
    arm_capture(h, dest, words);
}
void fj_hw_dma_chain_fire(struct fj_sd_hw *h, uint32_t *dest, unsigned words)
{
    ++m.chain_fires;
    arm_capture(h, dest, words);
}
bool fj_hw_dma_wait(struct fj_sd_hw *h, uint64_t deadline)
{
    while (fj_hw_dma_busy(h)) {
        if (fj_hw_now() >= deadline)
            return false;
    }
    return true;
}
uint32_t fj_hw_dma_moved(struct fj_sd_hw *h, const uint32_t *dest) { (void)h; CHECK(dest == m.destination); return m.moved; }
uint32_t fj_hw_dma_remaining(struct fj_sd_hw *h) { (void)h; return m.remaining; }
bool fj_hw_dma_error(struct fj_sd_hw *h) { (void)h; return m.mode == AHB_ERROR; }
void fj_hw_release(struct fj_sd_hw *h)
{
    CHECK(!m.dma && !m.pio && !m.abort); m.claimed = false; h->sm = h->dma = -1;
}
void fj_hw_info(struct fj_sd_hw *h, struct fruitjam_sd_info *i)
{
    i->dma_channel = h->dma; i->sm = h->sm; i->pio_index = 1; i->gpio_base = 16;
    i->program_offset = h->offset; i->dat0_pin = i->jmp_pin = 36; i->clock_pin = 34;
    i->clkdiv_raw = 832 << 8; i->clkdiv_256 = 832; i->sys_hz = m.sys_hz; i->derived_sd_hz = 24923076;
}

/*
 * CMD6 in mode 0 is asked only of a card listing class 10, a damaged answer is recorded without failing
 * the bring-up, and the guard admits no plain CMD6 but the query - nothing that switches - and only once ready.
 */
static void speed_cases(void)
{
    reset(); m.status_words[3] ^= 1;                    /* lane 0's data bit flipped: its CRC16 fails */
    CHECK(fruitjam_sd_init() && info.ready && info.error == FJ_SD_OK);
    CHECK(info.speed_asked && info.speed_error == FJ_SD_CRC16 && !info.speed_hs && !info.speed_max_ma); ++tests;
    reset(); m.status_words[18] = 0;                     /* no end bit */
    CHECK(fruitjam_sd_init() && info.speed_error == FJ_SD_FRAME && info.error == FJ_SD_OK); ++tests;
    reset(); csd_build(m.csd, 1, 0x7fff, 0, 9); csd_field(m.csd, 95, 12, 0x1b5); csd_finish(m.csd); m.custom_csd = true;
    CHECK(fruitjam_sd_init() && !info.speed_asked && m.history_count == 11); ++tests;   /* class 10 absent: not asked */
    reset(); CHECK(fruitjam_sd_init());
    CHECK(!command(6, 0x80fffff1u) && info.error == FJ_SD_ARGUMENT); ++tests;          /* mode 1 would switch */
    reset(); CHECK(!command(6, 0x00fffff1u) && info.error == FJ_SD_ARGUMENT); ++tests; /* not ready: refused */
}

/*
 * The high-speed trial switches the card, sweeps each rung's sample points, keeps the middle of a run of three or
 * more, reads it as a stream, stops at a narrower rung, and puts the card and the receiver back.
 */
static unsigned cmd6_count(uint32_t arg)
{
    unsigned n = 0;
    for (unsigned i = 0; i < m.history_count; ++i) n += m.history[i] == 6 && m.arguments[i] == arg;
    return n;
}
static void hs_cases(void)
{
    static uint8_t scratch[FRUITJAM_SD_HS_SECTORS * 512];
    struct fruitjam_sd_hs r;

    reset(); m.by_lba = true;
    m.eye_lo[13] = 4; m.eye_hi[13] = 9; m.eye_lo[10] = 3; m.eye_hi[10] = 7; m.eye_lo[8] = 3; m.eye_hi[8] = 4;
    CHECK(fruitjam_sd_init() && info.speed_hs);
    CHECK(fruitjam_sd_hs_train(scratch, false, 0)); fruitjam_sd_hs_get(&r);
    CHECK(r.error == FJ_SD_OK && r.switched && r.restored && !r.left_fast && r.base == 2048);
    CHECK(r.rungs == 3 && r.period[0] == 13 && r.period[1] == 10 && r.period[2] == 8);
    CHECK(r.pass[0] == 0x3f0 && r.run[0] == 6 && r.best[0] == 6 && r.stream[0]);
    CHECK(r.pass[1] == 0xf8 && r.run[1] == 5 && r.best[1] == 5 && r.stream[1]);
    CHECK(r.pass[2] == 0x18 && r.run[2] == 2 && !r.best[2] && !r.stream[2]);
    CHECK(r.back_error == FJ_SD_OK && !m.card_hs && m.rx_period == 0 && info.error == FJ_SD_OK);
    CHECK(cmd6_count(0x80fffff1u) == 1 && cmd6_count(0x80fffff0u) == 1); ++tests;
    /* the card reads normally after it */
    m.by_lba = false; payload(5); CHECK(fruitjam_sd_read(77, scratch) == 512 && !memcmp(scratch, m.expected, 512)); ++tests;

    /* no eye at all: nothing kept, the switch back read through a guess and failing, the card back all the same */
    reset(); m.by_lba = true;
    CHECK(fruitjam_sd_init() && fruitjam_sd_hs_train(scratch, false, 0)); fruitjam_sd_hs_get(&r);
    CHECK(r.switched && r.rungs == 1 && !r.run[0] && !r.pass[0] && r.back_error == FJ_SD_CRC16 && r.restored);
    CHECK(!m.card_hs && m.rx_period == 0); ++tests;

    /* with keep: kept at the highest rung whose point read the stream exact, and read at it */
    reset(); m.by_lba = true;
    m.eye_lo[13] = 4; m.eye_hi[13] = 9; m.eye_lo[10] = 3; m.eye_hi[10] = 7; m.eye_lo[8] = 3; m.eye_hi[8] = 4;
    CHECK(fruitjam_sd_init() && fruitjam_sd_hs_train(scratch, true, 0)); fruitjam_sd_hs_get(&r);
    CHECK(r.kept == 10 && m.card_hs && m.rx_period == 10 && m.rx_sample == 5 && cmd6_count(0x80fffff0u) == 0);
    CHECK(fruitjam_sd_hs_train(scratch, false, 0) && cmd6_count(0x80fffff1u) == 1);      /* already fast: no second trial */
    CHECK(fruitjam_sd_read(2049, scratch) == 512 && !memcmp(scratch, m.expected, 512) && info.error == FJ_SD_OK);
    ++tests;
    /* kept, then shut down and brought up again: CMD0 and the shipped receiver */
    CHECK(fruitjam_sd_shutdown() && fruitjam_sd_init() && !m.card_hs && m.rx_period == 0);
    fruitjam_sd_hs_get(&r); CHECK(!r.kept);
    CHECK(fruitjam_sd_read(2050, scratch) == 512 && !memcmp(scratch, m.expected, 512)); ++tests;

    /* the transmitter at speed only on a write that reads back - the mock serves its own bytes for a
     * sector, not what was written, so the check fails here: the shipped transmitter returns, the card stays fast */
    reset(); m.by_lba = true;
    m.eye_lo[13] = 4; m.eye_hi[13] = 9; m.eye_lo[10] = 3; m.eye_hi[10] = 7;
    CHECK(fruitjam_sd_init() && fruitjam_sd_hs_train(scratch, true, 8191)); fruitjam_sd_hs_get(&r);
    CHECK(r.kept == 10 && !r.tx_fast && !m.tx_fast && m.card_hs && m.rx_period == 10);
    CHECK(fruitjam_sd_read(4100, scratch) == 512 && !memcmp(scratch, m.expected, 512)); ++tests;
    /* no sector to write: the transmitter is not tried */
    reset(); m.by_lba = true; m.eye_lo[13] = 4; m.eye_hi[13] = 9;
    CHECK(fruitjam_sd_init() && fruitjam_sd_hs_train(scratch, true, 0)); fruitjam_sd_hs_get(&r);
    CHECK(r.kept == 13 && !r.tx_fast && m.tx_low == 0); ++tests;

    /* a card of flat sectors gives no test data: refused before anything is switched */
    reset(); m.by_lba = true; CHECK(fruitjam_sd_init()); m.flat = true;
    CHECK(fruitjam_sd_hs_train(scratch, false, 0)); fruitjam_sd_hs_get(&r);
    CHECK(r.error == FJ_SD_RANGE && !r.switched && !cmd6_count(0x80fffff1u)); m.flat = false; ++tests;

    /* a card without high speed is not switched; outside a trial the guard refuses the switch */
    reset(); m.by_lba = true; csd_build(m.csd, 1, 0x7fff, 0, 9); csd_field(m.csd, 95, 12, 0x1b5); csd_finish(m.csd);
    m.custom_csd = true;
    CHECK(fruitjam_sd_init() && fruitjam_sd_hs_train(scratch, false, 0)); fruitjam_sd_hs_get(&r);
    CHECK(r.error == FJ_SD_ARGUMENT && !r.switched && !cmd6_count(0x80fffff1u)); ++tests;
    reset(); CHECK(fruitjam_sd_init() && !command(6, 0x80fffff0u) && info.error == FJ_SD_ARGUMENT); ++tests;
}

static void init_cases(void)
{
    const unsigned sequence[] = {0,8,55,41,2,3,9,7,55,6,16,6};
    reset(); CHECK(fruitjam_sd_init()); CHECK(info.rca == 0xabcd && info.high_capacity);
    CHECK(m.history_count == 12 && !memcmp(m.history, sequence, sizeof(sequence)));
    /* the last is CMD6 in mode 0, its status read and nothing switched */
    CHECK(m.arguments[11] == 0x00fffff1u && info.speed_asked && info.speed_hs && info.speed_group1 == 1);
    CHECK(info.speed_max_ma == 200 && info.speed_error == FJ_SD_OK && info.error == FJ_SD_OK);
    CHECK(m.arguments[6] == 0xabcd0000u && info.sectors == 33554432 && info.capacity_bytes == 17179869184ull);
    CHECK(fruitjam_sd_shutdown() && !m.claimed); CHECK(fruitjam_sd_shutdown()); ++tests;
    reset(); m.silent8 = true; CHECK(fruitjam_sd_init() && !info.high_capacity);
    CHECK(m.arguments[3] == 0x00ff8000); ++tests;
    reset(); m.echo8 = 0x1ab; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_VOLTAGE && !m.claimed); ++tests;
    reset(); m.no_card = true; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_NO_RESPONSE && m.us < 20000); ++tests;
    reset(); m.ocr_busy = true; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_INIT_TIMEOUT && m.us < 2010000); ++tests;
    reset(); m.ocr_busy = true; m.now_step = 2000;
    CHECK(!fruitjam_sd_init() && info.error == FJ_SD_INIT_TIMEOUT && m.us < 2010000 && m.history_count < 1000); ++tests;
    reset(); m.select_busy = true; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_BUSY && m.us < 220000); ++tests;
    reset(); m.rca = 0; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_STATUS); ++tests;
    const int status_commands[] = {55,6,7,16};
    for (unsigned i = 0; i < 4; ++i) {
        reset(); m.status_cmd = status_commands[i]; m.injected_status = 0x80000000;
        CHECK(!fruitjam_sd_init() && info.error == FJ_SD_STATUS && !m.claimed); ++tests;
    }
    reset(); m.status_cmd = 3; m.injected_status = 0x8000;
    CHECK(!fruitjam_sd_init() && info.error == FJ_SD_STATUS); ++tests;
    const int app_commands[] = {55,6};
    for (unsigned i = 0; i < 2; ++i) {
        reset(); m.no_app_cmd = app_commands[i];
        CHECK(!fruitjam_sd_init() && info.error == FJ_SD_APP_CMD); ++tests;
    }
    reset(); m.corrupt_cmd = 8; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_CRC7 && m.history_count == 2); ++tests;
    reset(); m.wrong_index = 3; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_FRAME); ++tests;
    reset(); m.frame_cmd = 41; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_FRAME); ++tests;
    reset(); m.corrupt_cmd = 41; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_FRAME); ++tests;
    reset(); m.frame_cmd = 2; CHECK(!fruitjam_sd_init() && info.error == FJ_SD_FRAME); ++tests;
    reset(); m.sys_hz = 300000000; CHECK(!fruitjam_sd_init() && !m.claimed && !m.wire_commands); ++tests;
    reset(); m.resource_fail = true; CHECK(!fruitjam_sd_init() && !m.wire_commands); ++tests;
}
static void command_guards(void)
{
    reset(); unsigned commands = m.wire_commands;
    CHECK(!command(24, 0)); CHECK(!command(6, 2)); CHECK(!command(41, 0x40ff8000));
    CHECK(!command(8, 0)); CHECK(!command(16, 1024)); CHECK(!command(7, 0));
    CHECK(!command(17, 0)); CHECK(m.wire_commands == commands); ++tests;
    app_pending = true; CHECK(!command(17, 0) && !app_pending && !m.wire_commands); ++tests;
    uint8_t cmd0[5] = {0x40}, cmd8[5] = {0x48,0,0,1,0xaa};
    CHECK((crc7(cmd0, 5) << 1 | 1) == 0x95); CHECK((crc7(cmd8, 5) << 1 | 1) == 0x87); ++tests;
}
static void read_cases(void)
{
    uint8_t out[512];
    reset(); CHECK(fruitjam_sd_init());
    CHECK(fruitjam_sd_read(0, out) == 512 && !memcmp(out, m.expected, 512)); ++tests;
    {
        /* The decode writes all 512 bytes through the destination it is given and none where it was
         * asked, aligned or not (the kernel gives the uncached alias of the same page). */
        static uint8_t shadow[516];
        for (unsigned off = 0; off < 4; ++off) {
            unsigned prepares = m.out_prepares;
            memset(shadow, 0x5a, sizeof(shadow)); memset(out, 0xa5, sizeof(out)); m.shadow = shadow + off;
            CHECK(fruitjam_sd_read(0, out) == 512 && !memcmp(shadow + off, m.expected, 512));
            CHECK(m.out_prepares == prepares + 1 && m.out_dones == m.out_prepares);
            for (unsigned i = 0; i < 512; ++i) CHECK(out[i] == 0xa5);
            for (unsigned i = 0; i < off; ++i) CHECK(shadow[i] == 0x5a);
            for (unsigned i = off + 512; i < sizeof(shadow); ++i) CHECK(shadow[i] == 0x5a);
        }
        m.shadow = NULL; ++tests;
    }
    for (unsigned mode = EMPTY_TIMEOUT; mode <= BAD_LANE; ++mode) {
        m.mode = mode; memset(out, 0xa5, sizeof(out));
        CHECK(fruitjam_sd_read(1, out) == 0);
        if (mode != BAD_LANE) {
            for (unsigned i = 0; i < 512; ++i) CHECK(out[i] == 0xa5);
            CHECK(info.crc_bad_lane == -2);
        } else CHECK(info.crc_bad_lane == 0);
        CHECK(!m.pio && !m.dma && !m.abort); ++tests;
    }
    m.mode = GOOD; payload(9);
    CHECK(fruitjam_sd_read(77, out) == 512 && !memcmp(out, m.expected, 512));
    CHECK(m.arguments[m.history_count - 1] == 77); ++tests;
    for (unsigned kind = 0; kind < 4; ++kind) {
        unsigned starts = m.starts;
        m.corrupt_cmd = kind == 0 ? 17 : -1; m.wrong_index = kind == 1 ? 17 : -1;
        m.status_cmd = kind == 2 ? 17 : -1; m.injected_status = 0x80000000;
        m.no_card = kind == 3;
        CHECK(!fruitjam_sd_read(1, out) && m.starts == starts); ++tests;
    }
    reset(); m.silent8 = true; CHECK(fruitjam_sd_init());
    CHECK(fruitjam_sd_read(1, out) == 512 && m.arguments[m.history_count - 1] == 512);
    unsigned count = m.wire_commands;
    CHECK(!fruitjam_sd_read(8388608, out) && m.wire_commands == count); ++tests;
    for (unsigned fence = 0; fence < 2; ++fence) {
        reset(); CHECK(fruitjam_sd_init()); m.mode = EMPTY_TIMEOUT;
        m.fail_busy = fence == 0; m.fail_abort = fence == 1;
        uint64_t start = m.us;
        CHECK(!fruitjam_sd_read(1, out) && m.us - start < 202000);
        CHECK(info.abort_timed_out && !info.ready && !info.cleanup_ok);
        CHECK(!fruitjam_sd_shutdown() && m.claimed && !m.pio);
        m.fail_busy = m.fail_abort = false;
        CHECK(fruitjam_sd_shutdown() && !m.claimed); ++tests;
    }
    for (unsigned lane = 0; lane < 4; ++lane) {
        memcpy(capture, m.packed, sizeof(m.packed));
        capture[128] ^= 1u << lane; /* One transmitted CRC lane has a bad MSB. */
        CHECK(decode(capture, out) == (int)lane); ++tests;
    }
}
static void end_token_case(void)
{
    uint8_t out[512];
    reset(); CHECK(fruitjam_sd_init()); m.mode = BAD_END;
    CHECK(fruitjam_sd_read(0, out) == 0);
    CHECK(info.error == FJ_SD_FRAME && info.crc_bad_lane == -1);
    CHECK(!m.pio && !m.dma && !m.abort); ++tests;
}
static void capacity_cases(void)
{
    uint8_t response[17], out[512];
    const struct { uint32_t size; uint64_t sectors; } hc[] = {
        {0,1024}, {1,2048}, {0x1010,4211712}, {0xff5f,66945024},
        {0xffff,67108864}, {0x1ffff,134217728},
        {0x3ffffe,4294966272ull}, {0x3fffff,4294967296ull}
    };
    for (unsigned i = 0; i < sizeof(hc) / sizeof(hc[0]); ++i) {
        reset(); info.high_capacity = true;
        csd_build(response, 1, hc[i].size, 0, 9);
        CHECK(csd_capacity(response) && info.sectors == hc[i].sectors);
        CHECK(info.capacity_bytes == hc[i].sectors * 512 && !memcmp(info.csd, response + 1, 16)); ++tests;
    }
    const uint32_t sizes[] = {0,1,1023,4095};
    for (unsigned read_len = 9; read_len <= 11; ++read_len)
        for (unsigned mult = 0; mult < 8; ++mult)
            for (unsigned s = 0; s < 4; ++s) {
                reset(); csd_build(response, 0, sizes[s], mult, read_len);
                uint64_t bytes = (sizes[s] + 1ull) * (1u << (mult + 2)) * (1u << read_len);
                CHECK(csd_capacity(response) && info.capacity_bytes == bytes && info.sectors == bytes / 512);
            }
    ++tests; /* All 96 independently encoded v1 field combinations. */
    reset(); csd_build(response, 0, 4095, 7, 10);
    CHECK(csd_capacity(response) && info.capacity_bytes == 2147483648ull && info.sectors == 4194304); ++tests;
    for (unsigned bit = 0; bit < 128; ++bit) {
        reset(); info.high_capacity = true;
        csd_build(response, 1, 0x7fff, 0, 9);
        CHECK(csd_capacity(response));
        response[1 + bit / 8] ^= 1u << (7 - bit % 8);
        CHECK(!csd_capacity(response) && info.error == FJ_SD_CRC7);
        CHECK(!info.sectors && !info.capacity_bytes);
    }
    ++tests; /* Every register bit, including CRC and end, protected. */
    for (unsigned bit = 0; bit < 8; ++bit) {
        reset(); info.high_capacity = true; csd_build(response, 1, 0x7fff, 0, 9);
        response[0] ^= 1u << bit; CHECK(!csd_capacity(response) && info.error == FJ_SD_FRAME);
    }
    ++tests;
    reset(); info.high_capacity = true; csd_build(response, 1, 0x7fff, 0, 9);
    uint8_t correct = response[16]; response[16] = (golden_crc7(response, 16) << 1) | 1;
    CHECK(correct != response[16] && !csd_capacity(response) && info.error == FJ_SD_CRC7); ++tests;
    for (unsigned structure = 0; structure < 4; ++structure)
        for (unsigned hc_mode = 0; hc_mode < 2; ++hc_mode) {
            if (structure == hc_mode) continue;
            reset(); info.high_capacity = hc_mode; csd_build(response, structure, 4095, 7, 9);
            CHECK(!csd_capacity(response) && info.error == FJ_SD_CAPACITY); ++tests;
        }
    for (unsigned len = 0; len < 16; ++len) {
        reset(); csd_build(response, 0, 4095, 7, len);
        CHECK(csd_capacity(response) == (len >= 9 && len <= 11));
        reset(); info.high_capacity = true; csd_build(response, 1, 0x7fff, 0, len);
        CHECK(csd_capacity(response) == (len == 9));
    }
    ++tests;
    for (unsigned failure = 0; failure < 3; ++failure) {
        reset();
        m.corrupt_cmd = failure == 0 ? 9 : -1;
        m.frame_cmd = failure == 1 ? 9 : -1; m.silent_cmd = failure == 2 ? 9 : -1;
        CHECK(!fruitjam_sd_init() && !info.ready && !info.sectors && !m.claimed);
        CHECK(m.history_count == 7 && m.history[6] == 9); ++tests;
    }
    reset(); m.custom_csd = true; csd_build(m.csd, 1, 0x7fff, 0, 9);
    csd_field(m.csd, 119, 8, 0xff); csd_field(m.csd, 111, 8, 0xff); csd_finish(m.csd);
    CHECK(fruitjam_sd_init()); /* R2 register bits must not be tested as R1 status. */
    CHECK(info.sectors == 33554432); ++tests;
    uint64_t last = info.sectors - 1;
    CHECK(fruitjam_sd_read(last, out) == 512 && m.arguments[m.history_count - 1] == last);
    unsigned before = m.wire_commands, starts = m.starts;
    memset(out, 0xa5, sizeof(out));
    CHECK(!fruitjam_sd_read(last + 1, out) && info.error == FJ_SD_RANGE);
    CHECK(m.wire_commands == before && m.starts == starts && info.last_lba == last + 1);
    for (unsigned n = 0; n < 512; ++n) CHECK(out[n] == 0xa5);
    ++tests;
    reset(); m.custom_csd = true; csd_build(m.csd, 1, 0x3fffff, 0, 9);
    CHECK(fruitjam_sd_init() && info.sectors == 4294967296ull && info.capacity_bytes == 2199023255552ull);
    CHECK(fruitjam_sd_read(UINT32_MAX, out) == 512 && m.arguments[m.history_count - 1] == UINT32_MAX);
    before = m.wire_commands;
    CHECK(!fruitjam_sd_read(4294967296ull, out) && info.error == FJ_SD_RANGE && m.wire_commands == before);
    CHECK(!fruitjam_sd_read(UINT64_MAX, out) && info.last_lba == UINT64_MAX && m.wire_commands == before); ++tests;
    reset(); m.silent8 = true; m.custom_csd = true; csd_build(m.csd, 0, 4095, 7, 10);
    CHECK(fruitjam_sd_init() && info.sectors == 4194304 && !info.high_capacity);
    CHECK(fruitjam_sd_read(4194303, out) == 512 && m.arguments[m.history_count - 1] == 0x7ffffe00);
    before = m.wire_commands;
    CHECK(!fruitjam_sd_read(4194304, out) && info.error == FJ_SD_RANGE && m.wire_commands == before); ++tests;
    info.sectors = 0;
    CHECK(!fruitjam_sd_read(0, out) && info.error == FJ_SD_RANGE && m.wire_commands == before); ++tests;
    reset(); CHECK(!command(9, 0) && !m.wire_commands);
    info.rca = 0xabcd; CHECK(!command(9, 0xabcd0001) && !m.wire_commands); ++tests;
}
static void write_cases(void)
{
    uint8_t data[512];
    for (unsigned i = 0; i < 512; ++i) data[i] = (uint8_t)(i * 37 + 11);
    /* Accepted block: exact nibble stream, independent per-lane CRC16, CMD24 then CMD13. */
    reset(); CHECK(fruitjam_sd_init());
    unsigned before = m.history_count;
    CHECK(fruitjam_sd_write(12345, data) == 512 && info.good_writes == 1 && !info.bad_writes);
    CHECK(m.history_count == before + 2 && m.history[before] == 24 && m.arguments[before] == 12345);
    CHECK(m.history[before + 1] == 13 && m.arguments[before + 1] == 0xabcd0000u);
    CHECK(m.wcount == 1042 && m.wnib[0] == 0 && m.wnib[1041] == 15);
    for (unsigned i = 0; i < 512; ++i)
        CHECK(m.wnib[1 + 2 * i] == data[i] >> 4 && m.wnib[2 + 2 * i] == (data[i] & 15));
    for (unsigned lane = 0; lane < 4; ++lane) {
        uint16_t crc = golden_lane(data, lane);
        for (unsigned b = 0; b < 16; ++b)
            CHECK(((m.wnib[1025 + b] >> lane) & 1u) == ((crc >> (15 - b)) & 1u));
    }
    ++tests;
    /* Byte-addressed card: CMD24 argument is lba * 512. */
    reset(); m.silent8 = true; CHECK(fruitjam_sd_init() && !info.high_capacity);
    before = m.history_count;
    CHECK(fruitjam_sd_write(3, data) == 512 && m.arguments[before] == 3u * 512u); ++tests;
    /* CRC-status token 101: the card rejected the block. */
    reset(); CHECK(fruitjam_sd_init()); m.crc_token = 5;
    CHECK(!fruitjam_sd_write(7, data) && info.error == FJ_SD_CRC16 && info.bad_writes == 1); ++tests;
    /* Malformed token 111. */
    reset(); CHECK(fruitjam_sd_init()); m.crc_token = 7;
    CHECK(!fruitjam_sd_write(7, data) && info.error == FJ_SD_FRAME); ++tests;
    /* Card never leaves busy after the token. */
    reset(); CHECK(fruitjam_sd_init()); m.never_release = true;
    CHECK(!fruitjam_sd_write(7, data) && info.error == FJ_SD_BUSY && info.bad_writes == 1); ++tests;
    /* R1 not in transfer state: no data block is sent. */
    reset(); CHECK(fruitjam_sd_init()); m.cmd24_status = 0xa00;
    before = m.history_count;
    CHECK(!fruitjam_sd_write(7, data) && info.error == FJ_SD_STATUS && m.wcount == 0);
    CHECK(m.history_count == before + 1 && m.history[before] == 24); ++tests;
    /* ...and if the card then holds DAT0 low, abort with CMD12. */
    reset(); CHECK(fruitjam_sd_init()); m.cmd24_status = 0xa00; m.select_busy = true;
    CHECK(!fruitjam_sd_write(7, data) && info.error == FJ_SD_STATUS && m.wcount == 0);
    CHECK(m.history[m.history_count - 1] == 12 && m.arguments[m.history_count - 1] == 0); ++tests;
    /* Range, NULL and not-ready checks touch no wire. */
    reset(); CHECK(fruitjam_sd_init()); before = m.wire_commands;
    CHECK(!fruitjam_sd_write(info.sectors, data) && info.error == FJ_SD_RANGE && m.wire_commands == before);
    CHECK(!fruitjam_sd_write(0, NULL) && info.error == FJ_SD_ARGUMENT && m.wire_commands == before); ++tests;
    reset(); CHECK(!fruitjam_sd_write(0, data) && info.error == FJ_SD_ARGUMENT && !m.wire_commands); ++tests;
}
static void multi_write_cases(void)
{
    static uint8_t run[5][512];
    for (unsigned k = 0; k < 5; ++k)
        for (unsigned i = 0; i < 512; ++i) run[k][i] = (uint8_t)(i * 29 + k * 101 + 7);
    /* CMD25: each block framed as a single write's, the next encoded into the other capture while the card
     * programs the last - so no frame is its neighbour's - then CMD12 and CMD13 */
    reset(); CHECK(fruitjam_sd_init());
    unsigned before = m.history_count;
    CHECK(fruitjam_sd_write_n(40, &run[0][0], 5) == 5u * 512u && info.good_writes == 5 && info.multi_writes == 1);
    CHECK(m.history[before] == 25 && m.arguments[before] == 40);
    CHECK(m.history[before + 1] == 12 && m.history[before + 2] == 13 && m.history_count == before + 3);
    CHECK(m.nframes == 5);
    for (unsigned k = 0; k < 5 && k < m.nframes; ++k) {
        CHECK(m.frames[k][0] == 0 && m.frames[k][1041] == 15);
        for (unsigned i = 0; i < 512; ++i)
            CHECK(m.frames[k][1 + 2 * i] == run[k][i] >> 4 && m.frames[k][2 + 2 * i] == (run[k][i] & 15));
        for (unsigned lane = 0; lane < 4; ++lane) {
            uint16_t crc = golden_lane(run[k], lane);
            for (unsigned b = 0; b < 16; ++b)
                CHECK(((m.frames[k][1025 + b] >> lane) & 1u) == ((crc >> (15 - b)) & 1u));
        }
    }
    ++tests;
    /* The card rejects the third block: the run ends there, CMD12 stops it, and the write fails */
    reset(); CHECK(fruitjam_sd_init()); m.reject_frame = 2;
    before = m.history_count;
    CHECK(!fruitjam_sd_write_n(40, &run[0][0], 5) && info.error == FJ_SD_CRC16 && info.bad_writes == 1);
    CHECK(m.nframes == 3 && info.good_writes == 2 && !info.multi_writes);
    CHECK(m.history[before] == 25 && m.history[before + 1] == 12 && m.history_count == before + 2); ++tests;
    /* A card that never leaves busy after a block */
    reset(); CHECK(fruitjam_sd_init()); m.never_release = true;
    CHECK(!fruitjam_sd_write_n(40, &run[0][0], 3) && info.error == FJ_SD_BUSY && m.nframes == 1); ++tests;
    /* Past 16 blocks, or through the card's end, touches no wire */
    reset(); CHECK(fruitjam_sd_init()); before = m.wire_commands;
    CHECK(!fruitjam_sd_write_n(0, &run[0][0], 17) && info.error == FJ_SD_ARGUMENT && m.wire_commands == before);
    CHECK(!fruitjam_sd_write_n(info.sectors - 2, &run[0][0], 3) && info.error == FJ_SD_RANGE);
    CHECK(m.wire_commands == before); ++tests;
}
static void stream_cases(void)
{
    static uint8_t data[32][512];
    uint8_t *outs[33], expected[512];
    uint32_t scratch[131];
    for (unsigned i = 0; i < 33; ++i) outs[i] = data[i % 32];
    /* Five sectors as one stream: CMD18 then CMD12, every sector exact, one arm a block, and each block's
     * capture armed before the block before it is decoded - the overlap the stream exists for. */
    reset(); CHECK(fruitjam_sd_init());
    unsigned before = m.history_count, arms = m.arms, prepares = m.out_prepares;
    unsigned chains = info.chain_arms, cpu = m.cpu_arms;
    CHECK(fruitjam_sd_read_v(100, outs, 5) == 5 * 512 && info.multi_reads == 1 && info.good_reads == 5);
    CHECK(info.chain_arms == chains + 5 && m.chain_fires == 5 && m.cpu_arms == cpu);
    CHECK(m.history_count == before + 2 && m.history[before] == 18 && m.arguments[before] == 100);
    CHECK(m.history[before + 1] == 12 && m.arguments[before + 1] == 0 && !m.stream);
    for (unsigned k = 0; k < 5; ++k) {
        payload_into(100 + k, scratch, expected);
        CHECK(!memcmp(data[k], expected, 512));
        CHECK(m.arms_at_prepare[prepares + k] == arms + (k + 2 < 5 ? k + 2 : 5));
    }
    CHECK(m.arms == arms + 5 && m.out_dones == m.out_prepares && !m.pio && !m.dma && !m.abort); ++tests;
    /* the most a stream takes: one command, one stop, every block exact */
    before = m.history_count; prepares = m.out_prepares;
    CHECK(fruitjam_sd_read_v(4096, outs, FRUITJAM_SD_STREAM_MAX) == FRUITJAM_SD_STREAM_MAX * 512);
    payload_into(4096 + 31, scratch, expected); CHECK(!memcmp(data[31], expected, 512));
    CHECK(m.history[before] == 18 && m.history[before + 1] == 12 && m.history_count == before + 2);
    CHECK(m.out_prepares == prepares + FRUITJAM_SD_STREAM_MAX); ++tests;
    /* ...and one more is refused before the wire */
    before = m.wire_commands;
    CHECK(!fruitjam_sd_read_v(0, outs, FRUITJAM_SD_STREAM_MAX + 1) && info.error == FJ_SD_ARGUMENT);
    CHECK(m.wire_commands == before); ++tests;
    /* A byte-addressed card is sent the byte address. */
    reset(); m.silent8 = true; CHECK(fruitjam_sd_init() && !info.high_capacity);
    before = m.history_count;
    CHECK(fruitjam_sd_read_v(3, outs, 2) == 1024 && m.history[before] == 18 && m.arguments[before] == 3u * 512u); ++tests;
    /* A bad CRC in the third block: the stream fails, CMD12 still stops the card, the engine is quiet. */
    reset(); CHECK(fruitjam_sd_init()); m.bad_block = 2;
    before = m.history_count;
    CHECK(!fruitjam_sd_read_v(10, outs, 5) && info.error == FJ_SD_CRC16 && info.bad_reads == 1 && !info.multi_reads);
    CHECK(m.history[m.history_count - 1] == 12 && m.history[before] == 18 && m.stream_next == 3);
    CHECK(!m.pio && !m.dma && !m.abort && info.ready); ++tests;
    /* ...and the engine reads on: a sector, then a stream */
    m.bad_block = ~0u; payload(7);
    CHECK(fruitjam_sd_read(9, outs[0]) == 512 && !memcmp(outs[0], m.expected, 512));
    CHECK(fruitjam_sd_read_v(10, outs, 3) == 3 * 512); ++tests;
    /* A block whose end bit is wrong is a framing failure. */
    reset(); CHECK(fruitjam_sd_init()); m.bad_end_block = 1;
    CHECK(!fruitjam_sd_read_v(10, outs, 3) && info.error == FJ_SD_FRAME);
    CHECK(m.history[m.history_count - 1] == 12 && !m.pio && !m.dma && !m.abort); ++tests;
    /* A block that never starts times out; the capture is aborted and CMD12 sent. */
    reset(); CHECK(fruitjam_sd_init()); m.stall_block = 3;
    uint64_t start = m.us;
    CHECK(!fruitjam_sd_read_v(10, outs, 5) && info.error == FJ_SD_DMA_TIMEOUT && info.timed_out);
    CHECK(m.us - start < 2 * 202000 && m.history[m.history_count - 1] == 12 && !m.pio && !m.dma && !m.abort);
    CHECK(info.ready); ++tests;
    /* A run through the card's last sector goes a sector at a time. */
    reset(); CHECK(fruitjam_sd_init());
    before = m.history_count;
    CHECK(fruitjam_sd_read_v(info.sectors - 3, outs, 3) == 3 * 512 && !info.multi_reads);
    CHECK(m.history_count == before + 3);
    for (unsigned i = 0; i < 3; ++i) CHECK(m.history[before + i] == 17 && m.arguments[before + i] == info.sectors - 3 + i);
    ++tests;
    /* Range, NULL and one sector: no stream. */
    before = m.wire_commands;
    CHECK(!fruitjam_sd_read_v(info.sectors - 2, outs, 3) && info.error == FJ_SD_RANGE && m.wire_commands == before);
    outs[1] = NULL;
    CHECK(!fruitjam_sd_read_v(0, outs, 3) && info.error == FJ_SD_ARGUMENT && m.wire_commands == before);
    outs[1] = data[1];
    CHECK(!fruitjam_sd_read_v(0, NULL, 3) && info.error == FJ_SD_ARGUMENT && m.wire_commands == before);
    CHECK(!fruitjam_sd_read_v(0, outs, 0) && m.wire_commands == before);
    before = m.history_count;
    CHECK(fruitjam_sd_read_v(5, outs, 1) == 512 && m.history_count == before + 1 && m.history[before] == 17); ++tests;
    /* Not ready: nothing on the wire. */
    reset(); CHECK(!fruitjam_sd_read_v(0, outs, 2) && info.error == FJ_SD_ARGUMENT && !m.wire_commands); ++tests;
    /* A write after a stream lands as before (the TX overlay leaves X; the next read's prepare sets it). */
    reset(); CHECK(fruitjam_sd_init());
    CHECK(fruitjam_sd_read_v(20, outs, 4) == 4 * 512);
    for (unsigned i = 0; i < 512; ++i) data[0][i] = (uint8_t)(i * 5 + 1);
    CHECK(fruitjam_sd_write(21, data[0]) == 512 && info.good_writes == 1);
    CHECK(fruitjam_sd_read_v(20, outs, 4) == 4 * 512 && info.multi_reads == 2); ++tests;
}
/* crc4_word against the bit-serial CRC of each lane (golden_lane): over the capture words of a sector its state
 * ends as the wire's two CRC words, and back in crc4_lane_of()'s order it is the four lanes' CRCs; encode_frame
 * puts the start nibble, the data, the CRCs and the end nibble where the TX program shifts them. */
static void crc_word_cases(void)
{
    uint32_t packed[131], frame[131];
    uint8_t expected[512], data[512];
    uint16_t crc[4];
    for (unsigned seed = 0; seed < 64; ++seed) {
        uint32_t lo = 0, hi = 0;
        payload_into(seed * 7919u, packed, expected);
        for (unsigned n = 0; n < 128; ++n) crc4_word(&lo, &hi, packed[n]);
        CHECK(lo == packed[128] && hi == packed[129]);
        for (unsigned lane = 0; lane < 4; ++lane)
            CHECK(crc4_lane_of(nibble_reverse(lo), nibble_reverse(hi), lane) == golden_lane(expected, lane));
    }
    ++tests;
    srand(12345);
    for (unsigned round = 0; round < 64; ++round) {
        for (unsigned i = 0; i < 512; ++i) data[i] = (uint8_t)(round == 0 ? 0 : round == 1 ? 0xff : rand());
        encode_frame(data, frame, crc);
        CHECK(frame_nibble(frame, 0) == 0 && frame_nibble(frame, 1041) == 15);
        for (unsigned i = 0; i < 512; ++i)
            CHECK(frame_nibble(frame, 1 + 2 * i) == (unsigned)(data[i] >> 4) && frame_nibble(frame, 2 + 2 * i) == (data[i] & 15u));
        for (unsigned lane = 0; lane < 4; ++lane) {
            uint16_t g = golden_lane(data, lane);
            CHECK(crc[lane] == g);
            for (unsigned b = 0; b < 16; ++b)
                CHECK(((frame_nibble(frame, 1025 + b) >> lane) & 1u) == ((g >> (15 - b)) & 1u));
        }
        for (unsigned i = 1042; i < 1048; ++i) CHECK(frame_nibble(frame, i) == 0);
    }
    ++tests;
}
/*
 * A ready card's commands go through the PIO machine, identification's never; a capture it gets wrong -
 * no start bit, or a frame or CRC that fails - fails that command as the bit-bang's would and turns the machine off
 * for good, nothing sent twice; a machine not loaded leaves every command to the bit-bang.
 */
static void cmd_pio_cases(void)
{
    static uint8_t scratch[512];
    unsigned i, before;

    reset();
    CHECK(fruitjam_sd_init() && info.cmd_pio_on);
    for (i = 0; i < m.pio_commands; ++i)                /* identification bit-banged: only CMD6's query after it */
        CHECK(m.pio_history[i] == 6);
    CHECK(m.pio_commands == 1 && info.cmd_pio == 1 && !info.cmd_pio_errors);
    payload(3); CHECK(fruitjam_sd_read(9, scratch) == 512 && !memcmp(scratch, m.expected, 512));
    CHECK(m.pio_commands == 2 && m.pio_history[1] == 17 && info.cmd_pio == 2); ++tests;

    /* a bit captured wrong: the read fails on its CRC, the machine is off; the card, which took the read and is sending,
     * is asked its state and stopped (the trial's card was left sending, every read after it refused); never sent twice */
    m.pio_garble = true; before = m.wire_commands;
    CHECK(fruitjam_sd_read(10, scratch) == 0 && info.error == FJ_SD_CRC7 && !info.cmd_pio_on && info.cmd_pio_errors == 1);
    CHECK(info.cmd_pio_bad_cmd == 17 && info.cmd_pio_bad[0] == 17);
    CHECK(m.wire_commands == before + 3 && m.history[m.history_count - 3] == 17 && m.history[m.history_count - 2] == 13 &&
          m.history[m.history_count - 1] == 12 && !m.sending && info.read_recoveries == 1 && info.read_stops == 1);
    m.pio_garble = false; payload(4);
    CHECK(fruitjam_sd_read(11, scratch) == 512 && !memcmp(scratch, m.expected, 512) && m.pio_commands == 3); ++tests;

    /* no start bit: NO_RESPONSE, the machine off, the bit-bang after it */
    reset(); CHECK(fruitjam_sd_init());
    m.silent_cmd = 17; before = m.wire_commands;
    CHECK(fruitjam_sd_read(12, scratch) == 0 && info.error == FJ_SD_NO_RESPONSE && !info.cmd_pio_on && info.cmd_pio_errors == 1);
    CHECK(m.wire_commands == before + 2 && m.history[m.history_count - 1] == 13 && info.read_stops == 0);  /* not sending */
    m.silent_cmd = -1; payload(5);
    CHECK(fruitjam_sd_read(13, scratch) == 512 && !memcmp(scratch, m.expected, 512) && m.pio_commands == 2); ++tests;

    /* a stream's command misread: its response was read, so the stream is stopped as any failed stream is */
    reset(); CHECK(fruitjam_sd_init());
    {
        static uint8_t blocks[3][512];
        uint8_t *const outs[3] = { blocks[0], blocks[1], blocks[2] };

        m.pio_garble = true;
        CHECK(!fruitjam_sd_read_v(100, outs, 3) && info.error == FJ_SD_CRC7 && !info.cmd_pio_on);
        CHECK(m.history[m.history_count - 1] == 12 && !m.sending && !info.read_recoveries);
        m.pio_garble = false; payload(7);
        CHECK(fruitjam_sd_read(15, scratch) == 512 && !memcmp(scratch, m.expected, 512)); ++tests;
    }

    /* no machine: every command bit-banged */
    reset(); m.no_engine = true;
    payload(6); CHECK(fruitjam_sd_init() && fruitjam_sd_read(14, scratch) == 512 && !memcmp(scratch, m.expected, 512));
    CHECK(!m.pio_commands && !info.cmd_pio && !info.cmd_pio_errors); ++tests;
}

int main(void)
{
    init_cases(); speed_cases(); hs_cases(); command_guards(); read_cases(); end_token_case(); capacity_cases(); write_cases();
    multi_write_cases(); stream_cases(); crc_word_cases(); cmd_pio_cases();
    printf("PASS %u owned SD runtime cases: actual wire/CRC/init/read/write with hardware mocks\n", tests);
    return 0;
}
