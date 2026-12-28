/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NX729J SM8550 remote filesystem (rmtfs) service for the modem's EFS.
 *
 * The MPSS firmware reads and writes its EFS images (modemst1/modemst2/fsc/fsg,
 * the files the modem calls /boot/modem_fs1, /boot/modem_fs2,
 * /boot/modem_fsc and /boot/modem_fsg) through the AP's rmtfs daemon: QMI
 * service 14 version 1 instance 0 over QRTR, with 512-byte sectors moved
 * between the backing files and a physically shared rmtfs memory window.  The
 * wire protocol and message ids are the same as Linux's qcom/rmtfs
 * qmi_rmtfs.c and Coachz's wr_request() (which ran on real Coachz hardware,
 * bringing the modem out of factory-test with its FSG identity/calibration).
 *
 * This module is portable and host-testable: all memory is supplied by the
 * caller (partition backing buffers, a DMA-visible shared window) and the
 * answer is returned through the send callback.  Board glue owns reading the
 * real UFS partitions, allocating the physically contiguous window and adding
 * the QRTR service (service 14, instance 1) at NX729J_RMTFS_LOCAL_PORT.
 * Writes update the in-memory partition copy only (Coachz rmtfs -r
 * semantics); EFS persistence is a later board feature.  No hardware is
 * touched here.
 */
#ifndef NX729J_RMTFS_H
#define NX729J_RMTFS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX729J_RMTFS_SERVICE 14u
#define NX729J_RMTFS_INSTANCE 1u          /* version 1 | instance 0 << 8 */
#define NX729J_RMTFS_LOCAL_PORT 0x4010u   /* local QRTR port (0x4000 is the IPA bridge, 0x4100+ baseband clients) */
#define NX729J_RMTFS_SECTOR 512u
#define NX729J_RMTFS_MAX_PARTITIONS 4u
#define NX729J_RMTFS_MAX_NAME 64u
#define NX729J_RMTFS_MAX_IOVECS 32u

typedef struct {
    const char *path;   /* exact modem path, e.g. "/boot/modem_fsg" */
    uint8_t *data;      /* partition image (at least bytes long), modified in place on writes */
    uint32_t bytes;
} Nx729jRmtfsPartition;

typedef struct {
    Nx729jRmtfsPartition part[NX729J_RMTFS_MAX_PARTITIONS];
    unsigned part_count;
    uint8_t *shared_virt;   /* CPU mapping of the physically contiguous rmtfs window */
    uint64_t shared_phys;   /* physical address returned by ALLOC_BUFF */
    uint32_t shared_bytes;
    /* Sends one response QMI message to the requesting QRTR node/port. Returns 0 on success. */
    int (*send)(void *context, uint32_t node, uint32_t port, const void *data, uint32_t length);
    void *send_context;
    /* Optional trace: event name, two values (no EFS contents are passed). */
    void (*trace)(void *context, const char *event, uint32_t a, uint32_t b);
    void *trace_context;
} Nx729jRmtfsConfig;

typedef struct {
    Nx729jRmtfsConfig config;
    uint32_t ops, sectors, opens, open_failures, rw_errors, alloc_calls, alloc_failures;
    uint32_t unhandled, responses, send_failures, bad_requests, closes, dev_errors;
    uint32_t opened[NX729J_RMTFS_MAX_PARTITIONS];
} Nx729jRmtfs;

/* Validates pointers/counts and stores a copy of config. Returns 0 or -1. */
int nx729j_rmtfs_init(Nx729jRmtfs *rmtfs, const Nx729jRmtfsConfig *config);
/* Handles one QMI request body from (src_node, src_port) and sends the response through config.send.
 * Returns 0 when handled (a response was sent or an unknown request was intentionally ignored),
 * negative for a malformed request or send failure. */
int nx729j_rmtfs_receive(Nx729jRmtfs *rmtfs, uint32_t src_node, uint32_t src_port, const uint8_t *msg, uint32_t length);

#ifdef __cplusplus
}
#endif
#endif /* NX729J_RMTFS_H */
