/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NX729J owner-side IMSDCM service (see Nx729jImsDcm.h).
 *
 * Ported behavior from QcomSdx70Baseband/owner/XiguaImsDcmBearer.inc and
 * XiguaImsDcmActivation.h onto NX's QcomQrtr transport.  Timing values match
 * the xigua owner (15 s prepare window, 95 s stop lead before an owner
 * deadline, 190 s setup lead); with no owner deadline (NX has none) only the
 * 15 s prepare window applies.  On a valid Deactivate Request the slot is
 * closed and the modem receives a PDP Activate indication carrying the
 * abort error, matching the libqmi/openimsd deactivation wire sequence.
 */
#include "Nx729jImsDcm.h"

#include <string.h>

#define IM_DCM_STOP_LEAD_MS 95000ull
#define IM_DCM_SETUP_LEAD_MS (IM_DCM_STOP_LEAD_MS + 95000ull)
#define IM_DCM_PREPARE_MS 15000ull

static void imsdcm_trace(Nx729jImsDcm *s, const char *event, unsigned slot,
                         unsigned a, unsigned b, unsigned c)
{
    if (s && s->trace) s->trace(s->trace_context, event, slot, a, b, c);
}

static int imsdcm_has_time(const Nx729jImsDcm *s, uint64_t now, uint64_t lead)
{
    if (!s->deadline_ms) return 1;
    return s->deadline_ms > now && s->deadline_ms - now > lead;
}

static unsigned imsdcm_append_dec(char *out, unsigned cap, unsigned used, unsigned value)
{
    char tmp[10];
    unsigned n = 0;
    if (value == 0u) tmp[n++] = '0';
    while (value) {
        tmp[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (n) {
        if (used + 1u >= cap) return 0;
        out[used++] = tmp[--n];
    }
    return used;
}

static unsigned imsdcm_append_hex(char *out, unsigned cap, unsigned used, unsigned value)
{
    static const char digits[] = "0123456789abcdef";
    char tmp[4];
    unsigned n = 0;
    if (value == 0u) tmp[n++] = '0';
    while (value) {
        tmp[n++] = digits[value & 0xfu];
        value >>= 4;
    }
    while (n) {
        if (used + 1u >= cap) return 0;
        out[used++] = tmp[--n];
    }
    return used;
}

static unsigned imsdcm_format_ipv4(char *out, unsigned cap, const uint8_t ip[4])
{
    unsigned used = 0;
    for (unsigned i = 0; i < 4u; ++i) {
        if (i) {
            if (used + 1u >= cap) return 0;
            out[used++] = '.';
        }
        used = imsdcm_append_dec(out, cap, used, ip[i]);
        if (!used) return 0;
    }
    return used;
}

static unsigned imsdcm_format_ipv6(char *out, unsigned cap, const uint8_t ip[16])
{
    unsigned used = 0;
    for (unsigned i = 0; i < 8u; ++i) {
        if (i) {
            if (used + 1u >= cap) return 0;
            out[used++] = ':';
        }
        const unsigned group = ((unsigned)ip[i * 2u] << 8) | ip[i * 2u + 1u];
        used = imsdcm_append_hex(out, cap, used, group);
        if (!used) return 0;
    }
    return used;
}

static int imsdcm_reply(Nx729jImsDcm *s, QcomQrtr *q, uint32_t local, uint32_t node, uint32_t from,
                        const QcomQmiMessage *m, uint16_t error, uint8_t pdp_id, uint32_t instance,
                        const Nx729jImsDcmActivation *activation)
{
    uint8_t reply[64];
    unsigned used = qm_wds_hdr(reply, sizeof reply, QCOM_QMI_RESPONSE, m->transaction, m->message);
    if (!used) return -1;
    used = qm_wds_tlv_u32(reply, sizeof reply, used, 0x02,
                          error ? (1u | ((uint32_t)error << 16)) : 0u);
    if (!used) return -1;
    if (!error && activation) {
        used = qm_wds_tlv_u8(reply, sizeof reply, used, 0x10, pdp_id);
        if (used) used = qm_wds_tlv_u32(reply, sizeof reply, used, 0x11, activation->sequence);
        if (used) used = qm_wds_tlv_u32(reply, sizeof reply, used, 0x12, activation->instance);
    } else if (!error && m->message == NX729J_IMSDCM_DCM_DEACTIVATE) {
        used = qm_wds_tlv_u8(reply, sizeof reply, used, 0x10, pdp_id);
        if (used) used = qm_wds_tlv_u32(reply, sizeof reply, used, 0x11, instance);
    }
    if (!used) return -1;
    used = qm_wds_finish(reply, used);
    if (!used) return -1;
    if (qcom_qrtr_send_data(q, local, node, from, reply, used)) {
        if (s) s->errors++;
        return -1;
    }
    return 0;
}

static int imsdcm_indicate(Nx729jImsDcm *s, QcomQrtr *q, Nx729jImsDcmPdp *p)
{
    char address[48];
    uint8_t packet[96];
    const uint8_t pdp_id = (uint8_t)(p->slot_index + 1u);
    unsigned used = qm_wds_hdr(packet, sizeof packet, QCOM_QMI_INDICATION, (uint16_t)pdp_id,
                               NX729J_IMSDCM_DCM_ACTIVATE);
    if (!used) return -1;
    used = qm_wds_tlv_u32(packet, sizeof packet, used, 0x02,
                          p->failure ? (1u | ((uint32_t)p->failure << 16)) : 0u);
    if (used) used = qm_wds_tlv_u8(packet, sizeof packet, used, 0x01, pdp_id);
    if (used) used = qm_wds_tlv_u32(packet, sizeof packet, used, 0x10, p->sequence);
    if (!used) return -1;
    if (!p->failure) {
        const unsigned len = p->ip_family == 6u
            ? imsdcm_format_ipv6(address, sizeof address, p->wds.settings.ipv6)
            : imsdcm_format_ipv4(address, sizeof address, p->wds.settings.ipv4);
        if (!len || len >= sizeof address - 5u) return -1;
        uint8_t value[48];
        qm_wds_wr32(value, p->ip_family == 6u ? 1u : 0u);
        value[4] = (uint8_t)len;
        memcpy(value + 5, address, len);
        used = qm_wds_tlv_bytes(packet, sizeof packet, used, 0x11, value, 5u + len);
        if (!used) return -1;
    }
    used = qm_wds_tlv_u32(packet, sizeof packet, used, 0x12, p->instance);
    if (!used) return -1;
    used = qm_wds_finish(packet, used);
    if (!used) return -1;
    if (qcom_qrtr_send_data(q, p->dcm_port, p->requester_node, p->requester_port, packet, used)) {
        s->errors++;
        return -1;
    }
    s->indications++;
    imsdcm_trace(s, "imsdcm indication", p->slot_index + 1u, p->failure, p->ip_family, p->instance);
    return 0;
}

static void imsdcm_report_link(Nx729jImsDcm *s, Nx729jImsDcmPdp *p, int up)
{
    if (!s->link) {
        p->linked = up ? 1u : 0u;
        return;
    }
    Nx729jImsDcmLink link;
    memset(&link, 0, sizeof link);
    link.slot = p->slot_index;
    link.up = up ? 1u : 0u;
    link.family = p->ip_family;
    if (up) {
        memcpy(link.ipv4, p->wds.settings.ipv4, 4u);
        memcpy(link.gateway4, p->wds.settings.gateway4, 4u);
        memcpy(link.mask4, p->wds.settings.mask4, 4u);
        memcpy(link.ipv6, p->wds.settings.ipv6, 16u);
        link.prefix6 = p->wds.settings.prefix6;
        link.mtu = p->wds.settings.mtu ? p->wds.settings.mtu : 1500u;
        if (!p->wds.settings.prefix6) link.prefix6 = 64u;
    }
    s->link(s->link_context, &link);
    p->linked = up ? 1u : 0u;
}

static void imsdcm_release_slot(Nx729jImsDcm *s, Nx729jImsDcmPdp *p)
{
    if (p->linked) imsdcm_report_link(s, p, 0);
    if (p->wds.local && p->wds.epoch && s->qrtr)
        (void)qcom_qrtr_del_client(s->qrtr, p->wds.local);
    memset(p, 0, sizeof *p);
}

static int imsdcm_deactivate_request(Nx729jImsDcm *s, QcomQrtr *q, uint32_t local,
                                     uint32_t node, uint32_t from, const QcomQmiMessage *m)
{
    uint32_t size = 0;
    const uint8_t *id = qcom_qmi_tlv(m, 0x01, &size);
    if (!id || size != 1u || *id < 1u || *id > NX729J_IMSDCM_SLOTS) {
        (void)imsdcm_reply(s, q, local, node, from, m, NX729J_IMS_ERR_INVALID, 0, 0, NULL);
        return 1;
    }
    Nx729jImsDcmPdp *p = &s->pdp[*id - 1u];
    if (!p->accepted || node != p->requester_node || from != p->requester_port) {
        (void)imsdcm_reply(s, q, local, node, from, m, NX729J_IMS_ERR_INVALID, 0, 0, NULL);
        return 1;
    }
    const uint8_t *instance = qcom_qmi_tlv(m, 0x10, &size);
    if (instance) {
        if (size != 4u || nx_imsdcm_word(instance) != p->instance) {
            (void)imsdcm_reply(s, q, local, node, from, m, NX729J_IMS_ERR_INVALID, 0, 0, NULL);
            return 1;
        }
    }
    if (imsdcm_reply(s, q, local, node, from, m, 0, *id, p->instance, NULL))
        p->closing = 1;
    /* The modem asked for the IMS PDN to go down: stop WDS and report the
     * connection down with an Activate indication once the bearer is gone. */
    p->closing = 1;
    if (!p->failure) p->failure = NX729J_IMS_ERR_ABORTED;
    p->indicated = 0;
    imsdcm_trace(s, "imsdcm deactivate", *id, p->instance, 0, 0);
    return 1;
}

static int imsdcm_activate_request(Nx729jImsDcm *s, QcomQrtr *q, uint32_t local,
                                   uint32_t node, uint32_t from, const QcomQmiMessage *m)
{
    Nx729jImsDcmActivation activation;
    memset(&activation, 0, sizeof activation);
    if (!nx729j_imsdcm_activate(m, &activation) || activation.optional_fields != 15u) {
        (void)imsdcm_reply(s, q, local, node, from, m, NX729J_IMS_ERR_MISSING, 0, 0, NULL);
        return 1;
    }
    const uint32_t profile = activation.profile & 0xffffu;
    const uint32_t profile_type = activation.profile >> 16;
    const int ims = activation.apn_bytes == 3u &&
        (activation.apn[0] | 0x20u) == 'i' &&
        (activation.apn[1] | 0x20u) == 'm' &&
        (activation.apn[2] | 0x20u) == 's';
    if (!ims || activation.apn_type != 0u || (activation.rat != 1u && activation.rat != 2u) ||
        activation.ip_family > 1u || !profile || profile > 255u ||
        (profile_type && profile_type != 0xffffu) ||
        activation.subscription >= NX729J_IMSDCM_SLOTS ||
        activation.sim_slot != activation.subscription + 1u ||
        (activation.instance != 1u && activation.instance != 2u && activation.instance != 3u)) {
        imsdcm_trace(s, "imsdcm unsupported", 0, (unsigned)ims, activation.apn_bytes,
                     (activation.rat << 16) | (activation.ip_family << 8) | activation.subscription);
        (void)imsdcm_reply(s, q, local, node, from, m, NX729J_IMS_ERR_UNSUPPORTED, 0, 0, NULL);
        return 1;
    }
    const unsigned slot = activation.subscription;
    const uint8_t pdp_id = (uint8_t)(slot + 1u);
    Nx729jImsDcmPdp *p = &s->pdp[slot];
    if (p->accepted && p->completed && p->indicated)
        imsdcm_release_slot(s, p);
    if (p->accepted) {
        const int duplicate = !p->completed && !p->closing &&
            node == p->requester_node && from == p->requester_port &&
            activation.sequence == p->sequence && activation.instance == p->instance &&
            profile == p->profile && (activation.ip_family ? 6u : 4u) == p->ip_family;
        (void)imsdcm_reply(s, q, local, node, from, m, duplicate ? 0u : NX729J_IMS_ERR_BUSY,
                           duplicate ? pdp_id : 0u, 0,
                           duplicate ? &activation : NULL);
        return 1;
    }
    const uint64_t now = s->now_ms;
    if (!imsdcm_has_time(s, now, IM_DCM_SETUP_LEAD_MS)) {
        (void)imsdcm_reply(s, q, local, node, from, m, NX729J_IMS_ERR_NO_NETWORK, 0, 0, NULL);
        return 1;
    }
    if (imsdcm_reply(s, q, local, node, from, m, 0, pdp_id, 0, &activation))
        return 1;
    memset(p, 0, sizeof *p);
    p->accepted = 1;
    p->slot_index = (uint8_t)slot;
    p->dcm_port = local;
    p->requester_node = node;
    p->requester_port = from;
    p->sequence = activation.sequence;
    p->instance = activation.instance;
    p->ip_family = (uint8_t)(activation.ip_family ? 6u : 4u);
    p->profile = (uint8_t)profile;
    p->prepare_by = now + IM_DCM_PREPARE_MS;
    imsdcm_trace(s, "imsdcm accept", slot + 1u, p->profile, p->ip_family,
                 NX729J_IMSDCM_MUX_BASE + slot);
    return 1;
}

static void imsdcm_poll_one(Nx729jImsDcm *s, unsigned slot)
{
    Nx729jImsDcmPdp *p = &s->pdp[slot];
    QmWdsSession *w = &p->wds;
    if (!p->accepted) return;
    if (p->completed && p->indicated) {
        imsdcm_release_slot(s, p);
        return;
    }
    QcomQrtr *q = s->qrtr;
    if (!q) return;
    const uint64_t now = s->now_ms;
    const uint64_t epoch = s->epoch;
    const int wds_index = qcom_qrtr_find_remote(q, 1u);
    if (!w->epoch && !p->completed && !p->closing) {
        if (now >= p->prepare_by || !imsdcm_has_time(s, now, IM_DCM_SETUP_LEAD_MS)) {
            p->failure = NX729J_IMS_ERR_NO_NETWORK;
            p->completed = 1;
        } else if (epoch && wds_index >= 0 && q->remote[wds_index].node == p->requester_node) {
            const uint32_t local = NX729J_IMSDCM_WDS_PORT_BASE + slot;
            QmWdsConfig config;
            memset(&config, 0, sizeof config);
            config.subscription = slot + 1u;
            config.endpoint_type = 4u;
            config.interface_number = 1u;
            config.mux_id = (uint8_t)(NX729J_IMSDCM_MUX_BASE + slot);
            config.ip_family = p->ip_family;
            config.technology_preference = 1u;
            config.call_type_present = 1u;
            config.call_type = 1u;
            config.profile_index = p->profile;
            if (qm_wds_session_begin(w, &config, epoch, local, q->remote[wds_index].node,
                                     q->remote[wds_index].port,
                                     (uint16_t)(0x8300u + slot * 0x100u), now) ||
                qm_wds_session_require_connected(w)) {
                p->failure = NX729J_IMS_ERR_INTERNAL;
                p->completed = 1;
            } else {
                imsdcm_trace(s, "imsdcm wds begin", slot + 1u, local,
                             q->remote[wds_index].node, q->remote[wds_index].port);
            }
        }
    }
    if (w->epoch && !p->completed) {
        if (w->epoch != epoch || wds_index < 0 ||
            q->remote[wds_index].node != w->node || q->remote[wds_index].port != w->port) {
            qm_wds_session_peer_lost(w);
            p->failure = NX729J_IMS_ERR_ABORTED;
            p->completed = 1;
            imsdcm_trace(s, "imsdcm peer lost", slot + 1u, w->local, w->node, w->port);
        } else {
            qm_wds_session_tick(w, epoch, 1u, now);
            if (w->failed && !p->failure) p->failure = NX729J_IMS_ERR_CALL_FAILED;
            if (w->failed || !imsdcm_has_time(s, now, IM_DCM_STOP_LEAD_MS))
                p->closing = 1;
            if (p->closing && !w->pending) {
                if (!w->handle || w->stop_attempted || qm_wds_session_stop(w, epoch, 1u, now))
                    p->completed = 1;
            }
            if (!p->completed) {
                uint8_t request[160];
                const unsigned bytes = qm_wds_session_next(w, epoch, 1u, now, request, sizeof request);
                if (bytes) {
                    const int rc = qcom_qrtr_send_data(q, w->local, w->node, w->port, request, bytes) ? -1 : 0;
                    if (rc) s->errors++;
                    qm_wds_session_sent(w, epoch, 1u, rc, now);
                }
            }
        }
    } else if (p->closing && !w->epoch) {
        p->completed = 1;
    }
    if (w->ready && !p->linked && !p->completed && !p->failure)
        imsdcm_report_link(s, p, 1);
    if (!p->indicated && (w->ready || p->failure || p->completed)) {
        if (!w->ready && !p->failure) p->failure = NX729J_IMS_ERR_ABORTED;
        if (!imsdcm_indicate(s, q, p))
            p->indicated = 1;
    }
    if (p->completed && p->indicated)
        imsdcm_release_slot(s, p);
}

void nx729j_imsdcm_init(Nx729jImsDcm *s, Nx729jImsDcmLinkCallback link, void *link_context,
                        Nx729jImsDcmTraceCallback trace, void *trace_context)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->link = link;
    s->link_context = link_context;
    s->trace = trace;
    s->trace_context = trace_context;
}

void nx729j_imsdcm_set_deadline(Nx729jImsDcm *s, uint64_t deadline_ms)
{
    if (s) s->deadline_ms = deadline_ms;
}

int nx729j_imsdcm_register(Nx729jImsDcm *s, QcomQrtr *qrtr)
{
    if (!s || !qrtr) return -1;
    if (s->registered) return 0;
    s->qrtr = qrtr;
    s->enabled = 1;
    if (qcom_qrtr_add_service(qrtr, NX729J_IMSDCM_SERVICE, NX729J_IMSDCM_INSTANCE,
                              NX729J_IMSDCM_SERVICE_PORT, nx729j_imsdcm_dcm_receive, s))
        return -1;
    for (unsigned slot = 0; slot < NX729J_IMSDCM_SLOTS; ++slot) {
        if (qcom_qrtr_add_port(qrtr, NX729J_IMSDCM_WDS_PORT_BASE + slot,
                               nx729j_imsdcm_wds_receive, s)) {
            (void)qcom_qrtr_remove_port(qrtr, NX729J_IMSDCM_SERVICE_PORT);
            for (unsigned prior = 0; prior < slot; ++prior)
                (void)qcom_qrtr_remove_port(qrtr, NX729J_IMSDCM_WDS_PORT_BASE + prior);
            return -1;
        }
    }
    s->registered = 1;
    return 0;
}

void nx729j_imsdcm_dcm_receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node,
                               uint32_t from_port, const uint8_t *data, uint32_t length)
{
    Nx729jImsDcm *s = (Nx729jImsDcm *)context;
    if (!s || !s->enabled || !s->registered || !q) return;
    if (port != NX729J_IMSDCM_SERVICE_PORT) return;
    if (node != q->remote_node || !from_port || from_port == QCOM_QRTR_PORT_CTRL) return;
    if (!data) return;
    QcomQmiMessage message;
    if (qcom_qmi_parse(data, length, &message)) return;
    if (message.type != QCOM_QMI_REQUEST || message.length != length - QCOM_QMI_HEADER) return;
    if (message.message == NX729J_IMSDCM_DCM_ACTIVATE) {
        s->activate_requests++;
        (void)imsdcm_activate_request(s, q, port, node, from_port, &message);
        return;
    }
    if (message.message == NX729J_IMSDCM_DCM_DEACTIVATE) {
        s->deactivate_requests++;
        (void)imsdcm_deactivate_request(s, q, port, node, from_port, &message);
        return;
    }
    if (imsdcm_reply(s, q, port, node, from_port, &message, NX729J_IMS_ERR_UNSUPPORTED, 0, 0, NULL))
        s->errors++;
    imsdcm_trace(s, "imsdcm unknown", 0, message.message, message.transaction, 0);
}

void nx729j_imsdcm_wds_receive(void *context, QcomQrtr *q, uint32_t port, uint32_t node,
                               uint32_t from_port, const uint8_t *data, uint32_t length)
{
    (void)q;
    Nx729jImsDcm *s = (Nx729jImsDcm *)context;
    if (!s || !s->enabled || !s->registered || !data) return;
    if (port < NX729J_IMSDCM_WDS_PORT_BASE) return;
    const uint32_t slot = port - NX729J_IMSDCM_WDS_PORT_BASE;
    if (slot >= NX729J_IMSDCM_SLOTS) return;
    Nx729jImsDcmPdp *p = &s->pdp[slot];
    QmWdsSession *w = &p->wds;
    if (p->completed || !w->epoch || port != w->local || node != w->node || from_port != w->port)
        return;
    if (length >= QCOM_QMI_HEADER && data[0] == QCOM_QMI_INDICATION) {
        QmWdsPacketStatus status;
        if (w->ready && !qm_wds_packet_status_decode(0, data, length, &status) &&
            (status.state != 2u || status.reconfigure)) {
            p->closing = 1;
            imsdcm_trace(s, "imsdcm status down", slot + 1u, status.state, status.reconfigure,
                         status.call_end);
        }
        return;
    }
    if (s->epoch != w->epoch) return;
    const int rc = qm_wds_session_receive(w, s->epoch, 1u, port, node, from_port, data, length, s->now_ms);
    if (rc == QmUnrelated) return;
    s->wds_replies++;
    imsdcm_trace(s, "imsdcm wds reply", slot + 1u, w->message, (unsigned)rc, w->last_reply.error);
    if (rc && !p->indicated)
        p->failure = (rc == QmRemoteError && w->last_reply.error)
            ? w->last_reply.error : NX729J_IMS_ERR_CALL_FAILED;
    if (rc) s->errors++;
}

void nx729j_imsdcm_poll(Nx729jImsDcm *s, uint64_t now_ms)
{
    if (!s || !s->enabled || !s->registered || !s->qrtr) return;
    s->now_ms = now_ms;
    s->epoch = s->qrtr->hello_received ? 1u : 0u;
    for (unsigned slot = 0; slot < NX729J_IMSDCM_SLOTS; ++slot)
        imsdcm_poll_one(s, slot);
}
