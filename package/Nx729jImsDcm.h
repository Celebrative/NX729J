/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NX729J owner-side AP-local IMS-DCM bearer (QRTR service 0x302 instance 1).
 *
 * The QcomSdx70Baseband owner (owner/XiguaImsDcmBearer.inc) registers the
 * IMSDCM service on the AP so the MPSS IMS stack can ask the application
 * processor for the IMS PDN bearer (QMI IMSDCM PDP Activate Request 0x20 over
 * QRTR service 770).  The owner creates a WDS session for APN "ims" with a
 * dedicated QMAP mux (5 for subscription 1 / slot 1, 6 for subscription 2 /
 * slot 2), reads the runtime IP settings, and returns the address in the
 * PDP Activate indication (0x20).  Deactivate Request (0x21) stops the WDS
 * session and reports the connection down.
 *
 * This port keeps the xigua framing/behavior, decoded in C against the
 * existing NX QcomQrtr transport and the reconstructed QcomModemWdsSession.h
 * state machine.  Mux 5/6 packets are accepted by Nx729jIpaData and routed
 * through the QcomBaseband raw-IP pdp_ip4/pdp_ip5 interfaces.
 */
#ifndef NX729J_IMSDCM_H
#define NX729J_IMSDCM_H

#include <stddef.h>
#include <stdint.h>

#include "QcomQrtr.h"
#include "QcomModemWdsSession.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX729J_IMSDCM_SERVICE 0x302u
#define NX729J_IMSDCM_INSTANCE 1u          /* version 1 | instance 0 << 8, as rmtfs 14/1 */
#define NX729J_IMSDCM_SERVICE_PORT 0x4011u /* local QRTR port (0x4000 IPA, 0x4010 rmtfs, 0x4100+ bridge) */
#define NX729J_IMSDCM_WDS_PORT_BASE 0x4012u /* local WDS client ports: 0x4012 slot 1, 0x4013 slot 2 */
#define NX729J_IMSDCM_SLOTS 2u
#define NX729J_IMSDCM_MUX_BASE 5u
#define NX729J_IMSDCM_DCM_ACTIVATE 0x20u
#define NX729J_IMSDCM_DCM_DEACTIVATE 0x21u
#define NX729J_IMSDCM_MAX_PACKET 160u

/* IMSDCM QMI protocol error codes used by the xigua bearer. */
#define NX729J_IMS_ERR_INTERNAL 3u
#define NX729J_IMS_ERR_CALL_FAILED 14u
#define NX729J_IMS_ERR_MISSING 17u
#define NX729J_IMS_ERR_BUSY 23u
#define NX729J_IMS_ERR_INVALID 48u
#define NX729J_IMS_ERR_UNSUPPORTED 94u
#define NX729J_IMS_ERR_NO_NETWORK 13u
#define NX729J_IMS_ERR_ABORTED 97u

/* Same layout/constraints as XiguaImsDcmActivation.h. */
typedef struct Nx729jImsDcmActivation {
    const uint8_t *apn;
    unsigned apn_bytes;
    uint32_t apn_type, rat, ip_family, profile;
    uint32_t sequence, subscription, sim_slot, instance;
    unsigned optional_fields;
} Nx729jImsDcmActivation;

static inline uint32_t nx_imsdcm_word(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Parses QMI IMSDCM PDP Activate Request (0x20).  Returns 1 when the TLV 0x01
 * connection parameters and optional TLVs 0x10-0x13 are well formed. */
static inline int nx729j_imsdcm_activate(const QcomQmiMessage *message, Nx729jImsDcmActivation *activation)
{
    if (!message || !activation || message->type != QCOM_QMI_REQUEST ||
        message->message != NX729J_IMSDCM_DCM_ACTIVATE || !message->tlvs)
        return 0;
    Nx729jImsDcmActivation parsed;
    memset(&parsed, 0, sizeof parsed);
    uint32_t *const words[4] = {&parsed.sequence, &parsed.subscription, &parsed.sim_slot, &parsed.instance};
    uint32_t at = 0, present = 0;
    while (at < message->length) {
        if (message->length - at < 3u) return 0;
        const uint8_t *field = message->tlvs + at;
        const unsigned type = field[0], bytes = (unsigned)field[1] | ((unsigned)field[2] << 8);
        const uint8_t *value = field + 3;
        at += 3u;
        if (bytes > message->length - at) return 0;
        at += bytes;
        if (type == 1u) {
            if ((present & 1u) || bytes < 17u || value[0] > 100u || bytes != 17u + value[0]) return 0;
            parsed.apn = value + 1;
            parsed.apn_bytes = value[0];
            const uint8_t *fields = parsed.apn + parsed.apn_bytes;
            parsed.apn_type = nx_imsdcm_word(fields);
            parsed.rat = nx_imsdcm_word(fields + 4);
            parsed.ip_family = nx_imsdcm_word(fields + 8);
            parsed.profile = nx_imsdcm_word(fields + 12);
            present |= 1u;
        } else if (type >= 0x10u && type <= 0x13u) {
            const unsigned index = type - 0x10u, bit = 2u << index;
            if ((present & bit) || bytes != 4u) return 0;
            *words[index] = nx_imsdcm_word(value);
            present |= bit;
        }
    }
    if (!(present & 1u)) return 0;
    parsed.optional_fields = present >> 1;
    *activation = parsed;
    return 1;
}

/* Notification to the board/sideband data path when the IMS bearer's WDS
 * runtime settings arrive (up=1) or when the slot is torn down (up=0). */
typedef struct Nx729jImsDcmLink {
    unsigned slot;
    unsigned up;
    unsigned family;
    uint8_t ipv4[4];
    uint8_t gateway4[4];
    uint8_t mask4[4];
    uint8_t ipv6[16];
    uint8_t prefix6;
    uint16_t mtu;
} Nx729jImsDcmLink;

typedef void (*Nx729jImsDcmLinkCallback)(void *context, const Nx729jImsDcmLink *link);
typedef void (*Nx729jImsDcmTraceCallback)(void *context, const char *event, unsigned slot,
                                          unsigned a, unsigned b, unsigned c);

typedef struct Nx729jImsDcmPdp {
    QmWdsSession wds;
    uint32_t dcm_port;
    uint32_t requester_node, requester_port;
    uint32_t sequence, instance;
    uint64_t prepare_by;
    uint8_t ip_family, profile, slot_index;
    uint16_t failure;
    uint8_t accepted, closing, completed, indicated, linked;
} Nx729jImsDcmPdp;

typedef struct Nx729jImsDcm {
    QcomQrtr *qrtr;
    int enabled;
    int registered;
    uint64_t deadline_ms; /* 0 = unbounded (no baseband owner shutdown deadline) */
    uint64_t epoch;
    uint64_t now_ms;
    Nx729jImsDcmLinkCallback link;
    void *link_context;
    Nx729jImsDcmTraceCallback trace;
    void *trace_context;
    Nx729jImsDcmPdp pdp[NX729J_IMSDCM_SLOTS];
    uint32_t activate_requests, deactivate_requests, indications, wds_replies, errors;
} Nx729jImsDcm;

void nx729j_imsdcm_init(Nx729jImsDcm *s, Nx729jImsDcmLinkCallback link, void *link_context,
                        Nx729jImsDcmTraceCallback trace, void *trace_context);
void nx729j_imsdcm_set_deadline(Nx729jImsDcm *s, uint64_t deadline_ms);
/* Registers QRTR service 0x302/1 and the two local WDS client ports.  Returns 0 on success. */
int nx729j_imsdcm_register(Nx729jImsDcm *s, QcomQrtr *qrtr);
/* Receive callbacks: DCM service port and WDS client ports (0x4012/0x4013). */
void nx729j_imsdcm_dcm_receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node,
                               uint32_t from_port, const uint8_t *data, uint32_t length);
void nx729j_imsdcm_wds_receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node,
                               uint32_t from_port, const uint8_t *data, uint32_t length);
/* Drives both slots from the owner thread (200 ms cadence is sufficient). */
void nx729j_imsdcm_poll(Nx729jImsDcm *s, uint64_t now_ms);

#ifdef __cplusplus
}
#endif
#endif /* NX729J_IMSDCM_H */
