#include <stddef.h>
#include "services/audio_wav.h"

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int v, size_t n);
void *memmove(void *dst, const void *src, size_t n);
#include "hal/audio.h"
#include "hal/audio_pcm.h"
#include "hal/sd.h"
#include "services/log.h"

#ifdef FLASH_BUILD
#define WAV_PSRAM_BSS __attribute__((section(".psram_bss")))
#else
#define WAV_PSRAM_BSS
#endif

#define WAV_IO_BUF_SZ 4096u

static uint8_t  wav_io_buf[WAV_IO_BUF_SZ] WAV_PSRAM_BSS;
static int16_t  wav_out_frame[AUDIO_PCM_MAX_FRAME] WAV_PSRAM_BSS;

typedef struct {
    audio_wav_info_t info;
    sd_open_file_t   sd_file;
    const uint8_t   *mem_ptr;
    uint32_t         mem_len;
    uint32_t         mem_pos;
    uint8_t          use_mem;

    uint32_t         io_head;
    uint32_t         io_tail;
    uint8_t          stream_eof;

    uint32_t         phase_q16;
    uint32_t         step_q16;
    int16_t          s_prev;
    int16_t          s_next;
    uint8_t          eof_flush;
    uint8_t          just_finished;
} wav_ctx_t;

static wav_ctx_t g_wav;

static uint16_t wav_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t wav_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t wav_strlen(const char *s) {
    size_t n = 0u;
    while (s[n]) n++;
    return n;
}

static int wav_tag_eq(const uint8_t *p, const char *tag4) {
    return p[0] == (uint8_t)tag4[0] && p[1] == (uint8_t)tag4[1] &&
           p[2] == (uint8_t)tag4[2] && p[3] == (uint8_t)tag4[3];
}

static int has_wav_ext(const char *name) {
    if (!name) return 0;
    size_t len = wav_strlen(name);
    if (len < 4u) return 0;
    const char *e = &name[len - 4u];
    return e[0] == '.' &&
           (e[1] == 'w' || e[1] == 'W') &&
           (e[2] == 'a' || e[2] == 'A') &&
           (e[3] == 'v' || e[3] == 'V');
}

static int wav_fill_io(void) {
    while ((g_wav.io_tail - g_wav.io_head) <= (WAV_IO_BUF_SZ - 512u) && !g_wav.stream_eof) {
        if (g_wav.io_head > 0u) {
            uint32_t avail = g_wav.io_tail - g_wav.io_head;
            if (avail > 0u) {
                memmove(wav_io_buf, &wav_io_buf[g_wav.io_head], avail);
            }
            g_wav.io_head = 0u;
            g_wav.io_tail = avail;
        }
        if (g_wav.use_mem) {
            uint32_t rem = g_wav.mem_len - g_wav.mem_pos;
            uint32_t space = WAV_IO_BUF_SZ - g_wav.io_tail;
            uint32_t take = (rem < space) ? rem : space;
            if (take == 0u) {
                g_wav.stream_eof = 1u;
                break;
            }
            memcpy(&wav_io_buf[g_wav.io_tail], &g_wav.mem_ptr[g_wav.mem_pos], take);
            g_wav.mem_pos += take;
            g_wav.io_tail += take;
        } else {
            int got = sd_read_next_sector(&g_wav.sd_file, &wav_io_buf[g_wav.io_tail]);
            if (got < 0) return -1;
            if (got == 0) {
                g_wav.stream_eof = 1u;
                break;
            }
            g_wav.io_tail += (uint32_t)got;
        }
    }
    return 0;
}

static int wav_read_bytes(uint8_t *dst, uint32_t len) {
    while ((g_wav.io_tail - g_wav.io_head) < len) {
        if (g_wav.stream_eof) return -1;
        if (wav_fill_io() != 0) return -2;
        if ((g_wav.io_tail - g_wav.io_head) < len && g_wav.stream_eof) return -1;
    }
    if (dst) {
        memcpy(dst, &wav_io_buf[g_wav.io_head], len);
    }
    g_wav.io_head += len;
    return 0;
}

static int wav_skip_bytes(uint32_t len) {
    while (len > 0u) {
        uint32_t avail = g_wav.io_tail - g_wav.io_head;
        if (avail == 0u) {
            if (g_wav.stream_eof) return -1;
            if (wav_fill_io() != 0) return -2;
            avail = g_wav.io_tail - g_wav.io_head;
            if (avail == 0u) return -1;
        }
        uint32_t drop = (len < avail) ? len : avail;
        g_wav.io_head += drop;
        len -= drop;
    }
    return 0;
}

static int wav_parse_headers(void) {
    uint8_t hdr[12];
    if (wav_read_bytes(hdr, 12u) != 0) return -1;
    if (!wav_tag_eq(&hdr[0], "RIFF") || !wav_tag_eq(&hdr[8], "WAVE")) return -2;

    uint32_t pos = 12u;
    uint8_t have_fmt = 0u;
    uint8_t chdr[8];
    uint8_t fmt_buf[40];

    for (uint8_t chunks = 0u; chunks < 32u; chunks++) {
        if (wav_read_bytes(chdr, 8u) != 0) return -3;
        pos += 8u;
        uint32_t csize = wav_le32(&chdr[4]);

        if (wav_tag_eq(&chdr[0], "fmt ")) {
            if (csize < 16u) return -4;
            uint32_t to_read = (csize > sizeof(fmt_buf)) ? (uint32_t)sizeof(fmt_buf) : csize;
            if (wav_read_bytes(fmt_buf, to_read) != 0) return -5;
            if (csize > to_read && wav_skip_bytes(csize - to_read) != 0) return -5;

            uint16_t fmt_tag = wav_le16(&fmt_buf[0]);
            uint16_t ch      = wav_le16(&fmt_buf[2]);
            uint32_t rate    = wav_le32(&fmt_buf[4]);
            uint16_t bits    = wav_le16(&fmt_buf[14]);

            if (fmt_tag == 0xFFFEu && to_read >= 26u) {
                fmt_tag = wav_le16(&fmt_buf[24]);
            }
            if (fmt_tag != 1u) return -6;
            if (ch < 1u || ch > 2u) return -7;
            if (rate < 8000u || rate > 48000u) return -8;
            if (bits != 8u && bits != 16u) return -9;

            g_wav.info.channels        = ch;
            g_wav.info.src_rate        = rate;
            g_wav.info.bits_per_sample = bits;
            have_fmt = 1u;
        } else if (wav_tag_eq(&chdr[0], "data")) {
            if (!have_fmt) return -10;
            g_wav.info.data_offset = pos;
            g_wav.info.data_size   = csize;
            g_wav.info.data_read   = 0u;
            uint32_t bytes_per_sec = g_wav.info.src_rate * g_wav.info.channels *
                                     (uint32_t)(g_wav.info.bits_per_sample >> 3);
            g_wav.info.total_sec = bytes_per_sec ? (csize / bytes_per_sec) : 0u;
            return 0;
        } else {
            if (wav_skip_bytes(csize) != 0) return -11;
        }

        pos += csize;
        if (csize & 1u) {
            if (wav_skip_bytes(1u) != 0) return -12;
            pos += 1u;
        }
    }
    return -13;
}

static inline int wav_read_mono_sample(int16_t *out_s) {
    uint32_t bps = (uint32_t)(g_wav.info.bits_per_sample >> 3);
    uint32_t frame_bytes = bps * (uint32_t)g_wav.info.channels;
    if (g_wav.info.data_read + frame_bytes > g_wav.info.data_size) return 0;

    uint32_t avail = g_wav.io_tail - g_wav.io_head;
    const uint8_t *raw;
    uint8_t spill[4];
    if (avail >= frame_bytes) {
        /* Hot path: read straight out of wav_io_buf (no memcpy/call). */
        raw = &wav_io_buf[g_wav.io_head];
        g_wav.io_head += frame_bytes;
    } else {
        if (wav_read_bytes(spill, frame_bytes) != 0) return 0;
        raw = spill;
    }
    g_wav.info.data_read += frame_bytes;

    if (bps == 2u) {
        int32_t l = (int16_t)wav_le16(&raw[0]);
        if (g_wav.info.channels == 2u) {
            int32_t r = (int16_t)wav_le16(&raw[2]);
            *out_s = (int16_t)((l + r) >> 1);
        } else {
            *out_s = (int16_t)l;
        }
    } else {
        int32_t l = ((int32_t)raw[0] - 128) * 256;
        if (g_wav.info.channels == 2u) {
            int32_t r = ((int32_t)raw[1] - 128) * 256;
            *out_s = (int16_t)((l + r) >> 1);
        } else {
            *out_s = (int16_t)l;
        }
    }
    return 1;
}

static int wav_begin_playback(const char *name) {
    memset(wav_io_buf, 0, 64u);
    g_wav.io_head    = 0u;
    g_wav.io_tail    = 0u;
    g_wav.stream_eof = 0u;
    g_wav.eof_flush  = 0u;

    memset(&g_wav.info, 0, sizeof(g_wav.info));
    if (name) {
        size_t i = 0u;
        while (name[i] && i < sizeof(g_wav.info.name) - 1u) {
            g_wav.info.name[i] = name[i];
            i++;
        }
        g_wav.info.name[i] = '\0';
    }

    int rc = wav_parse_headers();
    if (rc != 0) {
        g_wav.info.state = AUDIO_WAV_ERROR;
        g_wav.info.err   = (int8_t)rc;
        return rc;
    }

    uint32_t dst_rate = (g_wav.info.src_rate <= 8000u) ? 8000u : 16000u;
    g_wav.info.dst_rate = dst_rate;
    g_wav.step_q16  = (uint32_t)(((uint64_t)g_wav.info.src_rate << 16) / (uint64_t)dst_rate);
    g_wav.phase_q16 = 0u;

    g_wav.s_prev = 0;
    g_wav.s_next = 0;
    (void)wav_read_mono_sample(&g_wav.s_prev);
    if (!wav_read_mono_sample(&g_wav.s_next)) {
        g_wav.s_next = g_wav.s_prev;
    }

    audio_pcm_init(dst_rate);
    g_wav.info.state = AUDIO_WAV_PLAYING;
    g_wav.info.err   = 0;
    os_log("WAV", "play %s %uHz %uch %ub",
           g_wav.info.name, g_wav.info.src_rate,
           (uint32_t)g_wav.info.channels, (uint32_t)g_wav.info.bits_per_sample);
    return 0;
}

static void wav_scan_dir_append(uint32_t dir_clus, sd_file_t *tmp_dir,
                                sd_file_t *out, uint8_t max_out, uint8_t *cnt) {
    int total = sd_list_dir(dir_clus, tmp_dir, 32u);
    if (total <= 0) return;
    for (int i = 0; i < total && *cnt < max_out; i++) {
        if (!tmp_dir[i].is_dir && has_wav_ext(tmp_dir[i].name)) {
            uint8_t dup = 0u;
            for (uint8_t j = 0u; j < *cnt; j++) {
                if (out[j].first_clus == tmp_dir[i].first_clus &&
                    out[j].size == tmp_dir[i].size) {
                    dup = 1u;
                    break;
                }
            }
            if (!dup) out[(*cnt)++] = tmp_dir[i];
        }
    }
}

int audio_wav_scan(sd_file_t *out, uint8_t max_out, uint8_t *from_audio_dir) {
    if (!out || max_out == 0u) return -1;
    if (from_audio_dir) *from_audio_dir = 0u;
    if (!g_sd.mounted) return -2;

    static sd_file_t tmp_dir[32] WAV_PSRAM_BSS;
    static sd_file_t sub_dir WAV_PSRAM_BSS;
    uint8_t cnt = 0u;

    if (sd_find_entry(g_sd.root_clus, "MUSIC", &sub_dir) == 0 && sub_dir.is_dir) {
        wav_scan_dir_append(sub_dir.first_clus, tmp_dir, out, max_out, &cnt);
        if (cnt > 0u && from_audio_dir) *from_audio_dir = 1u;
    }
    if (cnt < max_out &&
        sd_find_entry(g_sd.root_clus, "AUDIO", &sub_dir) == 0 && sub_dir.is_dir) {
        uint8_t prev = cnt;
        wav_scan_dir_append(sub_dir.first_clus, tmp_dir, out, max_out, &cnt);
        if (cnt > prev && from_audio_dir) *from_audio_dir = 1u;
    }
    if (cnt < max_out) {
        wav_scan_dir_append(g_sd.root_clus, tmp_dir, out, max_out, &cnt);
    }
    return (int)cnt;
}

int audio_wav_play_path(const char *path) {
    audio_wav_stop();
    if (!path) return -1;
    if (sd_open_path(&g_wav.sd_file, path) != 0) {
        g_wav.info.state = AUDIO_WAV_ERROR;
        g_wav.info.err = -20;
        return -20;
    }
    g_wav.use_mem = 0u;
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    return wav_begin_playback(base);
}

int audio_wav_play_clus(uint32_t first_clus, uint32_t size, const char *name) {
    audio_wav_stop();
    if (sd_open_clus(&g_wav.sd_file, first_clus, size) != 0) {
        g_wav.info.state = AUDIO_WAV_ERROR;
        g_wav.info.err = -21;
        return -21;
    }
    g_wav.use_mem = 0u;
    return wav_begin_playback(name);
}

int audio_wav_play_mem(const uint8_t *buf, uint32_t len, const char *name) {
    audio_wav_stop();
    if (!buf || len < 44u) return -22;
    g_wav.mem_ptr = buf;
    g_wav.mem_len = len;
    g_wav.mem_pos = 0u;
    g_wav.use_mem = 1u;
    return wav_begin_playback(name ? name : "MEM.WAV");
}

void audio_wav_pause(int paused) {
    if (g_wav.info.state == AUDIO_WAV_PLAYING && paused) {
        g_wav.info.state = AUDIO_WAV_PAUSED;
        audio_pcm_silence();
    } else if (g_wav.info.state == AUDIO_WAV_PAUSED && !paused) {
        g_wav.info.state = AUDIO_WAV_PLAYING;
    }
}

void audio_wav_stop(void) {
    if (g_wav.info.state == AUDIO_WAV_PLAYING || g_wav.info.state == AUDIO_WAV_PAUSED) {
        audio_pcm_stop();
    }
    g_wav.info.state = AUDIO_WAV_STOPPED;
    g_wav.eof_flush = 0u;
    g_wav.just_finished = 0u;
}

int audio_wav_seek_sec(int32_t delta_sec) {
    if (g_wav.info.state != AUDIO_WAV_PLAYING &&
        g_wav.info.state != AUDIO_WAV_PAUSED) {
        return -1;
    }
    uint32_t frame_bytes = (uint32_t)g_wav.info.channels *
                           (uint32_t)(g_wav.info.bits_per_sample >> 3);
    uint32_t bps = g_wav.info.src_rate * frame_bytes;
    if (frame_bytes == 0u || bps == 0u) return -2;

    int64_t target = (int64_t)g_wav.info.data_read + (int64_t)delta_sec * (int64_t)bps;
    if (target < 0) target = 0;
    if ((uint64_t)target > (uint64_t)g_wav.info.data_size) {
        target = (int64_t)g_wav.info.data_size;
    }
    uint32_t rel = (uint32_t)target;
    rel -= (rel % frame_bytes);
    uint32_t abs_off = g_wav.info.data_offset + rel;

    if (g_wav.use_mem) {
        g_wav.mem_pos = abs_off;
    } else {
        if (sd_seek_sector(&g_wav.sd_file, abs_off) != 0) return -3;
    }
    g_wav.io_head = 0u;
    g_wav.io_tail = 0u;
    g_wav.stream_eof = 0u;
    g_wav.phase_q16 = 0u;
    g_wav.eof_flush = 0u;
    g_wav.info.data_read = rel;
    g_wav.info.elapsed_sec = rel / bps;

    (void)wav_fill_io();
    if (!g_wav.use_mem) {
        uint32_t sec_skip = abs_off & 511u;
        if (g_wav.io_tail - g_wav.io_head >= sec_skip) {
            g_wav.io_head += sec_skip;
        }
    }
    g_wav.s_prev = 0;
    g_wav.s_next = 0;
    return 0;
}

int audio_wav_just_finished(void) {
    if (g_wav.just_finished) {
        g_wav.just_finished = 0u;
        return 1;
    }
    return 0;
}

int audio_wav_tick(void) {
    if (g_wav.info.state != AUDIO_WAV_PLAYING) return 0;

    /* Catch up up to 8 overdue frames per cooperative vUITask iteration
     * so playback keeps closer to real time without starving the UI. */
    for (uint8_t k = 0u; k < 8u; k++) {
        if (audio_pcm_poll_slot_due() < 0) break;

        if (g_wav.eof_flush) {
            audio_wav_stop();
            g_wav.just_finished = 1u;
            return 0;
        }

        const audio_pcm_state_t *pst = audio_pcm_state();
        uint16_t n = pst->count ? pst->count : AUDIO_PCM_DEFAULT_CNT;
        if (n > AUDIO_PCM_MAX_FRAME) n = AUDIO_PCM_MAX_FRAME;

        uint16_t filled = 0u;
        uint8_t hit_eof = 0u;
        for (; filled < n; filled++) {
            uint32_t frac = (g_wav.phase_q16 >> 8) & 0xFFu;
            int32_t diff = (int32_t)g_wav.s_next - (int32_t)g_wav.s_prev;
            wav_out_frame[filled] = (int16_t)((int32_t)g_wav.s_prev + ((diff * (int32_t)frac) >> 8));

            g_wav.phase_q16 += g_wav.step_q16;
            while (g_wav.phase_q16 >= 0x10000u) {
                g_wav.phase_q16 -= 0x10000u;
                g_wav.s_prev = g_wav.s_next;
                if (!wav_read_mono_sample(&g_wav.s_next)) {
                    g_wav.s_next = 0;
                    hit_eof = 1u;
                    break;
                }
            }
            if (hit_eof) {
                filled++;
                break;
            }
        }

        for (uint16_t i = filled; i < n; i++) {
            wav_out_frame[i] = 0;
        }

        audio_pcm_write(wav_out_frame, n);

        uint32_t bytes_per_sec = g_wav.info.src_rate * g_wav.info.channels *
                                 (uint32_t)(g_wav.info.bits_per_sample >> 3);
        if (bytes_per_sec) {
            g_wav.info.elapsed_sec = g_wav.info.data_read / bytes_per_sec;
        }

        if (hit_eof) {
            g_wav.eof_flush = 1u;
            break;
        }
    }
    return 1;
}

const audio_wav_info_t *audio_wav_info(void) {
    return &g_wav.info;
}
