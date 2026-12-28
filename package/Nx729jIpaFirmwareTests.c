/* SPDX-License-Identifier: BSD-2-Clause */
/* Host model tests for the NX729J ipa_fws PAS loader (Nx729jIpaFirmware.inc
 * compiled through Nx729jIpaModem.c).  Synthetic MDT, DMA, SCM and mapping
 * fixtures only; no phone, kernel or hardware access. */
#include "Nx729jIpaModem.h"
#include "Nx729jIpaFirmware.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
#define GROUP(name, body) do { const int before = failures; body; if (failures == before) printf("PASS %s\n", name); } while (0)

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

#define ELF_MAX 4096
typedef struct {
    uint8_t data[ELF_MAX];
    size_t size;
    size_t header_size, hash_offset, hash_size;
    size_t load1_offset, load1_filesz, load1_memsz;
    size_t load2_offset, load2_filesz;
} Elf;

static void phdr(uint8_t *d, unsigned i, uint32_t type, uint32_t off, uint32_t addr, uint32_t filesz, uint32_t memsz, uint32_t flags)
{
    uint8_t *p = d + 52 + 32 * i;
    put32(p + 0, type); put32(p + 4, off); put32(p + 8, addr); put32(p + 12, addr);
    put32(p + 16, filesz); put32(p + 20, memsz); put32(p + 24, flags); put32(p + 28, 0x1000);
}

static void build_elf(Elf *f, int relocatable)
{
    memset(f, 0, sizeof *f);
    const unsigned phnum = 4;
    f->header_size = 52 + 32 * phnum;
    f->hash_offset = 0x400;
    f->hash_size = 40 + 32 * phnum;
    f->load1_offset = 0x800;
    f->load1_filesz = 128;
    f->load1_memsz = 192;
    f->load2_offset = 0xa00;
    f->load2_filesz = 96;
    f->size = 0xb00;
    uint8_t *d = f->data;
    d[0] = 0x7f; d[1] = 'E'; d[2] = 'L'; d[3] = 'F'; d[4] = 1; d[5] = 1; d[6] = 1;
    put16(d + 16, 2); put16(d + 18, 183); put32(d + 20, 1); put32(d + 28, 52);
    put16(d + 40, 52); put16(d + 42, 32); put16(d + 44, phnum);
    phdr(d, 0, 0, 0, 0, (uint32_t)f->header_size, 0, 0x07000000u);
    phdr(d, 1, 0, (uint32_t)f->hash_offset, 0x9b0f0, (uint32_t)f->hash_size, (uint32_t)f->hash_size, 0x02200000u);
    if (relocatable) {
        phdr(d, 2, 1, (uint32_t)f->load1_offset, 0x1000, (uint32_t)f->load1_filesz, (uint32_t)f->load1_memsz, 0x08000005u);
        phdr(d, 3, 1, (uint32_t)f->load2_offset, 0x2000, (uint32_t)f->load2_filesz, (uint32_t)f->load2_filesz, 0x08000005u);
    } else {
        phdr(d, 2, 1, (uint32_t)f->load1_offset, 0x9b090400, (uint32_t)f->load1_filesz, (uint32_t)f->load1_memsz, 0x00000005u);
        phdr(d, 3, 1, (uint32_t)f->load2_offset, 0x9b091200, (uint32_t)f->load2_filesz, (uint32_t)f->load2_filesz, 0x00000005u);
    }
    memset(d + f->hash_offset, 0x5a, f->hash_size);
    for (size_t i = 0; i < f->load1_filesz; ++i) d[f->load1_offset + i] = (uint8_t)(0x30u + i);
    for (size_t i = 0; i < f->load2_filesz; ++i) d[f->load2_offset + i] = (uint8_t)(0x80u + i);
}

static int elf_read(void *ctx, uint64_t off, void *to, size_t n)
{
    Elf *f = ctx;
    if (!f || off > f->size || n > f->size - off) return -1;
    memcpy(to, f->data + off, n);
    return 0;
}

#define REGION_BYTES 0xa000u
typedef struct {
    uint8_t region[REGION_BYTES];
    uint8_t dma[0x4000];
    uint64_t dma_phys;
    uint32_t dma_size;
    int dma_used;
    unsigned map_calls, unmap_calls, dma_allocs, dma_frees, clean_calls;
    int fail_map, fail_dma, fail_scm_at, fail_read_after;
    unsigned scm_calls;
    struct { uint32_t svc, cmd, args; uint64_t a, b, c, x0, x1; } scm[16];
    uint8_t meta_copy[0x1000];
    uint32_t meta_size;
    int trace_last;
} Fixture;

static Fixture fx;

static int fx_map(void *ctx, uint64_t base, uint64_t size, volatile uint8_t **mapped)
{
    Fixture *f = ctx;
    (void)base; (void)size;
    f->map_calls++;
    if (f->fail_map) return -1;
    *mapped = f->region;
    return 0;
}
static void fx_unmap(void *ctx, uint64_t base, uint64_t size) { (void)base; (void)size; ((Fixture *)ctx)->unmap_calls++; }
static int fx_dma_alloc(void *ctx, uint32_t size, uint64_t *phys, uint8_t **va)
{
    Fixture *f = ctx;
    f->dma_allocs++;
    if (f->fail_dma || size > sizeof f->dma) return -1;
    f->dma_used = 1; f->dma_size = size; f->dma_phys = 0x90000000ull;
    *phys = f->dma_phys; *va = f->dma;
    return 0;
}
static void fx_dma_free(void *ctx, uint64_t phys, uint8_t *va, uint32_t size)
{
    Fixture *f = ctx;
    if (f->dma_used && phys == f->dma_phys && va == f->dma && size == f->dma_size) { f->dma_used = 0; f->dma_frees++; }
}
static void fx_clean(void *ctx, const void *addr, uint32_t size)
{
    Fixture *f = ctx;
    f->clean_calls++;
    if (addr == f->dma && size <= sizeof f->meta_copy) {
        memcpy(f->meta_copy, addr, size);
        f->meta_size = size;
    }
}
static int fx_scm(void *ctx, uint32_t svc, uint32_t cmd, uint32_t args, uint64_t a, uint64_t b, uint64_t c,
                  uint64_t *x0, uint64_t *x1)
{
    Fixture *f = ctx;
    const unsigned i = f->scm_calls++;
    if (i < 16) {
        f->scm[i].svc = svc; f->scm[i].cmd = cmd; f->scm[i].args = args;
        f->scm[i].a = a; f->scm[i].b = b; f->scm[i].c = c;
    }
    if (f->fail_scm_at && (int)f->scm_calls == f->fail_scm_at) { *x0 = (uint64_t)-1; *x1 = 0; return 0; }
    *x0 = 0; *x1 = 0;
    return 0;
}
static void fx_trace(void *ctx, int stage, int error) { (void)error; ((Fixture *)ctx)->trace_last = stage; }

static void reset(void)
{
    memset(&fx, 0, sizeof fx);
    memset(fx.region, 0xcc, sizeof fx.region);
    memset(fx.dma, 0xdd, sizeof fx.dma);
}

static Nx729jIpaFirmwareOps make_ops(void)
{
    Nx729jIpaFirmwareOps ops;
    memset(&ops, 0, sizeof ops);
    ops.context = &fx;
    ops.map_region = fx_map;
    ops.unmap_region = fx_unmap;
    ops.dma_alloc = fx_dma_alloc;
    ops.dma_free = fx_dma_free;
    ops.cache_clean = fx_clean;
    ops.scm = fx_scm;
    ops.trace = fx_trace;
    return ops;
}

static int do_load(Nx729jIpaFirmware *fw, const Elf *elf, const Nx729jIpaFirmwareConfig *cfg)
{
    const Nx729jIpaFirmwareImage img = {elf_read, (void *)elf, elf->size};
    const Nx729jIpaFirmwareOps ops = make_ops();
    return nx729j_ipa_firmware_load(fw, cfg, &ops, &img);
}

static void test_defaults_and_validation(void)
{
    reset();
    Nx729jIpaFirmwareConfig cfg;
    nx729j_ipa_firmware_config_defaults(&cfg);
    CHECK(cfg.pas_id == 0x0fu);
    CHECK(cfg.region_base == 0x9b090000ull && cfg.region_bytes == 0xa000u);
    Elf rel, fixed;
    build_elf(&rel, 1);
    build_elf(&fixed, 0);
    const Nx729jIpaFirmwareImage rimg = {elf_read, &rel, rel.size};
    QcomMdtImage image;
    uint64_t span = 0;
    uint32_t segments = 0;
    CHECK(nx729j_ipa_firmware_validate(&rimg, &cfg, &image, &span, &segments) == NxIpaFwOk);
    CHECK(segments == 2 && span == 0x2000 && image.relocatable == 1);
    const Nx729jIpaFirmwareImage fimg = {elf_read, &fixed, fixed.size};
    CHECK(nx729j_ipa_firmware_validate(&fimg, &cfg, &image, &span, &segments) == NxIpaFwOk);
    CHECK(segments == 2 && image.relocatable == 0);
    /* A too-small region rejects the relocatable span before any hardware access. */
    cfg.region_bytes = 0x1000;
    CHECK(nx729j_ipa_firmware_validate(&rimg, &cfg, &image, &span, &segments) == NxIpaFwErrLayout);
    /* Mainline ipa_fw_region override accepts the full span. */
    cfg.region_base = 0x9b080000ull;
    cfg.region_bytes = 0x10000u;
    CHECK(nx729j_ipa_firmware_validate(&rimg, &cfg, &image, &span, &segments) == NxIpaFwOk);
    Elf bad = rel;
    bad.size = 40;
    const Nx729jIpaFirmwareImage bimg = {elf_read, &bad, bad.size};
    CHECK(nx729j_ipa_firmware_validate(&bimg, &cfg, &image, &span, &segments) == NxIpaFwErrMdt);
}

static void test_load_and_shutdown(void)
{
    reset();
    Elf elf;
    build_elf(&elf, 1);
    Nx729jIpaFirmware fw;
    Nx729jIpaFirmwareConfig cfg;
    nx729j_ipa_firmware_config_defaults(&cfg);
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwOk);
    CHECK(fw.loaded == 1 && fw.stage == NxIpaFwStageStarted);
    CHECK(fw.segments == 2 && fw.span == 0x2000 && fw.written == 192 + 96);
    CHECK(fx.map_calls == 1 && fx.unmap_calls == 1 && fx.dma_allocs == 1 && fx.dma_frees == 1 && !fx.dma_used);
    CHECK(fx.scm_calls == 3);
    CHECK(fx.scm[0].svc == 0x02u && fx.scm[0].cmd == 0x01u && fx.scm[0].a == 0x0fu);
    CHECK(fx.scm[0].args == ((2u & 0xfu) | (0u << 4) | (2u << 6)) && fx.scm[0].b == 0x90000000ull && fx.scm[0].c == 0);
    CHECK(fx.scm[1].cmd == 0x02u && fx.scm[1].a == 0x0fu && fx.scm[1].b == 0x9b090000ull && fx.scm[1].c == 0x2000);
    CHECK(fx.scm[1].args == (3u & 0xf));
    CHECK(fx.scm[2].cmd == 0x05u && fx.scm[2].a == 0x0fu && fx.scm[2].b == 0 && fx.scm[2].c == 0);
    CHECK(fx.scm[2].args == (1u & 0xf));
    /* Metadata blob: headers followed by hash segment. */
    const uint32_t meta = (uint32_t)(elf.header_size + elf.hash_size);
    CHECK(fx.meta_size == meta);
    CHECK(memcmp(fx.meta_copy, elf.data, elf.header_size) == 0);
    CHECK(memcmp(fx.meta_copy + elf.header_size, elf.data + elf.hash_offset, elf.hash_size) == 0);
    /* Segments loaded at region offsets 0 and 0x1000, BSS zeroed, untouched bytes remain. */
    CHECK(memcmp(fx.region, elf.data + elf.load1_offset, elf.load1_filesz) == 0);
    for (size_t i = elf.load1_filesz; i < elf.load1_memsz; ++i) CHECK(fx.region[i] == 0);
    CHECK(memcmp(fx.region + 0x1000, elf.data + elf.load2_offset, elf.load2_filesz) == 0);
    CHECK(fx.region[0x3000] == 0xcc);
    CHECK(fx.clean_calls == 3); /* metadata + two segments */

    CHECK(nx729j_ipa_firmware_shutdown(&fw) == NxIpaFwOk);
    CHECK(fx.scm_calls == 4 && fx.scm[3].cmd == 0x06u && fx.scm[3].a == 0x0fu && fx.scm[3].args == 1u);
    CHECK(fw.loaded == 0);
    CHECK(nx729j_ipa_firmware_shutdown(&fw) == NxIpaFwOk && fx.scm_calls == 4);
}

static void test_fixed_and_override(void)
{
    reset();
    Elf elf;
    build_elf(&elf, 0);
    Nx729jIpaFirmware fw;
    Nx729jIpaFirmwareConfig cfg;
    nx729j_ipa_firmware_config_defaults(&cfg);
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwOk);
    CHECK(fx.scm_calls == 2);  /* no MEM_SETUP for fixed images */
    CHECK(fx.scm[0].cmd == 0x01u && fx.scm[1].cmd == 0x05u);
    CHECK(memcmp(fx.region + 0x400, elf.data + elf.load1_offset, elf.load1_filesz) == 0);
    for (size_t i = elf.load1_filesz; i < elf.load1_memsz; ++i) CHECK(fx.region[0x400 + i] == 0);
    CHECK(memcmp(fx.region + 0x1200, elf.data + elf.load2_offset, elf.load2_filesz) == 0);
    CHECK(fw.written == 192 + 96);

    /* Region override 0x9b080000/0x10000 and PAS override. */
    reset();
    build_elf(&elf, 1);
    nx729j_ipa_firmware_config_defaults(&cfg);
    cfg.pas_id = 0x14u;
    cfg.region_base = 0x9b080000ull;
    cfg.region_bytes = 0x10000u;
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwOk);
    CHECK(fw.config.pas_id == 0x14u && fw.config.region_base == 0x9b080000ull);
    CHECK(fx.scm[0].a == 0x14u && fx.scm[1].b == 0x9b080000ull);
}

static void test_failures(void)
{
    Elf elf;
    build_elf(&elf, 1);
    Nx729jIpaFirmware fw;
    Nx729jIpaFirmwareConfig cfg;
    nx729j_ipa_firmware_config_defaults(&cfg);

    reset(); fx.fail_dma = 1;
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwErrDma);
    CHECK(fw.last_error == NxIpaFwErrDma && fx.scm_calls == 0 && fx.map_calls == 0);

    reset(); fx.fail_map = 1;
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwErrMap);
    CHECK(fx.scm_calls == 1 && fx.scm[0].cmd == 0x01u && fx.dma_frees == 1 && fx.unmap_calls == 0);

    reset(); fx.fail_scm_at = 1;
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwErrScmInit);
    CHECK(fx.map_calls == 0 && fx.dma_allocs == 1 && fx.dma_frees == 1);

    reset(); fx.fail_scm_at = 2;
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwErrScmMemSetup);
    CHECK(fx.map_calls == 1 && fx.unmap_calls == 1 && fx.dma_frees == 1 && fx.clean_calls == 1);

    reset(); fx.fail_scm_at = 3;
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwErrScmAuth);
    CHECK(fx.map_calls == 1 && fx.unmap_calls == 1 && fx.dma_frees == 1 && fx.clean_calls == 3 && fw.loaded == 0);

    reset();
    Nx729jIpaFirmwareConfig small = cfg;
    small.region_bytes = 0x1000;
    CHECK(do_load(&fw, &elf, &small) == NxIpaFwErrLayout);
    CHECK(fx.scm_calls == 0 && fx.dma_allocs == 0 && fx.map_calls == 0);

    /* Missing metadata hash segment is rejected as MDT error. */
    Elf nohash = elf;
    put32(nohash.data + 52 + 32 + 24, 0x07000000u);
    reset();
    CHECK(do_load(&fw, &nohash, &cfg) == NxIpaFwErrMdt);
    CHECK(fx.dma_allocs == 0 && fx.scm_calls == 0);

    /* Bad arguments. */
    reset();
    const Nx729jIpaFirmwareOps ops = make_ops();
    const Nx729jIpaFirmwareImage img = {elf_read, &elf, elf.size};
    CHECK(nx729j_ipa_firmware_load(NULL, &cfg, &ops, &img) == NxIpaFwErrArgument);
    CHECK(nx729j_ipa_firmware_load(&fw, &cfg, NULL, &img) == NxIpaFwErrArgument);
    CHECK(nx729j_ipa_firmware_load(&fw, &cfg, &ops, NULL) == NxIpaFwErrArgument);
    CHECK(nx729j_ipa_firmware_validate(NULL, &cfg, NULL, NULL, NULL) == NxIpaFwErrArgument);

    /* Shutdown refusal surfaces. */
    reset();
    CHECK(do_load(&fw, &elf, &cfg) == NxIpaFwOk);
    fx.fail_scm_at = fx.scm_calls + 1;
    CHECK(nx729j_ipa_firmware_shutdown(&fw) == NxIpaFwErrScmShutdown);
    CHECK(fw.loaded == 1);
    CHECK(!strcmp(nx729j_ipa_firmware_error_name(NxIpaFwErrScmAuth), "scm-auth-and-reset"));
    CHECK(!strcmp(nx729j_ipa_firmware_error_name(NxIpaFwOk), "ok"));
}

int main(void)
{
    GROUP("ipa firmware defaults and validation", test_defaults_and_validation());
    GROUP("ipa firmware relocatable load, metadata, segments and shutdown", test_load_and_shutdown());
    GROUP("ipa firmware fixed layout and mainline region override", test_fixed_and_override());
    GROUP("ipa firmware failure cleanup and counter paths", test_failures());
    if (failures) {
        printf("FAIL %d checks failed\n", failures);
        return 1;
    }
    puts("PASS Nx729jIpaFirmware host tests");
    return 0;
}
