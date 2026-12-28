/* SPDX-License-Identifier: GPL-2.0-only */
#include "Nx729jGn5Dma.h"
#include <string.h>
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

/* NX729J msm_cam_smmu_ife: SID 0x800 mask 0x20, ACTLR 1. Use two
 * exact routes. The Iris allocator's low 32-bit window is wholly within
 * the IFE aperture [1 MiB, 64 GiB - 1 MiB). This is a separate domain. */
static const uint16_t sids[] = {0x800, 0x820};

/* Protected by the apps-SMMU lock. Keep only the identity of the last
 * successfully retired GN5 bank, never its table or mapping pointers. */
static struct {
    unsigned bank, cb;
    uint32_t rootLo, rootHi, actlr;
} retired;

static void reuse_retired(NxGn5Dma *d)
{
    struct sm8550_apps_smmu_io *r=&d->ops.routes;
    unsigned bank=retired.bank, cb=retired.cb;
    if (!bank || bank >= (d->domain.id1 & 255) ||
        cb != (d->domain.pages+bank)*4096) return;
    retired.bank=0;
    for (unsigned i=0;i<(d->domain.id0&255);++i) {
        if (!(r->read(r->context,0x800+4*i)&0x80000000u)) continue;
        if ((r->read(r->context,0xc00+4*i)&0x300ffu)==bank) return;
    }
    /* QcomCamVfe's idle signature plus our exact prior TTBR and ACTLR.
     * The common picker still owns SID conflict checks, slots and ASID. */
    if (r->read(r->context,0x1000+bank*4)!=0x1f300 ||
        r->read(r->context,0x1800+bank*4)!=1 ||
        r->read(r->context,cb) || (r->read(r->context,cb+0x58)&~0x400u) ||
        r->read(r->context,cb+4)!=retired.actlr ||
        r->read(r->context,cb+0x20)!=retired.rootLo ||
        r->read(r->context,cb+0x24)!=retired.rootHi) return;
    d->domain.bank=bank;
}

static int map_frame(NxGn5Dma *d, unsigned i)
{
    NxGn5DmaOps *o = &d->ops;
    size_t size = (d->rounded / 4096) * sizeof(struct qcom_iris_segment);
    struct qcom_iris_segment *sg = o->heap.allocate(o->heap.context, size);
    if (!sg) return -ENOMEM;
    size_t n = 0;
    int rc = -EINVAL;
    for (size_t off = 0; off < d->rounded;) {
        size_t len = 0;
        uint64_t pa = o->segment(o->ctx, d->buffers[i].handle, off, &len);
        if (!pa || !len || ((pa | len) & 4095) || len > d->rounded - off ||
            pa > (1ull << d->mmu.arena.config.output_bits) - len) goto out;
        sg[n++] = (struct qcom_iris_segment){pa, len};
        off += len;
    }
    rc = qcom_iris_mmu_map(&d->mmu, sg, n, 16384, &d->buffers[i].iova);
out:
    o->heap.release(o->heap.context, sg, size);
    return rc;
}

static int setup(NxGn5Dma *d)
{
    NxGn5DmaOps *o = &d->ops;
    struct sm8550_apps_smmu_io *r = &o->routes;
    int rc = sm8550_apps_smmu_pick(r, sids, 2, &d->domain);
    if (rc) return rc;
    unsigned code = (d->domain.id2 >> 4) & 15;
    static const unsigned bits[] = {32,36,40,42,44,48};
    if (!code || code >= 6) return -ENOTSUP;
    rc = qcom_iris_mmu_prepare(&d->mmu, &o->heap, &o->pages, &o->visibility, bits[code]);
    if (rc) return rc;
    reuse_retired(d);
    d->cb = (d->domain.pages + d->domain.bank) * 4096;
    rc = o->fault_handler(o->ctx, d->domain.bank, true);
    if (rc) return rc;
    d->installed = true;
    d->actlr = r->read(r->context, d->cb + 4);
    d->changed = true;
    r->write(r->context, d->cb + 4, 1);
    if (r->read(r->context, d->cb + 4) != 1) return -EIO;
    /* Keep the kit's retention decision on partial programming failure. */
    ArmSmmu4KProgramResult result = {0};
    d->mmu.context.asid = d->domain.asid;
    d->mmu.last_status = ArmSmmu4KProgramDisabledContext(&o->io, d->domain.bank,
        &d->mmu.context, 100000, &result);
    if (d->mmu.last_status != ArmSmmu4KSuccess) {
        d->retain = result.must_retain_tables != 0;
        return -EIO;
    }
    d->mmu.programmed = true;
    d->mmu.io = o->io;
    d->mmu.bank = d->domain.bank;
    d->mmu.poll_budget = 100000;
    for (unsigned i = 0; i < d->count; ++i)
        if ((rc = map_frame(d, i))) return rc;
    d->published = true; /* verify rollback even on partial route failure */
    return sm8550_apps_smmu_route(r, &d->domain);
}

static int detach(NxGn5Dma *d)
{
    NxGn5DmaOps *o = &d->ops;
    struct sm8550_apps_smmu_io *r = &o->routes;
    if (d->retain) return -EIO;
    if (d->published) {
        if (d->domain.routed) {
            for (unsigned k = 0; k < d->domain.count; ++k) {
                unsigned off = d->domain.slots[k] * 4;
                if (r->read(r->context, 0x800 + off) != (0x80000000u | sids[k]) ||
                    r->read(r->context, 0xc00 + off) != d->domain.bank) return -EBUSY;
            }
            sm8550_apps_smmu_unroute(r, &d->domain);
        }
        for (unsigned k = 0; k < d->domain.count; ++k) {
            unsigned off = d->domain.slots[k] * 4;
            if (r->read(r->context, 0x800 + off) ||
                r->read(r->context, 0xc00 + off) != (2u << 16)) return -EIO;
        }
        d->published = false;
    }
    bool programmed=d->mmu.programmed;
    if (programmed) {
        for (unsigned i = 0; i < d->count && !d->mmu.poisoned; ++i) {
            uint32_t *addr = &d->buffers[i].iova;
            if (*addr && qcom_iris_mmu_unmap(&d->mmu, *addr, d->rounded)) break;
            *addr = 0;
        }
        if (qcom_iris_mmu_disable(&d->mmu)) return -EIO;
    }
    if (d->changed) {
        r->write(r->context, d->cb + 4, d->actlr);
        if (r->read(r->context, d->cb + 4) != d->actlr) return -EIO;
        d->changed = false;
    }
    if (d->installed && o->fault_handler(o->ctx, d->domain.bank, false)) return -EIO;
    /* ArmSmmu4K disables translation but retains CBAR/CBA2R. Never zero
     * those registers here: that caused an external abort on NX729J. */
    if (programmed) {
        retired.bank=d->domain.bank;
        retired.cb=d->cb;
        retired.actlr=d->actlr;
        retired.rootLo=r->read(r->context,d->cb+0x20);
        retired.rootHi=r->read(r->context,d->cb+0x24);
    }
    d->installed = false;
    return 0;
}

int nx_gn5_dma_close(NxGn5Dma *d)
{
    if (!d || !d->session) return -EINVAL;
    NxGn5Session *s = d->session;
    if (s->votes || s->streaming || s->needs_idle || s->rdi.state) return -EBUSY;
    for (unsigned i = 0; i < NX_CAM_RING_SLOTS; ++i)
        if (s->bridge->dma[i] || s->bridge->leased[i]) return -EBUSY;
    NxGn5DmaOps *o = &d->ops;
    if (d->installed) {
        if (o->lock(o->ctx)) return -EBUSY;
        int rc = detach(d);
        o->unlock(o->ctx);
        if (rc) return rc;
    }
    qcom_iris_mmu_free(&d->mmu);
    for (unsigned i = 0; i < d->count; ++i)
        if (d->buffers[i].handle) o->unwire(o->ctx, d->buffers[i].handle);
    memset(s->pool, 0, sizeof s->pool);
    s->count = 0;
    memset(d, 0, sizeof *d);
    return 0;
}

int nx_gn5_dma_open(NxGn5Dma *d, NxGn5Session *s, const NxGn5DmaOps *o)
{
    uint32_t bytes;
    if (!d || d->session || !s || s->count || s->votes || s->needs_idle || s->streaming ||
        s->rdi.state || !s->bridge || s->bridge->state != NX_CAM_STATE_STREAMING ||
        !o || !o->lock || !o->unlock || !o->fault_handler || !o->sync || !o->wire ||
        !o->unwire || !o->segment || !o->heap.allocate || !o->heap.release ||
        !o->routes.read || !o->routes.write) return -EINVAL;
    const NxCamStreamConfig *c = &s->bridge->config;
    if (s->mode >= NX_GN5_MODE_COUNT || nx_gn5_stream_mode(c->width, c->height, c->fps) != (int)s->mode ||
        nx_cam_config_validate(c, &bytes) || c->sensor_cell ||
        c->format != NX_CAM_FMT_RAW10_PACKED || c->bayer != NX_CAM_BAYER_SGRBG ||
        c->width != nx_gn5_modes[s->mode].width || c->height != nx_gn5_modes[s->mode].height ||
        c->buffer_count < 2 || bytes > 64u*1024*1024)
        return -EINVAL;
    for (unsigned i = 0; i < NX_CAM_RING_SLOTS; ++i)
        if (s->bridge->dma[i] || s->bridge->leased[i]) return -EBUSY;
    d->ops = *o;
    d->session = s;
    d->count = c->buffer_count;
    d->bytes = bytes;
    d->rounded = (bytes + 16383u) & ~16383u;
    int rc = -ENOMEM;
    for (unsigned i = 0; i < d->count; ++i) {
        if (o->wire(o->ctx, d->rounded, &d->buffers[i].handle, &d->buffers[i].address)) goto fail;
        memset(d->buffers[i].address, 0, d->rounded);
        o->sync(o->ctx, d->buffers[i].address, d->rounded, false);
    }
    rc = o->lock(o->ctx);
    if (rc) goto fail;
    rc = setup(d);
    if (rc && d->installed && detach(d)) {
        o->unlock(o->ctx);
        return -EIO;
    }
    o->unlock(o->ctx);
    if (rc) goto fail;
    for (unsigned i = 0; i < d->count; ++i)
        s->pool[i] = (NxGn5DmaBuffer){d->buffers[i].iova, d->rounded};
    s->count = d->count;
    return 0;
fail:
    nx_gn5_dma_close(d);
    return rc;
}

static void *resolve(NxGn5Dma *d, const NxCamFrameDesc *f)
{
    NxCamBridge *b = d->session->bridge;
    if (!f || f->buffer_id >= d->count || f->bytes != d->bytes || !f->frame_id ||
        b->leased[f->buffer_id] != f->frame_id) return NULL;
    for (unsigned i = 0; i < d->count; ++i)
        if (d->buffers[i].iova == b->dma[f->buffer_id]) return d->buffers[i].address;
    return NULL;
}

int nx_gn5_dma_acquire(NxGn5Dma *d, NxCamFrameDesc *f, const void **pixels)
{
    if (!d || !d->domain.routed || !pixels || !f) return -EINVAL;
    *pixels = NULL;
    if (__atomic_load_n(&d->fault_status, __ATOMIC_ACQUIRE)) return -EIO;
    NxCamBridge *b = d->session->bridge;
    if (nx_cam_bridge_acquire_frame(b, f)) return -EAGAIN;
    void *p = resolve(d, f);
    if (!p) {
        nx_cam_bridge_release_frame(b, f->buffer_id, f->frame_id);
        return -EIO;
    }
    d->ops.sync(d->ops.ctx, p, d->rounded, true);
    *pixels = p;
    return 0;
}

int nx_gn5_dma_release(NxGn5Dma *d, const NxCamFrameDesc *f)
{
    if (!d || !d->domain.routed) return -EINVAL;
    void *p = resolve(d, f);
    if (!p) return -EINVAL;
    d->ops.sync(d->ops.ctx, p, d->rounded, false);
    return nx_cam_bridge_release_frame(d->session->bridge, f->buffer_id, f->frame_id);
}
