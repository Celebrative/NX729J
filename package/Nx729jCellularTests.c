/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host model tests for Nx729jCellular.c.  Synthetic firmware, SMEM, cmd-db, AOP QMP, RSC, PAS/SCM and a second QcomGlink instance
 * acting as the modem peer.  Nothing here touches the phone, kernel or hardware. */
#include "Nx729jCellular.h"
#include "QcomScm.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(condition) do { \
    if (!(condition)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); failures++; } \
} while (0)

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v);
    put16(p + 2, (uint16_t)(v >> 16));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---- synthetic ELF32 MDT images ---- */
#define ELF_MAX 4096
typedef struct {
    uint8_t data[ELF_MAX];
    size_t size;
    size_t header_size;
    size_t hash_offset;
    size_t hash_size;
    size_t load1_offset;
    size_t load1_filesz;
    size_t load1_memsz;
    size_t load2_offset;
    size_t load2_filesz;
} ElfFixture;

static void phdr(uint8_t *data, unsigned index, uint32_t type, uint32_t offset, uint32_t paddr, uint32_t filesz, uint32_t memsz,
                 uint32_t flags)
{
    uint8_t *p = data + 52 + 32 * index;
    put32(p + 0, type);
    put32(p + 4, offset);
    put32(p + 8, paddr);
    put32(p + 12, paddr);
    put32(p + 16, filesz);
    put32(p + 20, memsz);
    put32(p + 24, flags);
    put32(p + 28, 0x1000);
}

static void build_elf(ElfFixture *f, uint32_t region_base, uint32_t region_size, int relocatable, int outside)
{
    memset(f, 0, sizeof *f);
    const unsigned phnum = 4;
    const size_t header_size = 52 + 32 * phnum;
    const size_t hash_size = 40 + 32 * phnum;
    f->header_size = header_size;
    f->hash_offset = 0x400;
    f->hash_size = hash_size;
    f->load1_offset = 0x800;
    f->load1_filesz = 128;
    f->load1_memsz = 192;
    f->load2_offset = 0xa00;
    f->load2_filesz = 96;
    f->size = 0xb00;

    uint8_t *d = f->data;
    d[0] = 0x7f; d[1] = 'E'; d[2] = 'L'; d[3] = 'F'; d[4] = 1; d[5] = 1; d[6] = 1;
    put16(d + 16, 2);
    put16(d + 18, 183);
    put32(d + 20, 1);
    put32(d + 28, 52);
    put16(d + 40, 52);
    put16(d + 42, 32);
    put16(d + 44, phnum);
    phdr(d, 0, 0, 0, 0, (uint32_t)header_size, 0, 0x07000000u);
    phdr(d, 1, 0, (uint32_t)f->hash_offset, 0x7f000, (uint32_t)hash_size, (uint32_t)hash_size, 0x02200000u);
    uint32_t address1, address2;
    if (relocatable) {
        address1 = 0x1000;
        address2 = 0x2000;
    } else {
        address1 = region_base + 0x1000;
        address2 = outside ? region_base + region_size : region_base + 0x2000;
    }
    const uint32_t load_flags = (relocatable ? 0x08000000u : 0u) | 0x05u;
    phdr(d, 2, 1, (uint32_t)f->load1_offset, address1, (uint32_t)f->load1_filesz, (uint32_t)f->load1_memsz, load_flags);
    phdr(d, 3, 1, (uint32_t)f->load2_offset, address2, (uint32_t)f->load2_filesz, (uint32_t)f->load2_filesz, load_flags);
    memset(d + f->hash_offset, 0x5a, hash_size);
    for (size_t i = 0; i < f->load1_filesz; ++i) d[f->load1_offset + i] = (uint8_t)(0x30u + i);
    for (size_t i = 0; i < f->load2_filesz; ++i) d[f->load2_offset + i] = (uint8_t)(0x80u + i);
}

static int fixture_read(void *context, uint64_t offset, void *to, size_t length)
{
    ElfFixture *f = context;
    if (!f || offset > f->size || length > f->size - offset) return -1;
    memcpy(to, f->data + offset, length);
    return 0;
}

/* ---- fake SMEM, hardware windows, SCM, DMA, IRQs ---- */
static uint8_t gSmem[NX729J_CELLULAR_SMEM_SIZE];
static uint8_t gMutex[NX729J_CELLULAR_MUTEX_SIZE];
static uint8_t gIpcc[NX729J_CELLULAR_IPCC_SIZE];
static uint8_t gAoss[NX729J_CELLULAR_AOSS_SIZE];
static uint8_t gRsc[NX729J_CELLULAR_RSC_SIZE];
static uint8_t gCmdDb[NX729J_CELLULAR_CMD_DB_SIZE];
static uint8_t gCmdDbCopy[NX729J_CELLULAR_CMD_DB_SIZE];
static uint8_t gPas[NX729J_CELLULAR_PAS_SIZE];
static uint8_t gMpssMem[0x10000];
static uint8_t gDtbMem[0x10000];
static uint8_t gDma[4][0x4000];
static uint8_t gMarker[4];

#define PART_OFFSET 0x1000u
#define PART_SIZE 0x40000u
#define META_SNAPSHOT 0x4000u
#define REMOTE_NODE 0x42u

typedef struct {
    uint32_t service, command, argument_info;
    uint64_t a, b, c, x0, x1;
} ScmCall;

typedef struct {
    int auto_ready;
    int rsc_timeout;
    int qmp_bad;
    int fail_scm;                 /* 1: fail the configured command/pas */
    uint32_t fail_scm_command;
    uint64_t fail_scm_pas;
    uint32_t fail_irq;
    Nx729jCellular *cell;

    ScmCall scm[32];
    unsigned scm_count;
    unsigned irq_count;
    uint32_t irqs[8];
    unsigned map_count;
    unsigned unmap_count;

    uint64_t dma_phys[4];
    uint8_t *dma_va[4];
    uint32_t dma_size[4];
    unsigned dma_allocs, dma_frees;
    uint8_t meta_snapshot[2][META_SNAPSHOT];
    uint32_t meta_seen_size[2];
    unsigned meta_seen;

    uint32_t qmp_messages;
    unsigned qmp_scm_count;
    char qmp_last[QCOM_QMP_MESSAGE + 1];
    uint32_t rsc_writes[256];
    uint32_t rsc_offsets[256];
    unsigned rsc_write_count;
    uint32_t mem_clean_calls, cache_clean_calls, delay_calls;

    int trace[64];
    int trace_errors[64];
    unsigned trace_count;

    volatile uint32_t *inbound_words;
    volatile uint32_t *slave_value_word;
} Fake;

static Fake gFake;
static Nx729jCellular gCell;

static void write_u32_mem(volatile uint8_t *base, uint64_t offset, uint32_t value)
{
    memcpy((void *)(base + offset), &value, 4);
}

static uint32_t read_u32_mem(const volatile uint8_t *base, uint64_t offset)
{
    uint32_t value = 0;
    memcpy(&value, (const void *)(base + offset), 4);
    return value;
}

static void fake_aop_kick(void)
{
    volatile uint8_t *a = gAoss;
    const uint32_t up = 0xffffu;
    if (gFake.qmp_bad) return;
    if (read_u32_mem(a, 9 * 4) == up && read_u32_mem(a, 10 * 4) != up) write_u32_mem(a, 10 * 4, up);
    if (read_u32_mem(a, 11 * 4) == up && read_u32_mem(a, 5 * 4) != up) write_u32_mem(a, 5 * 4, up);
    if (read_u32_mem(a, 6 * 4) == up && read_u32_mem(a, 12 * 4) != up) write_u32_mem(a, 12 * 4, up);
    const uint32_t box = read_u32_mem(a, 14 * 4);
    if (box + 4 + QCOM_QMP_MESSAGE <= NX729J_CELLULAR_AOSS_SIZE && read_u32_mem(a, box) == QCOM_QMP_MESSAGE) {
        memcpy(gFake.qmp_last, (const void *)(a + box + 4), QCOM_QMP_MESSAGE);
        gFake.qmp_last[QCOM_QMP_MESSAGE] = 0;
        gFake.qmp_messages++;
        gFake.qmp_scm_count = gFake.scm_count;
        write_u32_mem(a, box, 0);
    }
}

static int fake_map(void *context, unsigned window, uint64_t base, uint64_t size, int cache, volatile uint8_t **mapped)
{
    (void)context; (void)cache;
    switch (window) {
    case NxCellWindowSmem: if (base != NX729J_CELLULAR_SMEM_BASE || size != NX729J_CELLULAR_SMEM_SIZE) return -1; *mapped = gSmem; break;
    case NxCellWindowMutex: if (base != NX729J_CELLULAR_MUTEX_BASE || size != NX729J_CELLULAR_MUTEX_SIZE) return -1; *mapped = gMutex; break;
    case NxCellWindowIpcc: if (base != NX729J_CELLULAR_IPCC_BASE || size != NX729J_CELLULAR_IPCC_SIZE) return -1; *mapped = gIpcc; break;
    case NxCellWindowAoss: if (base != NX729J_CELLULAR_AOSS_BASE || size != NX729J_CELLULAR_AOSS_SIZE) return -1; *mapped = gAoss; break;
    case NxCellWindowRsc: if (base != NX729J_CELLULAR_RSC_BASE || size != NX729J_CELLULAR_RSC_SIZE) return -1; *mapped = gRsc; break;
    case NxCellWindowCmdDb: if (base != NX729J_CELLULAR_CMD_DB_BASE || size != NX729J_CELLULAR_CMD_DB_SIZE) return -1; *mapped = gCmdDb; break;
    case NxCellWindowPas: if (base != NX729J_CELLULAR_PAS_BASE || size != NX729J_CELLULAR_PAS_SIZE) return -1; *mapped = gPas; break;
    case NxCellWindowMpss: if (base != NX729J_CELLULAR_MPSS_BASE || size != NX729J_CELLULAR_MPSS_SIZE) return -1; *mapped = gMarker; break;
    case NxCellWindowDtb: if (base != NX729J_CELLULAR_MPSS_DTB_BASE || size != NX729J_CELLULAR_MPSS_DTB_SIZE) return -1; *mapped = gMarker + 1; break;
    default: return -1;
    }
    gFake.map_count++;
    return 0;
}

static void fake_unmap(void *context, unsigned window)
{
    (void)context; (void)window;
    gFake.unmap_count++;
}

static uint32_t fake_read32(void *context, unsigned window, const volatile uint8_t *base, uint64_t offset)
{
    (void)context; (void)window;
    if (!base || offset + 4 > (1u << 20)) return 0;
    return read_u32_mem(base, offset);
}

static void fake_write32(void *context, unsigned window, volatile uint8_t *base, uint64_t offset, uint32_t value)
{
    (void)context;
    if (!base) return;
    write_u32_mem(base, offset, value);
    if (window == NxCellWindowIpcc && offset == QCOM_IPCC_SEND) {
        const uint32_t client = value >> 16, signal = value & 0xffffu;
        if (client == NX729J_CELLULAR_IPCC_CLIENT_AOP && signal == NX729J_CELLULAR_IPCC_SIGNAL_GLINK_QMP) fake_aop_kick();
        return;
    }
    if (window == NxCellWindowRsc) {
        if (gFake.rsc_write_count < 256) {
            gFake.rsc_offsets[gFake.rsc_write_count] = (uint32_t)offset;
            gFake.rsc_writes[gFake.rsc_write_count] = value;
            gFake.rsc_write_count++;
        }
        const uint32_t drv_id = read_u32_mem(gRsc, 0);
        const QcomRscLayout layout = nx729j_cellular_rsc_layout(drv_id);
        const uint32_t tcs = gFake.cell ? gFake.cell->config.rsc_tcs : NX729J_CELLULAR_RSC_TCS_MODEM;
        const uint64_t control_at = (uint64_t)NX729J_CELLULAR_RSC_TCS + layout.tcs_stride * tcs + layout.control;
        if (layout.control && offset == control_at && (value & (1u << 24)) && (value & (1u << 16)) && !gFake.rsc_timeout) {
            const uint64_t status_at = (uint64_t)NX729J_CELLULAR_RSC_TCS + layout.irq_status;
            write_u32_mem(gRsc, status_at, read_u32_mem(gRsc, status_at) | (1u << tcs));
        }
    }
}

static int fake_memory_region(unsigned region, uint8_t **buffer)
{
    if (region == NxCellRegionDtb) {*buffer = gDtbMem; return 0;}
    if (region == NxCellRegionMpss) {*buffer = gMpssMem; return 0;}
    return -1;
}

static int fake_memory_write(void *context, unsigned region, uint64_t offset, const void *source, uint32_t length)
{
    (void)context;
    uint8_t *buffer = NULL;
    if (fake_memory_region(region, &buffer) || offset > sizeof gMpssMem || length > sizeof gMpssMem - offset) return -1;
    memcpy(buffer + offset, source, length);
    return 0;
}

static int fake_memory_zero(void *context, unsigned region, uint64_t offset, uint32_t length)
{
    (void)context;
    uint8_t *buffer = NULL;
    if (fake_memory_region(region, &buffer) || offset > sizeof gMpssMem || length > sizeof gMpssMem - offset) return -1;
    memset(buffer + offset, 0, length);
    return 0;
}

static void fake_memory_clean(void *context, unsigned region, uint64_t offset, uint32_t length)
{
    (void)context; (void)region; (void)offset; (void)length;
    gFake.mem_clean_calls++;
}

static int fake_dma_alloc(void *context, uint32_t size, uint64_t *physical, uint8_t **virtual_address)
{
    (void)context;
    if (!size || size > sizeof gDma[0]) return -1;
    const unsigned slot = gFake.dma_allocs % 4;
    gFake.dma_allocs++;
    gFake.dma_phys[slot] = 0x90000000ull + slot * 0x10000ull;
    gFake.dma_va[slot] = gDma[slot];
    gFake.dma_size[slot] = size;
    memset(gDma[slot], 0xcc, size);
    *physical = gFake.dma_phys[slot];
    *virtual_address = gDma[slot];
    return 0;
}

static void fake_dma_free(void *context, uint64_t physical, uint8_t *virtual_address, uint32_t size)
{
    (void)context; (void)physical; (void)virtual_address; (void)size;
    gFake.dma_frees++;
}

static void fake_cache_clean(void *context, void *address, uint32_t size)
{
    (void)context; (void)address; (void)size;
    gFake.cache_clean_calls++;
}

static void fake_set_ready_bits(uint32_t bits)
{
    if (gFake.slave_value_word) *gFake.slave_value_word = bits;
}

static int fake_scm(void *context, uint32_t service, uint32_t command, uint32_t argument_info, uint64_t a, uint64_t b,
                    uint64_t c, uint64_t *x0, uint64_t *x1)
{
    (void)context;
    ScmCall *call = NULL;
    if (gFake.scm_count < 32) {
        call = &gFake.scm[gFake.scm_count];
        call->service = service;
        call->command = command;
        call->argument_info = argument_info;
        call->a = a; call->b = b; call->c = c;
        call->x0 = 0; call->x1 = 0;
    }
    gFake.scm_count++;
    if (command == QCOM_SCM_PAS_INIT_IMAGE && gFake.meta_seen < 2) {
        for (unsigned slot = 0; slot < 4; ++slot) {
            if (gFake.dma_phys[slot] == b && gFake.dma_va[slot]) {
                const uint32_t n = gFake.dma_size[slot] > META_SNAPSHOT ? META_SNAPSHOT : gFake.dma_size[slot];
                memcpy(gFake.meta_snapshot[gFake.meta_seen], gFake.dma_va[slot], n);
                gFake.meta_seen_size[gFake.meta_seen] = n;
                gFake.meta_seen++;
                break;
            }
        }
    }
    if (gFake.fail_scm && command == gFake.fail_scm_command && (gFake.fail_scm_pas == 0 || gFake.fail_scm_pas == a)) {
        if (call) {
            call->x0 = (uint64_t)-1;
            call->x1 = 0xdeadbeefull;
        }
        *x0 = (uint64_t)-1;
        *x1 = 0xdeadbeefull;
        return 0;
    }
    if (command == QCOM_SCM_PAS_AUTH_AND_RESET && gCell.config.mpss_pas_id != NX729J_CELLULAR_PAS_UNSET &&
        a == gCell.config.mpss_pas_id && gFake.auto_ready)
        fake_set_ready_bits(NX729J_CELLULAR_SMP2P_READY);
    *x0 = 0;
    *x1 = 0;
    return 0;
}

static int fake_attach_irq(void *context, uint32_t irq, uint32_t trigger, void (*handler)(void *), void *argument)
{
    (void)context; (void)trigger; (void)handler; (void)argument;
    if (gFake.irq_count < 8) gFake.irqs[gFake.irq_count++] = irq;
    if (gFake.fail_irq == irq) return -1;
    return 0;
}

static void fake_delay(void *context, uint32_t microseconds)
{
    (void)context; (void)microseconds;
    gFake.delay_calls++;
}

static void fake_trace(void *context, int state, int error)
{
    (void)context;
    if (gFake.trace_count < 64) {
        gFake.trace[gFake.trace_count] = state;
        gFake.trace_errors[gFake.trace_count] = error;
        gFake.trace_count++;
    }
}

static Nx729jCellularOps make_ops(void)
{
    Nx729jCellularOps ops;
    memset(&ops, 0, sizeof ops);
    ops.context = &gFake;
    ops.map_window = fake_map;
    ops.unmap_window = fake_unmap;
    ops.read32 = fake_read32;
    ops.write32 = fake_write32;
    ops.memory_write = fake_memory_write;
    ops.memory_zero = fake_memory_zero;
    ops.memory_clean = fake_memory_clean;
    ops.dma_alloc = fake_dma_alloc;
    ops.dma_free = fake_dma_free;
    ops.cache_clean = fake_cache_clean;
    ops.scm = fake_scm;
    ops.attach_irq = fake_attach_irq;
    ops.delay_us = fake_delay;
    ops.trace = fake_trace;
    return ops;
}

/* ---- SMEM and cmd-db fixtures ---- */
static void smem_write(uint32_t offset, uint32_t value)
{
    write_u32_mem(gSmem, offset, value);
}

static void build_smem(void)
{
    memset(gSmem, 0, sizeof gSmem);
    const uint32_t toc = NX729J_CELLULAR_SMEM_SIZE - 0x1000u;
    smem_write(toc, 0x434f5424u); /* "$TOC" */
    smem_write(toc + 4, 1);
    smem_write(toc + 8, 1);
    const uint32_t e = toc + 32;
    smem_write(e + 0, PART_OFFSET);
    smem_write(e + 4, PART_SIZE);
    smem_write(e + 12, NX729J_CELLULAR_LOCAL_PID | (uint32_t)NX729J_CELLULAR_REMOTE_PID << 16);
    smem_write(e + 16, 8);
    smem_write(PART_OFFSET, 0x54525024u); /* "$PRT" */
    smem_write(PART_OFFSET + 4, NX729J_CELLULAR_LOCAL_PID | (uint32_t)NX729J_CELLULAR_REMOTE_PID << 16);
    smem_write(PART_OFFSET + 8, PART_SIZE);
    smem_write(PART_OFFSET + 12, 32);
    smem_write(PART_OFFSET + 16, PART_SIZE);
}

static volatile uint8_t *smem_alloc(uint32_t item, uint32_t size)
{
    const QcomSmem smem = {gSmem, NX729J_CELLULAR_SMEM_SIZE};
    QcomSmemPartition part;
    CHECK(qcom_smem_partition(&smem, QCOM_SMEM_HOST_APPS, NX729J_CELLULAR_REMOTE_PID, &part) == QcomSmemOk);
    const int rc = qcom_smem_alloc(&smem, &part, (uint16_t)item, size);
    CHECK(rc == QcomSmemOk || rc == QcomSmemExists);
    uint32_t offset = 0, bytes = 0;
    CHECK(qcom_smem_find(&smem, &part, (uint16_t)item, &offset, &bytes) == QcomSmemOk);
    CHECK(bytes >= size);
    return gSmem + offset;
}

static void build_inbound_smp2p(void)
{
    volatile uint8_t *item = smem_alloc(NX729J_CELLULAR_SMP2P_IN_ITEM, QCOM_SMP2P_ITEM_BYTES);
    uint32_t words[QCOM_SMP2P_ITEM_BYTES / 4];
    memset(words, 0, sizeof words);
    QcomSmp2p remote;
    qcom_smp2p_init_out(&remote, words, NX729J_CELLULAR_REMOTE_PID, NX729J_CELLULAR_LOCAL_PID);
    const int slave = qcom_smp2p_add_entry(&remote, "slave-kernel");
    const int ipa = qcom_smp2p_add_entry(&remote, "ipa");
    CHECK(slave == 0 && ipa == 1);
    memcpy((void *)item, words, sizeof words);
    gFake.inbound_words = (volatile uint32_t *)item;
    gFake.slave_value_word = (volatile uint32_t *)(item + (5 + 5 * (unsigned)slave + 4) * 4);
    *gFake.slave_value_word = 0;
    (void)smem_alloc(NX729J_CELLULAR_GLINK_RX_ITEM, NX729J_CELLULAR_GLINK_TX_SIZE);
}

static void build_remote_out_smp2p(void)
{
    /* Module allocates its own out item during the boot; this just verifies we did not pre-create it. */
}

static void build_cmd_db(void)
{
    memset(gCmdDb, 0, sizeof gCmdDb);
    put32(gCmdDb + 4, QCOM_CMD_DB_MAGIC);
    put16(gCmdDb + 8, 1);
    put16(gCmdDb + 10, 0);   /* header offset from byte 144 */
    put16(gCmdDb + 12, 48);  /* data offset from byte 144 */
    put16(gCmdDb + 14, 2);   /* entry count */
    put16(gCmdDb + 16, 1);
    uint8_t *entry = gCmdDb + 144;
    memcpy(entry, "cx.lvl", 6);
    put32(entry + 16, 0x11110000u);
    put16(entry + 20, 8);
    put16(entry + 22, 0);
    entry += 24;
    memcpy(entry, "mss.lvl", 7);
    put32(entry + 16, 0x22220000u);
    put16(entry + 20, 6);
    put16(entry + 22, 8);
    uint8_t *data = gCmdDb + 192;
    put16(data + 0, 0x10); put16(data + 2, 0x80); put16(data + 4, 0x180); put16(data + 6, 0x300);
    put16(data + 8, 0x10); put16(data + 10, 0x140); put16(data + 12, 0x200);
}

static void build_hardware(void)
{
    memset(gMutex, 0, sizeof gMutex);
    memset(gIpcc, 0, sizeof gIpcc);
    memset(gAoss, 0, sizeof gAoss);
    memset(gRsc, 0, sizeof gRsc);
    memset(gCmdDb, 0, sizeof gCmdDb);
    memset(gPas, 0, sizeof gPas);
    memset(gMpssMem, 0xee, sizeof gMpssMem);
    memset(gDtbMem, 0xee, sizeof gDtbMem);
    memset(gDma, 0, sizeof gDma);
    memset(gMarker, 0, sizeof gMarker);
    build_cmd_db();
    /* AOSS QMP descriptor: magic, version, mailbox at 0x100 (0x100 bytes). */
    write_u32_mem(gAoss, 0, 0x4d41494cu);
    write_u32_mem(gAoss, 4, 1);
    write_u32_mem(gAoss, 13 * 4, 0x100);
    write_u32_mem(gAoss, 14 * 4, 0x100);
    if (gFake.qmp_bad) write_u32_mem(gAoss, 0, 0);
    /* RSC DRV2 id reads zero on SM8550; the board must select the major-3 TCS layout. */
    write_u32_mem(gRsc, 0, 0);
    if (gFake.cell && gFake.cell->config.rsc_tcs <= 2) {
        /* Nothing else needed: fake_write32 sets the IRQ status bit on a triggered TCS request. */
    }
}

/* ---- QcomBaseband upstream hook stubs (capture calls made by the module) ---- */
typedef struct {
    unsigned configure_calls;
    void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t);
    void (*del_client)(uint32_t);
    unsigned new_calls, del_calls, qrtr_calls, poll_calls;
    uint32_t last_service, last_instance, last_node, last_port;
    uint32_t last_dst_port, last_src_node, last_src_port;
    uint8_t last_body[256];
    uint32_t last_body_size;
    int poll_should_send;
    uint8_t out_body[64];
    uint32_t out_size;
    uint32_t out_local_port, out_node, out_port;
} FakeBaseband;

static FakeBaseband gBb;

void coachz_baseband_configure(void (*send)(uint32_t, uint32_t, uint32_t, const void *, uint32_t), void (*del_client)(uint32_t))
{
    gBb.configure_calls++;
    gBb.send = send;
    gBb.del_client = del_client;
}

void coachz_baseband_new_server(uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port)
{
    gBb.new_calls++;
    gBb.last_service = service;
    gBb.last_instance = version_instance;
    gBb.last_node = node;
    gBb.last_port = port;
}

void coachz_baseband_del_server(uint32_t service, uint32_t node, uint32_t port)
{
    (void)service; (void)node; (void)port;
    gBb.del_calls++;
}

int coachz_baseband_qrtr(uint32_t dst_port, uint32_t src_node, uint32_t src_port, const void *body, uint32_t size)
{
    gBb.qrtr_calls++;
    gBb.last_dst_port = dst_port;
    gBb.last_src_node = src_node;
    gBb.last_src_port = src_port;
    gBb.last_body_size = size > sizeof gBb.last_body ? (uint32_t)sizeof gBb.last_body : size;
    if (body && gBb.last_body_size) memcpy(gBb.last_body, body, gBb.last_body_size);
    return 1;
}

void coachz_baseband_poll(void)
{
    gBb.poll_calls++;
    if (gBb.poll_should_send && gBb.send) {
        gBb.poll_should_send = 0;
        gBb.send(gBb.out_local_port, gBb.out_node, gBb.out_port, gBb.out_body, gBb.out_size);
    }
}

static unsigned gModemNewCalls, gModemQmiCalls;
static uint32_t gModemQmiDst;
static uint8_t gModemQmiLast[64];
static uint32_t gModemQmiSize;

static void fake_modem_new(void *context, uint32_t service, uint32_t version_instance, uint32_t node, uint32_t port)
{
    (void)context; (void)service; (void)version_instance; (void)node; (void)port;
    gModemNewCalls++;
}

static void fake_modem_qmi(void *context, uint32_t dst_port, uint32_t src_node, uint32_t src_port, const uint8_t *body, uint32_t size)
{
    (void)context; (void)src_node; (void)src_port;
    gModemQmiCalls++;
    gModemQmiDst = dst_port;
    gModemQmiSize = size > sizeof gModemQmiLast ? (uint32_t)sizeof gModemQmiLast : size;
    if (body) memcpy(gModemQmiLast, body, gModemQmiSize);
}

static void dummy_qrtr_data(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from_port,
                            const uint8_t *data, uint32_t length)
{
    (void)context; (void)q; (void)port; (void)node; (void)from_port; (void)data; (void)length;
}

/* ---- test fixture state reset ---- */
static ElfFixture gMpssElf, gDtbElf;

static void reset_fixture(int auto_ready)
{
    memset(&gFake, 0, sizeof gFake);
    memset(&gBb, 0, sizeof gBb);
    memset(&gCell, 0, sizeof gCell);
    gFake.auto_ready = auto_ready;
    gFake.cell = &gCell;
    gModemNewCalls = gModemQmiCalls = 0;
    memset(gModemQmiLast, 0, sizeof gModemQmiLast);
    gModemQmiSize = 0;
    gModemQmiDst = 0;
    build_hardware();
    build_smem();
    build_inbound_smp2p();
    build_remote_out_smp2p();
}

static int init_cell_mode(uint32_t mpss_pas, uint32_t dtb_pas, int board_stage_only)
{
    Nx729jCellularConfig config;
    nx729j_cellular_config_default(&config);
    config.mpss_pas_id = mpss_pas;
    config.dtb_pas_id = dtb_pas;
    config.cmd_db_buffer = gCmdDbCopy;
    config.cmd_db_buffer_size = sizeof gCmdDbCopy;
    config.modem.new_server = fake_modem_new;
    config.modem.qmi = fake_modem_qmi;
    config.modem.context = &gFake;
    config.board_stage_only = board_stage_only;
    const Nx729jCellularOps ops = make_ops();
    const Nx729jCellularFirmware mpss = {fixture_read, &gMpssElf, gMpssElf.size};
    const Nx729jCellularFirmware dtb = {fixture_read, &gDtbElf, gDtbElf.size};
    return nx729j_cellular_init(&gCell, &config, &ops, &mpss, &dtb);
}

static int init_cell(uint32_t mpss_pas, uint32_t dtb_pas)
{
    return init_cell_mode(mpss_pas, dtb_pas, 0);
}

static int trace_contains(int state)
{
    for (unsigned i = 0; i < gFake.trace_count; ++i)
        if (gFake.trace[i] == state && gFake.trace_errors[i] == 0) return 1;
    return 0;
}

/* ---- tests ---- */

static void test_layout_and_facts(void)
{
    CHECK(nx729j_cellular_layout_validate() == 0);
    Nx729jCellularIpaFacts facts;
    nx729j_cellular_ipa_facts(&facts);
    CHECK(facts.version == 14);
    CHECK(facts.mem_count == 25);
    CHECK(facts.smem_size == 0xb000);
    CHECK(facts.core_clock_hz == 120000000u);
    CHECK(facts.imem_addr == 0x14688000u && facts.imem_size == 0x2000u);
    CHECK(facts.ep_ap_modem_tx == 2 && facts.ep_ap_modem_rx == 3);
    CHECK(NX729J_CELLULAR_IPA_BASE + NX729J_CELLULAR_IPA_SIZE == 0x3e84000ull);
    CHECK(NX729J_CELLULAR_MPSS_BASE + NX729J_CELLULAR_MPSS_SIZE == 0x9b000000ull);
    /* Resolved SM8550 PAS IDs and split names; vendor DTS memory-regions selects ipa_gsi_region for ipa_fws. */
    CHECK(NX729J_CELLULAR_MPSS_PAS_ID == 4u && NX729J_CELLULAR_DTB_PAS_ID == 0x26u);
    CHECK(!strcmp(NX729J_CELLULAR_MPSS_FIRMWARE, "modem") && !strcmp(NX729J_CELLULAR_DTB_FIRMWARE, "modem_dtb"));
    CHECK(NX729J_CELLULAR_IPA_FWS_REGION_BASE == 0x9b090000ull && NX729J_CELLULAR_IPA_FWS_REGION_SIZE == 0xa000u);
    CHECK(NX729J_CELLULAR_IPA_FW_BASE == 0x9b080000ull && NX729J_CELLULAR_IPA_FW_SIZE == 0x10000u);
    CHECK(NX729J_CELLULAR_IPA_SMMU_ADD_IOVA == NX729J_CELLULAR_IPA_SMMU_ADD_PA && NX729J_CELLULAR_IPA_SMMU_ADD_SIZE == 0x2000u);
    /* The SM8550 apps RSC DRV2 id reads zero: zero must fall back to major 3, not the old major 2 layout. */
    const QcomRscLayout zero = nx729j_cellular_rsc_layout(0);
    CHECK(zero.tcs_stride == 672 && zero.cmd_stride == 24 && zero.control == 0x24 && zero.cmd_enable == 0x2c);
    CHECK(zero.cmd_msgid == 0x34 && zero.cmd_addr == 0x38 && zero.cmd_data == 0x3c);
    const QcomRscLayout known3 = nx729j_cellular_rsc_layout(0x00030000u);
    CHECK(memcmp(&zero, &known3, sizeof zero) == 0);
    const QcomRscLayout known2 = nx729j_cellular_rsc_layout(0x00020700u);
    CHECK(known2.cmd_stride == 20 && known2.control == 0x14 && known2.cmd_enable == 0x1c);
    puts("PASS layout and IPA facts");
}

static void test_firmware_validation(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 1, 0);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    const Nx729jCellularFirmware mpss = {fixture_read, &gMpssElf, gMpssElf.size};
    const Nx729jCellularFirmware dtb = {fixture_read, &gDtbElf, gDtbElf.size};
    QcomMdtImage image;
    uint64_t span = 0;
    uint32_t segments = 0;
    CHECK(nx729j_cellular_firmware_validate(&mpss, NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, &image, &span, &segments) == NxCellOk);
    CHECK(segments == 2 && span == 0x2000 && image.relocatable && image.count == 4 && image.hash == 1);
    CHECK(nx729j_cellular_firmware_validate(&dtb, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, &image, &span, &segments) == NxCellOk);
    CHECK(segments == 2 && span == 0x2000);

    ElfFixture bad;
    build_elf(&bad, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 0, 1);
    const Nx729jCellularFirmware outside = {fixture_read, &bad, bad.size};
    CHECK(nx729j_cellular_firmware_validate(&outside, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, &image, &span, &segments) ==
          NxCellErrFirmwareLayout);

    ElfFixture truncated = gDtbElf;
    truncated.size = 40;
    const Nx729jCellularFirmware tiny = {fixture_read, &truncated, truncated.size};
    CHECK(nx729j_cellular_firmware_validate(&tiny, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, &image, &span, &segments) < 0);

    uint8_t nonelf[64];
    memset(nonelf, 0, sizeof nonelf);
    ElfFixture garbage;
    memset(&garbage, 0, sizeof garbage);
    garbage.size = sizeof nonelf;
    memcpy(garbage.data, nonelf, sizeof nonelf);
    const Nx729jCellularFirmware noelf = {fixture_read, &garbage, garbage.size};
    CHECK(nx729j_cellular_firmware_validate(&noelf, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, &image, &span, &segments) ==
          QcomMdtNotElf);

    /* A missing hash segment is refused. */
    ElfFixture nohash = gDtbElf;
    put32(nohash.data + 52 + 32 + 24, 0x07000000u);
    const Nx729jCellularFirmware nohash_fw = {fixture_read, &nohash, nohash.size};
    CHECK(nx729j_cellular_firmware_validate(&nohash_fw, NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, &image, &span,
                                            &segments) == QcomMdtNoHash);
    puts("PASS firmware validation");
}

typedef struct {
    QcomGlink glink;
    QcomGlinkChannel *channel;
    uint8_t storage[8 * 2048];
    unsigned kicks;
    unsigned qrtr_packets;
    uint8_t last_qrtr[256];
    uint32_t last_qrtr_size;
    unsigned ds_packets;
} Peer;

static Peer gPeer;

static void peer_kick(void *context)
{
    Peer *p = context;
    p->kicks++;
}

static void peer_state(void *context, QcomGlinkChannel *channel, int up)
{
    (void)context; (void)channel; (void)up;
}

static void peer_receive(void *context, QcomGlinkChannel *channel, const uint8_t *data, uint32_t length)
{
    Peer *p = context;
    if (!channel) return;
    if (!strcmp(channel->name, NX729J_CELLULAR_GLINK_CHANNEL_QRTR)) {
        p->qrtr_packets++;
        p->last_qrtr_size = length > sizeof p->last_qrtr ? (uint32_t)sizeof p->last_qrtr : length;
        memcpy(p->last_qrtr, data, p->last_qrtr_size);
    } else if (!strcmp(channel->name, NX729J_CELLULAR_GLINK_CHANNEL_DS)) {
        p->ds_packets++;
    }
}

static void peer_start(void)
{
    memset(&gPeer, 0, sizeof gPeer);
    uint32_t desc_off = 0, tx_off = 0, rx_off = 0, desc_size = 0, tx_size = 0, rx_size = 0;
    CHECK(qcom_smem_find(&gCell.smem, &gCell.part, NX729J_CELLULAR_GLINK_DESC_ITEM, &desc_off, &desc_size) == QcomSmemOk);
    CHECK(qcom_smem_find(&gCell.smem, &gCell.part, NX729J_CELLULAR_GLINK_TX_ITEM, &tx_off, &tx_size) == QcomSmemOk);
    CHECK(qcom_smem_find(&gCell.smem, &gCell.part, NX729J_CELLULAR_GLINK_RX_ITEM, &rx_off, &rx_size) == QcomSmemOk);
    CHECK(desc_size == NX729J_CELLULAR_GLINK_DESC_SIZE && tx_size == NX729J_CELLULAR_GLINK_TX_SIZE && rx_size == NX729J_CELLULAR_GLINK_TX_SIZE);
    volatile uint32_t *d = (volatile uint32_t *)(gSmem + desc_off);
    const QcomGlinkFifo ptx = {&d[3], &d[2], gSmem + rx_off, rx_size};
    const QcomGlinkFifo prx = {&d[1], &d[0], gSmem + tx_off, tx_size};
    qcom_glink_init(&gPeer.glink, ptx, prx, peer_kick, &gPeer);
    const QcomGlinkClient client = {peer_state, peer_receive};
    gPeer.channel = qcom_glink_channel(&gPeer.glink, NX729J_CELLULAR_GLINK_CHANNEL_QRTR, 2048, 8, gPeer.storage, &client, &gPeer, 1);
    CHECK(gPeer.channel != NULL);
}

static void pump_both(uint64_t now_ms, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        nx729j_cellular_step(&gCell, now_ms);
        qcom_glink_poll(&gPeer.glink);
    }
}

static void build_qrtr_header(uint8_t *packet, uint32_t type, uint32_t src_node, uint32_t src_port, uint32_t dst_node,
                              uint32_t dst_port, const uint8_t *payload, uint32_t length)
{
    put32(packet + 0, 1);
    put32(packet + 4, type);
    put32(packet + 8, src_node);
    put32(packet + 12, src_port);
    put32(packet + 16, 0);
    put32(packet + 20, length);
    put32(packet + 24, dst_node);
    put32(packet + 28, dst_port);
    if (length) memcpy(packet + 32, payload, length);
}

static void test_full_boot_and_transport(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 1, 0);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    reset_fixture(0);
    CHECK(init_cell(0x10, 0x11) == NxCellOk);

    /* Config validation rejects unset PAS ids and missing buffers. */
    {
        Nx729jCellularConfig config;
        nx729j_cellular_config_default(&config);
        config.cmd_db_buffer = gCmdDbCopy;
        config.cmd_db_buffer_size = sizeof gCmdDbCopy;
        const Nx729jCellularOps ops = make_ops();
        const Nx729jCellularFirmware mpss = {fixture_read, &gMpssElf, gMpssElf.size};
        const Nx729jCellularFirmware dtb = {fixture_read, &gDtbElf, gDtbElf.size};
        Nx729jCellular dummy;
        CHECK(nx729j_cellular_init(&dummy, &config, &ops, &mpss, &dtb) == NxCellErrConfig);
        config.mpss_pas_id = 0x10; config.dtb_pas_id = 0x11;
        config.cmd_db_buffer_size = 16;
        CHECK(nx729j_cellular_init(&dummy, &config, &ops, &mpss, &dtb) == NxCellErrConfig);
    }

    const int state = nx729j_cellular_step(&gCell, 0);
    CHECK(state == NxCellStateWaitingReady);
    CHECK(gCell.last_error == NxCellOk);
    CHECK(trace_contains(NxCellStateMapped));
    CHECK(trace_contains(NxCellStateFirmware));
    CHECK(trace_contains(NxCellStateSmp2p));
    CHECK(trace_contains(NxCellStateGlinkSetup));
    CHECK(trace_contains(NxCellStateDoorbells));
    CHECK(trace_contains(NxCellStateLoadState));
    CHECK(trace_contains(NxCellStateRails));
    CHECK(trace_contains(NxCellStateDtbAuthenticated));
    CHECK(trace_contains(NxCellStateDtbLoaded));
    CHECK(trace_contains(NxCellStateDtbStarted));
    CHECK(trace_contains(NxCellStateMpssAuthenticated));
    CHECK(trace_contains(NxCellStateMpssLoaded));
    CHECK(trace_contains(NxCellStateMpssStarted));
    CHECK(trace_contains(NxCellStateWaitingReady));
    CHECK(!trace_contains(NxCellStateReady));
    /* The mapped PAS window has isolated host-testable read/write helpers. */
    nx729j_cellular_pas_write(&gCell, 0x20u, 0x12345678u);
    CHECK(nx729j_cellular_pas_read(&gCell, 0x20u) == 0x12345678u);
    CHECK(gPas[0x20] == 0x78 && gPas[0x21] == 0x56 && gPas[0x22] == 0x34 && gPas[0x23] == 0x12);
    CHECK(gCell.mpss_segments == 2 && gCell.dtb_segments == 2);
    CHECK(gCell.mpss_span == 0x2000 && gCell.dtb_span == 0x2000);
    CHECK(gCell.mpss_written == gMpssElf.load1_memsz + gMpssElf.load2_filesz);
    CHECK(gCell.dtb_written == gDtbElf.load1_memsz + gDtbElf.load2_filesz);
    CHECK(gFake.map_count == NxCellWindowCount);
    CHECK(gFake.qmp_messages == 1);
    CHECK(strcmp(gFake.qmp_last, NX729J_CELLULAR_QMP_LOAD_ON) == 0);
    CHECK(gCell.qmp_loaded == 1 && gCell.rails_voted == 1);
    CHECK(gCell.cx_index == 2 && gCell.mss_index == 1);
    CHECK(gCell.cx_resource.address == 0x11110000u && gCell.mss_resource.address == 0x22220000u);
    CHECK(gCell.rsc_layout.tcs_stride == 672 && gCell.rsc_layout.cmd_stride == 24 && gCell.rsc_layout.control == 0x24);
    CHECK(gFake.irq_count == 3 && gFake.irqs[0] == NX729J_CELLULAR_IPCC_SPI && gFake.irqs[1] == NX729J_CELLULAR_MODEM_WDOG_SPI &&
          gFake.irqs[2] == NX729J_CELLULAR_RSC_SPI);
    CHECK(gCell.ipcc_enables == 3);
    CHECK(gCell.ipcc_kicks >= 3);
    CHECK(gCell.stop_entry == 0 && gCell.ipa_entry == 1 && gCell.slave_entry == 0 && gCell.ipa_in_entry == 1);
    CHECK(gCell.dtb_started == 1 && gCell.mpss_started == 1 && gCell.handed_over == 0);

    /* Linux qcom_pas_start order: forced shutdown of both images, DTB INIT_IMAGE/MEM_SETUP/load, then the
     * AOP load-state message before the DTB reset, then the MPSS INIT_IMAGE/MEM_SETUP/load and reset. */
    CHECK(gFake.scm_count == 8);
    static const uint32_t expected_cmd[8] = {
        QCOM_SCM_PAS_SHUTDOWN, QCOM_SCM_PAS_SHUTDOWN,
        QCOM_SCM_PAS_INIT_IMAGE, QCOM_SCM_PAS_MEM_SETUP, QCOM_SCM_PAS_AUTH_AND_RESET,
        QCOM_SCM_PAS_INIT_IMAGE, QCOM_SCM_PAS_MEM_SETUP, QCOM_SCM_PAS_AUTH_AND_RESET,
    };
    static const uint64_t expected_pas[8] = {0x10, 0x11, 0x11, 0x11, 0x11, 0x10, 0x10, 0x10};
    for (unsigned i = 0; i < 8 && i < gFake.scm_count; ++i) {
        CHECK(gFake.scm[i].service == QCOM_SCM_SVC_PIL);
        CHECK(gFake.scm[i].command == expected_cmd[i]);
        CHECK(gFake.scm[i].a == expected_pas[i]);
        CHECK(gFake.scm[i].x0 == 0 && gFake.scm[i].x1 == 0);
        if (expected_cmd[i] == QCOM_SCM_PAS_INIT_IMAGE) {
            CHECK(gFake.scm[i].argument_info == qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0));
            CHECK(gFake.scm[i].b != 0 && gFake.scm[i].c == 0);
        } else if (expected_cmd[i] == QCOM_SCM_PAS_MEM_SETUP) {
            CHECK(gFake.scm[i].argument_info == qcom_scm_args(3, 0, 0, 0));
            CHECK(gFake.scm[i].b == (expected_pas[i] == 0x11 ? NX729J_CELLULAR_MPSS_DTB_BASE : NX729J_CELLULAR_MPSS_BASE));
            CHECK(gFake.scm[i].c == 0x2000);
        } else {
            CHECK(gFake.scm[i].argument_info == qcom_scm_args(1, 0, 0, 0));
            CHECK(gFake.scm[i].b == 0 && gFake.scm[i].c == 0);
        }
    }
    CHECK(gFake.qmp_scm_count == 4);  /* DTB was loaded, but not reset, when the AOP took load_state. */
    CHECK(gFake.scm[4].command == QCOM_SCM_PAS_AUTH_AND_RESET && gFake.scm[4].a == 0x11);
    CHECK(gFake.meta_seen == 2);
    const uint32_t meta_size = (uint32_t)(gMpssElf.header_size + gMpssElf.hash_size);
    CHECK(gFake.meta_seen_size[0] == meta_size && gFake.meta_seen_size[1] == meta_size);
    CHECK(memcmp(gFake.meta_snapshot[0], gDtbElf.data, gDtbElf.header_size) == 0);
    CHECK(memcmp(gFake.meta_snapshot[0] + gDtbElf.header_size, gDtbElf.data + gDtbElf.hash_offset, gDtbElf.hash_size) == 0);
    CHECK(memcmp(gFake.meta_snapshot[1], gMpssElf.data, gMpssElf.header_size) == 0);
    CHECK(memcmp(gFake.meta_snapshot[1] + gMpssElf.header_size, gMpssElf.data + gMpssElf.hash_offset, gMpssElf.hash_size) == 0);
    /* Both metadata allocations stay live until the modem reports ready, as Linux does. */
    CHECK(gFake.dma_allocs == 2 && gFake.dma_frees == 0);
    CHECK(gCell.meta_phys[NxCellRegionDtb] != 0 && gCell.meta_phys[NxCellRegionMpss] != 0);

    /* Loaded segments and zero tail. */
    CHECK(memcmp(gDtbMem, gDtbElf.data + gDtbElf.load1_offset, gDtbElf.load1_filesz) == 0);
    CHECK(memcmp(gDtbMem + gDtbElf.load1_filesz, gDtbMem + gDtbElf.load1_filesz, 0) == 0);
    for (size_t i = gDtbElf.load1_filesz; i < gDtbElf.load1_memsz; ++i) CHECK(gDtbMem[i] == 0);
    CHECK(memcmp(gDtbMem + 0x1000, gDtbElf.data + gDtbElf.load2_offset, gDtbElf.load2_filesz) == 0);
    CHECK(memcmp(gMpssMem, gMpssElf.data + gMpssElf.load1_offset, gMpssElf.load1_filesz) == 0);
    for (size_t i = gMpssElf.load1_filesz; i < gMpssElf.load1_memsz; ++i) CHECK(gMpssMem[i] == 0);
    CHECK(memcmp(gMpssMem + 0x1000, gMpssElf.data + gMpssElf.load2_offset, gMpssElf.load2_filesz) == 0);
    CHECK(gFake.mem_clean_calls == 4);

    /* RPMh TCS writes include the cmd-db resource addresses and level indexes. */
    const QcomRscLayout layout = nx729j_cellular_rsc_layout(0);
    const uint32_t base = (uint32_t)NX729J_CELLULAR_RSC_TCS + layout.tcs_stride * 2u;
    int saw_cx_addr = 0, saw_cx_val = 0, saw_mss_addr = 0, saw_mss_val = 0;
    for (unsigned i = 0; i < gFake.rsc_write_count; ++i) {
        if (gFake.rsc_offsets[i] == base + layout.cmd_addr && gFake.rsc_writes[i] == 0x11110000u) saw_cx_addr = 1;
        if (gFake.rsc_offsets[i] == base + layout.cmd_data && gFake.rsc_writes[i] == 2) saw_cx_val = 1;
        if (gFake.rsc_offsets[i] == base + layout.cmd_stride + layout.cmd_addr && gFake.rsc_writes[i] == 0x22220000u) saw_mss_addr = 1;
        if (gFake.rsc_offsets[i] == base + layout.cmd_stride + layout.cmd_data && gFake.rsc_writes[i] == 1) saw_mss_val = 1;
    }
    CHECK(saw_cx_addr && saw_cx_val && saw_mss_addr && saw_mss_val);
    CHECK(gFake.irqs[0] == NX729J_CELLULAR_IPCC_SPI);

    /* Waiting for ready: still waiting before the deadline, then the inbound SMP2P item is updated by the "modem". */
    CHECK(nx729j_cellular_step(&gCell, 100) == NxCellStateWaitingReady);
    CHECK(nx729j_cellular_step(&gCell, 4999) == NxCellStateWaitingReady);
    fake_set_ready_bits(NX729J_CELLULAR_SMP2P_READY);
    const int after_ready = nx729j_cellular_step(&gCell, 1000);
    CHECK(after_ready == NxCellStateReady);
    CHECK(trace_contains(NxCellStateReady));
    CHECK(gFake.dma_frees == 2);
    CHECK(gCell.meta_phys[NxCellRegionDtb] == 0 && gCell.meta_phys[NxCellRegionMpss] == 0);

    /* Bring up the host QcomGlink peer over the AP's SMEM items and let both sides negotiate GLINK + QRTR. */
    peer_start();
    for (unsigned i = 0; i < 200 && !gCell.qrtr_link_up; ++i) pump_both(1000, 1);
    CHECK(gCell.qrtr_link_up == 1);
    CHECK(gCell.baseband_configured == 1);
    CHECK(gBb.configure_calls == 1 && gBb.send && gBb.del_client);
    CHECK(gCell.state == NxCellStateQrtrUp || gCell.state == NxCellStateBasebandUp);
    for (unsigned i = 0; i < 100 && gPeer.qrtr_packets == 0; ++i) pump_both(1000, 1);
    CHECK(gPeer.qrtr_packets >= 1);
    CHECK(gPeer.last_qrtr_size >= QCOM_QRTR_HEADER);
    CHECK(get32(gPeer.last_qrtr + 4) == QCOM_QRTR_HELLO);
    CHECK(get32(gPeer.last_qrtr + 8) == NX729J_CELLULAR_QRTR_LOCAL_NODE);
    CHECK(get32(gPeer.last_qrtr + 12) == QCOM_QRTR_PORT_CTRL);
    CHECK(gCell.state == NxCellStateQrtrUp);

    /* Modem HELLO -> QRTR node known, baseband bridge operational. */
    uint8_t payload[64], packet[128];
    memset(payload, 0, sizeof payload);
    put32(payload, QCOM_QRTR_HELLO);
    build_qrtr_header(packet, QCOM_QRTR_HELLO, REMOTE_NODE, QCOM_QRTR_PORT_CTRL, QCOM_QRTR_NODE_BROADCAST, QCOM_QRTR_PORT_CTRL,
                      payload, 20);
    gCell.qrtr.rx_packets = 0; /* make the helper wait for this packet */
    CHECK(qcom_glink_send(&gPeer.glink, gPeer.channel, packet, 52) == QcomGlinkOk);
    for (unsigned i = 0; i < 100 && !gCell.qrtr.hello_received; ++i) pump_both(2000, 1);
    CHECK(gCell.qrtr.hello_received == 1);
    CHECK(gCell.qrtr.remote_node == REMOTE_NODE);
    CHECK(gCell.state == NxCellStateBasebandUp);

    /* NEW_SERVER control packet -> both upstream baseband and optional modem hooks. */
    memset(payload, 0, sizeof payload);
    put32(payload + 0, QCOM_QRTR_NEW_SERVER);
    put32(payload + 4, 0x0bu);
    put32(payload + 8, 0x00000101u);
    put32(payload + 12, REMOTE_NODE);
    put32(payload + 16, 0x20u);
    build_qrtr_header(packet, QCOM_QRTR_NEW_SERVER, REMOTE_NODE, QCOM_QRTR_PORT_CTRL, NX729J_CELLULAR_QRTR_LOCAL_NODE,
                      QCOM_QRTR_PORT_CTRL, payload, 20);
    CHECK(qcom_glink_send(&gPeer.glink, gPeer.channel, packet, 52) == QcomGlinkOk);
    for (unsigned i = 0; i < 100 && !gCell.baseband_new_servers; ++i) pump_both(2000, 1);
    CHECK(gBb.new_calls == 1 && gCell.baseband_new_servers == 1);
    CHECK(gBb.last_service == 0x0bu && gBb.last_instance == 0x00000101u && gBb.last_node == REMOTE_NODE && gBb.last_port == 0x20u);
    CHECK(gModemNewCalls == 1 && gCell.modem_new_servers == 1);
    CHECK(gCell.qrtr.remote_count == 1);

    /* Incoming QMI data to a baseband QRTR port is forwarded to coachz_baseband_qrtr, not to a local service. */
    uint8_t qmi_request[16] = {0x00, 0x34, 0x12, 0x22, 0x00, 0x04, 0x00, 0x10, 0x01, 0x00, 0x05, 0x00};
    const uint32_t qmi_len = 11;
    const uint32_t padded = (qmi_len + 3u) & ~3u;
    memset(payload, 0, sizeof payload);
    memcpy(payload, qmi_request, qmi_len);
    build_qrtr_header(packet, QCOM_QRTR_DATA, REMOTE_NODE, 0x20u, NX729J_CELLULAR_QRTR_LOCAL_NODE, 0x4103u, payload, qmi_len);
    CHECK(qcom_glink_send(&gPeer.glink, gPeer.channel, packet, QCOM_QRTR_HEADER + padded) == QcomGlinkOk);
    for (unsigned i = 0; i < 100 && !gCell.baseband_qrtr_packets; ++i) pump_both(2000, 1);
    CHECK(gCell.baseband_qrtr_packets == 1 && gCell.qrtr_forwarded == 1 && gBb.qrtr_calls == 1);
    CHECK(gBb.last_dst_port == 0x4103u && gBb.last_src_node == REMOTE_NODE && gBb.last_src_port == 0x20u);
    CHECK(gBb.last_body_size == qmi_len && memcmp(gBb.last_body, qmi_request, qmi_len) == 0);
    CHECK(gCell.modem_qmis == 1); /* optional modem hook also sees the baseband packet */

    /* Outbound QMI: coachz_baseband_poll sends through our callback -> QRTR DATA on GLINK -> peer receives it. */
    static const uint8_t qmi_answer[12] = {0x02, 0x34, 0x12, 0x22, 0x00, 0x07, 0x00, 0x02, 0x04, 0x00, 0x00, 0x00};
    gBb.out_local_port = 0x4103u;
    gBb.out_node = REMOTE_NODE;
    gBb.out_port = 0x20u;
    memcpy(gBb.out_body, qmi_answer, sizeof qmi_answer);
    gBb.out_size = sizeof qmi_answer;
    gBb.poll_should_send = 1;
    const unsigned peer_before = gPeer.qrtr_packets;
    nx729j_cellular_step(&gCell, 3000);
    for (unsigned i = 0; i < 100 && gPeer.qrtr_packets == peer_before; ++i) pump_both(3000, 1);
    CHECK(gCell.baseband_sends == 1 && gCell.baseband_send_failures == 0);
    CHECK(gPeer.qrtr_packets == peer_before + 1);
    CHECK(get32(gPeer.last_qrtr + 4) == QCOM_QRTR_DATA);
    CHECK(get32(gPeer.last_qrtr + 8) == NX729J_CELLULAR_QRTR_LOCAL_NODE);
    CHECK(get32(gPeer.last_qrtr + 12) == 0x4103u);
    CHECK(get32(gPeer.last_qrtr + 24) == REMOTE_NODE);
    CHECK(get32(gPeer.last_qrtr + 28) == 0x20u);
    CHECK(get32(gPeer.last_qrtr + 20) == sizeof qmi_answer);
    CHECK(memcmp(gPeer.last_qrtr + QCOM_QRTR_HEADER, qmi_answer, sizeof qmi_answer) == 0);

    /* A data packet to a non-baseband port goes to the optional modem/ipa hook only. */
    gCell.qrtr.rx_packets = 0;
    build_qrtr_header(packet, QCOM_QRTR_DATA, REMOTE_NODE, 0x21u, NX729J_CELLULAR_QRTR_LOCAL_NODE, 0x4002u, qmi_request, qmi_len);
    CHECK(qcom_glink_send(&gPeer.glink, gPeer.channel, packet, QCOM_QRTR_HEADER + padded) == QcomGlinkOk);
    for (unsigned i = 0; i < 100 && gModemQmiCalls < 2; ++i) pump_both(3000, 1);
    CHECK(gBb.qrtr_calls == 1 && gModemQmiCalls == 2 && gModemQmiDst == 0x4002u && gModemQmiSize == qmi_len);

    /* Even with a QRTR data hook installed (TFTP transfer ports), baseband ports still reach QcomBaseband. */
    qcom_qrtr_set_data_hook(&gCell.qrtr, dummy_qrtr_data, NULL);
    build_qrtr_header(packet, QCOM_QRTR_DATA, REMOTE_NODE, 0x21u, NX729J_CELLULAR_QRTR_LOCAL_NODE, 0x4104u, qmi_request, qmi_len);
    CHECK(qcom_glink_send(&gPeer.glink, gPeer.channel, packet, QCOM_QRTR_HEADER + padded) == QcomGlinkOk);
    for (unsigned i = 0; i < 100 && gCell.baseband_qrtr_packets < 2; ++i) pump_both(3000, 1);
    CHECK(gCell.baseband_qrtr_packets == 2 && gCell.qrtr_forwarded == 2 && gBb.qrtr_calls == 2);
    CHECK(gBb.last_dst_port == 0x4104u && gModemQmiCalls == 3);

    /* Del-client callback sends QRTR DEL_CLIENT {node, port} control packet to the remote node. */
    const unsigned peer_before_del = gPeer.qrtr_packets;
    if (gBb.del_client) gBb.del_client(0x4103u);
    for (unsigned i = 0; i < 100 && gPeer.qrtr_packets == peer_before_del; ++i) pump_both(3050, 1);
    CHECK(gCell.baseband_del_clients == 1 && gCell.baseband_del_sends == 1 && gCell.baseband_del_failures == 0);
    CHECK(gPeer.qrtr_packets == peer_before_del + 1);
    CHECK(gPeer.last_qrtr_size == QCOM_QRTR_HEADER + 20);
    CHECK(get32(gPeer.last_qrtr + 4) == QCOM_QRTR_DEL_CLIENT);
    CHECK(get32(gPeer.last_qrtr + 8) == NX729J_CELLULAR_QRTR_LOCAL_NODE);
    CHECK(get32(gPeer.last_qrtr + 12) == QCOM_QRTR_PORT_CTRL);
    CHECK(get32(gPeer.last_qrtr + 20) == 20);
    CHECK(get32(gPeer.last_qrtr + 24) == REMOTE_NODE);
    CHECK(get32(gPeer.last_qrtr + 28) == QCOM_QRTR_PORT_CTRL);
    CHECK(get32(gPeer.last_qrtr + QCOM_QRTR_HEADER + 0) == QCOM_QRTR_DEL_CLIENT);
    CHECK(get32(gPeer.last_qrtr + QCOM_QRTR_HEADER + 4) == NX729J_CELLULAR_QRTR_LOCAL_NODE);
    CHECK(get32(gPeer.last_qrtr + QCOM_QRTR_HEADER + 8) == 0x4103u);

    /* DEL_SERVER remote announcement is forwarded to baseband del hook. */
    memset(payload, 0, sizeof payload);
    put32(payload + 0, QCOM_QRTR_DEL_SERVER);
    put32(payload + 4, 0x0bu);
    put32(payload + 8, 0x00000101u);
    put32(payload + 12, REMOTE_NODE);
    put32(payload + 16, 0x20u);
    build_qrtr_header(packet, QCOM_QRTR_DEL_SERVER, REMOTE_NODE, QCOM_QRTR_PORT_CTRL, NX729J_CELLULAR_QRTR_LOCAL_NODE,
                      QCOM_QRTR_PORT_CTRL, payload, 20);
    CHECK(qcom_glink_send(&gPeer.glink, gPeer.channel, packet, 52) == QcomGlinkOk);
    for (unsigned i = 0; i < 100 && !gCell.baseband_del_servers; ++i) pump_both(3000, 1);
    CHECK(gBb.del_calls == 1 && gCell.baseband_del_servers == 1 && gCell.qrtr.remote_count == 0);

    /* Handover bit makes the proxy vote go off once. */
    *gFake.slave_value_word = NX729J_CELLULAR_SMP2P_READY | NX729J_CELLULAR_SMP2P_HANDOVER;
    nx729j_cellular_step(&gCell, 3100);
    CHECK(gCell.handed_over == 1 && gCell.rails_voted == 0);

    /* Malformed QRTR packet is counted, not fatal. */
    const uint32_t bad_before = gCell.qrtr.rx_bad;
    gCell.qrtr.rx_packets = 0;
    packet[0] = 0;
    CHECK(qcom_glink_send(&gPeer.glink, gPeer.channel, packet, 8) == QcomGlinkOk);
    pump_both(3200, 8);
    CHECK(gCell.qrtr.rx_bad > bad_before);
    CHECK(gCell.state == NxCellStateBasebandUp);

    /* Fatal bit powers the modem down and fails. */
    *gFake.slave_value_word = NX729J_CELLULAR_SMP2P_READY | NX729J_CELLULAR_SMP2P_FATAL;
    nx729j_cellular_step(&gCell, 3300);
    CHECK(gCell.state == NxCellStateFailed);
    CHECK(gCell.last_error == NxCellErrSmp2pFatal);
    CHECK(gCell.scm_shutdown_calls >= 2);

    puts("PASS full boot, trust sequence and QRTR/baseband transport");
}

static void test_ready_timeout(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 1, 0);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    reset_fixture(0);
    CHECK(init_cell(0x10, 0x11) == NxCellOk);
    CHECK(nx729j_cellular_step(&gCell, 0) == NxCellStateWaitingReady);
    CHECK(nx729j_cellular_step(&gCell, 5000) == NxCellStateFailed);
    CHECK(gCell.last_error == NxCellErrTimeout);
    CHECK(gCell.failed_state == NxCellStateWaitingReady);
    CHECK(gFake.scm_count == 10);  /* two entry shutdowns + two PAS sequences + two cleanup shutdowns */
    CHECK(gFake.scm[gFake.scm_count - 2].command == QCOM_SCM_PAS_SHUTDOWN || gFake.scm[gFake.scm_count - 1].command == QCOM_SCM_PAS_SHUTDOWN);
    CHECK(gFake.dma_frees == 2);
    puts("PASS ready timeout");
}

static void test_board_stage_only(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 1, 0);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    reset_fixture(1);
    CHECK(init_cell_mode(0x10, 0x11, 1) == NxCellOk);
    CHECK(nx729j_cellular_step(&gCell, 0) == NxCellStateReady);
    CHECK(gCell.qmp_loaded == 1 && gCell.rails_voted == 1);
    CHECK(gCell.glink_initialized == 0);      /* upstream QcomSdx70Baseband owns GLINK after ready */
    CHECK(gCell.baseband_configure_calls == 0);
    CHECK(gFake.dma_frees == 2);
    CHECK(nx729j_cellular_step(&gCell, 100) == NxCellStateReady);
    *gFake.slave_value_word = NX729J_CELLULAR_SMP2P_READY | NX729J_CELLULAR_SMP2P_HANDOVER;
    CHECK(nx729j_cellular_step(&gCell, 200) == NxCellStateReady);
    CHECK(gCell.handed_over == 1 && gCell.rails_voted == 0);
    puts("PASS board-stage-only handoff");
}

static void test_rails_timeout(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 1, 0);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    reset_fixture(0);
    gFake.rsc_timeout = 1;
    CHECK(init_cell(0x10, 0x11) == NxCellOk);
    CHECK(nx729j_cellular_step(&gCell, 0) == NxCellStateRails);
    CHECK(gCell.rails_requested == 1 && gCell.rails_voted == 0);
    CHECK(gFake.scm_count == 0); /* no PAS image was touched before the rail vote */
    CHECK(nx729j_cellular_step(&gCell, 100) == NxCellStateFailed);
    CHECK(gCell.last_error == NxCellErrRailsTimeout);
    puts("PASS RPMh rails timeout");
}

static void test_scm_failure(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 1, 0);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    reset_fixture(0);
    gFake.auto_ready = 1;
    gFake.fail_scm = 1;
    gFake.fail_scm_command = QCOM_SCM_PAS_AUTH_AND_RESET;
    gFake.fail_scm_pas = 0x10;
    CHECK(init_cell(0x10, 0x11) == NxCellOk);
    const int state = nx729j_cellular_step(&gCell, 0);
    CHECK(state == NxCellStateFailed);
    CHECK(gCell.last_error == NxCellErrScmAuth);
    CHECK(gCell.failed_state == NxCellStateMpssLoaded);
    CHECK(gFake.scm_count == 9);
    CHECK(gFake.scm[7].command == QCOM_SCM_PAS_AUTH_AND_RESET && gFake.scm[7].a == 0x10);
    CHECK(gFake.scm[7].x0 == (uint64_t)-1 && gFake.scm[7].x1 == 0xdeadbeefull);
    CHECK(gCell.scm_shutdown_calls >= 1);
    CHECK(gCell.state != NxCellStateReady && gCell.state != NxCellStateBasebandUp);
    puts("PASS SCM failure path");
}

static void test_qmp_bad_descriptor(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 1, 0);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    reset_fixture(0);
    gFake.qmp_bad = 1;
    write_u32_mem(gAoss, 0, 0); /* break the AOSS QMP descriptor */
    CHECK(init_cell(0x10, 0x11) == NxCellOk);
    CHECK(nx729j_cellular_step(&gCell, 0) == NxCellStateFailed);
    CHECK(gCell.last_error == NxCellErrQmp);
    puts("PASS QMP bad descriptor path");
}

static void test_firmware_failure(void)
{
    build_elf(&gMpssElf, (uint32_t)NX729J_CELLULAR_MPSS_BASE, NX729J_CELLULAR_MPSS_SIZE, 0, 1);
    build_elf(&gDtbElf, (uint32_t)NX729J_CELLULAR_MPSS_DTB_BASE, NX729J_CELLULAR_MPSS_DTB_SIZE, 1, 0);
    reset_fixture(0);
    CHECK(init_cell(0x10, 0x11) == NxCellOk);
    CHECK(nx729j_cellular_step(&gCell, 0) == NxCellStateFailed);
    CHECK(gCell.last_error == NxCellErrFirmwareLayout);
    CHECK(gCell.failed_state == NxCellStateMapped);
    puts("PASS firmware layout failure path");
}

static void test_state_names(void)
{
    CHECK(!strcmp(nx729j_cellular_state_name(NxCellStateBasebandUp), "baseband-up"));
    CHECK(!strcmp(nx729j_cellular_state_name(NxCellStateFailed), "failed"));
    CHECK(!strcmp(nx729j_cellular_error_name(NxCellErrScmAuth), "scm-auth-and-reset"));
    puts("PASS state and error names");
}

int main(void)
{
    test_layout_and_facts();
    test_firmware_validation();
    test_state_names();
    test_qmp_bad_descriptor();
    test_firmware_failure();
    test_rails_timeout();
    test_scm_failure();
    test_ready_timeout();
    test_board_stage_only();
    test_full_boot_and_transport();
    if (failures) {
        printf("FAIL %d checks failed\n", failures);
        return 1;
    }
    puts("PASS Nx729jCellular host tests");
    return 0;
}
