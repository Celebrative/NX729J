/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Minimal reconstruction of the QcomSdx70Baseband/QcomModemWdsSession.h
 * owner WDS session state machine used by XiguaImsDcmBearer.inc.
 *
 * The original public export of QcomSdx70Baseband does not ship this header.
 * This version is reconstructed from:
 *   - libqmi data/qmi-service-wds.json (message IDs, TLV IDs and layouts),
 *   - libqmi qmi-enums-wds.h / qmi-enums.h (enum values), and
 *   - the call sites in owner/XiguaImsDcmBearer.inc and
 *     wds-bridge/baseband/CommCenterEmbeddedBearer.inc / CommCenterWdsBinding.inc.
 *
 * It covers only the single-client sequence that those callers use:
 * Bind Mux Data Port (0x00a2) -> Bind Subscription (0x00af) -> Start Network
 * (0x0020) -> Get Current Settings (0x002d), Packet Service Status (0x22)
 * indication handling, and Stop Network (0x0021).  Every request carries the
 * caller's QRTR source port as the QMI client endpoint, so no CTL client id
 * allocation is needed (same as the other owner QMI clients in XiguaMpssBoot).
 */
#ifndef QCOM_MODEM_WDS_SESSION_H
#define QCOM_MODEM_WDS_SESSION_H

#include <sys/errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "QcomQrtr.h"

/* Session return codes (XiguaImsDcmBearer only distinguishes success,
 * QmUnrelated and QmRemoteError; keep them nonzero and distinct). */
enum {
    QmUnrelated = 1,
    QmRemoteError = 2,
    QmProtocolError = 3,
    QmTimeoutError = 4,
};

/* QMI WDS message IDs used by this state machine. */
enum {
    QmWdsBindMux = 0x00a2,
    QmWdsBindSubscription = 0x00af,
    QmWdsGetSubscription = 0x00b0,
    QmWdsStart = 0x0020,
    QmWdsStop = 0x0021,
    QmWdsStatus = 0x0022,
    QmWdsSettings = 0x002d,
    QmWdsFamily = 0x004d,
    QmWdsEventReport = 0x0001,
};

/* QmWdsSettings.present bits.  The names match the call sites that check
 * QmWdsV4Address|QmWdsV4Gateway|QmWdsV4Mask|QmWdsV4Dns1|QmWdsMtu. */
enum {
    QmWdsV4Address = 1u << 0,
    QmWdsV4Gateway = 1u << 1,
    QmWdsV4Mask = 1u << 2,
    QmWdsV4Dns1 = 1u << 3,
    QmWdsV4Dns2 = 1u << 4,
    QmWdsV6Address = 1u << 5,
    QmWdsV6Gateway = 1u << 6,
    QmWdsV6Dns1 = 1u << 7,
    QmWdsV6Dns2 = 1u << 8,
    QmWdsMtu = 1u << 9,
    QmWdsIpFamilyPresent = 1u << 10,
    QmWdsSubscription = 1u << 11,
};

/* QmWdsSession.phase values. */
enum {
    QmWdsSessionIdle = 0,
    QmWdsSessionStart = 1,
    QmWdsSessionReady = 2,
    QmWdsSessionStopping = 3,
    QmWdsSessionStopped = 4,
    QmWdsSessionFailed = 5,
};

/* Internal request sequence. */
enum {
    QmWdsStepBindMux = 0,
    QmWdsStepBindSub = 1,
    QmWdsStepStart = 2,
    QmWdsStepSettings = 3,
    QmWdsStepStop = 4,
    QmWdsStepDone = 5,
};

#define QM_WDS_REQUEST_TIMEOUT_MS 8000u
#define QM_WDS_REQUEST_RETRIES 3u

typedef struct {
    uint32_t subscription;       /* 1 primary, 2 secondary (QmiSubscriptionType) */
    uint32_t endpoint_type;      /* Bind Mux Data Port TLV 0x10, e.g. 4 */
    uint32_t interface_number;   /* Bind Mux Data Port TLV 0x10, e.g. 1 */
    uint8_t mux_id;              /* Bind Mux Data Port TLV 0x11 */
    uint8_t ip_family;           /* QmiWdsIpFamily: 4 or 6 */
    uint8_t technology_preference; /* Start Network TLV 0x30 (1 = 3GPP) */
    uint8_t call_type_present;   /* Start Network TLV 0x35 present */
    uint8_t call_type;           /* QmiWdsCallType (1 = embedded) */
    uint8_t profile_index;       /* Start Network TLV 0x31, 3GPP profile 1..255 */
    uint8_t query_embedded_profile; /* embedded-bearer call site compatibility */
} QmWdsConfig;

typedef struct {
    uint16_t present;
    uint8_t ipv4[4];             /* presentation order: 10.0.0.1 = {10,0,0,1} */
    uint8_t gateway4[4];
    uint8_t mask4[4];
    uint8_t dns1[4];
    uint8_t dns2[4];
    uint8_t ipv6[16];            /* network order bytes */
    uint8_t gateway6[16];
    uint8_t dns6_1[16];
    uint8_t dns6_2[16];
    uint8_t prefix6;
    uint16_t mtu;
    uint8_t ip_family;
    uint8_t pdp_type;
} QmWdsRuntimeSettings;

typedef struct {
    uint16_t error;              /* QMI protocol error code */
    uint16_t call_end;           /* TLV 0x10 */
    uint16_t verbose_type;       /* TLV 0x11 type */
    int16_t verbose_reason;      /* TLV 0x11 reason */
    uint8_t present;             /* QmWdsSubscription etc. */
    uint8_t subscription;
    uint32_t handle;
} QmWdsReply;

typedef struct {
    uint8_t state;               /* QmiWdsConnectionStatus: 2 = connected */
    uint8_t reconfigure;         /* Reconfiguration Required */
    uint16_t call_end;
    uint16_t verbose_type;
    int16_t verbose_reason;
} QmWdsPacketStatus;

typedef struct {
    uint64_t epoch;
    uint64_t sent_ms;
    uint64_t now_ms;
    uint32_t local, node, port;
    uint32_t handle;
    int result;
    uint16_t transaction;
    uint16_t pending_transaction;
    uint16_t pending_message;
    uint16_t message;            /* last message id handled (for owner logs) */
    uint8_t phase;
    uint8_t step;
    uint8_t pending;
    uint8_t ready;
    uint8_t failed;
    uint8_t stopped;
    uint8_t stop_attempted;
    uint8_t started;
    uint8_t uncertain;
    uint8_t timeouts;
    QmWdsConfig config;
    QmWdsRuntimeSettings settings;
    QmWdsReply last_reply;
} QmWdsSession;

static inline uint16_t qm_wds_rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t qm_wds_rd32(const uint8_t *p)
{
    return (uint32_t)qm_wds_rd16(p) | ((uint32_t)qm_wds_rd16(p + 2) << 16);
}

static inline void qm_wds_wr16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static inline void qm_wds_wr32(uint8_t *p, uint32_t v)
{
    qm_wds_wr16(p, v);
    qm_wds_wr16(p + 2, v >> 16);
}

static inline unsigned qm_wds_hdr(uint8_t *buf, size_t capacity, uint8_t type, uint16_t txn, uint16_t message)
{
    if (!buf || capacity < 7u) return 0;
    buf[0] = type;
    qm_wds_wr16(buf + 1, txn);
    qm_wds_wr16(buf + 3, message);
    qm_wds_wr16(buf + 5, 0);
    return 7u;
}

static inline unsigned qm_wds_tlv_bytes(uint8_t *buf, size_t capacity, unsigned used, uint8_t type,
                                        const uint8_t *value, unsigned length)
{
    if (length > 0xffffu || capacity < (size_t)used + 3u + length) return 0;
    buf[used] = type;
    qm_wds_wr16(buf + used + 1, length);
    if (length) memcpy(buf + used + 3, value, length);
    return used + 3u + length;
}

static inline unsigned qm_wds_tlv_u8(uint8_t *buf, size_t capacity, unsigned used, uint8_t type, uint8_t value)
{
    return qm_wds_tlv_bytes(buf, capacity, used, type, &value, 1u);
}

static inline unsigned qm_wds_tlv_u32(uint8_t *buf, size_t capacity, unsigned used, uint8_t type, uint32_t value)
{
    uint8_t v[4];
    qm_wds_wr32(v, value);
    return qm_wds_tlv_bytes(buf, capacity, used, type, v, sizeof v);
}

static inline unsigned qm_wds_finish(uint8_t *buf, unsigned used)
{
    if (!used || used < 7u || used - 7u > 0xffffu) return 0;
    qm_wds_wr16(buf + 5, used - 7u);
    return used;
}

/* Encode one owner WDS request for the small subset CommCenterWdsBinding and
 * the session need.  flags is unused (matches the xigua call sites). */
static inline size_t qm_wds_request(uint16_t message, uint16_t transaction, const QmWdsConfig *config,
                                    unsigned flags, uint8_t *buf, size_t capacity)
{
    (void)flags;
    unsigned used = qm_wds_hdr(buf, capacity, QCOM_QMI_REQUEST, transaction, message);
    if (!used) return 0;
    switch (message) {
    case QmWdsBindMux: {
        uint8_t endpoint[8];
        if (!config) return 0;
        qm_wds_wr32(endpoint, config->endpoint_type);
        qm_wds_wr32(endpoint + 4, config->interface_number);
        used = qm_wds_tlv_bytes(buf, capacity, used, 0x10, endpoint, sizeof endpoint);
        if (used) used = qm_wds_tlv_u8(buf, capacity, used, 0x11, config->mux_id);
        break;
    }
    case QmWdsBindSubscription:
        if (!config) return 0;
        used = qm_wds_tlv_u32(buf, capacity, used, 0x01, config->subscription);
        break;
    case QmWdsGetSubscription:
        break;
    default:
        return 0;
    }
    return used ? qm_wds_finish(buf, used) : 0;
}

static inline void qm_wds_parse_settings(const QcomQmiMessage *m, QmWdsRuntimeSettings *s)
{
    memset(s, 0, sizeof *s);
    s->mtu = 1500u;
    s->prefix6 = 64u;
    uint32_t size = 0;
    const uint8_t *v;
    if ((v = qcom_qmi_tlv(m, 0x1e, &size)) && size >= 4u) {
        const uint32_t word = qm_wds_rd32(v);
        s->ipv4[0] = (uint8_t)(word >> 24);
        s->ipv4[1] = (uint8_t)(word >> 16);
        s->ipv4[2] = (uint8_t)(word >> 8);
        s->ipv4[3] = (uint8_t)word;
        s->present |= QmWdsV4Address;
    }
    if ((v = qcom_qmi_tlv(m, 0x20, &size)) && size >= 4u) {
        const uint32_t word = qm_wds_rd32(v);
        s->gateway4[0] = (uint8_t)(word >> 24);
        s->gateway4[1] = (uint8_t)(word >> 16);
        s->gateway4[2] = (uint8_t)(word >> 8);
        s->gateway4[3] = (uint8_t)word;
        s->present |= QmWdsV4Gateway;
    }
    if ((v = qcom_qmi_tlv(m, 0x21, &size)) && size >= 4u) {
        const uint32_t word = qm_wds_rd32(v);
        s->mask4[0] = (uint8_t)(word >> 24);
        s->mask4[1] = (uint8_t)(word >> 16);
        s->mask4[2] = (uint8_t)(word >> 8);
        s->mask4[3] = (uint8_t)word;
        s->present |= QmWdsV4Mask;
    }
    if ((v = qcom_qmi_tlv(m, 0x15, &size)) && size >= 4u) {
        const uint32_t word = qm_wds_rd32(v);
        s->dns1[0] = (uint8_t)(word >> 24);
        s->dns1[1] = (uint8_t)(word >> 16);
        s->dns1[2] = (uint8_t)(word >> 8);
        s->dns1[3] = (uint8_t)word;
        s->present |= QmWdsV4Dns1;
    }
    if ((v = qcom_qmi_tlv(m, 0x16, &size)) && size >= 4u) {
        const uint32_t word = qm_wds_rd32(v);
        s->dns2[0] = (uint8_t)(word >> 24);
        s->dns2[1] = (uint8_t)(word >> 16);
        s->dns2[2] = (uint8_t)(word >> 8);
        s->dns2[3] = (uint8_t)word;
        s->present |= QmWdsV4Dns2;
    }
    if ((v = qcom_qmi_tlv(m, 0x25, &size)) && size >= 16u) {
        memcpy(s->ipv6, v, 16u);
        if (size >= 17u) s->prefix6 = v[16];
        s->present |= QmWdsV6Address;
    }
    if ((v = qcom_qmi_tlv(m, 0x26, &size)) && size >= 16u) {
        memcpy(s->gateway6, v, 16u);
        s->present |= QmWdsV6Gateway;
    }
    if ((v = qcom_qmi_tlv(m, 0x27, &size)) && size == 16u) {
        memcpy(s->dns6_1, v, 16u);
        s->present |= QmWdsV6Dns1;
    }
    if ((v = qcom_qmi_tlv(m, 0x28, &size)) && size == 16u) {
        memcpy(s->dns6_2, v, 16u);
        s->present |= QmWdsV6Dns2;
    }
    if ((v = qcom_qmi_tlv(m, 0x29, &size)) && size >= 4u) {
        s->mtu = (uint16_t)qm_wds_rd32(v);
        s->present |= QmWdsMtu;
    }
    if ((v = qcom_qmi_tlv(m, 0x2b, &size)) && size >= 1u) {
        s->ip_family = v[0];
        s->present |= QmWdsIpFamilyPresent;
    }
    if ((v = qcom_qmi_tlv(m, 0x11, &size)) && size >= 1u) s->pdp_type = v[0];
    if (!(s->present & QmWdsMtu)) s->mtu = 1500u;
}

/* Parse a QMI WDS response into the reply fields XiguaImsDcmBearer logs. */
static inline int qm_wds_response(uint16_t message, uint16_t transaction, const uint8_t *data, size_t bytes,
                                  QmWdsReply *reply)
{
    QcomQmiMessage m;
    uint32_t size = 0;
    const uint8_t *v;
    if (!reply) return EINVAL;
    memset(reply, 0, sizeof *reply);
    if (!data || qcom_qmi_parse(data, (uint32_t)bytes, &m)) return EPROTO;
    if (m.type != QCOM_QMI_RESPONSE || m.message != message || m.transaction != transaction) return QmUnrelated;
    if ((v = qcom_qmi_tlv(&m, 0x02, &size)) && size >= 4u)
        reply->error = qm_wds_rd16(v + 2);
    if ((v = qcom_qmi_tlv(&m, 0x10, &size)) && size >= 2u) reply->call_end = qm_wds_rd16(v);
    if ((v = qcom_qmi_tlv(&m, 0x11, &size)) && size >= 4u) {
        reply->verbose_type = qm_wds_rd16(v);
        reply->verbose_reason = (int16_t)qm_wds_rd16(v + 2);
    }
    if (message == QmWdsGetSubscription) {
        if ((v = qcom_qmi_tlv(&m, 0x10, &size)) && size >= 4u) {
            reply->subscription = (uint8_t)qm_wds_rd32(v);
            reply->present |= QmWdsSubscription;
        }
    }
    return 0;
}

static inline int qm_wds_session_begin(QmWdsSession *s, const QmWdsConfig *config, uint64_t epoch,
                                       uint32_t local, uint32_t node, uint32_t port,
                                       uint16_t first_transaction, uint64_t now)
{
    if (!s || !config || !epoch || !local || !node || !port) return EINVAL;
    memset(s, 0, sizeof *s);
    s->config = *config;
    s->epoch = epoch;
    s->local = local;
    s->node = node;
    s->port = port;
    s->transaction = first_transaction ? first_transaction : 1u;
    s->phase = QmWdsSessionStart;
    s->step = QmWdsStepBindMux;
    s->now_ms = now;
    return 0;
}

static inline int qm_wds_session_require_connected(const QmWdsSession *s)
{
    if (!s || !s->epoch) return EINVAL;
    const QmWdsConfig *c = &s->config;
    if (!c->subscription || c->subscription > 2u) return EINVAL;
    if (!c->mux_id) return EINVAL;
    if (c->ip_family != 4u && c->ip_family != 6u) return EINVAL;
    if (!c->endpoint_type) return EINVAL;
    if (!c->query_embedded_profile && !c->profile_index) return EINVAL;
    return 0;
}

static inline unsigned qm_wds_session_next(QmWdsSession *s, uint64_t epoch, unsigned admitted,
                                           uint64_t now, uint8_t *buf, size_t capacity)
{
    if (!s || !buf || s->epoch != epoch || !admitted || s->pending || s->failed || s->stopped) return 0;
    s->now_ms = now;
    if (s->step == QmWdsStepDone) return 0;
    if (s->ready && s->step != QmWdsStepStop) return 0;
    uint16_t message = 0;
    unsigned used = 0;
    const uint16_t txn = s->transaction++;
    if (!txn) return 0;
    switch (s->step) {
    case QmWdsStepBindMux: {
        uint8_t endpoint[8];
        qm_wds_wr32(endpoint, s->config.endpoint_type);
        qm_wds_wr32(endpoint + 4, s->config.interface_number);
        message = QmWdsBindMux;
        used = qm_wds_hdr(buf, capacity, QCOM_QMI_REQUEST, txn, message);
        if (used) used = qm_wds_tlv_bytes(buf, capacity, used, 0x10, endpoint, sizeof endpoint);
        if (used) used = qm_wds_tlv_u8(buf, capacity, used, 0x11, s->config.mux_id);
        break;
    }
    case QmWdsStepBindSub:
        message = QmWdsBindSubscription;
        used = qm_wds_hdr(buf, capacity, QCOM_QMI_REQUEST, txn, message);
        if (used) used = qm_wds_tlv_u32(buf, capacity, used, 0x01, s->config.subscription);
        break;
    case QmWdsStepStart:
        message = QmWdsStart;
        used = qm_wds_hdr(buf, capacity, QCOM_QMI_REQUEST, txn, message);
        if (used) used = qm_wds_tlv_u8(buf, capacity, used, 0x19, s->config.ip_family);
        if (used) used = qm_wds_tlv_u8(buf, capacity, used, 0x30, s->config.technology_preference);
        if (used && s->config.profile_index)
            used = qm_wds_tlv_u8(buf, capacity, used, 0x31, s->config.profile_index);
        if (used && s->config.call_type_present)
            used = qm_wds_tlv_u8(buf, capacity, used, 0x35, s->config.call_type);
        break;
    case QmWdsStepSettings:
        message = QmWdsSettings;
        used = qm_wds_hdr(buf, capacity, QCOM_QMI_REQUEST, txn, message);
        /* PDP type, APN, DNS, IP address, gateway, MTU and IP family. */
        if (used) used = qm_wds_tlv_u32(buf, capacity, used, 0x10, 0x0000a31cu);
        break;
    case QmWdsStepStop:
        message = QmWdsStop;
        used = qm_wds_hdr(buf, capacity, QCOM_QMI_REQUEST, txn, message);
        if (used) used = qm_wds_tlv_u32(buf, capacity, used, 0x01, s->handle);
        if (used) used = qm_wds_tlv_u8(buf, capacity, used, 0x10, 1u);
        break;
    default:
        return 0;
    }
    if (!used) return 0;
    used = qm_wds_finish(buf, used);
    if (!used) return 0;
    s->pending_message = message;
    s->pending_transaction = txn;
    s->message = message;
    return used;
}

static inline void qm_wds_session_sent(QmWdsSession *s, uint64_t epoch, unsigned admitted, int rc, uint64_t now)
{
    if (!s || s->epoch != epoch || !admitted) return;
    s->now_ms = now;
    if (rc) {
        s->pending = 0;
        return;
    }
    s->pending = 1;
    s->sent_ms = now;
}

static inline void qm_wds_parse_call_end(QmWdsReply *reply, const QcomQmiMessage *m)
{
    uint32_t size = 0;
    const uint8_t *v;
    if ((v = qcom_qmi_tlv(m, 0x10, &size)) && size >= 2u) reply->call_end = qm_wds_rd16(v);
    if ((v = qcom_qmi_tlv(m, 0x11, &size)) && size >= 4u) {
        reply->verbose_type = qm_wds_rd16(v);
        reply->verbose_reason = (int16_t)qm_wds_rd16(v + 2);
    }
}

static inline int qm_wds_session_receive(QmWdsSession *s, uint64_t epoch, unsigned admitted,
                                         uint32_t local, uint32_t node, uint32_t port,
                                         const uint8_t *data, size_t bytes, uint64_t now)
{
    QcomQmiMessage m;
    uint32_t size = 0;
    const uint8_t *v;
    if (!s || !data || s->epoch != epoch || !admitted) return QmUnrelated;
    if (local != s->local || node != s->node || port != s->port) return QmUnrelated;
    if (qcom_qmi_parse(data, (uint32_t)bytes, &m)) return QmUnrelated;
    if (m.type != QCOM_QMI_RESPONSE) return QmUnrelated;
    if (!s->pending || m.transaction != s->pending_transaction || m.message != s->pending_message)
        return QmUnrelated;
    s->pending = 0;
    s->now_ms = now;
    s->message = m.message;
    s->timeouts = 0;
    memset(&s->last_reply, 0, sizeof s->last_reply);
    const uint8_t *result = qcom_qmi_tlv(&m, 0x02, &size);
    uint16_t status = 0, error = 0;
    if (!result || size < 4u) {
        s->failed = 1;
        s->phase = QmWdsSessionFailed;
        s->result = EIO;
        return QmProtocolError;
    }
    status = qm_wds_rd16(result);
    error = qm_wds_rd16(result + 2);
    s->last_reply.error = error;
    qm_wds_parse_call_end(&s->last_reply, &m);
    if (status || error) {
        s->failed = 1;
        s->phase = QmWdsSessionFailed;
        s->result = QmRemoteError;
        return QmRemoteError;
    }
    switch (m.message) {
    case QmWdsBindMux:
        s->step = QmWdsStepBindSub;
        return 0;
    case QmWdsBindSubscription:
        s->step = QmWdsStepStart;
        return 0;
    case QmWdsStart:
        v = qcom_qmi_tlv(&m, 0x01, &size);
        if (!v || size < 4u || qm_wds_rd32(v) == 0xffffffffu) {
            s->failed = 1;
            s->phase = QmWdsSessionFailed;
            s->result = EIO;
            return QmProtocolError;
        }
        s->handle = qm_wds_rd32(v);
        s->started = 1;
        s->step = QmWdsStepSettings;
        return 0;
    case QmWdsSettings:
        qm_wds_parse_settings(&m, &s->settings);
        s->ready = 1;
        s->phase = QmWdsSessionReady;
        s->step = QmWdsStepDone;
        return 0;
    case QmWdsStop:
        s->stopped = 1;
        s->phase = QmWdsSessionStopped;
        s->step = QmWdsStepDone;
        return 0;
    default:
        return QmUnrelated;
    }
}

static inline void qm_wds_session_tick(QmWdsSession *s, uint64_t epoch, unsigned admitted, uint64_t now)
{
    if (!s || s->epoch != epoch || !admitted) return;
    s->now_ms = now;
    if (!s->pending || !s->sent_ms) return;
    if (now < s->sent_ms || now - s->sent_ms < QM_WDS_REQUEST_TIMEOUT_MS) return;
    s->pending = 0;
    s->timeouts++;
    if (s->timeouts >= QM_WDS_REQUEST_RETRIES) {
        s->failed = 1;
        s->phase = QmWdsSessionFailed;
        s->result = QmTimeoutError;
    }
}

/* Arm Stop Network.  Returns 0 when a stop request should be emitted by the
 * next qm_wds_session_next call, nonzero when no stop can/should be sent. */
static inline int qm_wds_session_stop(QmWdsSession *s, uint64_t epoch, unsigned admitted, uint64_t now)
{
    if (!s || s->epoch != epoch || !admitted || s->stop_attempted || s->failed || s->stopped || !s->handle)
        return -1;
    s->stop_attempted = 1;
    s->pending = 0;
    s->step = QmWdsStepStop;
    s->phase = QmWdsSessionStopping;
    s->now_ms = now;
    return 0;
}

static inline void qm_wds_session_peer_lost(QmWdsSession *s)
{
    if (!s) return;
    s->pending = 0;
    s->failed = 1;
    s->uncertain = 1;
    s->phase = QmWdsSessionFailed;
    s->result = ECONNRESET;
}

/* Decode a WDS Packet Service Status indication (0x22).  Returns 0 and fills
 * status for a valid indication, nonzero otherwise.  The transaction argument
 * exists only to match the xigua call site (indications carry transaction 0). */
static inline int qm_wds_packet_status_decode(uint16_t transaction, const uint8_t *data, size_t bytes,
                                              QmWdsPacketStatus *status)
{
    QcomQmiMessage m;
    uint32_t size = 0;
    const uint8_t *v;
    (void)transaction;
    if (!status || !data) return -1;
    memset(status, 0, sizeof *status);
    if (qcom_qmi_parse(data, (uint32_t)bytes, &m)) return -1;
    if (m.type != QCOM_QMI_INDICATION || m.message != QmWdsStatus) return -1;
    v = qcom_qmi_tlv(&m, 0x01, &size);
    if (!v || size < 2u) return -1;
    status->state = v[0];
    status->reconfigure = v[1];
    if ((v = qcom_qmi_tlv(&m, 0x10, &size)) && size >= 2u) status->call_end = qm_wds_rd16(v);
    if ((v = qcom_qmi_tlv(&m, 0x11, &size)) && size >= 4u) {
        status->verbose_type = qm_wds_rd16(v);
        status->verbose_reason = (int16_t)qm_wds_rd16(v + 2);
    }
    return 0;
}

#endif /* QCOM_MODEM_WDS_SESSION_H */
