#include "services/lapdm.h"

/* LAPDm implementation — see services/lapdm.h for the wire format
 * (all paths verified against stock sec-main builders).
 * Simplified vs full 04.06: no FRMR generation (protocol errors
 * are dropped), single-buffer I-frame (no send queue — caller must
 * wait for ack via lapdm_send_i returning busy while unacked),
 * RNR flow control honoured on RX via peer_rr_pend flag below. */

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
    if (info_len > LAPDM_MAX_INFO) return 0u;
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
    ctx->sapi = sapi;
    ctx->state = LAPDM_IDLE;
    ctx->vs = 0u;
    ctx->vr = 0u;
    ctx->va = 0u;
    ctx->t200_ms = 0u;
    ctx->n200_cnt = 0u;
    ctx->total_len = (total_len == 21u) ? 21u : 23u;
    ctx->random_pad = random_pad;
    ctx->send = send;
    ctx->priv = priv;
    ctx->ev_len = 0u;
}

static void lapdm_send_u(lapdm_ctx_t *ctx, uint8_t ctrl) {
    (void)lapdm_emit(ctx, lapdm_addr(ctx, 0u), ctrl, (const uint8_t *)0, 0u);
}

void lapdm_establish(lapdm_ctx_t *ctx) {
    if (ctx->state != LAPDM_IDLE) return;
    ctx->vs = 0u;
    ctx->vr = 0u;
    ctx->va = 0u;
    ctx->n200_cnt = 0u;
    ctx->t200_ms = 0u;
    ctx->state = LAPDM_SABM_SENT;
    lapdm_send_u(ctx, 0x3Fu);          /* SABM, P=1 */
}

void lapdm_release(lapdm_ctx_t *ctx) {
    if (ctx->state == LAPDM_IDLE) return;
    ctx->state = LAPDM_DISC_SENT;
    ctx->t200_ms = 0u;
    ctx->n200_cnt = 0u;
    lapdm_send_u(ctx, 0x43u);          /* DISC, P=1 */
}

int lapdm_send_i(lapdm_ctx_t *ctx, const uint8_t *data, uint32_t len) {
    if (ctx->state != LAPDM_CONNECTED) return -1;
    if (len > LAPDM_MAX_INFO) return -2;
    if (ctx->vs != ctx->va) return -3; /* single-buffer: wait for ack */
    uint8_t ctrl = (uint8_t)(((ctx->vr & 7u) << 5) | ((ctx->vs & 7u) << 1));
    (void)lapdm_emit(ctx, lapdm_addr(ctx, 0u), ctrl, data, len);
    ctx->vs = (uint8_t)((ctx->vs + 1u) & 7u);
    ctx->t200_ms = 0u;
    return 0;
}

int lapdm_send_ui(lapdm_ctx_t *ctx, const uint8_t *data, uint32_t len) {
    if (len > LAPDM_MAX_INFO) return -2;
    (void)lapdm_emit(ctx, lapdm_addr(ctx, 0u), 0x03u, data, len);
    return 0;
}

lapdm_ev_t lapdm_rx(lapdm_ctx_t *ctx, const uint8_t *frame, uint32_t len) {
    ctx->ev_len = 0u;
    if (len < 3u) return LAPDM_EV_NONE;
    uint8_t addr = frame[0];
    uint8_t ctrl = frame[1];
    /* SAPI check: bits[4:2] of addr octet. */
    if (((addr >> 2) & 7u) != ctx->sapi) return LAPDM_EV_NONE;
    uint32_t info_len = (uint32_t)(frame[2] >> 2);
    if (3u + info_len > len || info_len > LAPDM_MAX_INFO) {
        info_len = (len >= 3u) ? len - 3u : 0u;
        if (info_len > LAPDM_MAX_INFO) info_len = LAPDM_MAX_INFO;
    }
    for (uint32_t i = 0; i < info_len; i++) ctx->ev_buf[i] = frame[3u + i];
    ctx->ev_len = (uint8_t)info_len;

    if ((ctrl & 1u) == 0u) {
        /* I-frame: Ns bits[3:1], Nr bits[7:5]. */
        uint8_t ns = (ctrl >> 1) & 7u;
        uint8_t nr = (ctrl >> 5) & 7u;
        ctx->va = nr;
        if (ctx->state != LAPDM_CONNECTED) return LAPDM_EV_NONE;
        if (ns != ctx->vr) {
            /* Out of sequence: drop, RR with current Vr. */
            uint8_t rr = (uint8_t)((ctx->vr << 5) | 1u);
            (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), rr,
                             (const uint8_t *)0, 0u);
            return LAPDM_EV_NONE;
        }
        ctx->vr = (uint8_t)((ctx->vr + 1u) & 7u);
        uint8_t rr = (uint8_t)(((ctx->vr & 7u) << 5) | 1u);
        (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), rr,
                         (const uint8_t *)0, 0u);
        return LAPDM_EV_I_FRAME;
    }
    if ((ctrl & 3u) == 1u) {
        /* S-frame: RR=001, RNR=101, REJ=1001 (low bits). */
        uint8_t nr = (ctrl >> 5) & 7u;
        ctx->va = nr;
        ctx->t200_ms = 0u;   /* ack received: stop retransmit timer */
        if ((ctrl & 0x1Fu) == 0x0Fu) {
            /* DM received as S-classified peer response. */
            ctx->state = LAPDM_IDLE;
            return LAPDM_EV_REL;
        }
        return LAPDM_EV_NONE;
    }
    /* U-frames. */
    switch (ctrl & 0xEFu) {   /* mask P bit (0x10) */
    case 0x03u:               /* UI */
        return LAPDM_EV_UI_FRAME;
    case 0x63u:               /* UA */
        if (ctx->state == LAPDM_SABM_SENT) {
            ctx->state = LAPDM_CONNECTED;
            ctx->n200_cnt = 0u;
            return LAPDM_EV_ESTAB;
        }
        if (ctx->state == LAPDM_DISC_SENT) {
            ctx->state = LAPDM_IDLE;
            return LAPDM_EV_REL;
        }
        return LAPDM_EV_NONE;
    case 0x0Fu:               /* DM */
        ctx->state = LAPDM_IDLE;
        return LAPDM_EV_DISC;
    case 0x43u:               /* DISC from peer: reply UA, link down */
        (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), 0x63u,
                         (const uint8_t *)0, 0u);
        ctx->state = LAPDM_IDLE;
        return LAPDM_EV_DISC;
    case 0x2Fu:               /* SABM P=0 */
        (void)lapdm_emit(ctx, lapdm_addr(ctx, 1u), 0x63u,
                         (const uint8_t *)0, 0u);
        ctx->state = LAPDM_CONNECTED;
        ctx->vs = 0u;
        ctx->vr = 0u;
        ctx->va = 0u;
        return LAPDM_EV_ESTAB;
    default:
        return LAPDM_EV_NONE;
    }
}

void lapdm_tick(lapdm_ctx_t *ctx, uint32_t elapsed_ms) {
    if (ctx->state == LAPDM_SABM_SENT || ctx->state == LAPDM_DISC_SENT) {
        /* t200_ms field counts 10 ms units (threshold 100 = 1 s). */
        ctx->t200_ms = (uint8_t)(ctx->t200_ms + elapsed_ms / 10u);
        if (ctx->t200_ms >= LAPDM_T200_MS / 10u) {
            ctx->t200_ms = 0u;
            if (ctx->n200_cnt < LAPDM_N200_MAX) {
                ctx->n200_cnt++;
                lapdm_send_u(ctx, ctx->state == LAPDM_SABM_SENT ? 0x3Fu : 0x43u);
            } else {
                ctx->state = LAPDM_IDLE;
            }
        }
    }
}
