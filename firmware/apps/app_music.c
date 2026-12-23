/* iPod-inspired Music app: owns SCENE_MUSIC state, drawing, and keys.
 * Supports .WAV (PCM + IMA-ADPCM), .PCM/.RAW (16kHz 16-bit mono), and
 * .M3U playlists with lazy directory caching in .psram_bss. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_music.h"
#include "hal/audio_pcm.h"
#include "hal/sd.h"
#include "services/audio_wav.h"
#include "services/scene.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"

/* Kernel port provides memcpy/memset (kernel/port/mem.S). */
void *memset(void *dst, int v, size_t n);
void *memcpy(void *dst, const void *src, size_t n);

#ifdef FLASH_BUILD
#define MUSIC_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define MUSIC_PSRAM_BSS
#endif

#define MUSIC_MAGIC          0x4D555349u /* "MUSI" */
#define MUSIC_MAX_TRACKS     32u
#define MUSIC_MAX_PLAYLISTS  8u
#define MUSIC_MAX_PL_TRACKS  24u
#define MUSIC_MAX_RECENT     12u
#define MUSIC_DIR_SCAN_MAX   24u
#define MUSIC_LIST_ROWS      4u
#define MUSIC_M3U_BUF_SZ     2048u

typedef enum {
    MUSIC_TAB_SONGS = 0,
    MUSIC_TAB_FOLDERS = 1,
    MUSIC_TAB_PLAYLISTS = 2,
    MUSIC_TAB_RECENT = 3,
    MUSIC_TAB_NOW = 4
} music_tab_t;

typedef enum {
    MUSIC_FMT_WAV_PCM = 0,
    MUSIC_FMT_WAV_ADPCM = 1,
    MUSIC_FMT_PCM_RAW = 2
} music_fmt_t;

typedef enum {
    MUSIC_MODE_SEQ = 0,
    MUSIC_MODE_ALL = 1,
    MUSIC_MODE_ONE = 2,
    MUSIC_MODE_SHF = 3
} music_mode_t;

typedef struct {
    sd_file_t ent;
    uint8_t   folder_id; /* 0=SD, 1=MUSIC, 2=AUDIO */
    uint8_t   fmt;       /* music_fmt_t */
    uint16_t  sample_rate;
    uint16_t  channels;
    uint16_t  block_align;
    uint32_t  data_offset;
    uint32_t  data_size;
} music_track_t;

typedef struct {
    sd_file_t ent;
    uint8_t   folder_id;
} music_playlist_t;

typedef struct {
    uint8_t        active;
    uint8_t        paused;
    uint8_t        fmt;        /* MUSIC_FMT_WAV_ADPCM or MUSIC_FMT_PCM_RAW */
    uint8_t        dsp_ok;
    sd_open_file_t fp;
    uint32_t       data_offset;
    uint32_t       data_size;
    uint32_t       byte_pos;
    uint32_t       sample_rate;
    uint16_t       channels;
    uint16_t       block_align;
    uint32_t       elapsed_sec;
    uint32_t       total_sec;
    uint32_t       last_ms;
    uint32_t       sec_accum_ms;
    uint8_t        sec_buf[512];
    uint16_t       sec_off;
    uint16_t       sec_len;
    int16_t        pcm_frame[512];
    int16_t        adpcm_pred[2];
    int8_t         adpcm_idx[2];
} music_raw_stream_t;

typedef struct {
    music_track_t    tracks[MUSIC_MAX_TRACKS];
    music_playlist_t playlists[MUSIC_MAX_PLAYLISTS];
    sd_file_t        scan_tmp[MUSIC_DIR_SCAN_MAX];
    uint8_t          m3u_buf[MUSIC_M3U_BUF_SZ];
    uint8_t          pl_tracks[MUSIC_MAX_PL_TRACKS];
    uint8_t          recent[MUSIC_MAX_RECENT];
    uint8_t          hdr_scratch[512];
    music_raw_stream_t raw;
    uint8_t          track_cnt;
    uint8_t          pl_cnt;
    uint8_t          pl_track_cnt;
    uint8_t          recent_cnt;
    uint8_t          scanned;
    uint8_t          tab;         /* music_tab_t */
    uint8_t          cursor;
    uint8_t          scroll;
    uint8_t          folder_open; /* 1 when browsing inside a folder */
    uint8_t          folder_sel;  /* 0=MUSIC, 1=AUDIO, 2=SD */
    uint8_t          pl_open;     /* 1 when browsing inside a .M3U */
    uint8_t          pl_sel;
    uint8_t          active_idx;  /* 0xFF = none */
    uint8_t          play_mode;   /* music_mode_t */
    uint8_t          now_subview; /* 0=8-band EQ, 1=Queue */
    uint8_t          eq_bars[8];
    uint8_t          eq_peaks[8];
    uint32_t         eq_ms;
    uint32_t         vol_toast_ms;
} music_state_t;

static music_state_t g_music MUSIC_PSRAM_BSS;
static uint32_t g_music_magic_sram = 0u;

static const char * const k_music_folders[3] = { "SD", "MUSIC", "AUDIO" };
static const char * const k_music_modes[4]   = { "SEQ", "ALL", "1", "SHF" };
static const char * const k_music_tabs[5]    = { "SNG", "DIR", "PLS", "REC", "NOW" };

static const int8_t k_ima_index_tab[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int16_t k_ima_step_tab[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static char music_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static bool music_str_eq_ci(const char *a, const char *b)
{
    uint8_t i = 0u;
    if (a == NULL || b == NULL) return false;
    while (a[i] != '\0' && b[i] != '\0') {
        if (music_upper(a[i]) != music_upper(b[i])) return false;
        i++;
    }
    return a[i] == b[i];
}

static bool music_has_ext(const char *name, const char *ext)
{
    uint8_t nlen = ui_slen(name);
    uint8_t elen = ui_slen(ext);
    if (nlen < elen) return false;
    return music_str_eq_ci(name + (nlen - elen), ext);
}

static uint16_t music_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t music_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void music_reset(void)
{
    memset(&g_music, 0, sizeof(g_music));
    g_music.active_idx = 0xFFu;
    g_music.play_mode = MUSIC_MODE_ALL;
    g_music_magic_sram = MUSIC_MAGIC;
}

static void music_ensure_init(void)
{
    if (g_music_magic_sram != MUSIC_MAGIC) {
        music_reset();
    }
}

static void music_probe_wav(music_track_t *tr)
{
    int rd;
    uint32_t pos = 12u;

    tr->fmt = MUSIC_FMT_WAV_PCM;
    tr->sample_rate = AUDIO_PCM_DEFAULT_RATE;
    tr->channels = 1u;
    tr->block_align = 2u;
    tr->data_offset = 44u;
    tr->data_size = (tr->ent.size > 44u) ? (tr->ent.size - 44u) : 0u;

    rd = sd_read_clus_range(tr->ent.first_clus, tr->ent.size, 0u,
                            g_music.hdr_scratch, sizeof(g_music.hdr_scratch));
    if (rd < 44) return;
    if (g_music.hdr_scratch[0] != 'R' || g_music.hdr_scratch[1] != 'I' ||
        g_music.hdr_scratch[2] != 'F' || g_music.hdr_scratch[3] != 'F' ||
        g_music.hdr_scratch[8] != 'W' || g_music.hdr_scratch[9] != 'A' ||
        g_music.hdr_scratch[10] != 'V' || g_music.hdr_scratch[11] != 'E') {
        return;
    }

    while (pos + 8u <= (uint32_t)rd) {
        const uint8_t *ch = &g_music.hdr_scratch[pos];
        uint32_t csz = music_le32(ch + 4);
        if (ch[0] == 'f' && ch[1] == 'm' && ch[2] == 't' && ch[3] == ' ' &&
            pos + 8u + 16u <= (uint32_t)rd) {
            uint16_t tag = music_le16(ch + 8);
            tr->channels = music_le16(ch + 10);
            tr->sample_rate = (uint16_t)music_le32(ch + 12);
            tr->block_align = music_le16(ch + 20);
            if (tag == 0x0011u) {
                tr->fmt = MUSIC_FMT_WAV_ADPCM;
            } else {
                tr->fmt = MUSIC_FMT_WAV_PCM;
            }
        } else if (ch[0] == 'd' && ch[1] == 'a' && ch[2] == 't' && ch[3] == 'a') {
            tr->data_offset = pos + 8u;
            tr->data_size = csz;
            break;
        }
        pos += 8u + csz + (csz & 1u);
    }
}

static void music_append_dir(uint32_t dir_clus, uint8_t folder_id)
{
    int n;
    uint8_t i;

    n = sd_list_dir(dir_clus, g_music.scan_tmp, MUSIC_DIR_SCAN_MAX);
    if (n <= 0) return;

    for (i = 0u; i < (uint8_t)n; i++) {
        const sd_file_t *ent = &g_music.scan_tmp[i];
        if (ent->is_dir) continue;

        if ((music_has_ext(ent->name, ".M3U") || music_has_ext(ent->name, ".M3U8")) &&
            g_music.pl_cnt < MUSIC_MAX_PLAYLISTS) {
            g_music.playlists[g_music.pl_cnt].ent = *ent;
            g_music.playlists[g_music.pl_cnt].folder_id = folder_id;
            g_music.pl_cnt++;
            continue;
        }

        if (g_music.track_cnt >= MUSIC_MAX_TRACKS) continue;

        if (music_has_ext(ent->name, ".WAV")) {
            music_track_t *tr = &g_music.tracks[g_music.track_cnt++];
            tr->ent = *ent;
            tr->folder_id = folder_id;
            music_probe_wav(tr);
        } else if (music_has_ext(ent->name, ".PCM") || music_has_ext(ent->name, ".RAW")) {
            music_track_t *tr = &g_music.tracks[g_music.track_cnt++];
            tr->ent = *ent;
            tr->folder_id = folder_id;
            tr->fmt = MUSIC_FMT_PCM_RAW;
            tr->sample_rate = AUDIO_PCM_DEFAULT_RATE;
            tr->channels = 1u;
            tr->block_align = 2u;
            tr->data_offset = 0u;
            tr->data_size = ent->size;
        }
    }
}

static void music_scan_all(void)
{
    sd_file_t dir_ent;

    g_music.track_cnt = 0u;
    g_music.pl_cnt = 0u;
    g_music.scanned = 1u;

    if (!g_sd.mounted) {
        (void)sd_init();
    }
    if (!g_sd.mounted) return;

    if (sd_find_entry(g_sd.root_clus, "MUSIC", &dir_ent) == 0 &&
        dir_ent.is_dir != 0u && dir_ent.first_clus >= 2u) {
        music_append_dir(dir_ent.first_clus, 1u);
    }
    if (sd_find_entry(g_sd.root_clus, "AUDIO", &dir_ent) == 0 &&
        dir_ent.is_dir != 0u && dir_ent.first_clus >= 2u) {
        music_append_dir(dir_ent.first_clus, 2u);
    }
    music_append_dir(g_sd.root_clus, 0u);
}

static void music_parse_m3u(uint8_t pl_idx)
{
    const music_playlist_t *pl;
    int rd;
    uint16_t pos = 0u;

    g_music.pl_track_cnt = 0u;
    if (pl_idx >= g_music.pl_cnt) return;
    pl = &g_music.playlists[pl_idx];

    rd = sd_read_clus_range(pl->ent.first_clus, pl->ent.size, 0u,
                            g_music.m3u_buf, (uint32_t)(MUSIC_M3U_BUF_SZ - 1u));
    if (rd <= 0) return;
    g_music.m3u_buf[rd] = '\0';

    while (pos < (uint16_t)rd && g_music.pl_track_cnt < MUSIC_MAX_PL_TRACKS) {
        uint16_t start = pos;
        uint16_t base = pos;
        uint8_t t;
        char line[64];
        uint8_t llen = 0u;

        while (pos < (uint16_t)rd &&
               g_music.m3u_buf[pos] != '\n' &&
               g_music.m3u_buf[pos] != '\r') {
            if (g_music.m3u_buf[pos] == '/' || g_music.m3u_buf[pos] == '\\') {
                base = (uint16_t)(pos + 1u);
            }
            pos++;
        }
        while (pos < (uint16_t)rd &&
               (g_music.m3u_buf[pos] == '\n' || g_music.m3u_buf[pos] == '\r')) {
            pos++;
        }
        if (g_music.m3u_buf[start] == '#' || base >= pos) continue;

        while (base < pos && llen + 1u < (uint8_t)sizeof(line)) {
            uint8_t ch = g_music.m3u_buf[base++];
            if (ch == '\r' || ch == '\n') break;
            line[llen++] = (char)ch;
        }
        line[llen] = '\0';
        if (llen == 0u) continue;

        for (t = 0u; t < g_music.track_cnt; t++) {
            if (music_str_eq_ci(g_music.tracks[t].ent.name, line)) {
                g_music.pl_tracks[g_music.pl_track_cnt++] = t;
                break;
            }
        }
    }
}

static void music_push_recent(uint8_t track_idx)
{
    uint8_t i, found = 0u;
    for (i = 0u; i < g_music.recent_cnt; i++) {
        if (g_music.recent[i] == track_idx) {
            found = 1u;
            break;
        }
    }
    if (found) {
        for (; i > 0u; i--) {
            g_music.recent[i] = g_music.recent[i - 1u];
        }
        g_music.recent[0] = track_idx;
    } else {
        uint8_t lim = (g_music.recent_cnt < MUSIC_MAX_RECENT)
                          ? g_music.recent_cnt
                          : (uint8_t)(MUSIC_MAX_RECENT - 1u);
        for (i = lim; i > 0u; i--) {
            g_music.recent[i] = g_music.recent[i - 1u];
        }
        g_music.recent[0] = track_idx;
        if (g_music.recent_cnt < MUSIC_MAX_RECENT) g_music.recent_cnt++;
    }
}

static int16_t music_ima_decode_nibble(uint8_t nib, int16_t *pred, int8_t *idx)
{
    int32_t step = k_ima_step_tab[(uint8_t)*idx];
    int32_t diff = step >> 3;
    int32_t p = *pred;
    int8_t ni;

    if (nib & 4u) diff += step;
    if (nib & 2u) diff += (step >> 1);
    if (nib & 1u) diff += (step >> 2);
    if (nib & 8u) p -= diff;
    else          p += diff;

    if (p > 32767) p = 32767;
    if (p < -32768) p = -32768;
    *pred = (int16_t)p;

    ni = (int8_t)(*idx + k_ima_index_tab[nib & 0x0Fu]);
    if (ni < 0) ni = 0;
    if (ni > 88) ni = 88;
    *idx = ni;
    return (int16_t)p;
}

static void music_raw_stop(void)
{
    if (g_music.raw.active) {
        if (g_music.raw.dsp_ok) {
            audio_pcm_stop();
        }
        g_music.raw.active = 0u;
        g_music.raw.paused = 0u;
    }
}

static void music_raw_start(const music_track_t *tr, uint32_t now)
{
    uint32_t rate = tr->sample_rate ? tr->sample_rate : AUDIO_PCM_DEFAULT_RATE;
    uint32_t bps;

    audio_wav_stop();
    music_raw_stop();

    memset(&g_music.raw, 0, sizeof(g_music.raw));
    g_music.raw.active = 1u;
    g_music.raw.fmt = tr->fmt;
    g_music.raw.data_offset = tr->data_offset;
    g_music.raw.data_size = tr->data_size;
    g_music.raw.sample_rate = rate;
    g_music.raw.channels = tr->channels ? tr->channels : 1u;
    g_music.raw.block_align = tr->block_align ? tr->block_align : 2u;
    g_music.raw.last_ms = now;

    if (tr->fmt == MUSIC_FMT_WAV_ADPCM) {
        bps = (rate * g_music.raw.channels) / 2u;
    } else {
        bps = rate * 2u * g_music.raw.channels;
    }
    g_music.raw.total_sec = (bps > 0u) ? (tr->data_size / bps) : 0u;

    if (sd_open_clus(&g_music.raw.fp, tr->ent.first_clus, tr->ent.size) == 0) {
        if (tr->data_offset > 0u) {
            (void)sd_seek_sector(&g_music.raw.fp, tr->data_offset);
        }
    }
    g_music.raw.dsp_ok = (audio_pcm_init(rate) == 0) ? 1u : 0u;
}

static void music_raw_seek(int32_t delta_sec)
{
    int32_t target_sec;
    uint32_t bps;
    uint32_t new_pos;

    if (!g_music.raw.active) return;
    target_sec = (int32_t)g_music.raw.elapsed_sec + delta_sec;
    if (target_sec < 0) target_sec = 0;
    if ((uint32_t)target_sec > g_music.raw.total_sec) {
        target_sec = (int32_t)g_music.raw.total_sec;
    }

    bps = (g_music.raw.fmt == MUSIC_FMT_WAV_ADPCM)
              ? ((g_music.raw.sample_rate * g_music.raw.channels) / 2u)
              : (g_music.raw.sample_rate * 2u * g_music.raw.channels);
    new_pos = (uint32_t)target_sec * bps;
    if (new_pos > g_music.raw.data_size) new_pos = g_music.raw.data_size;

    g_music.raw.byte_pos = new_pos;
    g_music.raw.elapsed_sec = (uint32_t)target_sec;
    g_music.raw.sec_off = 0u;
    g_music.raw.sec_len = 0u;
    (void)sd_seek_sector(&g_music.raw.fp, g_music.raw.data_offset + new_pos);
}

static int music_raw_tick(uint32_t now)
{
    uint32_t dt;
    uint16_t frame_cnt;

    if (!g_music.raw.active || g_music.raw.paused) {
        g_music.raw.last_ms = now;
        return 0;
    }

    dt = (uint32_t)(now - g_music.raw.last_ms);
    g_music.raw.last_ms = now;

    if (!g_music.raw.dsp_ok) {
        g_music.raw.sec_accum_ms += dt;
        while (g_music.raw.sec_accum_ms >= 1000u) {
            g_music.raw.sec_accum_ms -= 1000u;
            g_music.raw.elapsed_sec++;
        }
        if (g_music.raw.total_sec > 0u && g_music.raw.elapsed_sec >= g_music.raw.total_sec) {
            music_raw_stop();
            return 1; /* finished */
        }
        return 0;
    }

    while (audio_pcm_poll_slot_due() >= 0) {
        frame_cnt = audio_pcm_state()->count;
        if (frame_cnt == 0u || frame_cnt > 512u) frame_cnt = 512u;

        if (g_music.raw.fmt == MUSIC_FMT_PCM_RAW) {
            uint16_t i;
            for (i = 0u; i < frame_cnt; i++) {
                if (g_music.raw.sec_off + 2u > g_music.raw.sec_len) {
                    int n = sd_read_next_sector(&g_music.raw.fp, g_music.raw.sec_buf);
                    if (n <= 0) {
                        music_raw_stop();
                        return 1;
                    }
                    g_music.raw.sec_off = 0u;
                    g_music.raw.sec_len = (uint16_t)n;
                }
                g_music.raw.pcm_frame[i] =
                    (int16_t)music_le16(&g_music.raw.sec_buf[g_music.raw.sec_off]);
                g_music.raw.sec_off += 2u;
                g_music.raw.byte_pos += 2u;
            }
        } else {
            uint16_t i = 0u;
            while (i < frame_cnt) {
                uint8_t b;
                if (g_music.raw.sec_off >= g_music.raw.sec_len) {
                    int n = sd_read_next_sector(&g_music.raw.fp, g_music.raw.sec_buf);
                    if (n <= 0) {
                        music_raw_stop();
                        return 1;
                    }
                    g_music.raw.sec_off = 0u;
                    g_music.raw.sec_len = (uint16_t)n;
                }
                b = g_music.raw.sec_buf[g_music.raw.sec_off++];
                g_music.raw.byte_pos++;
                g_music.raw.pcm_frame[i++] =
                    music_ima_decode_nibble(b & 0x0Fu, &g_music.raw.adpcm_pred[0],
                                            &g_music.raw.adpcm_idx[0]);
                if (i < frame_cnt) {
                    g_music.raw.pcm_frame[i++] =
                        music_ima_decode_nibble((uint8_t)(b >> 4),
                                                &g_music.raw.adpcm_pred[0],
                                                &g_music.raw.adpcm_idx[0]);
                }
            }
        }

        (void)audio_pcm_write(g_music.raw.pcm_frame, frame_cnt);
        if (g_music.raw.byte_pos >= g_music.raw.data_size) {
            music_raw_stop();
            return 1;
        }
        {
            uint32_t bps = (g_music.raw.fmt == MUSIC_FMT_WAV_ADPCM)
                               ? ((g_music.raw.sample_rate * g_music.raw.channels) / 2u)
                               : (g_music.raw.sample_rate * 2u * g_music.raw.channels);
            g_music.raw.elapsed_sec = (bps > 0u) ? (g_music.raw.byte_pos / bps) : 0u;
        }
    }
    return 0;
}

static int music_play_track(uint8_t track_idx, uint32_t now)
{
    const music_track_t *tr;
    if (track_idx >= g_music.track_cnt) return -1;
    tr = &g_music.tracks[track_idx];

    g_music.active_idx = track_idx;
    music_push_recent(track_idx);

    if (tr->fmt == MUSIC_FMT_WAV_PCM) {
        music_raw_stop();
        if (audio_wav_play_clus(tr->ent.first_clus, tr->ent.size, tr->ent.name) != 0) {
            return -1;
        }
    } else {
        music_raw_start(tr, now);
    }
    return 0;
}

static void music_step_track(int8_t dir, bool auto_adv, uint32_t now)
{
    uint8_t next;
    if (g_music.track_cnt == 0u) return;

    if (auto_adv && g_music.play_mode == MUSIC_MODE_ONE && g_music.active_idx < g_music.track_cnt) {
        (void)music_play_track(g_music.active_idx, now);
        return;
    }

    if (g_music.play_mode == MUSIC_MODE_SHF && g_music.track_cnt > 1u) {
        next = (uint8_t)((now ^ (now >> 7) ^ g_music.active_idx) % g_music.track_cnt);
        if (next == g_music.active_idx) {
            next = (uint8_t)((next + 1u) % g_music.track_cnt);
        }
    } else if (g_music.active_idx >= g_music.track_cnt) {
        next = 0u;
    } else if (dir > 0) {
        if ((uint16_t)g_music.active_idx + 1u >= g_music.track_cnt) {
            if (auto_adv && g_music.play_mode == MUSIC_MODE_SEQ) {
                g_music.active_idx = 0xFFu;
                return;
            }
            next = 0u;
        } else {
            next = (uint8_t)(g_music.active_idx + 1u);
        }
    } else {
        next = (g_music.active_idx == 0u) ? (uint8_t)(g_music.track_cnt - 1u)
                                          : (uint8_t)(g_music.active_idx - 1u);
    }

    (void)music_play_track(next, now);
}

static uint8_t music_current_list_count(void)
{
    if (g_music.tab == MUSIC_TAB_SONGS) return g_music.track_cnt;
    if (g_music.tab == MUSIC_TAB_FOLDERS) {
        if (!g_music.folder_open) return 3u;
        {
            uint8_t i, c = 0u;
            for (i = 0u; i < g_music.track_cnt; i++) {
                if (g_music.tracks[i].folder_id == g_music.folder_sel) c++;
            }
            return c;
        }
    }
    if (g_music.tab == MUSIC_TAB_PLAYLISTS) {
        return g_music.pl_open ? g_music.pl_track_cnt : g_music.pl_cnt;
    }
    if (g_music.tab == MUSIC_TAB_RECENT) return g_music.recent_cnt;
    return 0u;
}

static uint8_t music_track_at_cursor(uint8_t row_idx)
{
    if (g_music.tab == MUSIC_TAB_SONGS) return row_idx;
    if (g_music.tab == MUSIC_TAB_FOLDERS && g_music.folder_open) {
        uint8_t i, c = 0u;
        for (i = 0u; i < g_music.track_cnt; i++) {
            if (g_music.tracks[i].folder_id == g_music.folder_sel) {
                if (c == row_idx) return i;
                c++;
            }
        }
    }
    if (g_music.tab == MUSIC_TAB_PLAYLISTS && g_music.pl_open) {
        if (row_idx < g_music.pl_track_cnt) return g_music.pl_tracks[row_idx];
    }
    if (g_music.tab == MUSIC_TAB_RECENT) {
        if (row_idx < g_music.recent_cnt) return g_music.recent[row_idx];
    }
    return 0xFFu;
}

static void music_ensure_visible(void)
{
    uint8_t cnt = music_current_list_count();
    if (cnt == 0u) {
        g_music.cursor = 0u;
        g_music.scroll = 0u;
        return;
    }
    if (g_music.cursor >= cnt) g_music.cursor = (uint8_t)(cnt - 1u);
    if (g_music.cursor < g_music.scroll) g_music.scroll = g_music.cursor;
    if ((uint16_t)g_music.cursor >= (uint16_t)g_music.scroll + MUSIC_LIST_ROWS) {
        g_music.scroll = (uint8_t)(g_music.cursor - (MUSIC_LIST_ROWS - 1u));
    }
}

static void music_fmt_mmss(char *dst, uint8_t cap, uint32_t sec)
{
    uint32_t m = sec / 60u;
    uint32_t s = sec % 60u;
    if (cap < 6u) return;
    dst[0] = (char)('0' + (m / 10u) % 10u);
    dst[1] = (char)('0' + (m % 10u));
    dst[2] = ':';
    dst[3] = (char)('0' + (s / 10u));
    dst[4] = (char)('0' + (s % 10u));
    dst[5] = '\0';
}

static bool music_is_playing(void)
{
    if (g_music.raw.active) return !g_music.raw.paused;
    return (audio_wav_info()->state == AUDIO_WAV_PLAYING);
}

static bool music_is_paused(void)
{
    if (g_music.raw.active) return g_music.raw.paused != 0u;
    return (audio_wav_info()->state == AUDIO_WAV_PAUSED);
}

static void music_update_eq(uint32_t now, bool playing)
{
    uint8_t i;
    if ((uint32_t)(now - g_music.eq_ms) < 60u) return;
    g_music.eq_ms = now;

    for (i = 0u; i < 8u; i++) {
        if (playing) {
            uint32_t h = (now * 37u + (uint32_t)i * 73u +
                          (uint32_t)g_music.active_idx * 19u) ^ (now >> 4);
            uint8_t target = (uint8_t)(3u + (h % 14u));
            g_music.eq_bars[i] = (uint8_t)((g_music.eq_bars[i] + target) >> 1);
            if (g_music.eq_bars[i] > g_music.eq_peaks[i]) {
                g_music.eq_peaks[i] = g_music.eq_bars[i];
            } else if (g_music.eq_peaks[i] > 0u) {
                g_music.eq_peaks[i]--;
            }
        } else {
            if (g_music.eq_bars[i] > 0u) g_music.eq_bars[i]--;
            if (g_music.eq_peaks[i] > 0u) g_music.eq_peaks[i]--;
        }
    }
}

static void draw_music_tabs(const ui_theme_t *th)
{
    uint8_t i;
    ui_fill_rect(0, UI_VIEW_Y, UI_W, 13, th->surface);
    for (i = 0u; i < 5u; i++) {
        int16_t tx = (int16_t)(2 + i * 25);
        bool act = (g_music.tab == i);
        if (act) {
            ui_fill_rect(tx, UI_VIEW_Y + 1, 24, 11, th->accent);
        }
        ui_txt_cx(tx + 12, UI_VIEW_Y + 2, FONT_MICRO, k_music_tabs[i],
                  act ? th->accent_fg : th->muted, 24);
    }
    ui_fill_rect(0, UI_VIEW_Y + 13, UI_W, 1, th->border);
}

static void draw_music_library(const ui_theme_t *th)
{
    uint8_t cnt = music_current_list_count();
    uint8_t i;

    draw_music_tabs(th);

    if (!g_sd.mounted) {
        ui_draw_card_nb(8, 48, 112, 54, th->surface, true);
        ui_txt_cx(64, 62, FONT_BODY, "NO SD CARD", th->err, 100);
        ui_txt_cx(64, 80, FONT_MICRO, "PRESS LSK TO SCAN", th->muted, 104);
        return;
    }

    if (cnt == 0u) {
        ui_draw_card_nb(8, 48, 112, 54, th->surface, true);
        ui_txt_cx(64, 62, FONT_BODY, "EMPTY", th->fg, 100);
        ui_txt_cx(64, 80, FONT_MICRO,
                  (g_music.tab == MUSIC_TAB_PLAYLISTS) ? "NO .M3U FILES"
                                                       : "NO AUDIO FILES",
                  th->muted, 104);
        return;
    }

    for (i = 0u; i < MUSIC_LIST_ROWS; i++) {
        uint8_t row = (uint8_t)(g_music.scroll + i);
        int16_t ry = (int16_t)(UI_VIEW_Y + 17 + i * 27);
        bool sel = (row == g_music.cursor);
        char num[8];

        if (row >= cnt) break;

        if (sel) {
            ui_fill_rect(3, ry, UI_W - 6, 24, th->accent);
            ui_draw_box_border(3, ry, UI_W - 6, 24, th->ink);
        } else {
            ui_fill_rect(3, ry, UI_W - 6, 24, th->surface);
            ui_draw_box_border(3, ry, UI_W - 6, 24, th->border);
        }

        if (g_music.tab == MUSIC_TAB_FOLDERS && !g_music.folder_open) {
            uint8_t fidx = (uint8_t)((row == 0u) ? 1u : (row == 1u) ? 2u : 0u);
            uint8_t j, fc = 0u;
            for (j = 0u; j < g_music.track_cnt; j++) {
                if (g_music.tracks[j].folder_id == fidx) fc++;
            }
            ui_txt(8, ry + 6, FONT_BODY, k_music_folders[fidx],
                   sel ? th->accent_fg : th->fg, 76);
            ui_fmt_u32(num, (uint8_t)sizeof(num), fc);
            ui_txt_right(120, ry + 7, FONT_MICRO, num,
                         sel ? th->accent_fg : th->muted, 30);
        } else if (g_music.tab == MUSIC_TAB_PLAYLISTS && !g_music.pl_open) {
            ui_txt(8, ry + 6, FONT_BODY, g_music.playlists[row].ent.name,
                   sel ? th->accent_fg : th->fg, 90);
            ui_txt_right(120, ry + 7, FONT_MICRO, "M3U",
                         sel ? th->accent_fg : th->accent2, 24);
        } else {
            uint8_t tidx = music_track_at_cursor(row);
            if (tidx < g_music.track_cnt) {
                const music_track_t *tr = &g_music.tracks[tidx];
                const char *ftag = (tr->fmt == MUSIC_FMT_WAV_ADPCM) ? "ADPCM"
                                 : (tr->fmt == MUSIC_FMT_PCM_RAW)   ? "PCM"
                                                                    : "WAV";
                bool act = (tidx == g_music.active_idx);
                ui_txt(8, ry + 3, FONT_BODY, tr->ent.name,
                       sel ? th->accent_fg : (act ? th->accent : th->fg), 84);
                ui_txt(8, ry + 14, FONT_MICRO, k_music_folders[tr->folder_id],
                       sel ? th->accent_fg : th->muted, 56);
                ui_txt_right(120, ry + 14, FONT_MICRO, ftag,
                             sel ? th->accent_fg : th->accent2, 36);
            }
        }
    }
}

static void draw_music_now_playing(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    const audio_wav_info_t *wi = audio_wav_info();
    const audio_pcm_state_t *pcm = audio_pcm_state();
    bool playing = music_is_playing();
    bool paused = music_is_paused();
    uint32_t el = 0u, tot = 0u;
    uint16_t pct = 0u;
    char t_el[8], t_tot[8], time_str[18];
    const music_track_t *tr = NULL;
    const char *dsp_badge = NULL;
    uint16_t dsp_col = th->warn;

    if (g_music.active_idx < g_music.track_cnt) {
        tr = &g_music.tracks[g_music.active_idx];
    }

    if (g_music.raw.active) {
        el = g_music.raw.elapsed_sec;
        tot = g_music.raw.total_sec;
    } else if (wi->state != AUDIO_WAV_STOPPED) {
        el = wi->elapsed_sec;
        tot = wi->total_sec;
    }

    if (tot > 0u) {
        uint32_t p = (el * 1000u) / tot;
        if (p > 1000u) p = 1000u;
        pct = (uint16_t)p;
    }

    /* Album art / vinyl card */
    ui_draw_card_nb(4, UI_VIEW_Y + 3, 38, 38, th->surface, true);
    ui_fill_rect(10, UI_VIEW_Y + 9, 26, 26, th->ink);
    ui_draw_box_border(13, UI_VIEW_Y + 12, 20, 20, th->border);
    ui_fill_rect(20, UI_VIEW_Y + 19, 6, 6, playing ? th->accent : th->muted);
    if (playing) {
        uint8_t phase = (uint8_t)((now / 200u) & 3u);
        int16_t sx = (int16_t)(16 + ((phase & 1u) ? 12 : 0));
        int16_t sy = (int16_t)(UI_VIEW_Y + 15 + ((phase & 2u) ? 12 : 0));
        ui_fill_rect(sx, sy, 2, 2, th->accent2);
    }

    /* Track title, folder, format & DSP status */
    if (tr != NULL) {
        const char *ftag = (tr->fmt == MUSIC_FMT_WAV_ADPCM) ? "ADPCM"
                         : (tr->fmt == MUSIC_FMT_PCM_RAW)   ? "PCM"
                                                            : "WAV";
        ui_txt(46, UI_VIEW_Y + 4, FONT_BODY, tr->ent.name, th->fg, 78);
        ui_txt(46, UI_VIEW_Y + 17, FONT_MICRO, k_music_folders[tr->folder_id], th->muted, 44);
        ui_txt_right(124, UI_VIEW_Y + 17, FONT_MICRO, ftag, th->accent2, 34);
    } else {
        ui_txt(46, UI_VIEW_Y + 4, FONT_BODY, "NO TRACK", th->muted, 78);
        ui_txt(46, UI_VIEW_Y + 17, FONT_MICRO, "PICK A SONG", th->muted, 78);
    }

    if (wi->state == AUDIO_WAV_ERROR || pcm->dsp_boot_rc != 0 ||
        (pcm->active && pcm->dsp_start_rc != DSP_PCM_CTRL_RUNNING)) {
        dsp_badge = "DSP ERR";
        dsp_col = th->err;
    } else if (!pcm->dsp_geom_ok || !pcm->active) {
        if (playing) {
            dsp_badge = "DSP MUTED";
            dsp_col = th->warn;
        }
    }

    if (dsp_badge != NULL) {
        ui_txt(46, UI_VIEW_Y + 28, FONT_MICRO, dsp_badge, dsp_col, 56);
    } else {
        ui_txt(46, UI_VIEW_Y + 28, FONT_MICRO,
               playing ? "PLAY" : (paused ? "PAUSE" : "STOP"),
               playing ? th->ok : th->muted, 40);
    }
    ui_txt_right(124, UI_VIEW_Y + 28, FONT_MICRO,
                 k_music_modes[g_music.play_mode & 3u], th->accent, 26);

    /* Scrubber + time */
    music_fmt_mmss(t_el, (uint8_t)sizeof(t_el), el);
    music_fmt_mmss(t_tot, (uint8_t)sizeof(t_tot), tot);
    ui_scopy(time_str, (uint8_t)sizeof(time_str), t_el);
    ui_scat(time_str, (uint8_t)sizeof(time_str), "/");
    ui_scat(time_str, (uint8_t)sizeof(time_str), t_tot);

    ui_draw_progress_bar(4, UI_VIEW_Y + 45, 120, 8, pct, th->accent, th->surface, th->ink);
    ui_txt(4, UI_VIEW_Y + 56, FONT_MICRO, time_str, th->fg, 74);

    /* Volume badge */
    {
        uint8_t vol = (cfg != NULL) ? cfg->volume : ui_cfg()->volume;
        char vbuf[10];
        char nbuf[6];
        if (vol > 10u) vol = 10u;
        ui_scopy(vbuf, (uint8_t)sizeof(vbuf), "VOL ");
        ui_fmt_u32(nbuf, (uint8_t)sizeof(nbuf), vol);
        ui_scat(vbuf, (uint8_t)sizeof(vbuf), nbuf);
        ui_txt_right(124, UI_VIEW_Y + 56, FONT_MICRO, vbuf,
                     ((uint32_t)(now - g_music.vol_toast_ms) < 1200u) ? th->accent : th->muted,
                     42);
    }

    /* Bottom subview: 8-band visualizer OR Queue */
    ui_draw_card_nb(4, UI_VIEW_Y + 68, 120, 58, th->surface, false);
    if (g_music.now_subview == 0u) {
        uint8_t b;
        music_update_eq(now, playing);
        ui_txt(8, UI_VIEW_Y + 71, FONT_MICRO, "8-BAND EQ", th->muted, 60);
        ui_txt_right(120, UI_VIEW_Y + 71, FONT_MICRO, "# QUEUE", th->accent2, 48);
        for (b = 0u; b < 8u; b++) {
            int16_t bx = (int16_t)(10 + b * 14);
            int16_t bh = (int16_t)(g_music.eq_bars[b] * 2);
            int16_t py = (int16_t)(UI_VIEW_Y + 120 - g_music.eq_peaks[b] * 2);
            if (bh > 36) bh = 36;
            ui_fill_rect(bx, UI_VIEW_Y + 84, 10, 36, th->bg);
            if (bh > 0) {
                ui_fill_rect(bx, (int16_t)(UI_VIEW_Y + 120 - bh), 10, bh, th->accent);
            }
            if (g_music.eq_peaks[b] > 0u) {
                ui_fill_rect(bx, py, 10, 2, th->accent2);
            }
        }
    } else {
        uint8_t q;
        ui_txt(8, UI_VIEW_Y + 71, FONT_MICRO, "QUEUE", th->muted, 50);
        ui_txt_right(120, UI_VIEW_Y + 71, FONT_MICRO, "# EQ", th->accent2, 40);
        for (q = 0u; q < 3u; q++) {
            uint8_t tidx;
            int16_t qy = (int16_t)(UI_VIEW_Y + 84 + q * 13);
            if (g_music.track_cnt == 0u) break;
            tidx = (uint8_t)(((g_music.active_idx < g_music.track_cnt
                                   ? g_music.active_idx : 0u) + q) % g_music.track_cnt);
            ui_txt(8, qy, FONT_MICRO, g_music.tracks[tidx].ent.name,
                   (q == 0u) ? th->accent : th->fg, 110);
        }
    }

    if (playing) {
        ui_request_redraw();
    }
}

static void draw_music(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    music_ensure_init();

    if (g_music.raw.active) {
        if (music_raw_tick(now) != 0) {
            music_step_track(1, true, now);
        }
    } else {
        (void)audio_wav_tick();
        if (audio_wav_just_finished()) {
            music_step_track(1, true, now);
        }
    }

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    if (g_music.tab == MUSIC_TAB_NOW) {
        draw_music_now_playing(now, th, cfg);
    } else {
        draw_music_library(th);
    }
}

static void key_music_now(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    bool is_press = (ev == EV_PRESS);
    bool is_nav = (ev == EV_PRESS || ev == EV_REPEAT);

    if (!is_nav) return;

    if ((key == KEY_OK || key == KEY_LSK) && is_press) {
        if (g_music.raw.active) {
            g_music.raw.paused = g_music.raw.paused ? 0u : 1u;
            g_music.raw.last_ms = now;
        } else if (audio_wav_info()->state == AUDIO_WAV_PLAYING) {
            audio_wav_pause(1);
        } else if (audio_wav_info()->state == AUDIO_WAV_PAUSED) {
            audio_wav_pause(0);
        } else if (g_music.track_cnt > 0u) {
            uint8_t tidx = (g_music.active_idx < g_music.track_cnt) ? g_music.active_idx : 0u;
            (void)music_play_track(tidx, now);
        }
        ui_feedback(FB_CLICK);
    } else if ((key == KEY_RSK || key == KEY_END) && is_press) {
        g_music.tab = MUSIC_TAB_SONGS;
        ui_feedback(FB_BACK);
    } else if (key == KEY_1 && is_press) {
        music_step_track(-1, false, now);
        ui_feedback(FB_NAV);
    } else if (key == KEY_3 && is_press) {
        music_step_track(1, false, now);
        ui_feedback(FB_NAV);
    } else if (key == KEY_4) {
        if (g_music.raw.active) music_raw_seek(-10);
        else (void)audio_wav_seek_sec(-10);
        ui_feedback(FB_NAV);
    } else if (key == KEY_6) {
        if (g_music.raw.active) music_raw_seek(10);
        else (void)audio_wav_seek_sec(10);
        ui_feedback(FB_NAV);
    } else if (key == KEY_UP) {
        sys_cfg_t *cfg = ui_cfg();
        if (cfg->volume < 10u) cfg->volume++;
        g_music.vol_toast_ms = now;
        ui_feedback(FB_NAV);
    } else if (key == KEY_DOWN) {
        sys_cfg_t *cfg = ui_cfg();
        if (cfg->volume > 0u) cfg->volume--;
        g_music.vol_toast_ms = now;
        ui_feedback(FB_NAV);
    } else if (key == KEY_STAR && is_press) {
        g_music.play_mode = (uint8_t)((g_music.play_mode + 1u) & 3u);
        ui_feedback(FB_CLICK);
    } else if (key == KEY_HASH && is_press) {
        g_music.now_subview = g_music.now_subview ? 0u : 1u;
        ui_feedback(FB_NAV);
    } else if (key == KEY_LEFT && is_press) {
        g_music.tab = MUSIC_TAB_RECENT;
        music_ensure_visible();
        ui_feedback(FB_NAV);
    }
    ui_request_redraw();
}

static void key_music(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    bool is_press = (ev == EV_PRESS);
    bool is_nav = (ev == EV_PRESS || ev == EV_REPEAT);
    uint8_t cnt;

    music_ensure_init();

    if (g_music.tab == MUSIC_TAB_NOW) {
        key_music_now(key, ev, now);
        return;
    }

    if (!is_nav) return;
    cnt = music_current_list_count();

    if (key == KEY_LEFT && is_press) {
        g_music.tab = (g_music.tab == 0u) ? MUSIC_TAB_NOW : (uint8_t)(g_music.tab - 1u);
        g_music.folder_open = 0u;
        g_music.pl_open = 0u;
        g_music.cursor = 0u;
        g_music.scroll = 0u;
        music_ensure_visible();
        ui_feedback(FB_NAV);
    } else if (key == KEY_RIGHT && is_press) {
        g_music.tab = (uint8_t)((g_music.tab + 1u) % 5u);
        g_music.folder_open = 0u;
        g_music.pl_open = 0u;
        g_music.cursor = 0u;
        g_music.scroll = 0u;
        music_ensure_visible();
        ui_feedback(FB_NAV);
    } else if (key == KEY_UP && cnt > 0u) {
        g_music.cursor = (g_music.cursor == 0u) ? (uint8_t)(cnt - 1u)
                                                : (uint8_t)(g_music.cursor - 1u);
        music_ensure_visible();
        ui_feedback(FB_NAV);
    } else if (key == KEY_DOWN && cnt > 0u) {
        g_music.cursor = (uint8_t)((g_music.cursor + 1u) % cnt);
        music_ensure_visible();
        ui_feedback(FB_NAV);
    } else if (key == KEY_OK && is_press) {
        if (g_music.tab == MUSIC_TAB_FOLDERS && !g_music.folder_open) {
            g_music.folder_sel = (uint8_t)((g_music.cursor == 0u) ? 1u
                                         : (g_music.cursor == 1u) ? 2u : 0u);
            g_music.folder_open = 1u;
            g_music.cursor = 0u;
            g_music.scroll = 0u;
            music_ensure_visible();
            ui_feedback(FB_CLICK);
        } else if (g_music.tab == MUSIC_TAB_PLAYLISTS && !g_music.pl_open) {
            if (g_music.pl_cnt > 0u) {
                g_music.pl_sel = g_music.cursor;
                music_parse_m3u(g_music.pl_sel);
                g_music.pl_open = 1u;
                g_music.cursor = 0u;
                g_music.scroll = 0u;
                music_ensure_visible();
                ui_feedback(FB_CLICK);
            }
        } else {
            uint8_t tidx = music_track_at_cursor(g_music.cursor);
            if (tidx < g_music.track_cnt) {
                (void)music_play_track(tidx, now);
                g_music.tab = MUSIC_TAB_NOW;
                ui_feedback(FB_CLICK);
            }
        }
    } else if (key == KEY_LSK && is_press) {
        music_scan_all();
        music_ensure_visible();
        ui_feedback(FB_CLICK);
    } else if (key == KEY_RSK && is_press) {
        if (g_music.tab == MUSIC_TAB_FOLDERS && g_music.folder_open) {
            g_music.folder_open = 0u;
            g_music.cursor = 0u;
            g_music.scroll = 0u;
            ui_feedback(FB_BACK);
        } else if (g_music.tab == MUSIC_TAB_PLAYLISTS && g_music.pl_open) {
            g_music.pl_open = 0u;
            g_music.cursor = 0u;
            g_music.scroll = 0u;
            ui_feedback(FB_BACK);
        } else {
            g_music.tab = MUSIC_TAB_NOW;
            ui_feedback(FB_NAV);
        }
    } else if (key == KEY_END && is_press) {
        if (g_music.tab == MUSIC_TAB_FOLDERS && g_music.folder_open) {
            g_music.folder_open = 0u;
            g_music.cursor = 0u;
            g_music.scroll = 0u;
            ui_feedback(FB_BACK);
        } else if (g_music.tab == MUSIC_TAB_PLAYLISTS && g_music.pl_open) {
            g_music.pl_open = 0u;
            g_music.cursor = 0u;
            g_music.scroll = 0u;
            ui_feedback(FB_BACK);
        } else {
            ui_scene_pop(now);
            return;
        }
    }
    ui_request_redraw();
}

static const char *music_soft(uint8_t which)
{
    music_ensure_init();
    if (g_music.tab == MUSIC_TAB_NOW) {
        if (which == 0u) return "STOP";
        if (which == 1u) return music_is_playing() ? "PAUSE" : "PLAY";
        return "LIST";
    }
    if (which == 0u) return "SCAN";
    if (which == 1u) return "OPEN";
    if ((g_music.tab == MUSIC_TAB_FOLDERS && g_music.folder_open) ||
        (g_music.tab == MUSIC_TAB_PLAYLISTS && g_music.pl_open)) {
        return "UP";
    }
    return "NOW";
}

static void music_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    music_ensure_init();
    if (!g_music.scanned) {
        music_scan_all();
    }
    music_ensure_visible();
}

/* Playback position/progress repaints once per second while playing. */
static uint8_t music_animating(uint32_t now)
{
    if (!music_is_playing()) return 0u;
    return scene_anim_second(now);
}

static const scene_ops_t MUSIC_SCENE = {
    SCENE_MUSIC, "Music", music_enter, NULL,
    draw_music, key_music, music_soft, music_animating
};

const scene_ops_t *app_music_scene(void)
{
    return &MUSIC_SCENE;
}
