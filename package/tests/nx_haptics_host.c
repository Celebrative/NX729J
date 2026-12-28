/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only register/transport simulation for the NX729J dual-AW86927 haptics backend.
 * Build as C++:
 *   clang++ -x c++ -std=c++17 -Wall -Wextra -Werror -pthread -DNX_HAPTICS_HOST \
 *     -I package -I haptics-fix-port/aw86927 nx_haptics_host.c GeniI2c.c
 * No kernel build, flash or phone access is involved. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "GeniI2c.h"
#include "Nx729jTouchBoard.h"

static uint64_t hostNowNs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

struct Window { void *map; volatile uint32_t *va; };

/* ---- Fake GCC, TLMM and GENI MMIO ---- */
static uint32_t hostGcc17[0x1000 / 4];
static uint32_t hostGcc23[0x1000 / 4];
static uint32_t hostGccVote[0x1000 / 4];
static uint32_t hostTlmm[64][0x1000 / 4];
static uint32_t hostSe[2][0x4000 / 4];
static uint32_t hostResetLow[2], hostResetHigh[2];

/* ---- AW86927 model ---- */
struct ChipModel {
    uint8_t regs[256];
    uint8_t ram[0x900];
    uint32_t ramAddr, ramWrites, ramDataSeen;
    uint8_t fifo[4096];
    uint32_t fifoCount, fifoOverflow;
    uint8_t submitted[262144];
    uint32_t submittedCount, submittedTotal, playedTotal;
    uint8_t played[262144];
    uint32_t playedCount;
    uint64_t lastConsumeNs, consumeFrac;
    uint32_t state, goes, stops, stopWithSamples, softResets, autoStandbys;
};
static ChipModel hostChip[2];
static volatile bool hostStallConsume;

/* The AW86927 RTP FIFO consumes at 24 kHz while GLB_STATE=RTP.  An initial GO with an empty FIFO
 * waits in RTP indefinitely; once data has been played and the FIFO becomes empty, the chip
 * automatically returns to STANDBY.  STOP leaves unplayed FIFO bytes in place for a later GO unless
 * software reset (or an explicit flush we do not have) discards them. */
static void chipConsume(unsigned side) {
    ChipModel &c = hostChip[side];
    const uint64_t now = hostNowNs();
    if (!c.lastConsumeNs) {c.lastConsumeNs = now; return;}
    const uint64_t dt = now - c.lastConsumeNs;
    c.lastConsumeNs = now;
    if (c.state != 8 || !c.fifoCount || hostStallConsume) {c.consumeFrac = 0; return;}
    const uint64_t num = c.consumeFrac + dt * 24000ull;
    uint64_t n = num / 1000000000ull;
    c.consumeFrac = num % 1000000000ull;
    if (n > c.fifoCount) n = c.fifoCount;
    if (n) {
        for (uint64_t i = 0; i < n; ++i) {
            const uint8_t v = c.fifo[i];
            if (c.playedCount < sizeof c.played) c.played[c.playedCount++] = v;
            c.playedTotal++;
        }
        if (n < c.fifoCount) memmove(c.fifo, c.fifo + n, (size_t)(c.fifoCount - n));
        c.fifoCount -= (uint32_t)n;
        if (!c.fifoCount) { /* RTP FIFO played empty: automatic STANDBY. */
            c.state = 0;
            c.autoStandbys++;
            c.consumeFrac = 0;
            c.lastConsumeNs = 0;
        }
    }
}
static void chipReset(unsigned side, bool full) {
    ChipModel &c = hostChip[side];
    if (full) memset(&c, 0, sizeof c);
    memset(c.regs, 0, sizeof c.regs);
    memset(c.ram, 0, sizeof c.ram);
    c.regs[0x57] = 0x92;
    c.regs[0x58] = 0x70;
    c.fifoCount = 0;
    c.consumeFrac = 0;
    c.lastConsumeNs = 0;
    c.state = 0;
    c.ramAddr = 0;
}
static uint8_t chipReadReg(unsigned side, uint8_t reg) {
    ChipModel &c = hostChip[side];
    chipConsume(side);
    switch (reg) {
    case 0x01: { /* SYSST: FF_AFS when the modeled 0x600-byte almost-full threshold is reached. */
        uint8_t v = 0;
        if (c.fifoCount >= 0x600) v |= 1u << 3;
        if (c.fifoCount && c.fifoCount < 0x400) v |= 1u << 4;
        return v;
    }
    case 0x02: return 0;
    case 0x04: { /* SYSST2: FF_EMPTY / FF_FULL, plus BST/LDO ready bits. */
        uint8_t v = 0x1c;
        if (c.fifoCount == 0) v |= 1u;
        if (c.fifoCount >= 2048) v |= 2u;
        return v;
    }
    case 0x3f: return (uint8_t)c.state;
    default: return c.regs[reg];
    }
}
static void chipWriteReg(unsigned side, uint8_t reg, uint8_t val) {
    ChipModel &c = hostChip[side];
    chipConsume(side);
    if (reg == 0x00 && val == 0xaa) {c.softResets++; chipReset(side, false); return;}
    if (reg == 0x09) {
        if (val & 0x02) {
            chipConsume(side);
            if (c.fifoCount) c.stopWithSamples++;
            c.stops++;
            c.state = 0;
            /* STOP does not flush unplayed FIFO bytes in this model. */
            c.consumeFrac = 0;
            c.lastConsumeNs = 0;
        } else if (val & 0x01) {
            if (c.state != 8) {
                c.state = 8;
                c.lastConsumeNs = hostNowNs();
                c.consumeFrac = 0;
                c.goes++;
            }
        }
        c.regs[reg] = val;
        return;
    }
    if (reg == 0x32) {
        /* RTPDATA is handled by the multi-byte write path in hostI2cWrite. */
        c.regs[reg] = val;
        return;
    }
    c.regs[reg] = val;
}
static void chipRtpData(unsigned side, const uint8_t *data, uint32_t len) {
    ChipModel &c = hostChip[side];
    chipConsume(side);
    if (c.state == 8 && c.fifoCount == 0) { /* first bytes after an empty GO: consumption starts now */
        c.lastConsumeNs = hostNowNs();
        c.consumeFrac = 0;
    }
    for (uint32_t i = 0; i < len; ++i) {
        if (c.submittedCount < sizeof c.submitted) c.submitted[c.submittedCount++] = data[i];
        c.submittedTotal++;
        if (c.fifoCount >= sizeof c.fifo) c.fifoOverflow++;
        else c.fifo[c.fifoCount++] = data[i];
    }
}
static void chipRamData(unsigned side, const uint8_t *data, uint32_t len) {
    ChipModel &c = hostChip[side];
    for (uint32_t i = 0; i < len; ++i) {
        if (c.ramAddr < sizeof c.ram) c.ram[c.ramAddr] = data[i];
        c.ramAddr++;
        c.ramWrites++;
    }
}
static void hostI2cWrite(unsigned side, const uint8_t *bytes, uint32_t len) {
    if (!len) return;
    ChipModel &c = hostChip[side];
    const uint8_t reg = bytes[0];
    if (reg == 0x40 && len >= 2) {
        c.ramAddr = ((uint32_t)(bytes[1] & 0x1f) << 8) | (c.ramAddr & 0xff);
        c.regs[0x40] = bytes[1];
        return;
    }
    if (reg == 0x41 && len >= 2) {
        c.ramAddr = (c.ramAddr & 0x1f00) | bytes[1];
        c.regs[0x41] = bytes[1];
        return;
    }
    if (reg == 0x32) {chipRtpData(side, bytes + 1, len - 1); return;}
    if (reg == 0x42) {chipRamData(side, bytes + 1, len - 1); return;}
    for (uint32_t i = 1; i < len; ++i) chipWriteReg(side, (uint8_t)(reg + i - 1), bytes[i]);
}
static uint32_t chipI2cRead(unsigned side, uint8_t reg, uint32_t len) {
    uint32_t word = 0;
    for (uint32_t i = 0; i < len; ++i) word |= (uint32_t)chipReadReg(side, (uint8_t)(reg + i)) << (8 * i);
    return word;
}

/* ---- GENI I2C engine model (TX FIFO watermark chunking, STOP-STRETCH read) ---- */
struct GeniModel {
    uint32_t mem[0x4000 / 4];
    uint32_t irqStatus, rxWord, rxLen;
    bool writeActive, hold;
    uint32_t txLen, txWordsTotal, txWordsGot, txWords[GENI_I2C_MAX_WRITE / 4];
    uint8_t currentReg;
};
static GeniModel hostGeni[2];
static bool hostFailI2c;

static void geniReset(unsigned side) {
    GeniModel &g = hostGeni[side];
    memset(&g, 0, sizeof g);
    g.mem[0x68u / 4] = 0x00000300;                 // FW revision protocol = I2C (3)
    g.mem[0x64u / 4] = 0;                          // FIFO interface enabled
    g.mem[0xe24u / 4] = (8u << 24) | (4u << 16);   // width 8 bits, depth 4 FIFO words (forces TX watermark chunking)
}
static uint32_t geniRead(unsigned side, uint32_t off) {
    GeniModel &g = hostGeni[side];
    switch (off) {
    case GENI_M_IRQ_STATUS:
        if (g.writeActive && g.txWordsGot < g.txWordsTotal) g.irqStatus |= GENI_M_TX_WATERMARK;
        return g.irqStatus;
    case GENI_RX_FIFO_STATUS: return g.rxLen ? 1u : 0u;
    case GENI_RX_FIFO: return g.rxWord;
    default: return g.mem[off / 4];
    }
}
static void geniStartWrite(unsigned side) {
    GeniModel &g = hostGeni[side];
    g.txLen = g.mem[GENI_TX_LEN / 4];
    g.txWordsTotal = (g.txLen + 3) / 4;
    if (g.txWordsTotal > GENI_I2C_MAX_WRITE / 4) g.txWordsTotal = GENI_I2C_MAX_WRITE / 4;
    g.txWordsGot = 0;
    g.writeActive = true;
    g.irqStatus = 0;
}
static void geniStartRead(unsigned side) {
    GeniModel &g = hostGeni[side];
    g.rxLen = g.mem[GENI_RX_LEN / 4];
    if (g.rxLen > 4) g.rxLen = 4;
    if (hostFailI2c) {g.rxWord = 0; g.rxLen = 0; g.irqStatus = 1u << 9; return;} // NACK via GP_IRQ
    g.rxWord = chipI2cRead(side, g.currentReg, g.rxLen);
    g.irqStatus = GENI_M_CMD_DONE;
}
static void geniWrite(unsigned side, uint32_t off, uint32_t val) {
    GeniModel &g = hostGeni[side];
    if (off == GENI_M_IRQ_CLEAR) {g.irqStatus &= ~val; return;}
    if (off == GENI_TX_WATERMARK) {
        if (val) g.irqStatus |= GENI_M_TX_WATERMARK;
        else g.irqStatus &= ~GENI_M_TX_WATERMARK;
        return;
    }
    if (off == GENI_M_CMD0) {
        const uint32_t op = (val >> 27) & 0x1f;
        if (op == GENI_OP_WRITE) geniStartWrite(side);
        else if (op == GENI_OP_READ) geniStartRead(side);
        return;
    }
    if (off == GENI_TX_FIFO) {
        if (g.writeActive && g.txWordsGot < g.txWordsTotal) g.txWords[g.txWordsGot++] = val;
        if (g.writeActive && g.txWordsGot == g.txWordsTotal) {
            g.writeActive = false;
            if (hostFailI2c) {g.irqStatus = 1u << 9; return;} // NACK
            uint8_t bytes[GENI_I2C_MAX_WRITE];
            for (uint32_t i = 0; i < g.txLen && i < sizeof bytes; ++i) bytes[i] = (uint8_t)(g.txWords[i / 4] >> (8 * (i % 4)));
            g.currentReg = bytes[0];
            hostI2cWrite(side, bytes, g.txLen);
            g.irqStatus = GENI_M_CMD_DONE;
        }
        return;
    }
    g.mem[off / 4] = val;
}

/* ---- MMIO hooks used by the included driver ---- */
extern "C" uint32_t hapHostRd(volatile uint32_t *base, uint32_t off) {
    if (base == hostGcc17) return hostGcc17[off / 4];
    if (base == hostGcc23) return hostGcc23[off / 4];
    if (base == hostGccVote) return hostGccVote[off / 4];
    if (base == hostSe[0]) return geniRead(0, off);
    if (base == hostSe[1]) return geniRead(1, off);
    for (unsigned i = 0; i < 64; ++i) if (base == hostTlmm[i]) return hostTlmm[i][off / 4];
    return 0;
}
extern "C" void hapHostWr(volatile uint32_t *base, uint32_t off, uint32_t val) {
    if (base == hostGcc17) {
        const uint32_t idx = off / 4;
        if (off == 0x78 || off == 0x94) {
            if (val & 1u) val &= ~1u;            // update completes immediately
            if (val & 2u) val &= ~0x80000000u;   // root enable clears ROOT_OFF
        }
        hostGcc17[idx] = val;
        return;
    }
    if (base == hostGcc23) {hostGcc23[off / 4] = val; return;}
    if (base == hostGccVote) {
        hostGccVote[off / 4] = val;
        if (off == 0x08) {
            hostGcc17[0x74 / 4] = (val & (1u << 14)) ? 0u : 0x80000000u;
            hostGcc17[0x90 / 4] = (val & (1u << 15)) ? 0u : 0x80000000u;
            hostGcc23[0x140 / 4] = (val & (1u << 7)) ? 0u : 0x80000000u;
            hostGcc23[0x144 / 4] = (val & (1u << 8)) ? 0u : 0x80000000u;
        }
        return;
    }
    if (base == hostSe[0]) {geniWrite(0, off, val); return;}
    if (base == hostSe[1]) {geniWrite(1, off, val); return;}
    for (unsigned i = 0; i < 64; ++i) {
        if (base == hostTlmm[i]) {
            hostTlmm[i][off / 4] = val;
            if ((i == 60 || i == 61) && off == 4) {
                const unsigned side = i == 60 ? 0u : 1u;
                if (val & 2u) hostResetHigh[side]++; else hostResetLow[side]++;
            }
            return;
        }
    }
}

static bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    w.map = nullptr;
    w.va = nullptr;
    if (base == 0x00117000ULL && size >= 0x1000) w.va = hostGcc17;
    else if (base == 0x00123000ULL && size >= 0x1000) w.va = hostGcc23;
    else if (base == 0x00152000ULL && size >= 0x1000) w.va = hostGccVote;
    else if (base == 0x00990000ULL && size >= 0x4000) w.va = hostSe[0];
    else if (base == 0x00994000ULL && size >= 0x4000) w.va = hostSe[1];
    else if (base >= TB_TLMM_BASE && base < TB_TLMM_BASE + 64ull * TB_GPIO_STRIDE && size >= 0x1000) {
        const unsigned gpio = (unsigned)((base - TB_TLMM_BASE) / TB_GPIO_STRIDE);
        w.va = hostTlmm[gpio];
    }
    return w.va != nullptr;
}

/* ---- Kernel/IOKit stubs ---- */
typedef int wait_result_t;
typedef void *thread_continue_t;
typedef void *event_t;
typedef struct HostThread { int dummy; } *thread_t;
typedef struct HostLock { pthread_mutex_t m; } IOLock;
typedef int boolean_t;
enum { KERN_SUCCESS = 0, THREAD_UNINT = 0, THREAD_AWAKENED = 0, kMillisecondScale = 1000 * 1000 };
#define THREAD_CONTINUE_NULL ((thread_continue_t)0)

static HostThread hostThreadDummy;
static pthread_t hostPthread;
static void (*hostThreadFn)(void *, wait_result_t);
static void *hostThreadArg;
static void *hostThreadTramp(void *) {hostThreadFn(hostThreadArg, 0); return nullptr;}
static int kernel_thread_start(void (*fn)(void *, wait_result_t), void *arg, thread_t *out) {
    hostThreadFn = fn; hostThreadArg = arg;
    if (pthread_create(&hostPthread, nullptr, hostThreadTramp, nullptr) != 0) return 1;
    if (out) *out = &hostThreadDummy;
    return 0;
}
static void thread_deallocate(thread_t) {}
static thread_t current_thread(void) {return &hostThreadDummy;}
static void thread_set_thread_name(thread_t, const char *) {}
static wait_result_t assert_wait_timeout(event_t, int, uint32_t, uint32_t) {return 0;}
static int clear_wait(thread_t, int) {return 0;}
static wait_result_t thread_block(thread_continue_t) {usleep(400); return 0;}
static int thread_wakeup(event_t) {return 0;}

static IOLock *IOLockAlloc(void) {
    IOLock *l = (IOLock *)malloc(sizeof(*l));
    if (l) pthread_mutex_init(&l->m, nullptr);
    return l;
}
static void IOLockLock(IOLock *l) {if (l) pthread_mutex_lock(&l->m);}
static void IOLockUnlock(IOLock *l) {if (l) pthread_mutex_unlock(&l->m);}
static boolean_t IOLockTryLock(IOLock *l) {return l && pthread_mutex_trylock(&l->m) == 0;}
static uint64_t mach_absolute_time(void) {return hostNowNs();}
static void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *ns) {if (ns) *ns = abstime;}
static void IODelay(unsigned) {}
static void IOSleep(unsigned ms) {if (ms <= 100) usleep(ms * 1000);} // skip the 7.5 s init settle locally
static int PE_parse_boot_argn(const char *, void *, unsigned) {return 0;}

extern "C" { volatile int32_t native_haptics_stats[16]; }

namespace {
#include "Nx729jHapticsProbe.cpp.inc"
}

static bool waitUntil(bool (*cond)(void), unsigned timeoutMs) {
    const uint64_t end = hostNowNs() + (uint64_t)timeoutMs * 1000000ull;
    while (!cond()) {
        if (hostNowNs() >= end) return false;
        usleep(300);
    }
    return true;
}
static bool hapReadyCond(void) {return nx_haptics_ready() == 1;}
static bool streamDoneCond(void) {return !gHapThreadStreaming;}

static void hostResetModel(void) {
    memset(hostGcc17, 0, sizeof hostGcc17);
    memset(hostGcc23, 0, sizeof hostGcc23);
    memset(hostGccVote, 0, sizeof hostGccVote);
    memset(hostTlmm, 0, sizeof hostTlmm);
    memset(hostSe, 0, sizeof hostSe);
    memset(hostResetLow, 0, sizeof hostResetLow);
    memset(hostResetHigh, 0, sizeof hostResetHigh);
    hostGcc17[0x78 / 4] = 0x80000000u; // both RCGs start with CMD_ROOT_OFF
    hostGcc17[0x94 / 4] = 0x80000000u;
    hostGcc17[0x74 / 4] = 0x80000000u;
    hostGcc17[0x90 / 4] = 0x80000000u;
    hostGcc23[0x140 / 4] = 0x80000000u;
    hostGcc23[0x144 / 4] = 0x80000000u;
    for (unsigned side = 0; side < 2; ++side) {
        chipReset(side, true);
        geniReset(side);
    }
    hostFailI2c = false;
}

static int checkBootState(void) {
    if (native_haptics_stats[1] != 0x9270 || native_haptics_stats[2] != 0x9270 ||
        native_haptics_stats[3] != 0x03000011 || native_haptics_stats[4] != (int32_t)0x0000c180) {
        fprintf(stderr, "FAIL: boot identity stats id=%04x/%04x geni=%08x gcc=%08x\n",
                native_haptics_stats[1], native_haptics_stats[2], (unsigned)native_haptics_stats[3],
                (unsigned)native_haptics_stats[4]);
        return 1;
    }
    if (hostGcc17[0x7c / 4] != 0 || hostGcc17[0x98 / 4] != 0 ||
        (hostGcc17[0x78 / 4] & 0x80000000u) || (hostGcc17[0x94 / 4] & 0x80000000u)) {
        fprintf(stderr, "FAIL: GCC RCG cfg=%x/%x cmd=%x/%x\n", hostGcc17[0x7c / 4], hostGcc17[0x98 / 4],
                hostGcc17[0x78 / 4], hostGcc17[0x94 / 4]);
        return 1;
    }
    for (unsigned pin = 4; pin <= 7; ++pin) {
        if (hostTlmm[pin][0] != (tb_pin_cfg(1, 0) | 3u)) {
            fprintf(stderr, "FAIL: TLMM gpio%u ctl=%x\n", pin, hostTlmm[pin][0]);
            return 1;
        }
    }
    for (unsigned chip = 0; chip < 2; ++chip) {
        const unsigned resetPin = chip == 0 ? 60 : 61;
        if ((hostTlmm[resetPin][0] & (1u << 9)) == 0 || hostTlmm[resetPin][1] != 2u ||
            hostResetLow[chip] == 0 || hostResetHigh[chip] == 0) {
            fprintf(stderr, "FAIL: reset gpio%u ctl/data=%x/%u low=%u high=%u\n", resetPin,
                    hostTlmm[resetPin][0], hostTlmm[resetPin][1], hostResetLow[chip], hostResetHigh[chip]);
            return 1;
        }
        if (hostGeni[chip].mem[GENI_CLK_CFG / 4] != ((1u << 4) | 1u) ||
            hostGeni[chip].mem[GENI_SCL_COUNTERS / 4] != ((3u << 20) | (9u << 10) | 18u) ||
            hostGeni[chip].mem[0x7c / 4] != 0) {
            fprintf(stderr, "FAIL: GENI chip%u config=%x scl=%x clksel=%u\n", chip,
                    hostGeni[chip].mem[GENI_CLK_CFG / 4], hostGeni[chip].mem[GENI_SCL_COUNTERS / 4], hostGeni[chip].mem[0x7c / 4]);
            return 1;
        }
        if (hostChip[chip].softResets != 1 || hostChip[chip].ramWrites != 5 + 102 ||
            hostChip[chip].ram[0x800] != 0x01 || hostChip[chip].ram[0x801] != 0x08 ||
            hostChip[chip].ram[0x802] != 0x05 || hostChip[chip].ram[0x803] != 0x08 ||
            hostChip[chip].ram[0x804] != 0x6a || hostChip[chip].ram[0x805] != 0x00 ||
            hostChip[chip].ram[0x805 + 51] != 0x00 || hostChip[chip].ram[0x805 + 52] != 0xfc ||
            hostChip[chip].ram[0x805 + 101] != 0xfb) {
            fprintf(stderr, "FAIL: chip%u RAM header/waveform writes=%u addr=%x\n", chip,
                    hostChip[chip].ramWrites, hostChip[chip].ramAddr);
            return 1;
        }
        if (hostChip[chip].regs[0x08] != 0x0d || hostChip[chip].regs[0x46] != 0x00 ||
            hostChip[chip].regs[0x06] != 0xd0 || hostChip[chip].regs[0x07] != 0x80 ||
            hostChip[chip].regs[0x2f] != 0x46 || hostChip[chip].regs[0x30] != 0x00 ||
            hostChip[chip].regs[0x31] != 0x00) {
            fprintf(stderr, "FAIL: chip%u init regs pcfg3=%x sctrl4=%x pcfg1=%x gain=%x rtp3=%x/%x/%x\n", chip,
                    hostChip[chip].regs[0x08], hostChip[chip].regs[0x46], hostChip[chip].regs[0x06],
                    hostChip[chip].regs[0x07], hostChip[chip].regs[0x2f], hostChip[chip].regs[0x30],
                    hostChip[chip].regs[0x31]);
            return 1;
        }
        if (hostChip[chip].state != 0 || hostChip[chip].fifoCount != 0 || hostChip[chip].fifoOverflow != 0) {
            fprintf(stderr, "FAIL: chip%u state after boot pulse=%u fifo=%u overflow=%u\n", chip,
                    hostChip[chip].state, hostChip[chip].fifoCount, hostChip[chip].fifoOverflow);
            return 1;
        }
        if (hostChip[chip].submittedTotal != 768 || hostChip[chip].stopWithSamples != 0 || hostChip[chip].goes != 1 ||
            hostChip[chip].autoStandbys != 1 || hostChip[chip].playedTotal != 768) {
            fprintf(stderr, "FAIL: chip%u boot pulse submitted=%u played=%u stopWithSamples=%u goes=%u autoStandby=%u\n", chip,
                    hostChip[chip].submittedTotal, hostChip[chip].playedTotal, hostChip[chip].stopWithSamples,
                    hostChip[chip].goes, hostChip[chip].autoStandbys);
            return 1;
        }
    }
    if (native_haptics_stats[14] != 2 || native_haptics_stats[0] != 7 || nx_haptics_cap_mv() != 3600) {
        fprintf(stderr, "FAIL: ready state stage=%d pulse=%d cap=%u\n",
                native_haptics_stats[0], native_haptics_stats[14], nx_haptics_cap_mv());
        return 1;
    }
    return 0;
}

static int runStreamCase(uint32_t rate, uint32_t vmax, uint32_t count, int drain) {
    const uint32_t baseR = hostChip[0].submittedCount, baseL = hostChip[1].submittedCount;
    if (nx_haptics_stream_begin(rate, vmax) != 0) {fprintf(stderr, "FAIL: begin %u rc\n", rate); return 1;}
    const uint32_t expectCap = vmax ? vmax : 3600;
    if (nx_haptics_cap_mv() != expectCap || native_haptics_stats[0] != 8) {
        fprintf(stderr, "FAIL: begin %u cap=%u st=%d\n", rate, nx_haptics_cap_mv(), native_haptics_stats[0]);
        return 1;
    }
    int8_t samples[4096];
    for (uint32_t i = 0; i < count; ++i) samples[i] = (int8_t)(((i * 37u) % 251u) - 125);
    uint32_t off = 0;
    while (off < count) {
        const uint32_t chunk = count - off > 64 ? 64 : count - off;
        const int n = nx_haptics_stream_write(samples + off, chunk);
        if (n <= 0) {fprintf(stderr, "FAIL: write %u at %u rc=%d\n", rate, off, n); return 1;}
        off += (uint32_t)n;
    }
    if (nx_haptics_stream_end(drain) != 0) {fprintf(stderr, "FAIL: end %u drain=%d rc\n", rate, drain); return 1;}
    if (!waitUntil(streamDoneCond, 2000)) {fprintf(stderr, "FAIL: drain %u did not finish st=%d\n", rate, native_haptics_stats[0]); return 1;}
    const uint32_t expect = (count * 24000u + rate - 1u) / rate;
    const uint32_t gotR = hostChip[0].submittedCount - baseR;
    const uint32_t gotL = hostChip[1].submittedCount - baseL;
    if (gotR != expect || gotL != expect) {
        fprintf(stderr, "FAIL: rate %u samples %u -> submitted R=%u L=%u expected=%u\n", rate, count, gotR, gotL, expect);
        return 1;
    }
    if (memcmp(hostChip[0].submitted + baseR, hostChip[1].submitted + baseL, expect) != 0) {
        fprintf(stderr, "FAIL: rate %u left/right stream bytes differ\n", rate); return 1;
    }
    for (unsigned chip = 0; chip < 2; ++chip) {
        if (hostChip[chip].state != 0 || hostChip[chip].fifoCount != 0 || hostChip[chip].fifoOverflow != 0 ||
            hostChip[chip].stopWithSamples != 0) {
            fprintf(stderr, "FAIL: rate %u chip%u tail state=%u fifo=%u overflow=%u stopWithSamples=%u\n",
                    rate, chip, hostChip[chip].state, hostChip[chip].fifoCount, hostChip[chip].fifoOverflow,
                    hostChip[chip].stopWithSamples);
            return 1;
        }
        if ((hostChip[chip].regs[0x07] != (uint8_t)((expectCap * 0x80u + 1800u) / 3600u))) {
            fprintf(stderr, "FAIL: rate %u chip%u gain=%x\n", rate, chip, hostChip[chip].regs[0x07]); return 1;
        }
    }
    if (native_haptics_stats[0] != 7 || nx_haptics_ready() != 1) {
        fprintf(stderr, "FAIL: rate %u final stage=%d ready=%d\n", rate, native_haptics_stats[0], nx_haptics_ready()); return 1;
    }
    return 0;
}

int main(void) {
    hostResetModel();
    nx_haptics_probe();
    if (!waitUntil(hapReadyCond, 3000)) {
        fprintf(stderr, "FAIL: haptics not ready stage=%d err=%x wr=%d/%d rd=%d ids=%04x/%04x\n",
                native_haptics_stats[0], (unsigned)native_haptics_stats[8], native_haptics_stats[5],
                native_haptics_stats[6], native_haptics_stats[7], native_haptics_stats[1], native_haptics_stats[2]);
        return 1;
    }
    if (checkBootState()) return 1;

    int8_t one = 1;
    if (nx_haptics_stream_write(&one, 1) != -22) {fprintf(stderr, "FAIL: write before begin\n"); return 1;}
    if (nx_haptics_stream_begin(44100, 3600) != -22) {fprintf(stderr, "FAIL: invalid rate accepted\n"); return 1;}

    if (runStreamCase(8000, 3600, 1000, 1)) return 1;    // 3000 output bytes, 125 ms
    if (runStreamCase(16000, 3200, 750, 1)) return 1;    // 1125 output bytes, 46.9 ms
    if (runStreamCase(24000, 2400, 1200, 1)) return 1;   // 1200 output bytes, 50 ms
    if (runStreamCase(48000, 3600, 3000, 1)) return 1;   // 1500 output bytes, 62.5 ms

    /* Cancel path: end(0) drops queued data and stops immediately. */
    if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: cancel begin\n"); return 1;}
    int8_t buf[200];
    for (unsigned i = 0; i < sizeof buf; ++i) buf[i] = (int8_t)(i - 100);
    if (nx_haptics_stream_write(buf, sizeof buf) != (int)sizeof buf) {fprintf(stderr, "FAIL: cancel write\n"); return 1;}
    if (nx_haptics_stream_end(0) != 0) {fprintf(stderr, "FAIL: cancel end rc\n"); return 1;}
    if (!waitUntil(streamDoneCond, 500)) {fprintf(stderr, "FAIL: cancel did not finish\n"); return 1;}
    if (hostChip[0].state != 0 || hostChip[1].state != 0 || native_haptics_stats[0] != 7) {
        fprintf(stderr, "FAIL: cancel end state\n"); return 1;
    }
    if (nx_haptics_stream_write(&one, 1) != -22) {fprintf(stderr, "FAIL: write after end\n"); return 1;}

    /* Immediate stop while a stream is playing/queued. */
    if (nx_haptics_stream_begin(16000, 0) != 0) {fprintf(stderr, "FAIL: begin default\n"); return 1;}
    if (nx_haptics_stream_write(buf, 64) != 64) {fprintf(stderr, "FAIL: stop write\n"); return 1;}
    if (nx_haptics_stop() != 0) {fprintf(stderr, "FAIL: stop rc\n"); return 1;}
    if (nx_haptics_ready() != 1 || hostChip[0].state != 0 || hostChip[1].state != 0) {
        fprintf(stderr, "FAIL: stop final state\n"); return 1;
    }

    /* Live underrun: the AW86927 FIFO plays empty and auto-enters STANDBY while the stream is still
     * active.  Both chips report STANDBY + FF_EMPTY, so the backend must fast re-arm without RSTCFG/base
     * config (no software reset), never write in STANDBY, and play only the fresh data after the next
     * begin.  Dirty STOP/preemption below still uses the software-reset flush. */
    {
        const int32_t urBase = native_haptics_aw_stats[1];
        const int32_t resetCountBase = native_haptics_aw_stats[2];
        const uint32_t resetBase = hostChip[0].softResets;
        const uint32_t oldSubmit = hostChip[0].submittedCount;
        if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: underrun begin\n"); return 1;}
        int8_t oldSamples[600];
        memset(oldSamples, 9, sizeof oldSamples);
        if (nx_haptics_stream_write(oldSamples, sizeof oldSamples) != (int)sizeof oldSamples) {
            fprintf(stderr, "FAIL: underrun old write\n"); return 1;
        }
        bool sawLive = false, sawUnderrun = false;
        const uint64_t until = hostNowNs() + 1500000000ull;
        while (hostNowNs() < until) {
            if (native_haptics_stats[0] == 8 && (native_haptics_stats[12] & 0x0fff) == 0x0808 &&
                hostChip[0].state == 8 && hostChip[0].fifoCount > 0)
                sawLive = true;
            if (native_haptics_aw_stats[1] >= urBase + 1 && hostChip[0].state == 0 && hostChip[1].state == 0) {
                sawUnderrun = true;
                break;
            }
            usleep(500);
        }
        if (!sawLive || !sawUnderrun || hostChip[0].softResets != resetBase ||
            native_haptics_aw_stats[2] != resetCountBase) {
            fprintf(stderr, "FAIL: underrun live=%d detected=%d resets=%u/%u raw=%d/%u ur=%d/%d state=%u/%u\n",
                    sawLive, sawUnderrun, hostChip[0].softResets, resetBase, native_haptics_aw_stats[2], resetCountBase,
                    native_haptics_aw_stats[1], urBase, hostChip[0].state, hostChip[1].state);
            return 1;
        }
        const uint32_t oldSubmitted = hostChip[0].submittedCount - oldSubmit;
        if (oldSubmitted < 1700 || oldSubmitted > 1800) {
            fprintf(stderr, "FAIL: underrun old submitted=%u\n", oldSubmitted);
            return 1;
        }
        if (nx_haptics_stop() != 0 || !waitUntil(streamDoneCond, 500)) {
            fprintf(stderr, "FAIL: underrun stop\n"); return 1;
        }
        const uint32_t basePlayed = hostChip[0].playedCount;
        const uint32_t baseSubmit = hostChip[0].submittedCount;
        if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: underrun fresh begin\n"); return 1;}
        int8_t fresh[200];
        memset(fresh, 60, sizeof fresh);
        if (nx_haptics_stream_write(fresh, sizeof fresh) != (int)sizeof fresh ||
            nx_haptics_stream_end(1) != 0 || !waitUntil(streamDoneCond, 1000)) {
            fprintf(stderr, "FAIL: underrun fresh stream\n"); return 1;
        }
        const uint32_t gotSub = hostChip[0].submittedCount - baseSubmit;
        const uint32_t gotPlay = hostChip[0].playedCount - basePlayed;
        if (gotSub != 600 || gotPlay != 600 || hostChip[0].fifoCount != 0 || hostChip[0].state != 0) {
            fprintf(stderr, "FAIL: underrun fresh sub=%u play=%u fifo=%u state=%u\n",
                    gotSub, gotPlay, hostChip[0].fifoCount, hostChip[0].state);
            return 1;
        }
        for (uint32_t i = 0; i < 600; ++i) {
            if (hostChip[0].submitted[baseSubmit + i] != 60 ||
                hostChip[0].played[basePlayed + i] != 60) {
                fprintf(stderr, "FAIL: underrun stale byte at %u sub=%u played=%u\n", i,
                        hostChip[0].submitted[baseSubmit + i], hostChip[0].played[basePlayed + i]);
                return 1;
            }
        }
    }

    /* Nonblocking drain/preemption: end(1) of a 125 ms stream must not hold the single haptics
     * thread for the stream duration; a new begin preempts the drain and starts a fresh stream in a
     * few milliseconds, never replaying the old tail later. */
    {
        const int32_t preBase = native_haptics_aw_stats[0];
        const uint32_t resetBase = hostChip[0].softResets;
        if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: preempt old begin\n"); return 1;}
        int8_t oldSamples[1000];
        memset(oldSamples, 11, sizeof oldSamples);
        if (nx_haptics_stream_write(oldSamples, sizeof oldSamples) != (int)sizeof oldSamples) {
            fprintf(stderr, "FAIL: preempt old write\n"); return 1;
        }
        const uint64_t playUntil = hostNowNs() + 500000000ull;
        bool oldPlaying = false;
        while (hostNowNs() < playUntil) {
            if (hostChip[0].state == 8 && hostChip[0].fifoCount > 0 && hostChip[1].state == 8) {
                oldPlaying = true;
                break;
            }
            usleep(300);
        }
        if (!oldPlaying || nx_haptics_stream_end(1) != 0) {
            fprintf(stderr, "FAIL: preempt old not playing/end\n"); return 1;
        }
        const uint64_t t0 = hostNowNs();
        const int rc = nx_haptics_stream_begin(24000, 3000);
        const uint64_t latencyMs = (hostNowNs() - t0) / 1000000ull;
        if (rc != 0 || latencyMs >= 50 || native_haptics_aw_stats[0] <= preBase) {
            fprintf(stderr, "FAIL: preempt begin rc=%d latency=%llums preempts=%d/%d\n", rc,
                    (unsigned long long)latencyMs, native_haptics_aw_stats[0], preBase);
            return 1;
        }
        if (hostChip[0].softResets < resetBase + 1) {
            fprintf(stderr, "FAIL: preempt did not flush dirty FIFO resets=%u/%u\n",
                    hostChip[0].softResets, resetBase);
            return 1;
        }
        const uint32_t basePlayed = hostChip[0].playedCount;
        const uint32_t baseSubmit = hostChip[0].submittedCount;
        int8_t fresh[240];
        memset(fresh, 20, sizeof fresh);
        if (nx_haptics_stream_write(fresh, sizeof fresh) != (int)sizeof fresh ||
            nx_haptics_stream_end(1) != 0 || !waitUntil(streamDoneCond, 1000)) {
            fprintf(stderr, "FAIL: preempt fresh stream\n"); return 1;
        }
        if (hostChip[0].submittedCount - baseSubmit != 240 || hostChip[0].playedCount - basePlayed != 240) {
            fprintf(stderr, "FAIL: preempt fresh counts sub=%u play=%u\n",
                    hostChip[0].submittedCount - baseSubmit, hostChip[0].playedCount - basePlayed);
            return 1;
        }
        for (uint32_t i = 0; i < 240; ++i) {
            if (hostChip[0].submitted[baseSubmit + i] != 20 || hostChip[0].played[basePlayed + i] != 20) {
                fprintf(stderr, "FAIL: preempt stale byte at %u sub=%u play=%u\n", i,
                        hostChip[0].submitted[baseSubmit + i], hostChip[0].played[basePlayed + i]);
                return 1;
            }
        }
    }

    /* Cancel/STOP leaves unplayed FIFO bytes on the AW86927.  The next begin must reset the chip so
     * those stale bytes are never played by the new stream. */
    {
        const uint32_t stopBase = hostChip[0].stopWithSamples;
        const int32_t dirtyBase = native_haptics_aw_stats[6];
        if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: dirty begin\n"); return 1;}
        int8_t oldSamples[800];
        memset(oldSamples, 22, sizeof oldSamples);
        if (nx_haptics_stream_write(oldSamples, sizeof oldSamples) != (int)sizeof oldSamples) {
            fprintf(stderr, "FAIL: dirty write\n"); return 1;
        }
        const uint64_t playUntil = hostNowNs() + 500000000ull;
        while (hostNowNs() < playUntil && !(hostChip[0].state == 8 && hostChip[0].fifoCount > 0)) usleep(300);
        if (hostChip[0].fifoCount == 0 || nx_haptics_stream_end(0) != 0 || !waitUntil(streamDoneCond, 500)) {
            fprintf(stderr, "FAIL: dirty cancel\n"); return 1;
        }
        if (hostChip[0].stopWithSamples <= stopBase || native_haptics_aw_stats[6] <= dirtyBase ||
            hostChip[0].fifoCount == 0 || hostChip[0].state != 0) {
            fprintf(stderr, "FAIL: dirty model stopSamples=%u/%u dirty=%d/%d fifo=%u state=%u\n",
                    hostChip[0].stopWithSamples, stopBase, native_haptics_aw_stats[6], dirtyBase,
                    hostChip[0].fifoCount, hostChip[0].state);
            return 1;
        }
        const uint32_t basePlayed = hostChip[0].playedCount;
        const uint32_t baseSubmit = hostChip[0].submittedCount;
        if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: dirty new begin\n"); return 1;}
        int8_t fresh[200];
        memset(fresh, 77, sizeof fresh);
        if (nx_haptics_stream_write(fresh, sizeof fresh) != (int)sizeof fresh ||
            nx_haptics_stream_end(1) != 0 || !waitUntil(streamDoneCond, 1000)) {
            fprintf(stderr, "FAIL: dirty fresh stream\n"); return 1;
        }
        const uint32_t gotSub = hostChip[0].submittedCount - baseSubmit;
        const uint32_t gotPlay = hostChip[0].playedCount - basePlayed;
        if (gotSub != 600 || gotPlay != 600) {
            fprintf(stderr, "FAIL: dirty fresh counts sub=%u play=%u (stale FIFO replayed?)\n", gotSub, gotPlay);
            return 1;
        }
        for (uint32_t i = 0; i < 600; ++i) {
            if (hostChip[0].submitted[baseSubmit + i] != 77 || hostChip[0].played[basePlayed + i] != 77) {
                fprintf(stderr, "FAIL: dirty stale byte at %u sub=%u play=%u\n", i,
                        hostChip[0].submitted[baseSubmit + i], hostChip[0].played[basePlayed + i]);
                return 1;
            }
        }
    }

    /* Drain timeout: if the FIFO never reports empty, the bounded nonblocking fallback fires after
     * kHapDrainEmptyTimeoutMs (not the stream duration), stops, marks the chip dirty, and the next
     * begin resets it cleanly. */
    {
        const int32_t timeoutBase = native_haptics_aw_stats[4];
        hostStallConsume = true;
        if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: timeout begin\n"); hostStallConsume = false; return 1;}
        int8_t oldSamples[300];
        memset(oldSamples, 44, sizeof oldSamples);
        if (nx_haptics_stream_write(oldSamples, sizeof oldSamples) != (int)sizeof oldSamples ||
            nx_haptics_stream_end(1) != 0) {
            fprintf(stderr, "FAIL: timeout old stream\n"); hostStallConsume = false; return 1;
        }
        const uint64_t t0 = hostNowNs();
        if (!waitUntil(streamDoneCond, 800)) {
            fprintf(stderr, "FAIL: timeout drain did not finish\n"); hostStallConsume = false; return 1;
        }
        const uint64_t elapsedMs = (hostNowNs() - t0) / 1000000ull;
        hostStallConsume = false;
        if (native_haptics_aw_stats[4] <= timeoutBase || elapsedMs < 60 || elapsedMs >= 500) {
            fprintf(stderr, "FAIL: timeout stats=%d/%d elapsed=%llums\n",
                    native_haptics_aw_stats[4], timeoutBase, (unsigned long long)elapsedMs);
            return 1;
        }
        if (hostChip[0].fifoCount == 0) {
            fprintf(stderr, "FAIL: timeout model expected dirty FIFO\n"); return 1;
        }
        const uint32_t basePlayed = hostChip[0].playedCount;
        const uint32_t baseSubmit = hostChip[0].submittedCount;
        if (nx_haptics_stream_begin(8000, 3600) != 0) {fprintf(stderr, "FAIL: timeout recovery begin\n"); return 1;}
        int8_t fresh[100];
        memset(fresh, 33, sizeof fresh);
        if (nx_haptics_stream_write(fresh, sizeof fresh) != (int)sizeof fresh ||
            nx_haptics_stream_end(1) != 0 || !waitUntil(streamDoneCond, 1000)) {
            fprintf(stderr, "FAIL: timeout recovery stream\n"); return 1;
        }
        if (hostChip[0].submittedCount - baseSubmit != 300 || hostChip[0].playedCount - basePlayed != 300 ||
            hostChip[0].fifoCount != 0) {
            fprintf(stderr, "FAIL: timeout recovery counts sub=%u play=%u fifo=%u\n",
                    hostChip[0].submittedCount - baseSubmit, hostChip[0].playedCount - basePlayed,
                    hostChip[0].fifoCount);
            return 1;
        }
        for (uint32_t i = 0; i < 300; ++i) {
            if (hostChip[0].submitted[baseSubmit + i] != 33 || hostChip[0].played[basePlayed + i] != 33) {
                fprintf(stderr, "FAIL: timeout recovery stale byte at %u\n", i); return 1;
            }
        }
    }

    /* Bus NACK during begin must fault the backend permanently and make the API refuse. */
    hostFailI2c = true;
    const int failRc = nx_haptics_stream_begin(24000, 1800);
    if (failRc != -19 || nx_haptics_ready() != 0 || nx_haptics_cap_mv() != 0 ||
        nx_haptics_stream_write(&one, 1) != -19 || nx_haptics_stream_end(1) != -19 || nx_haptics_stop() != -19) {
        fprintf(stderr, "FAIL: fault state rc=%d ready=%d cap=%u st=%d\n", failRc, nx_haptics_ready(), nx_haptics_cap_mv(), native_haptics_stats[0]);
        return 1;
    }

    printf("PASS: dual AW86927 host model (GCC/TLMM/GENI 1MHz, ID 0x9270 x2, RAM sine, boot 768, resample 8/16/24/48k, drain/cancel/stop, nonblocking preempt, underrun recovery, stale FIFO flush, drain timeout, fault)\n");
    return 0;
}
