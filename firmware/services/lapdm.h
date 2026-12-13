#ifndef SERVICES_LAPDM_H
#define SERVICES_LAPDM_H

#include <stdint.h>

/* GSM LAPDm (04.06) — datalink layer, implemented against the
 * stock sec-main builders located by RE (docs/STOCK_RE.md §14.2 /
 * overnight log): generic formatter sec+0xA43A0, UI sender
 * sec+0xEE04, SABM/DISC builder sec+0x62304.
 *   addr octet : (SAPI<<2) | (CR<<1) | 1        (LPD=0)
 *   len octet  : (info_len<<2) | 1               (single octet)
 *   ctrl I     : (Nr<<5) | (P<<4) | (Ns<<1)
 *   ctrl RR/RNR/REJ : (Nr<<5) | (P<<4) | 1/5/9
 *   ctrl SABM 0x3F, UA 0x63, DISC 0x43, DM 0x0F, UI 0x03 (P=1 forms)
 *   pad        : frames padded to 21 B (SACCH) or 23 B (SDCCH/FACCH)
 *                with 0x2B (stock L2_rand_fill_bit off) or random.
 *
 * Transport is abstracted: the caller supplies send_cb (L1 prim
 * sink) — in stock this is the PH-DATA ILM to L1/DSP. Without a
 * working L1 this layer cannot reach the air interface; see
 * docs/reports/RE2_CONSOLIDATION.md GSM sections. RX/TX timers (T200/N200) are
 * driven by lapdm_tick() with elapsed milliseconds. */

#define LAPDM_MAX_INFO   20u   /* 23 total - 3 header */
#define LAPDM_SAPI_CC    0u    /* RR/MM/CC/SMS on SAPI 0 */
#define LAPDM_SAPI_SMS   3u    /* SMS on SAPI 3 */

typedef enum {
    LAPDM_IDLE = 0,
    LAPDM_SABM_SENT,       /* awaiting UA (T200/N200 active) */
    LAPDM_CONNECTED,
    LAPDM_DISC_SENT,       /* awaiting UA */
} lapdm_state_t;

typedef enum {
    LAPDM_EV_NONE = 0,
    LAPDM_EV_ESTAB,        /* link established (UA received) */
    LAPDM_EV_DISC,         /* peer DM/DISC: link down */
    LAPDM_EV_I_FRAME,      /* info received; data in ev buf */
    LAPDM_EV_UI_FRAME,     /* UI received; data in ev buf */
    LAPDM_EV_REL,          /* locally released (DM/UA ack done) */
} lapdm_ev_t;

/* L1 sink: send one complete LAPDm frame (already padded). */
typedef void (*lapdm_send_fn)(const uint8_t *frame, uint32_t len,
                              void *priv);

typedef struct {
    uint8_t sapi;
    lapdm_state_t state;
    uint8_t vs;            /* send seq (our Ns) */
    uint8_t vr;            /* expect seq (peer Ns next) */
    uint8_t va;            /* acked up to */
    uint32_t t200_ms;      /* retransmit timer accumulator (ms) */
    uint8_t n200_cnt;      /* retransmits used */
    uint8_t peer_rnr;      /* peer sent RNR: hold I-frame sends */
    uint8_t tx_valid;      /* tx_buf holds unacked I-frame */
    uint8_t tx_len;        /* retained frame length (padded) */
    uint8_t tx_buf[23];    /* retained I-frame for T200/REJ resend */
    uint8_t total_len;     /* 21 or 23 */
    uint8_t random_pad;    /* 0 = 0x2B pad (stock default) */
    lapdm_send_fn send;
    void *priv;
    /* last rx event payload (I/UI) */
    uint8_t ev_buf[LAPDM_MAX_INFO];
    uint8_t ev_len;
} lapdm_ctx_t;

void lapdm_init(lapdm_ctx_t *ctx, uint8_t sapi, uint8_t total_len,
                uint8_t random_pad, lapdm_send_fn send, void *priv);

/* Queue an I-frame (connected state). Returns 0 if sent. */
int lapdm_send_i(lapdm_ctx_t *ctx, const uint8_t *data, uint32_t len);
/* Send a UI frame (any state). */
int lapdm_send_ui(lapdm_ctx_t *ctx, const uint8_t *data, uint32_t len);
/* Initiate link establishment (SABM). */
void lapdm_establish(lapdm_ctx_t *ctx);
/* Initiate release (DISC). */
void lapdm_release(lapdm_ctx_t *ctx);
/* Feed a received frame; returns event code, payload in ctx->ev_buf. */
lapdm_ev_t lapdm_rx(lapdm_ctx_t *ctx, const uint8_t *frame, uint32_t len);
/* Drive timers; call periodically with elapsed ms since last call. */
void lapdm_tick(lapdm_ctx_t *ctx, uint32_t elapsed_ms);

#endif /* SERVICES_LAPDM_H */
