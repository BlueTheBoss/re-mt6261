#include <stddef.h>
#include "services/lapdm.h"

/* LAPDm implementation — see services/lapdm.h for the wire format
 * (all paths verified against stock sec-main builders).
 * Simplified vs full 04.06: no FRMR generation (protocol errors
 * are dropped), single-buffer I-frame (no send queue — caller must
 * wait for ack via lapdm_send_i returning busy while unacked),
 * RNR flow control honoured on RX via peer_rnr flag below. */

#define LAPDM_T200_MS   1000u
#define LAPDM_N200_MAX  4u

static uint8_t lapdm_pad_byte(const lapdm_ctx_t *ctx) {
    if (ctx->random_pad == 0u) return 0x2Bu;
    /* xorshift PRNG stand-in for stock's rand fill (identity of the
     * stock source, ALICE 0x103271FD, is unconfirmed). */
    static uint32_t rng = 0x12345678u;
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return (uint8_t)(rng >> 24);
}

static uint32_t lapdm_emit(lapdm_ctx_t *ctx, uint8_t addr, uint8_t ctrl,
                           const uint8_t *info, uint32_t info_len) {
    uint8_t frame[23];
    uint32_t max_info = (ctx->total_len >= 3u) ? (uint32_t)ctx->total_len - 3u : 0u;
    if (info_len > max_info) return 0u;
    frame[0] = addr;
    frame[1] = ctrl;
    frame[2] = (uint8_t)((info_len << 2) | 1u);
    for (uint32_t i = 0; i < info_len; i++) frame[3u + i] = info[i];
    uint32_t total = ctx->total_len;
    if (total < 3u + info_len) total = 3u + info_len;
    if (total > 23u) total = 23u;
    for (uint32_t i = 3u + info_len; i < total; i++) {
        frame[i] = lapdm_pad_byte(ctx);
    }
    ctx->send(frame, total, ctx->priv);
    return total;
}

static uint8_t lapdm_addr(const lapdm_ctx_t *ctx, uint8_t cr) {
    return (uint8_t)((ctx->sapi << 2) | (cr << 1) | 1u);
}

void lapdm_init(lapdm_ctx_t *ctx, uint8_t sapi, uint8_t total_len,
                uint8_t random_pad, lapdm_send_fn send, void *priv) {
    if (ctx == NULL) return;
    ctx->sapi = sapi;
    ctx->state = LAPDM_IDLE;
    ctx->vs = 0u;
    ctx->vr = 0u;
    ctx->va = 0u;
    ctx->peer_rnr = 0u;
    ctx->tx_valid = 0u;
    ctx->tx_len = 0u;
    ctx->t200_ms = 0u;
    ctx->n200_cnt = 0u;
    ctx->total_len = (total_len == 21u) ? 21u : 23u;
    ctx->random_pad = random_pad;
    ctx->send = send;
    ctx->priv = priv;
    ctx->ev_len = 0u;
}

static void lapdm_send_u(lapdm_ctx_t *ctx, uint8_t cr, uint8_t ctrl) {
    (void)lapdm_emit(ctx, lapdm_addr(ctx, cr), ctrl, (const uint8_t *)0, 0u);
}

void lapdm_establish(lapdm_ctx_t *ctx) {
    if (ctx == NULL || ctx->state != LAPDM_IDLE) return;
    ctx->vs = 0u;
    ctx->vr = 0u;
    ctx->va = 0u;
    ctx->peer_rnr = 0u;
    ctx->tx_valid = 0u;
    ctx->n200_cnt = 0u;
    ctx->t200_ms = 0u;
    ctx->state = LAPDM_SABM_SENT;
    lapdm_send_u(ctx, 0u, 0x3Fu);          /* SABM, P=1 */
}

void lapdm_release(lapdm_ctx_t *ctx) {
    if (ctx == NULL || ctx->state == LAPDM_IDLE) return;
    ctx->state = LAPDM_DISC_SENT;
    ctx->t200_ms = 0u;
    ctx->n200_cnt = 0u;
    lapdm_send_u(ctx, 0u, 0x53u);          /* DISC, P=1 */
}

/* Emit an I-frame and retain a verbatim copy in ctx->tx_buf for
 * T200 retransmit / REJ resend. Returns frame length or 0. */
static uint32_t lapdm_emit_keep(lapdm_ctx_t *ctx, uint8_t addr, uint8_t ctrl,
                                const uint8_t *info, uint32_t info_len) {
    uint8_t frame[23];
    uint32_t max_info = (ctx->total_len >= 3u) ? (uint32_t)ctx->total_len - 3u : 0u;
    if (info_len > max_info) return 0u;
    frame[0] = addr;
    frame[1] = ctrl;
    frame[2] = (uint8_t)((info_len << 2) | 1u);
    for (uint32_t i = 0; i < info_len; i++) frame[3u + i] = info[i];
    uint32_t total = ctx->total_len;
    for (uint32_t i = 3u + info_len; i < total; i++) {
        frame[i] = lapdm_pad_byte(ctx);
    }
    for (uint32_t i = 0; i < total; i++) ctx->tx_buf[i] = frame[i];
    ctx->tx_len = (uint8_t)total;
    ctx->tx_valid = 1u;
    ctx->send(frame, total, ctx->priv);
    return total;
}

int lapdm_send_i(lapdm_ctx_t *ctx, const uint8_t *data, uint32_t len) {
    if (ctx == NULL || (len > 0u && data == NULL) || ctx->send == NULL) return -1;
    if (ctx->state != LAPDM_CONNECTED) return -1;
    uint32_t max_info = (ctx->total_len >= 3u) ? (uint32_t)ctx->total_len - 3u : 0u;
    if (len > max_info) return -2;
    if (ctx->peer_rnr) return -4;
    if (ctx->vs != ctx->va) return -3; /* single-buffer: wait for ack */
    uint8_t ctrl = (uint8_t)(((ctx->vr & 7u) << 5) | ((ctx->vs & 7u) << 1));
    uint32_t n = lapdm_emit_keep(ctx, lapdm_addr(ctx, 0u), ctrl, data, len);
    if (n == 0u) return -2;
    ctx->vs = (uint8_t)((ctx->vs + 1u) & 7u);
    ctx->t200_ms = 0u;
    ctx->n200_cnt = 0u;
    return 0;
}

int lapdm_send_ui(lapdm_ctx_t *ctx, const uint8_t *data, uint32_t len) {
    if (ctx == NULL || (len > 0u && data == NULL) || ctx->send == NULL) return -1;
    uint32_t max_info = (ctx->total_len >= 3u) ? (uint32_t)ctx->total_len - 3u : 0u;
    if (len > max_info) return -2;
    return lapdm_emit(ctx, lapdm_addr(ctx, 0u), 0x03u, data, len) ? 0 : -1;
}

static int lapdm_nr_valid(const lapdm_ctx_t *ctx, uint8_t nr) {
    /* Nr must lie within [va, vs] modulo 8. */
    uint8_t span = (uint8_t)((ctx->vs - ctx->va) & 7u);
    uint8_t off = (uint8_t)((nr - ctx->va) & 7u);
    return off <= span;
}

lapdm_ev_t lapdm_rx(lapdm_ctx_t *ctx, const uint8_t *frame, uint32_t len) {
    if (ctx == NULL || frame == NULL) return LAPDM_EV_NONE;
    ctx->ev_len = 0u;
    if (len < 3u) return LAPDM_EV_NONE;
    uint8_t addr = frame[0];
    uint8_t ctrl = frame[1];
    if (((addr >> 2) & 7u) != ctx->sapi) return LAPDM_EV_NONE;
    uint32_t info_len = (uint32_t)(frame[2] >> 2);
    uint32_t max_info = (ctx->total_len >= 3u) ? (uint32_t)ctx->total_len - 3u : 0u;
    if (info_len > max_info || 3u + info_len > len) {
        return LAPDM_EV_NONE;   /* malformed: drop silently */
    }

    if ((ctrl & 1u) == 0u) {
        if (ctx->state != LAPDM_CONNECTED) return LAPDM_EV_NONE;
        /* I-frame: Ns bits[3:1], Nr bits[7:5]. */
        uint8_t ns = (ctrl >> 1) & 7u;
        uint8_t nr = (ctrl >> 5) & 7u;
        if (!lapdm_nr_valid(ctx, nr)) return LAPDM_EV_NONE;
        if (nr != ctx->va) ctx->t200_ms = 0u;
        ctx->va = nr;
        if (nr == ctx->vs) ctx->tx_valid = 0u;
        ctx->peer_rnr = 0u;
        if (ns != ctx->vr) {
            uint8_t rr = (uint8_t)((ctx->vr << 5) | 1u);
            (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), rr, (const uint8_t *)0, 0u);
            return LAPDM_EV_NONE;
        }
        for (uint32_t i = 0; i < info_len; i++) ctx->ev_buf[i] = frame[3u + i];
        ctx->ev_len = (uint8_t)info_len;
        ctx->vr = (uint8_t)((ctx->vr + 1u) & 7u);
        uint8_t rr = (uint8_t)(((ctx->vr & 7u) << 5) | 1u);
        (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), rr, (const uint8_t *)0, 0u);
        return LAPDM_EV_I_FRAME;
    }
    if ((ctrl & 3u) == 1u) {
        if (ctx->state != LAPDM_CONNECTED || info_len != 0u) return LAPDM_EV_NONE;
        /* S-frame: low5 = RR 00001, RNR 00101, REJ 01001. */
        uint8_t nr = (ctrl >> 5) & 7u;
        uint8_t kind = ctrl & 0x1Fu;
        if (!lapdm_nr_valid(ctx, nr)) return LAPDM_EV_NONE;
        if (kind == 0x09u) {   /* REJ */
            ctx->peer_rnr = 0u;
            if (nr != ctx->va) ctx->t200_ms = 0u;
            ctx->va = nr;
            if (nr == ctx->vs) {
                ctx->tx_valid = 0u;
            } else if (ctx->tx_valid && ctx->send != NULL) {
                ctx->vs = nr;
                ctx->send(ctx->tx_buf, ctx->tx_len, ctx->priv);
                ctx->vs = (uint8_t)((ctx->vs + 1u) & 7u);
                ctx->t200_ms = 0u;
            }
            return LAPDM_EV_NONE;
        }
        if (nr != ctx->va) ctx->t200_ms = 0u;
        ctx->va = nr;
        if (nr == ctx->vs) ctx->tx_valid = 0u;
        ctx->peer_rnr = (kind == 0x05u) ? 1u : 0u;
        return LAPDM_EV_NONE;
    }
    /* U-frames. */
    uint8_t f_bit = (uint8_t)(ctrl & 0x10u);
    switch (ctrl & 0xEFu) {   /* mask P/F bit (0x10) */
    case 0x03u:               /* UI */
        for (uint32_t i = 0; i < info_len; i++) ctx->ev_buf[i] = frame[3u + i];
        ctx->ev_len = (uint8_t)info_len;
        return LAPDM_EV_UI_FRAME;
    case 0x63u:               /* UA */
        if (info_len != 0u) return LAPDM_EV_NONE;
        if (ctx->state == LAPDM_SABM_SENT) {
            ctx->state = LAPDM_CONNECTED;
            ctx->n200_cnt = 0u;
            ctx->tx_valid = 0u;
            ctx->peer_rnr = 0u;
            return LAPDM_EV_ESTAB;
        }
        if (ctx->state == LAPDM_DISC_SENT) {
            ctx->state = LAPDM_IDLE;
            ctx->tx_valid = 0u;
            ctx->peer_rnr = 0u;
            return LAPDM_EV_REL;
        }
        return LAPDM_EV_NONE;
    case 0x0Fu:               /* DM */
        if (info_len != 0u) return LAPDM_EV_NONE;
        ctx->state = LAPDM_IDLE;
        ctx->tx_valid = 0u;
        ctx->peer_rnr = 0u;
        return LAPDM_EV_DISC;
    case 0x43u:               /* DISC from peer: reply UA with F=P, link down */
        if (info_len != 0u) return LAPDM_EV_NONE;
        (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), (uint8_t)(0x63u | f_bit), (const uint8_t *)0, 0u);
        ctx->state = LAPDM_IDLE;
        ctx->tx_valid = 0u;
        ctx->peer_rnr = 0u;
        return LAPDM_EV_DISC;
    case 0x2Fu:               /* SABM: reply UA with F=P */
        if (info_len != 0u) return LAPDM_EV_NONE;
        (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), (uint8_t)(0x63u | f_bit), (const uint8_t *)0, 0u);
        ctx->state = LAPDM_CONNECTED;
        ctx->vs = 0u;
        ctx->vr = 0u;
        ctx->va = 0u;
        ctx->tx_valid = 0u;
        ctx->peer_rnr = 0u;
        return LAPDM_EV_ESTAB;
    default:
        return LAPDM_EV_NONE;
    }
}

void lapdm_tick(lapdm_ctx_t *ctx, uint32_t elapsed_ms) {
    if (ctx == NULL) return;
    ctx->t200_ms += elapsed_ms;
    if (ctx->state == LAPDM_SABM_SENT || ctx->state == LAPDM_DISC_SENT) {
        if (ctx->t200_ms >= LAPDM_T200_MS) {
            ctx->t200_ms = 0u;
            if (ctx->n200_cnt < LAPDM_N200_MAX) {
                ctx->n200_cnt++;
                lapdm_send_u(ctx, 0u, ctx->state == LAPDM_SABM_SENT ? 0x3Fu : 0x53u);
            } else {
                ctx->state = LAPDM_IDLE;
                ctx->tx_valid = 0u;
            }
        }
    } else if (ctx->state == LAPDM_CONNECTED && ctx->tx_valid) {
        if (ctx->t200_ms >= LAPDM_T200_MS) {
            ctx->t200_ms = 0u;
            if (ctx->n200_cnt < LAPDM_N200_MAX) {
                ctx->n200_cnt++;
                if (ctx->send != NULL) {
                    ctx->send(ctx->tx_buf, ctx->tx_len, ctx->priv);   /* resend I-frame */
                }
            } else {
                lapdm_send_u(ctx, 1u, 0x0Fu);   /* DM response: give up */
                ctx->state = LAPDM_IDLE;
                ctx->tx_valid = 0u;
            }
        }
    }
}
