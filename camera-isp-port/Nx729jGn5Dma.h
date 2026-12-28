/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NX729J_GN5_DMA_H
#define NX729J_GN5_DMA_H
#include "Nx729jGn5Session.h"
#include "QcomIrisMmu.h"
#include "Sm8550AppsSmmu.h"
#ifdef __cplusplus
extern "C" {
#endif

/* All calls serialized on the capture worker. The board owns the powered
 * apps-SMMU window and exclusive, idle IFE/SFE masters through close. */
typedef struct {
    void *ctx;
    int (*lock)(void *);
    void (*unlock)(void *);
    int (*fault_handler)(void *, unsigned bank, bool install);
    ArmSmmu4KIo io;
    struct sm8550_apps_smmu_io routes;
    struct qcom_iris_mmu_memory heap;
    ArmSmmu4KTablePages pages;
    ArmSmmu4KLiveVisibility visibility;
    int (*wire)(void *, size_t, void **handle, void **address);
    void (*unwire)(void *, void *);
    uint64_t (*segment)(void *, void *handle, size_t offset, size_t *length);
    void (*sync)(void *, void *, size_t, bool for_cpu);
} NxGn5DmaOps;

typedef struct {
    NxGn5DmaOps ops;
    NxGn5Session *session;
    struct sm8550_apps_smmu_domain domain;
    struct qcom_iris_mmu mmu;
    struct { void *handle, *address; uint32_t iova; } buffers[NX_CAM_RING_SLOTS];
    unsigned count, cb;
    uint32_t bytes, rounded, actlr;
    bool installed, changed, retain, published;
    uint32_t fault_status;
} NxGn5Dma;

/* Heap allocate and zero once. Even after an open error, call close if
 * session is non-null. Never release the backing store on a close error. */
int nx_gn5_dma_open(NxGn5Dma *, NxGn5Session *, const NxGn5DmaOps *);
int nx_gn5_dma_close(NxGn5Dma *);
/* Use these from dispatch instead of accessing the bridge directly. */
int nx_gn5_dma_acquire(NxGn5Dma *, NxCamFrameDesc *, const void **pixels);
int nx_gn5_dma_release(NxGn5Dma *, const NxCamFrameDesc *);

/* XNU adapter. Window must map the entire SM8550_APPS_SMMU_SIZE uncached.
 * Keep it and any non-null pool through successful close, even on failure.
 * Run on the capture thread. If votes remain, retry nx_gn5_irq_close before
 * draining leases, stopping the bridge and closing the pool. */
typedef struct NxGn5XnuPool NxGn5XnuPool;
int nx_gn5_xnu_pool_open(NxGn5XnuPool **, NxGn5Session *, volatile void *window);
int nx_gn5_xnu_pool_activate(NxGn5XnuPool *);
int nx_gn5_xnu_pool_run(NxGn5XnuPool *);
NxGn5Dma *nx_gn5_xnu_dma(NxGn5XnuPool *);
int nx_gn5_xnu_pool_close(NxGn5XnuPool **);
#ifdef __cplusplus
}
#endif
#endif
