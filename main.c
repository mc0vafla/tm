#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/if.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MAX_CORES       64
#define MAX_DISKS       8
#define MAX_NET_IFACES  8
#define MAX_GPUS        4
#define MAX_HIST        128
#define UID_CACHE_SIZE  64
#define FILTER_MAX      64
#define PATH_BUF        512
#define SCRATCH_SZ      8192

static const unsigned char g_ascii_lower[256] = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
    0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
    0x40,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x6e,0x6f,
    0x70,0x71,0x72,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x5b,0x5c,0x5d,0x5e,0x5f,
    0x60,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x6e,0x6f,
    0x70,0x71,0x72,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x7b,0x7c,0x7d,0x7e,0x7f,
    0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x8b,0x8c,0x8d,0x8e,0x8f,
    0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0x9b,0x9c,0x9d,0x9e,0x9f,
    0xa0,0xa1,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xab,0xac,0xad,0xae,0xaf,
    0xb0,0xb1,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xbb,0xbc,0xbd,0xbe,0xbf,
    0xc0,0xc1,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xcb,0xcc,0xcd,0xce,0xcf,
    0xd0,0xd1,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xdb,0xdc,0xdd,0xde,0xdf,
    0xe0,0xe1,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xeb,0xec,0xed,0xee,0xef,
    0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xff
};

typedef struct { uint8_t r, g, b; } rgb_t;

static const rgb_t C_BG        = { 28,  25,  24 };
static const rgb_t C_BORDER    = { 112, 104, 102 };
static const rgb_t C_BORDER_HI = { 214, 165, 138 };
static const rgb_t C_TITLE     = { 226, 178, 152 };
static const rgb_t C_TEXT      = { 224, 214, 206 };
static const rgb_t C_DIM       = { 142, 132, 128 };
static const rgb_t C_DARK_BAR  = { 96,  90,  86 };
static const rgb_t C_ACCENT    = { 217, 124, 124 };
static const rgb_t C_CPU_LO    = { 126, 200, 198 };
static const rgb_t C_CPU_MID   = { 226, 198, 156 };
static const rgb_t C_CPU_HI    = { 222, 110, 112 };
static const rgb_t C_NET_RX    = { 126, 200, 198 };
static const rgb_t C_NET_TX    = { 217, 124, 124 };
static const rgb_t C_WARN      = { 232, 192, 122 };
static const rgb_t C_SEL_BG    = { 68,  58,  56 };
static const rgb_t C_PANEL_HI  = { 174, 196, 192 };

static rgb_t lerp_rgb(rgb_t a, rgb_t b, double t) {
    if (t <= 0.0) return a;
    if (t >= 1.0) return b;
    rgb_t out = {
        (uint8_t)(a.r + (b.r - a.r) * t),
        (uint8_t)(a.g + (b.g - a.g) * t),
        (uint8_t)(a.b + (b.b - a.b) * t)
    };
    return out;
}

static rgb_t heat_color(double pct) {
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    if (pct < 50.0) return lerp_rgb(C_CPU_LO, C_CPU_MID, pct / 50.0);
    return lerp_rgb(C_CPU_MID, C_CPU_HI, (pct - 50.0) / 50.0);
}

static int utf8_width(const char *s) {
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0u) != 0x80u) w++;
    }
    return w;
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (dst_sz == 0) return;
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memmove(dst, src, n);
    dst[n] = '\0';
}

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} outbuf_t;

typedef struct {
    char    ch[4];
    uint8_t len;
    uint8_t attr;
    rgb_t   fg;
    rgb_t   bg;
} cell_t;

static outbuf_t g_out = {0};
static char g_scratch[SCRATCH_SZ];

static bool    g_is_linux_tty = false;
static bool    g_use_sync = true;
static cell_t *g_cur_buf = NULL;
static cell_t *g_prev_buf = NULL;
static int     g_rows = 40, g_cols = 120;
static int     g_buf_rows = 0;
static int     g_buf_cols = 0;
static bool    g_force_full = true;
static int     g_cur_r = 0;
static int     g_cur_c = 0;
static rgb_t   g_cur_fg = { 224, 214, 206 };
static rgb_t   g_cur_bg = { 28,  25,  24 };
static uint8_t g_cur_attr = 0;

static void detect_term_caps(void) {
    const char *term = getenv("TERM");
    const char *ct = getenv("COLORTERM");
    if (term && strcmp(term, "linux") == 0) {
        g_is_linux_tty = true;
        g_use_sync = false;
    } else if (ct && (strstr(ct, "truecolor") || strstr(ct, "24bit"))) {
        g_is_linux_tty = false;
        g_use_sync = true;
    } else if (term && (strstr(term, "xterm") || strstr(term, "kitty") ||
                        strstr(term, "alacritty") || strstr(term, "foot") ||
                        strstr(term, "wezterm") || strstr(term, "tmux") ||
                        strstr(term, "screen") || strstr(term, "256color"))) {
        g_is_linux_tty = false;
        g_use_sync = true;
    } else {
        g_is_linux_tty = false;
        g_use_sync = false;
    }
}

static int rgb_to_ansi16(rgb_t c) {
    static const rgb_t pal[16] = {
        {   0,   0,   0 }, { 170,   0,   0 }, {   0, 170,   0 }, { 170,  85,   0 },
        {   0,   0, 170 }, { 170,   0, 170 }, {   0, 170, 170 }, { 170, 170, 170 },
        {  85,  85,  85 }, { 255,  85,  85 }, {  85, 255,  85 }, { 255, 255,  85 },
        {  85,  85, 255 }, { 255,  85, 255 }, {  85, 255, 255 }, { 255, 255, 255 }
    };
    int best = 7;
    int best_d = 0x7fffffff;
    for (int i = 0; i < 16; i++) {
        int dr = (int)c.r - (int)pal[i].r;
        int dg = (int)c.g - (int)pal[i].g;
        int db = (int)c.b - (int)pal[i].b;
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

static inline bool rgb_eq(rgb_t a, rgb_t b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

static void screen_ensure_size(void) {
    if (g_buf_rows == g_rows && g_buf_cols == g_cols && g_cur_buf && g_prev_buf) return;
    free(g_cur_buf);
    free(g_prev_buf);
    size_t n = (size_t)g_rows * (size_t)g_cols;
    if (n == 0) n = 1;
    g_cur_buf = calloc(n, sizeof(cell_t));
    g_prev_buf = calloc(n, sizeof(cell_t));
    if (!g_cur_buf || !g_prev_buf) _exit(1);
    g_buf_rows = g_rows;
    g_buf_cols = g_cols;
    g_force_full = true;
}

static void ob_reserve(size_t extra) {
    if (g_out.len + extra + 1 <= g_out.cap) return;
    size_t ncap = g_out.cap ? (g_out.cap + g_out.cap / 2) : 16384;
    while (ncap < g_out.len + extra + 1) ncap *= 2;
    char *p = realloc(g_out.data, ncap);
    if (!p) _exit(1);
    g_out.data = p;
    g_out.cap = ncap;
}

static inline void out_raw(const char *s, size_t n) {
    ob_reserve(n);
    memcpy(g_out.data + g_out.len, s, n);
    g_out.len += n;
}

static inline char *put_uint(char *p, unsigned int v) {
    if (v >= 100) {
        *p++ = (char)('0' + (v / 100));
        v %= 100;
        *p++ = (char)('0' + (v / 10));
        *p++ = (char)('0' + (v % 10));
    } else if (v >= 10) {
        *p++ = (char)('0' + (v / 10));
        *p++ = (char)('0' + (v % 10));
    } else {
        *p++ = (char)('0' + v);
    }
    return p;
}

static inline char *put_int_any(char *p, int v) {
    char tmp[16];
    int i = 0;
    unsigned int u = (unsigned int)v;
    if (v < 0) {
        *p++ = '-';
        u = (unsigned int)(-v);
    }
    if (u == 0) {
        *p++ = '0';
        return p;
    }
    while (u > 0) {
        tmp[i++] = (char)('0' + (u % 10));
        u /= 10;
    }
    while (i > 0) *p++ = tmp[--i];
    return p;
}

static inline void out_move_seq(int r, int c) {
    char tmp[32];
    char *p = tmp;
    *p++ = '\x1b';
    *p++ = '[';
    p = put_int_any(p, r);
    *p++ = ';';
    p = put_int_any(p, c);
    *p++ = 'H';
    out_raw(tmp, (size_t)(p - tmp));
}

static inline void out_rgb_seq(bool is_bg, rgb_t c) {
    char tmp[24];
    char *p = tmp;
    *p++ = '\x1b';
    *p++ = '[';
    *p++ = is_bg ? '4' : '3';
    *p++ = '8';
    *p++ = ';';
    *p++ = '2';
    *p++ = ';';
    p = put_uint(p, c.r);
    *p++ = ';';
    p = put_uint(p, c.g);
    *p++ = ';';
    p = put_uint(p, c.b);
    *p++ = 'm';
    out_raw(tmp, (size_t)(p - tmp));
}

static inline void out_ansi_sgr2(int a, int b) {
    char tmp[16];
    char *p = tmp;
    *p++ = '\x1b';
    *p++ = '[';
    p = put_uint(p, (unsigned int)a);
    *p++ = ';';
    p = put_uint(p, (unsigned int)b);
    *p++ = 'm';
    out_raw(tmp, (size_t)(p - tmp));
}

static inline void out_ansi_sgr1(int a) {
    char tmp[12];
    char *p = tmp;
    *p++ = '\x1b';
    *p++ = '[';
    p = put_uint(p, (unsigned int)a);
    *p++ = 'm';
    out_raw(tmp, (size_t)(p - tmp));
}

static void ob_clear(void) {
    g_out.len = 0;
    screen_ensure_size();
    cell_t blank;
    blank.ch[0] = ' ';
    blank.ch[1] = 0;
    blank.ch[2] = 0;
    blank.ch[3] = 0;
    blank.len = 1;
    blank.attr = 0;
    blank.fg = C_TEXT;
    blank.bg = C_BG;
    size_t total = (size_t)g_buf_rows * (size_t)g_buf_cols;
    for (size_t i = 0; i < total; i++) g_cur_buf[i] = blank;
    g_cur_r = 0;
    g_cur_c = 0;
    g_cur_fg = C_TEXT;
    g_cur_bg = C_BG;
    g_cur_attr = 0;
}

static void ob_raw(const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1b && i + 1 < n && s[i + 1] == '[') {
            size_t j = i + 2;
            while (j < n && (unsigned char)s[j] != 'm') j++;
            if (j < n && s[j] == 'm') {
                size_t slen = j - (i + 2);
                if (slen == 3 && memcmp(s + i + 2, "1;4", 3) == 0) g_cur_attr |= 3;
                else if (slen == 5 && memcmp(s + i + 2, "22;24", 5) == 0) g_cur_attr &= (uint8_t)~3u;
                else if (slen == 1 && s[i + 2] == '0') { g_cur_attr = 0; g_cur_fg = C_TEXT; g_cur_bg = C_BG; }
                i = j + 1;
                continue;
            }
        }
        size_t clen = 1;
        if ((c & 0xE0u) == 0xC0u) clen = 2;
        else if ((c & 0xF0u) == 0xE0u) clen = 3;
        else if ((c & 0xF8u) == 0xF0u) clen = 4;
        if (i + clen > n) clen = n - i;
        if (g_cur_r >= 0 && g_cur_r < g_buf_rows && g_cur_c >= 0 && g_cur_c < g_buf_cols) {
            cell_t *cell = &g_cur_buf[(size_t)g_cur_r * (size_t)g_buf_cols + (size_t)g_cur_c];
            memcpy(cell->ch, s + i, clen);
            cell->len = (uint8_t)clen;
            cell->attr = g_cur_attr;
            cell->fg = g_cur_fg;
            cell->bg = g_cur_bg;
        }
        g_cur_c++;
        i += clen;
    }
}

static inline void ob_str(const char *s) { ob_raw(s, strlen(s)); }

static void ob_str_clip(const char *s, int max_cols) {
    if (max_cols <= 0) return;
    const unsigned char *p = (const unsigned char *)s;
    int cols = 0;
    while (*p && cols < max_cols) {
        size_t clen = 1;
        if ((*p & 0xE0u) == 0xC0u) clen = 2;
        else if ((*p & 0xF0u) == 0xE0u) clen = 3;
        else if ((*p & 0xF8u) == 0xF0u) clen = 4;
        ob_raw((const char *)p, clen);
        p += clen;
        cols++;
    }
}

static void ob_fmt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ob_fmt(const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n < sizeof(tmp)) {
        ob_raw(tmp, (size_t)n);
    } else {
        char *dyn = malloc((size_t)n + 1);
        if (!dyn) return;
        va_start(ap, fmt);
        n = vsnprintf(dyn, (size_t)n + 1, fmt, ap);
        va_end(ap);
        if (n > 0) ob_raw(dyn, (size_t)n);
        free(dyn);
    }
}

static inline void ob_move(int r, int c) {
    g_cur_r = r < 0 ? 0 : r;
    g_cur_c = c < 0 ? 0 : c;
}

static inline void ob_fg(rgb_t c) { g_cur_fg = c; }
static inline void ob_bg(rgb_t c) { g_cur_bg = c; }
static inline void ob_reset(void) { g_cur_attr = 0; g_cur_fg = C_TEXT; g_cur_bg = C_BG; }

static void screen_present(void) {
    g_out.len = 0;
    if (g_use_sync) out_raw("\x1b[?2026h", 8);
    if (g_force_full) out_raw("\x1b[0m\x1b[2J", 8);

    int last_r = -1, last_c = -1;
    bool have_fg = false, have_bg = false, have_attr = false;
    rgb_t last_fg = {0}, last_bg = {0};
    int last_fg16 = -1, last_bg16 = -1;
    uint8_t last_attr = 0;

    for (int r = 0; r < g_buf_rows; r++) {
        size_t row_off = (size_t)r * (size_t)g_buf_cols;
        for (int c = 0; c < g_buf_cols; c++) {
            size_t idx = row_off + (size_t)c;
            cell_t *cur = &g_cur_buf[idx];
            cell_t *prv = &g_prev_buf[idx];
            if (!g_force_full &&
                cur->len == prv->len &&
                cur->attr == prv->attr &&
                rgb_eq(cur->fg, prv->fg) &&
                rgb_eq(cur->bg, prv->bg) &&
                memcmp(cur->ch, prv->ch, cur->len) == 0) {
                continue;
            }
            if (r != last_r || c != last_c) {
                out_move_seq(r + 1, c + 1);
            }
            if (!have_attr || cur->attr != last_attr) {
                if (cur->attr & 2) out_raw("\x1b[4m", 4);
                else out_raw("\x1b[24m", 5);
                if (!g_is_linux_tty) {
                    if (cur->attr & 1) out_raw("\x1b[1m", 4);
                    else out_raw("\x1b[22m", 5);
                }
                last_attr = cur->attr;
                have_attr = true;
            }
            if (g_is_linux_tty) {
                int fg16 = rgb_to_ansi16(cur->fg);
                if ((cur->attr & 1) && fg16 < 8) fg16 += 8;
                if (!have_fg || fg16 != last_fg16) {
                    if (fg16 >= 8) out_ansi_sgr2(1, 30 + (fg16 - 8));
                    else out_ansi_sgr2(22, 30 + fg16);
                    last_fg16 = fg16;
                    have_fg = true;
                }
                int bg16 = rgb_eq(cur->bg, C_BG) ? -1 : 4;
                if (!have_bg || bg16 != last_bg16) {
                    if (bg16 < 0) out_raw("\x1b[49m", 5);
                    else out_ansi_sgr1(40 + bg16);
                    last_bg16 = bg16;
                    have_bg = true;
                }
            } else {
                if (!have_fg || !rgb_eq(cur->fg, last_fg)) {
                    out_rgb_seq(false, cur->fg);
                    last_fg = cur->fg;
                    have_fg = true;
                }
                if (!have_bg || !rgb_eq(cur->bg, last_bg)) {
                    if (rgb_eq(cur->bg, C_BG)) out_raw("\x1b[49m", 5);
                    else out_rgb_seq(true, cur->bg);
                    last_bg = cur->bg;
                    have_bg = true;
                }
            }
            out_raw(cur->ch, cur->len);
            last_r = r;
            last_c = c + 1;
        }
    }
    if (g_out.len > (g_use_sync ? 8u : 0u)) out_raw("\x1b[0m", 4);
    if (g_use_sync) out_raw("\x1b[?2026l", 8);

    cell_t *tmp = g_prev_buf;
    g_prev_buf = g_cur_buf;
    g_cur_buf = tmp;
    g_force_full = false;
}

static void ob_flush(void) {
    size_t off = 0;
    while (off < g_out.len) {
        ssize_t w = write(STDOUT_FILENO, g_out.data + off, g_out.len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += (size_t)w;
    }
}

static void ob_block_v(int level) {
    static const char *blk[9] = { " ", "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
    if (level < 0) level = 0;
    if (level > 8) level = 8;
    ob_str(blk[level]);
}

typedef struct {
    float vals[MAX_HIST];
    int   head;
    int   count;
} hist_t;

static void hist_push(hist_t *h, float v) {
    h->vals[h->head] = v;
    h->head = (h->head + 1) % MAX_HIST;
    if (h->count < MAX_HIST) h->count++;
}

static float hist_get_rev(const hist_t *h, int idx_from_newest) {
    if (idx_from_newest < 0 || idx_from_newest >= h->count) return 0.0f;
    int p = (h->head - 1 - idx_from_newest + MAX_HIST) % MAX_HIST;
    return h->vals[p];
}

typedef struct {
    uint64_t user, nice, sys, idle, iowait, irq, softirq, steal;
    double   usage;
} core_stat_t;

typedef struct {
    char        model[64];
    int         num_cores;
    core_stat_t prev[MAX_CORES + 1];
    core_stat_t cur[MAX_CORES + 1];
    double      total_usage;
    double      freq_ghz;
    double      load1, load5, load15;
    double      uptime_sec;
    double      temp_c;
    double      power_w;
    bool        has_temp;
    bool        has_power;
    uint64_t    prev_energy_uj;
    hist_t      hist_total;
    bool        has_bat;
    int         bat_pct;
    double      bat_watts;
    char        bat_status[16];
} cpu_data_t;

typedef struct {
    bool     present;
    bool     is_nvidia;
    char     name[64];
    char     drm_path[160];
    char     hwmon_path[160];
    double   util_pct;
    double   mem_util_pct;
    double   enc_pct;
    double   dec_pct;
    double   temp_c;
    double   power_w;
    uint32_t clk_mhz;
    uint32_t mem_clk_mhz;
    uint64_t vram_total;
    uint64_t vram_used;
    int      pstate;
    double   tx_bps;
    double   rx_bps;
    hist_t   hist_util;
} gpu_info_t;

typedef struct {
    uint64_t total_kb;
    uint64_t free_kb;
    uint64_t avail_kb;
    uint64_t cached_kb;
    uint64_t buffers_kb;
    uint64_t sreclaim_kb;
    uint64_t swap_total_kb;
    uint64_t swap_free_kb;
    double   used_pct, avail_pct, cached_pct, free_pct, swap_pct;
} mem_data_t;

typedef struct {
    char     mount[64];
    char     label[24];
    char     dev[64];
    char     dev_base[32];
    uint64_t total_b;
    uint64_t used_b;
    uint64_t free_b;
    double   used_pct;
    uint64_t prev_io_ms;
    uint64_t prev_read_sec;
    uint64_t prev_write_sec;
    double   io_pct;
    double   read_bps;
    double   write_bps;
    bool     seen_io;
} disk_info_t;

typedef struct {
    char     name[32];
    uint64_t rx_bytes, tx_bytes;
    uint64_t prev_rx, prev_tx;
    double   rx_bps, tx_bps;
    double   rx_top, tx_top;
    bool     valid;
    hist_t   hist_rx;
    hist_t   hist_tx;
} net_iface_t;

typedef struct {
    uint64_t utime;
    uint64_t stime;
    uint64_t starttime;
    uint64_t rss_pages;
    uint64_t vsize_b;
    uint64_t mem_b;
    pid_t    pid;
    pid_t    ppid;
    uid_t    uid;
    float    cpu_pct;
    uint16_t threads;
    int8_t   nice_val;
    char     state;
    uint8_t  depth;
    uint8_t  tree_last;
    char     comm[24];
    char     user[16];
    char     cmd[80];
} proc_entry_t;

typedef struct {
    pid_t    pid;
    uid_t    uid;
    uint64_t ticks;
    uint64_t starttime;
    char     user[16];
    char     cmd[80];
} proc_cache_slot_t;

typedef struct {
    proc_cache_slot_t *slots;
    size_t             cap;
    size_t             len;
} proc_cache_map_t;

typedef struct {
    pid_t pid;
    int   idx;
} pid_idx_slot_t;

typedef struct {
    uid_t uid;
    char  name[16];
    bool  valid;
} uid_cache_t;

typedef enum {
    SORT_CPU = 0,
    SORT_MEM,
    SORT_PID,
    SORT_NAME,
    SORT_THREADS,
    SORT_USER,
    SORT_COUNT
} sort_mode_t;

static const char *SORT_NAMES[SORT_COUNT] = {
    "cpu", "memory", "pid", "program", "threads", "user"
};

typedef enum {
    MODE_NORMAL = 0,
    MODE_FILTER,
    MODE_INFO,
    MODE_SIGNALS,
    MODE_NICE,
    MODE_CONFIRM_KILL,
    MODE_MENU
} ui_mode_t;

static struct termios g_orig_term;
static bool           g_term_raw = false;
static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_resized = 0;

static long           g_page_size = 4096;

static cpu_data_t     g_cpu;
static gpu_info_t     g_gpus[MAX_GPUS];
static int            g_gpu_count = 0;
static mem_data_t     g_mem;
static disk_info_t    g_disks[MAX_DISKS];
static int            g_disk_count = 0;
static net_iface_t    g_nets[MAX_NET_IFACES];
static int            g_net_count = 0;
static int            g_net_sel = 0;
static bool           g_net_user_picked = false;
static bool           g_net_auto = true;
static bool           g_net_zero = false;
static bool           g_net_sync = false;

static proc_entry_t    *g_procs = NULL;
static proc_entry_t   **g_view = NULL;
static proc_entry_t   **g_tmp_view = NULL;
static proc_cache_map_t g_prev_map = {0};
static proc_cache_map_t g_cur_map = {0};
static pid_idx_slot_t  *g_tree_pid_map = NULL;
static size_t           g_tree_pid_cap = 0;
static int             *g_tree_head = NULL;
static int             *g_tree_next = NULL;
static uint8_t         *g_tree_has_parent = NULL;
static int              g_tree_arr_cap = 0;
static int              g_proc_cap = 0;
static int              g_proc_count = 0;
static int              g_view_count = 0;
static uint64_t         g_prev_total_ticks = 0;
static uint64_t         g_cur_total_ticks = 0;
static uid_cache_t      g_uid_cache[UID_CACHE_SIZE];

static bool           g_show_cpu  = true;
static bool           g_show_gpu  = true;
static bool           g_use_nvml  = false;
static bool           g_show_mem  = true;
static bool           g_show_net  = true;
static bool           g_show_proc = true;

static int            g_interval_ms = 2000;
static sort_mode_t    g_sort_mode = SORT_MEM;
static bool           g_sort_rev = false;
static bool           g_tree_mode = false;
static bool           g_per_core = false;
static bool           g_proc_paused = false;
static bool           g_follow_pid = false;
static pid_t          g_followed_pid = -1;

static int            g_sel_idx = 0;
static int            g_scroll_off = 0;
static char           g_filter[FILTER_MAX] = "";
static int            g_filter_len = 0;
static ui_mode_t      g_mode = MODE_NORMAL;
static int            g_sig_sel = 0;
static int            g_pending_sig = 0;
static pid_t          g_pending_pid = -1;
static char           g_pending_sig_name[24] = "";
static char           g_pending_comm[32] = "";
static char           g_nice_buf[8] = "";
static char           g_status_msg[96] = "";
static double         g_status_until = 0.0;
static double         g_last_sample_ts = 0.0;
static double         g_last_disk_ts = 0.0;
static bool           g_pending_g = false;

static int            g_proc_y = 0, g_proc_x = 0, g_proc_w = 0, g_proc_h = 0;
static int            g_proc_list_y = 0, g_proc_list_h = 0;
static bool           g_dragging_sb = false;
static int            g_sb_grab_off = 0;
static bool           g_follow_sel = true;

typedef struct { int num; const char *name; const char *desc; } sig_item_t;
static const sig_item_t g_signals[] = {
    { SIGTERM, "SIGTERM (15)", "Graceful terminate" },
    { SIGKILL, "SIGKILL (9)",  "Force kill" },
    { SIGHUP,  "SIGHUP  (1)",  "Hangup / reload" },
    { SIGINT,  "SIGINT  (2)",  "Interrupt" },
    { SIGSTOP, "SIGSTOP (19)", "Stop / pause" },
    { SIGCONT, "SIGCONT (18)", "Continue" },
    { SIGUSR1, "SIGUSR1 (10)", "User signal 1" },
    { SIGUSR2, "SIGUSR2 (12)", "User signal 2" },
};
#define NUM_SIG_ITEMS ((int)(sizeof(g_signals) / sizeof(g_signals[0])))

static inline uint32_t hash_pid(pid_t pid) {
    uint32_t x = (uint32_t)pid;
    x = ((x >> 16) ^ x) * 0x45d9f3bu;
    x = ((x >> 16) ^ x) * 0x45d9f3bu;
    x = (x >> 16) ^ x;
    return x;
}

static void pcm_ensure(proc_cache_map_t *m, size_t need) {
    size_t want_cap = 256;
    while (want_cap < need * 2) want_cap *= 2;
    if (m->cap >= want_cap) return;
    free(m->slots);
    m->slots = calloc(want_cap, sizeof(proc_cache_slot_t));
    if (!m->slots) _exit(1);
    m->cap = want_cap;
    m->len = 0;
}

static inline void pcm_reset(proc_cache_map_t *m) {
    if (m->cap > 0) memset(m->slots, 0, m->cap * sizeof(proc_cache_slot_t));
    m->len = 0;
}

static proc_cache_slot_t *pcm_find(const proc_cache_map_t *m, pid_t pid) {
    if (m->cap == 0 || pid <= 0) return NULL;
    size_t mask = m->cap - 1;
    size_t idx = hash_pid(pid) & mask;
    while (m->slots[idx].pid != 0) {
        if (m->slots[idx].pid == pid) return &m->slots[idx];
        idx = (idx + 1) & mask;
    }
    return NULL;
}

static void pcm_insert(proc_cache_map_t *m, const proc_entry_t *pe) {
    if ((m->len + 1) * 2 >= m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 256;
        proc_cache_slot_t *ns = calloc(ncap, sizeof(proc_cache_slot_t));
        if (!ns) _exit(1);
        size_t mask = ncap - 1;
        for (size_t i = 0; i < m->cap; i++) {
            if (m->slots[i].pid != 0) {
                size_t idx = hash_pid(m->slots[i].pid) & mask;
                while (ns[idx].pid != 0) idx = (idx + 1) & mask;
                ns[idx] = m->slots[i];
            }
        }
        free(m->slots);
        m->slots = ns;
        m->cap = ncap;
    }
    size_t mask = m->cap - 1;
    size_t idx = hash_pid(pe->pid) & mask;
    while (m->slots[idx].pid != 0) idx = (idx + 1) & mask;
    proc_cache_slot_t *s = &m->slots[idx];
    s->pid = pe->pid;
    s->uid = pe->uid;
    s->ticks = pe->utime + pe->stime;
    s->starttime = pe->starttime;
    memcpy(s->user, pe->user, sizeof(s->user));
    memcpy(s->cmd, pe->cmd, sizeof(s->cmd));
    m->len++;
}

static void ensure_proc_cap(int need) {
    if (need <= g_proc_cap) return;
    int ncap = g_proc_cap ? g_proc_cap * 2 : 128;
    while (ncap < need) ncap *= 2;
    proc_entry_t  *np = realloc(g_procs, (size_t)ncap * sizeof(proc_entry_t));
    proc_entry_t **nv = realloc(g_view, (size_t)ncap * sizeof(proc_entry_t *));
    proc_entry_t **nt = realloc(g_tmp_view, (size_t)ncap * sizeof(proc_entry_t *));
    if (!np || !nv || !nt) _exit(1);
    g_procs = np;
    g_view = nv;
    g_tmp_view = nt;
    g_proc_cap = ncap;
    pcm_ensure(&g_cur_map, (size_t)ncap);
    pcm_ensure(&g_prev_map, (size_t)ncap);
}

static void ensure_tree_cap(int n) {
    if (n > g_tree_arr_cap) {
        int ncap = g_tree_arr_cap ? g_tree_arr_cap * 2 : 128;
        while (ncap < n) ncap *= 2;
        int *nh = realloc(g_tree_head, (size_t)ncap * sizeof(int));
        int *nn = realloc(g_tree_next, (size_t)ncap * sizeof(int));
        uint8_t *hp = realloc(g_tree_has_parent, (size_t)ncap);
        if (!nh || !nn || !hp) _exit(1);
        g_tree_head = nh;
        g_tree_next = nn;
        g_tree_has_parent = hp;
        g_tree_arr_cap = ncap;
    }
    size_t want_map = 256;
    while (want_map < (size_t)n * 2) want_map *= 2;
    if (want_map > g_tree_pid_cap) {
        pid_idx_slot_t *nm = realloc(g_tree_pid_map, want_map * sizeof(pid_idx_slot_t));
        if (!nm) _exit(1);
        g_tree_pid_map = nm;
        g_tree_pid_cap = want_map;
    }
}

static void free_all_mem(void) {
    free(g_procs);
    free(g_view);
    free(g_tmp_view);
    free(g_prev_map.slots);
    free(g_cur_map.slots);
    free(g_tree_pid_map);
    free(g_tree_head);
    free(g_tree_next);
    free(g_tree_has_parent);
    free(g_cur_buf);
    free(g_prev_buf);
    free(g_out.data);
    g_cur_buf = NULL;
    g_prev_buf = NULL;
    g_procs = NULL;
    g_view = NULL;
    g_tmp_view = NULL;
    g_prev_map.slots = NULL;
    g_cur_map.slots = NULL;
    g_tree_pid_map = NULL;
    g_tree_head = NULL;
    g_tree_next = NULL;
    g_tree_has_parent = NULL;
    g_out.data = NULL;
    g_proc_cap = 0;
    g_tree_arr_cap = 0;
    g_tree_pid_cap = 0;
}

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_status_msg, sizeof(g_status_msg), fmt, ap);
    va_end(ap);
    g_status_until = now_sec() + 2.5;
}

static ssize_t read_file_fast(const char *path, char *buf, size_t max_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t tot = 0;
    while (tot < max_len - 1) {
        ssize_t r = read(fd, buf + tot, max_len - 1 - tot);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        tot += (size_t)r;
    }
    close(fd);
    buf[tot] = '\0';
    return (ssize_t)tot;
}

static bool read_uint64_file(const char *path, uint64_t *out) {
    char buf[64];
    if (read_file_fast(path, buf, sizeof(buf)) <= 0) return false;
    char *end = NULL;
    unsigned long long v = strtoull(buf, &end, 10);
    if (end == buf) return false;
    *out = (uint64_t)v;
    return true;
}

static void fmt_bytes(uint64_t b, char *out, size_t n, bool bits) {
    static const char *bu[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    static const char *bi[] = { "bps", "Kbps", "Mbps", "Gbps", "Tbps" };
    double v = bits ? (double)b * 8.0 : (double)b;
    double div = bits ? 1000.0 : 1024.0;
    int i = 0;
    while (v >= div && i < 4) { v /= div; i++; }
    if (i == 0 || v >= 100.0) snprintf(out, n, "%.0f %s", v, bits ? bi[i] : bu[i]);
    else if (v >= 10.0) snprintf(out, n, "%.1f %s", v, bits ? bi[i] : bu[i]);
    else snprintf(out, n, "%.2f %s", v, bits ? bi[i] : bu[i]);
}

static void fmt_bytes_short(uint64_t b, char *out, size_t n) {
    static const char *u[] = { "B", "K", "M", "G", "T" };
    double v = (double)b;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    if (i == 0 || v >= 10.0) snprintf(out, n, "%.0f%s", v, u[i]);
    else snprintf(out, n, "%.1f%s", v, u[i]);
}

static void fmt_uptime(double sec, char *out, size_t n) {
    uint64_t s = (uint64_t)(sec < 0 ? 0 : sec);
    uint64_t d = s / 86400; s %= 86400;
    uint64_t h = s / 3600;  s %= 3600;
    uint64_t m = s / 60;    s %= 60;
    if (d > 0) snprintf(out, n, "%lud %02lu:%02lu:%02lu",
                        (unsigned long)d, (unsigned long)h,
                        (unsigned long)m, (unsigned long)s);
    else snprintf(out, n, "%02lu:%02lu:%02lu",
                  (unsigned long)h, (unsigned long)m, (unsigned long)s);
}

static bool str_contains_ci_fast(const char *hay, const char *ndl_low, size_t nlen) {
    if (nlen == 0) return true;
    unsigned char first = (unsigned char)ndl_low[0];
    for (const char *h = hay; *h; h++) {
        if (g_ascii_lower[(unsigned char)*h] != first) continue;
        size_t j = 1;
        while (j < nlen && h[j] && g_ascii_lower[(unsigned char)h[j]] == (unsigned char)ndl_low[j]) j++;
        if (j == nlen) return true;
    }
    return false;
}

static const char *lookup_uid(uid_t uid) {
    unsigned h = (unsigned)uid % UID_CACHE_SIZE;
    if (g_uid_cache[h].valid && g_uid_cache[h].uid == uid)
        return g_uid_cache[h].name;
    struct passwd *pw = getpwuid(uid);
    g_uid_cache[h].uid = uid;
    g_uid_cache[h].valid = true;
    if (pw && pw->pw_name) copy_str(g_uid_cache[h].name, sizeof(g_uid_cache[h].name), pw->pw_name);
    else snprintf(g_uid_cache[h].name, sizeof(g_uid_cache[h].name), "%u", (unsigned)uid);
    return g_uid_cache[h].name;
}

static void on_sigint(int s) { (void)s; g_running = 0; }
static void on_sigwinch(int s) { (void)s; g_resized = 1; }

static void term_update_size(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 && ws.ws_col > 0) {
        g_rows = ws.ws_row;
        g_cols = ws.ws_col;
    }
}

static void term_restore(void) {
    if (g_term_raw) {
        const char *seq = g_is_linux_tty
            ? "\x1b[?25h\x1b[0m\x1b[2J\x1b[H"
            : "\x1b[?1006l\x1b[?1002l\x1b[?25h\x1b[0m\x1b[?1049l";
        ssize_t unused = write(STDOUT_FILENO, seq, strlen(seq));
        (void)unused;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_term);
        g_term_raw = false;
    }
}

static bool term_init(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return false;
    if (tcgetattr(STDIN_FILENO, &g_orig_term) != 0) return false;
    struct termios raw = g_orig_term;
    raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_oflag &= ~(OPOST);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return false;
    g_term_raw = true;
    atexit(term_restore);
    detect_term_caps();
    const char *seq = g_is_linux_tty
        ? "\x1b[?25l\x1b[2J"
        : "\x1b[?1049h\x1b[?25l\x1b[?1002h\x1b[?1006h\x1b[2J";
    ssize_t unused = write(STDOUT_FILENO, seq, strlen(seq));
    (void)unused;
    term_update_size();
    return true;
}

static void cpu_init_model(void) {
    if (read_file_fast("/proc/cpuinfo", g_scratch, SCRATCH_SZ) <= 0) {
        copy_str(g_cpu.model, sizeof(g_cpu.model), "CPU");
        return;
    }
    char *line = g_scratch;
    while (line) {
        if (strncmp(line, "model name", 10) == 0) {
            char *colon = strchr(line, ':');
            if (colon) {
                colon++;
                while (*colon == ' ' || *colon == '\t') colon++;
                char *nl = strchr(colon, '\n');
                if (nl) *nl = '\0';
                if (strncmp(colon, "AMD ", 4) == 0) colon += 4;
                copy_str(g_cpu.model, sizeof(g_cpu.model), colon);
                char *p = strstr(g_cpu.model, " with Radeon");
                if (p) *p = '\0';
                p = strstr(g_cpu.model, " CPU @");
                if (p) *p = '\0';
                return;
            }
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    copy_str(g_cpu.model, sizeof(g_cpu.model), "CPU");
}

static char g_temp_path[PATH_BUF] = "";
static char g_bat_cap_path[PATH_BUF] = "";
static char g_bat_stat_path[PATH_BUF] = "";
static char g_bat_pwr_path[PATH_BUF] = "";
static char g_bat_cur_path[PATH_BUF] = "";
static char g_bat_volt_path[PATH_BUF] = "";
static bool g_paths_cached = false;

static void cache_sysfs_paths(void) {
    if (g_paths_cached) return;
    g_paths_cached = true;
    DIR *d = opendir("/sys/class/hwmon");
    if (d) {
        struct dirent *de;
        char fallback[PATH_BUF] = "";
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char path[PATH_BUF], name[64];
            snprintf(path, sizeof(path), "/sys/class/hwmon/%.200s/name", de->d_name);
            if (read_file_fast(path, name, sizeof(name)) <= 0) continue;
            char *nl = strchr(name, '\n');
            if (nl) *nl = '\0';
            bool is_cpu = (strcmp(name, "coretemp") == 0 ||
                           strcmp(name, "k10temp") == 0 ||
                           strcmp(name, "zenpower") == 0 ||
                           strcmp(name, "cpu_thermal") == 0);
            snprintf(path, sizeof(path), "/sys/class/hwmon/%.200s/temp1_input", de->d_name);
            uint64_t mv = 0;
            if (read_uint64_file(path, &mv) && mv > 0 && mv < 150000) {
                if (is_cpu) { copy_str(g_temp_path, sizeof(g_temp_path), path); break; }
                if (!fallback[0]) copy_str(fallback, sizeof(fallback), path);
            }
        }
        closedir(d);
        if (!g_temp_path[0] && fallback[0]) copy_str(g_temp_path, sizeof(g_temp_path), fallback);
    }
    if (!g_temp_path[0]) {
        uint64_t mv = 0;
        if (read_uint64_file("/sys/class/thermal/thermal_zone0/temp", &mv) && mv > 0 && mv < 150000)
            copy_str(g_temp_path, sizeof(g_temp_path), "/sys/class/thermal/thermal_zone0/temp");
    }
    d = opendir("/sys/class/power_supply");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "BAT", 3) != 0) continue;
            snprintf(g_bat_cap_path, sizeof(g_bat_cap_path), "/sys/class/power_supply/%.200s/capacity", de->d_name);
            snprintf(g_bat_stat_path, sizeof(g_bat_stat_path), "/sys/class/power_supply/%.200s/status", de->d_name);
            snprintf(g_bat_pwr_path, sizeof(g_bat_pwr_path), "/sys/class/power_supply/%.200s/power_now", de->d_name);
            snprintf(g_bat_cur_path, sizeof(g_bat_cur_path), "/sys/class/power_supply/%.200s/current_now", de->d_name);
            snprintf(g_bat_volt_path, sizeof(g_bat_volt_path), "/sys/class/power_supply/%.200s/voltage_now", de->d_name);
            break;
        }
        closedir(d);
    }
}

static void read_cpu_temp_and_power(double dt) {
    cache_sysfs_paths();
    g_cpu.has_temp = false;
    if (g_temp_path[0]) {
        uint64_t mv = 0;
        if (read_uint64_file(g_temp_path, &mv) && mv > 0 && mv < 150000) {
            g_cpu.temp_c = (double)mv / 1000.0;
            g_cpu.has_temp = true;
        }
    }
    uint64_t ej = 0;
    if ((read_uint64_file("/sys/class/powercap/intel-rapl:0/energy_uj", &ej) ||
         read_uint64_file("/sys/class/powercap/intel-rapl/intel-rapl:0/energy_uj", &ej)) && ej > 0) {
        if (g_cpu.prev_energy_uj > 0 && dt > 0.05 && ej >= g_cpu.prev_energy_uj) {
            g_cpu.power_w = ((double)(ej - g_cpu.prev_energy_uj) / 1e6) / dt;
            g_cpu.has_power = true;
        }
        g_cpu.prev_energy_uj = ej;
    }
}

static void read_battery(void) {
    cache_sysfs_paths();
    g_cpu.has_bat = false;
    if (!g_bat_cap_path[0]) return;
    uint64_t cap = 0;
    if (!read_uint64_file(g_bat_cap_path, &cap)) return;
    g_cpu.bat_pct = (int)(cap > 100 ? 100 : cap);
    g_cpu.has_bat = true;
    char buf[64];
    if (read_file_fast(g_bat_stat_path, buf, sizeof(buf)) > 0) {
        char *nl = strchr(buf, '\n');
        if (nl) *nl = '\0';
        copy_str(g_cpu.bat_status, sizeof(g_cpu.bat_status), buf);
    }
    uint64_t pw = 0;
    if (read_uint64_file(g_bat_pwr_path, &pw)) {
        g_cpu.bat_watts = (double)pw / 1e6;
    } else {
        uint64_t cur = 0, volt = 0;
        bool hc = read_uint64_file(g_bat_cur_path, &cur);
        bool hv = read_uint64_file(g_bat_volt_path, &volt);
        if (hc && hv) g_cpu.bat_watts = ((double)cur * (double)volt) / 1e12;
    }
}

static inline uint64_t parse_u64_adv(const char **pp) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    uint64_t v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10u + (uint64_t)(*p - '0');
        p++;
    }
    *pp = p;
    return v;
}

static void collect_cpu(double dt) {
    if (read_file_fast("/proc/stat", g_scratch, SCRATCH_SZ) <= 0) return;

    int cores = 0;
    char *line = g_scratch;
    while (line && strncmp(line, "cpu", 3) == 0) {
        int idx = -1;
        if (line[3] == ' ') idx = 0;
        else if (line[3] >= '0' && line[3] <= '9') {
            idx = atoi(line + 3) + 1;
            if (idx > cores) cores = idx;
        }
        if (idx >= 0 && idx <= MAX_CORES) {
            core_stat_t cs = {0};
            const char *p = strchr(line, ' ');
            if (p) {
                cs.user    = parse_u64_adv(&p);
                cs.nice    = parse_u64_adv(&p);
                cs.sys     = parse_u64_adv(&p);
                cs.idle    = parse_u64_adv(&p);
                cs.iowait  = parse_u64_adv(&p);
                cs.irq     = parse_u64_adv(&p);
                cs.softirq = parse_u64_adv(&p);
                cs.steal   = parse_u64_adv(&p);
                uint64_t prev_idle = g_cpu.prev[idx].idle + g_cpu.prev[idx].iowait;
                uint64_t cur_idle  = cs.idle + cs.iowait;
                uint64_t prev_tot  = g_cpu.prev[idx].user + g_cpu.prev[idx].nice +
                                     g_cpu.prev[idx].sys  + g_cpu.prev[idx].idle +
                                     g_cpu.prev[idx].iowait + g_cpu.prev[idx].irq +
                                     g_cpu.prev[idx].softirq + g_cpu.prev[idx].steal;
                uint64_t cur_tot   = cs.user + cs.nice + cs.sys + cs.idle +
                                     cs.iowait + cs.irq + cs.softirq + cs.steal;
                uint64_t dtot = cur_tot - prev_tot;
                uint64_t didle = cur_idle - prev_idle;
                if (idx == 0) {
                    g_prev_total_ticks = prev_tot;
                    g_cur_total_ticks = cur_tot;
                }
                if (dtot > 0 && prev_tot > 0)
                    cs.usage = 100.0 * (double)(dtot - (didle <= dtot ? didle : dtot)) / (double)dtot;
                else
                    cs.usage = 0.0;
                g_cpu.prev[idx] = g_cpu.cur[idx];
                g_cpu.cur[idx] = cs;
            }
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    if (cores > MAX_CORES) cores = MAX_CORES;
    g_cpu.num_cores = cores;
    g_cpu.total_usage = g_cpu.cur[0].usage;
    hist_push(&g_cpu.hist_total, (float)g_cpu.total_usage);

    uint64_t khz = 0;
    if (read_uint64_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", &khz) && khz > 0) {
        g_cpu.freq_ghz = (double)khz / 1e6;
    } else if (read_file_fast("/proc/cpuinfo", g_scratch, SCRATCH_SZ) > 0) {
        char *p = strstr(g_scratch, "cpu MHz");
        if (p) {
            p = strchr(p, ':');
            if (p) g_cpu.freq_ghz = atof(p + 1) / 1000.0;
        }
    }
    if (read_file_fast("/proc/loadavg", g_scratch, 128) > 0)
        sscanf(g_scratch, "%lf %lf %lf", &g_cpu.load1, &g_cpu.load5, &g_cpu.load15);
    if (read_file_fast("/proc/uptime", g_scratch, 64) > 0)
        g_cpu.uptime_sec = atof(g_scratch);
    read_cpu_temp_and_power(dt);
    read_battery();
}

static void collect_nvidia_smi(void) {
    if (!g_use_nvml) return;
    FILE *fp = popen("nvidia-smi --query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw,clocks.gr,clocks.mem,pstate,utilization.encoder,utilization.decoder --format=csv,noheader,nounits 2>/dev/null", "r");
    if (!fp) return;
    char line[256];
    int n_idx = 0;
    while (fgets(line, sizeof(line), fp) && n_idx < MAX_GPUS) {
        char name[96] = "", pstate[16] = "";
        double util = 0, mem_used_m = 0, mem_tot_m = 0, temp = 0, pwr = 0, enc = 0, dec = 0;
        unsigned int clk = 0, mclk = 0;
        int parsed = sscanf(line, " %95[^,], %lf, %lf, %lf, %lf, %lf, %u, %u, %15[^,], %lf, %lf",
                            name, &util, &mem_used_m, &mem_tot_m, &temp, &pwr,
                            &clk, &mclk, pstate, &enc, &dec);
        if (parsed >= 6) {
            int slot = -1, seen = 0;
            for (int i = 0; i < g_gpu_count; i++) {
                if (g_gpus[i].is_nvidia) {
                    if (seen == n_idx) { slot = i; break; }
                    seen++;
                }
            }
            if (slot < 0 && g_gpu_count < MAX_GPUS) {
                slot = g_gpu_count++;
                memset(&g_gpus[slot], 0, sizeof(gpu_info_t));
            }
            if (slot >= 0) {
                gpu_info_t *g = &g_gpus[slot];
                g->present = true;
                g->is_nvidia = true;
                const char *np = name;
                if (strncmp(np, "NVIDIA ", 7) == 0) np += 7;
                copy_str(g->name, sizeof(g->name), np);
                g->util_pct = util;
                g->vram_used = (uint64_t)(mem_used_m * 1024.0 * 1024.0);
                g->vram_total = (uint64_t)(mem_tot_m * 1024.0 * 1024.0);
                g->mem_util_pct = g->vram_total > 0 ? 100.0 * (double)g->vram_used / (double)g->vram_total : 0.0;
                g->temp_c = temp;
                g->power_w = pwr;
                g->clk_mhz = clk;
                g->mem_clk_mhz = mclk;
                if (pstate[0] == 'P' && isdigit((unsigned char)pstate[1])) g->pstate = atoi(pstate + 1);
                g->enc_pct = enc;
                g->dec_pct = dec;
                hist_push(&g->hist_util, (float)g->util_pct);
            }
            n_idx++;
        }
    }
    pclose(fp);
}

static void gpu_init(void) {
    g_gpu_count = 0;
    DIR *d = opendir("/sys/class/drm");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_gpu_count < MAX_GPUS) {
        if (strncmp(de->d_name, "card", 4) != 0) continue;
        if (strchr(de->d_name, '-') != NULL) continue;
        char base[PATH_BUF], vendor_s[32], vpath[PATH_BUF];
        snprintf(base, sizeof(base), "/sys/class/drm/%.200s/device", de->d_name);
        snprintf(vpath, sizeof(vpath), "%.500s/vendor", base);
        if (read_file_fast(vpath, vendor_s, sizeof(vendor_s)) <= 0) continue;
        bool is_nv = (strncmp(vendor_s, "0x10de", 6) == 0);
        if (is_nv && g_use_nvml) continue;
        gpu_info_t *g = &g_gpus[g_gpu_count];
        memset(g, 0, sizeof(*g));
        copy_str(g->drm_path, sizeof(g->drm_path), base);
        if (strncmp(vendor_s, "0x1002", 6) == 0)
            copy_str(g->name, sizeof(g->name), "AMD GPU");
        else if (strncmp(vendor_s, "0x8086", 6) == 0)
            copy_str(g->name, sizeof(g->name), "Intel GPU");
        else if (is_nv)
            copy_str(g->name, sizeof(g->name), "NVIDIA GPU");
        else continue;
        char hdir[PATH_BUF];
        snprintf(hdir, sizeof(hdir), "%.490s/hwmon", base);
        DIR *hd = opendir(hdir);
        if (hd) {
            struct dirent *he;
            while ((he = readdir(hd)) != NULL) {
                if (strncmp(he->d_name, "hwmon", 5) == 0) {
                    snprintf(g->hwmon_path, sizeof(g->hwmon_path), "%.120s/%.32s", hdir, he->d_name);
                    break;
                }
            }
            closedir(hd);
        }
        g->present = true;
        g->is_nvidia = false;
        g_gpu_count++;
    }
    closedir(d);
    if (g_gpu_count == 0 && !g_use_nvml) g_show_gpu = false;
}

static void collect_gpus(void) {
    for (int i = 0; i < g_gpu_count; i++) {
        gpu_info_t *g = &g_gpus[i];
        if (!g->present || g->is_nvidia) continue;
        if (g->drm_path[0]) {
            char p[PATH_BUF];
            uint64_t v = 0;
            snprintf(p, sizeof(p), "%.150s/gpu_busy_percent", g->drm_path);
            if (read_uint64_file(p, &v)) g->util_pct = (double)v;
            snprintf(p, sizeof(p), "%.150s/mem_info_vram_total", g->drm_path);
            if (read_uint64_file(p, &v)) g->vram_total = v;
            snprintf(p, sizeof(p), "%.150s/mem_info_vram_used", g->drm_path);
            if (read_uint64_file(p, &v)) g->vram_used = v;
            if (g->vram_total > 0) g->mem_util_pct = 100.0 * (double)g->vram_used / (double)g->vram_total;
            if (g->hwmon_path[0]) {
                snprintf(p, sizeof(p), "%.150s/temp1_input", g->hwmon_path);
                if (read_uint64_file(p, &v)) g->temp_c = (double)v / 1000.0;
                snprintf(p, sizeof(p), "%.150s/power1_average", g->hwmon_path);
                if (read_uint64_file(p, &v)) g->power_w = (double)v / 1e6;
                snprintf(p, sizeof(p), "%.150s/freq1_input", g->hwmon_path);
                if (read_uint64_file(p, &v)) g->clk_mhz = (uint32_t)(v / 1000000ULL);
            }
        }
        hist_push(&g->hist_util, (float)g->util_pct);
    }
    collect_nvidia_smi();
}

static void collect_mem(void) {
    if (read_file_fast("/proc/meminfo", g_scratch, SCRATCH_SZ) <= 0) return;
    const char *line = g_scratch;
    while (line && *line) {
        if (line[0] == 'M' && line[1] == 'e' && line[2] == 'm') {
            if (strncmp(line + 3, "Total:", 6) == 0) { const char *p = line + 9; g_mem.total_kb = parse_u64_adv(&p); }
            else if (strncmp(line + 3, "Free:", 5) == 0) { const char *p = line + 8; g_mem.free_kb = parse_u64_adv(&p); }
            else if (strncmp(line + 3, "Available:", 10) == 0) { const char *p = line + 13; g_mem.avail_kb = parse_u64_adv(&p); }
        } else if (line[0] == 'B' && strncmp(line, "Buffers:", 8) == 0) {
            const char *p = line + 8; g_mem.buffers_kb = parse_u64_adv(&p);
        } else if (line[0] == 'C' && strncmp(line, "Cached:", 7) == 0) {
            const char *p = line + 7; g_mem.cached_kb = parse_u64_adv(&p);
        } else if (line[0] == 'S') {
            if (strncmp(line, "SReclaimable:", 13) == 0) { const char *p = line + 13; g_mem.sreclaim_kb = parse_u64_adv(&p); }
            else if (strncmp(line, "SwapTotal:", 10) == 0) { const char *p = line + 10; g_mem.swap_total_kb = parse_u64_adv(&p); }
            else if (strncmp(line, "SwapFree:", 9) == 0) { const char *p = line + 9; g_mem.swap_free_kb = parse_u64_adv(&p); }
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    if (g_mem.total_kb > 0) {
        uint64_t used = g_mem.total_kb > g_mem.avail_kb ? g_mem.total_kb - g_mem.avail_kb : 0;
        uint64_t cached = g_mem.cached_kb + g_mem.buffers_kb + g_mem.sreclaim_kb;
        double inv = 100.0 / (double)g_mem.total_kb;
        g_mem.used_pct   = (double)used * inv;
        g_mem.avail_pct  = (double)g_mem.avail_kb * inv;
        g_mem.cached_pct = (double)cached * inv;
        g_mem.free_pct   = (double)g_mem.free_kb * inv;
        if (g_mem.cached_pct > 100.0) g_mem.cached_pct = 100.0;
    }
    if (g_mem.swap_total_kb > 0)
        g_mem.swap_pct = 100.0 * (double)(g_mem.swap_total_kb - g_mem.swap_free_kb) / (double)g_mem.swap_total_kb;
    else
        g_mem.swap_pct = 0.0;
}

static bool is_pseudo_fs(const char *fstype) {
    static const char *skip[] = {
        "proc", "sysfs", "devtmpfs", "devpts", "tmpfs", "securityfs", "cgroup",
        "cgroup2", "pstore", "bpf", "autofs", "debugfs", "tracefs", "mqueue",
        "hugetlbfs", "fusectl", "configfs", "ramfs", "nsfs", "squashfs",
        "rpc_pipefs", "binfmt_misc", "efivarfs", "overlay", NULL
    };
    for (int i = 0; skip[i]; i++) {
        if (strcmp(fstype, skip[i]) == 0) return true;
    }
    return false;
}

static void collect_disks(void) {
    double now = now_sec();
    double dt = g_last_disk_ts > 0.0 ? (now - g_last_disk_ts) : 1.0;
    if (dt < 0.05) dt = 0.05;
    g_last_disk_ts = now;

    disk_info_t old_disks[MAX_DISKS];
    int old_cnt = g_disk_count;
    memcpy(old_disks, g_disks, sizeof(old_disks));

    if (read_file_fast("/proc/mounts", g_scratch, SCRATCH_SZ) <= 0) return;

    int cnt = 0;
    char *line = g_scratch;
    while (line && cnt < MAX_DISKS) {
        char dev[64], mnt[64], fstype[32];
        if (sscanf(line, "%63s %63s %31s", dev, mnt, fstype) == 3) {
            if (!is_pseudo_fs(fstype) && strncmp(dev, "/dev/", 5) == 0) {
                bool dup = false;
                for (int i = 0; i < cnt; i++) {
                    if (strcmp(g_disks[i].mount, mnt) == 0) { dup = true; break; }
                }
                struct statvfs sv;
                if (!dup && statvfs(mnt, &sv) == 0 && sv.f_blocks > 0) {
                    disk_info_t *d = &g_disks[cnt];
                    memset(d, 0, sizeof(*d));
                    copy_str(d->mount, sizeof(d->mount), mnt);
                    copy_str(d->dev, sizeof(d->dev), dev);
                    const char *base = strrchr(dev, '/');
                    copy_str(d->dev_base, sizeof(d->dev_base), base ? base + 1 : dev);
                    if (strcmp(mnt, "/") == 0) copy_str(d->label, sizeof(d->label), "root");
                    else {
                        const char *sl = strrchr(mnt, '/');
                        copy_str(d->label, sizeof(d->label), (sl && sl[1]) ? sl + 1 : mnt);
                    }
                    d->total_b = (uint64_t)sv.f_blocks * (uint64_t)sv.f_frsize;
                    d->free_b  = (uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize;
                    uint64_t raw_free = (uint64_t)sv.f_bfree * (uint64_t)sv.f_frsize;
                    d->used_b  = d->total_b > raw_free ? d->total_b - raw_free : 0;
                    d->used_pct = d->total_b > 0 ? 100.0 * (double)d->used_b / (double)d->total_b : 0.0;
                    for (int k = 0; k < old_cnt; k++) {
                        if (strcmp(old_disks[k].mount, d->mount) == 0) {
                            d->prev_io_ms = old_disks[k].prev_io_ms;
                            d->prev_read_sec = old_disks[k].prev_read_sec;
                            d->prev_write_sec = old_disks[k].prev_write_sec;
                            d->seen_io = old_disks[k].seen_io;
                            break;
                        }
                    }
                    cnt++;
                }
            }
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    g_disk_count = cnt;

    if (read_file_fast("/proc/diskstats", g_scratch, SCRATCH_SZ) > 0) {
        line = g_scratch;
        while (line) {
            unsigned int maj, min;
            char name[32];
            uint64_t r_comp, r_mrg, r_sec, r_ms, w_comp, w_mrg, w_sec, w_ms, in_prog, io_ms;
            if (sscanf(line, " %u %u %31s %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu",
                       &maj, &min, name, &r_comp, &r_mrg, &r_sec, &r_ms,
                       &w_comp, &w_mrg, &w_sec, &w_ms, &in_prog, &io_ms) == 13) {
                for (int i = 0; i < g_disk_count; i++) {
                    if (strcmp(g_disks[i].dev_base, name) == 0) {
                        disk_info_t *d = &g_disks[i];
                        if (d->seen_io) {
                            double dio = (double)(io_ms >= d->prev_io_ms ? io_ms - d->prev_io_ms : 0);
                            d->io_pct = (dio / (dt * 1000.0)) * 100.0;
                            if (d->io_pct > 100.0) d->io_pct = 100.0;
                            d->read_bps = ((double)(r_sec >= d->prev_read_sec ? r_sec - d->prev_read_sec : 0) * 512.0) / dt;
                            d->write_bps = ((double)(w_sec >= d->prev_write_sec ? w_sec - d->prev_write_sec : 0) * 512.0) / dt;
                        }
                        d->prev_io_ms = io_ms;
                        d->prev_read_sec = r_sec;
                        d->prev_write_sec = w_sec;
                        d->seen_io = true;
                    }
                }
            }
            line = strchr(line, '\n');
            if (line) line++;
        }
    }
}

static void collect_net(double dt) {
    if (read_file_fast("/proc/net/dev", g_scratch, SCRATCH_SZ) <= 0) return;
    if (dt < 0.05) dt = 0.05;
    char *line = g_scratch;
    int line_no = 0;
    while (line) {
        if (line_no++ >= 2) {
            char *colon = strchr(line, ':');
            if (colon) {
                char name[32];
                const char *ns = line;
                while (*ns == ' ' || *ns == '\t') ns++;
                size_t nlen = (size_t)(colon - ns);
                if (nlen > 0 && nlen < sizeof(name)) {
                    memcpy(name, ns, nlen);
                    name[nlen] = '\0';
                    if (strcmp(name, "lo") != 0) {
                        uint64_t rx = 0, tx = 0, d1, d2, d3, d4, d5, d6, d7;
                        if (sscanf(colon + 1, " %lu %lu %lu %lu %lu %lu %lu %lu %lu",
                                   &rx, &d1, &d2, &d3, &d4, &d5, &d6, &d7, &tx) == 9) {
                            int idx = -1;
                            for (int i = 0; i < g_net_count; i++) {
                                if (strcmp(g_nets[i].name, name) == 0) { idx = i; break; }
                            }
                            if (idx < 0 && g_net_count < MAX_NET_IFACES) {
                                idx = g_net_count++;
                                memset(&g_nets[idx], 0, sizeof(net_iface_t));
                                copy_str(g_nets[idx].name, sizeof(g_nets[idx].name), name);
                            }
                            if (idx >= 0) {
                                net_iface_t *ni = &g_nets[idx];
                                if (ni->valid) {
                                    uint64_t drx = rx >= ni->prev_rx ? rx - ni->prev_rx : 0;
                                    uint64_t dtx = tx >= ni->prev_tx ? tx - ni->prev_tx : 0;
                                    ni->rx_bps = (double)drx / dt;
                                    ni->tx_bps = (double)dtx / dt;
                                    if (ni->rx_bps > ni->rx_top) ni->rx_top = ni->rx_bps;
                                    if (ni->tx_bps > ni->tx_top) ni->tx_top = ni->tx_bps;
                                }
                                ni->prev_rx = rx;
                                ni->prev_tx = tx;
                                ni->rx_bytes = rx;
                                ni->tx_bytes = tx;
                                ni->valid = true;
                                hist_push(&ni->hist_rx, (float)ni->rx_bps);
                                hist_push(&ni->hist_tx, (float)ni->tx_bps);
                            }
                        }
                    }
                }
            }
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    if (!g_net_user_picked && g_net_count > 0) {
        int best = 0;
        uint64_t best_tot = 0;
        for (int i = 0; i < g_net_count; i++) {
            uint64_t tot = g_nets[i].rx_bytes + g_nets[i].tx_bytes;
            if (tot > best_tot) { best_tot = tot; best = i; }
        }
        g_net_sel = best;
    }
    if (g_net_sel >= g_net_count) g_net_sel = 0;
}

static inline pid_t parse_pid_dir(const char *s, size_t *out_len) {
    pid_t v = 0;
    size_t i = 0;
    if (s[0] < '1' || s[0] > '9') return 0;
    while (s[i] >= '0' && s[i] <= '9') {
        v = v * 10 + (pid_t)(s[i] - '0');
        i++;
    }
    if (s[i] != '\0') return 0;
    *out_len = i;
    return v;
}

static void collect_procs(void) {
    if (g_proc_paused) return;
    DIR *d = opendir("/proc");
    if (!d) return;
    int dfd = dirfd(d);

    uint64_t dt_total = (g_cur_total_ticks > g_prev_total_ticks)
                        ? (g_cur_total_ticks - g_prev_total_ticks) : 1;
    double ncpu = g_cpu.num_cores > 0 ? (double)g_cpu.num_cores : 1.0;

    pcm_reset(&g_cur_map);

    int count = 0;
    struct dirent *de;
    char buf[2048], path[PATH_BUF];

    while ((de = readdir(d)) != NULL) {
        size_t nlen = 0;
        pid_t pid = parse_pid_dir(de->d_name, &nlen);
        if (pid <= 0 || nlen > 32) continue;

        ensure_proc_cap(count + 1);
        memcpy(path, de->d_name, nlen);
        memcpy(path + nlen, "/stat", 6);
        int fd = openat(dfd, path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) continue;
        buf[n] = '\0';

        proc_entry_t *pe = &g_procs[count];
        pe->pid = pid;
        pe->ppid = 0;
        pe->utime = 0;
        pe->stime = 0;
        pe->starttime = 0;
        pe->rss_pages = 0;
        pe->vsize_b = 0;
        pe->uid = 0;
        pe->cpu_pct = 0.0f;
        pe->threads = 0;
        pe->nice_val = 0;
        pe->depth = 0;
        pe->tree_last = 0;

        char *lp = strchr(buf, '(');
        char *rp = strrchr(buf, ')');
        if (!lp || !rp || rp <= lp) continue;
        size_t clen = (size_t)(rp - lp - 1);
        if (clen >= sizeof(pe->comm)) clen = sizeof(pe->comm) - 1;
        memcpy(pe->comm, lp + 1, clen);
        pe->comm[clen] = '\0';

        char *p = rp + 2;
        if (*p == '\0') continue;
        pe->state = *p;
        int field = 3;
        while (*p) {
            char *next = p;
            if (field == 4) pe->ppid = (pid_t)strtol(p, &next, 10);
            else if (field == 14) pe->utime = strtoull(p, &next, 10);
            else if (field == 15) pe->stime = strtoull(p, &next, 10);
            else if (field == 19) pe->nice_val = (int8_t)strtol(p, &next, 10);
            else if (field == 20) pe->threads = (uint16_t)strtol(p, &next, 10);
            else if (field == 22) pe->starttime = strtoull(p, &next, 10);
            else if (field == 23) pe->vsize_b = strtoull(p, &next, 10);
            else if (field == 24) { pe->rss_pages = strtoull(p, &next, 10); break; }
            if (next == p) {
                while (*p && *p != ' ') p++;
            } else {
                p = next;
            }
            while (*p == ' ') p++;
            field++;
        }

        pe->mem_b = pe->rss_pages * (uint64_t)g_page_size;
        uint64_t cur_ticks = pe->utime + pe->stime;
        proc_cache_slot_t *prev = pcm_find(&g_prev_map, pid);
        bool same_proc = (prev && prev->starttime == pe->starttime);

        if (same_proc && cur_ticks >= prev->ticks && dt_total > 0) {
            double pct = 100.0 * (double)(cur_ticks - prev->ticks) / (double)dt_total;
            pe->cpu_pct = (float)(g_per_core ? pct : pct * ncpu);
            pe->uid = prev->uid;
            memcpy(pe->user, prev->user, sizeof(pe->user));
            memcpy(pe->cmd, prev->cmd, sizeof(pe->cmd));
        } else {
            pe->user[0] = '\0';
            pe->cmd[0] = '\0';
            struct stat st;
            if (fstatat(dfd, de->d_name, &st, 0) == 0) {
                pe->uid = st.st_uid;
                copy_str(pe->user, sizeof(pe->user), lookup_uid(st.st_uid));
            }
            memcpy(path + nlen, "/cmdline", 9);
            fd = openat(dfd, path, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                ssize_t cn = read(fd, pe->cmd, sizeof(pe->cmd) - 1);
                close(fd);
                if (cn > 0) {
                    for (ssize_t i = 0; i < cn - 1; i++) {
                        if (pe->cmd[i] == '\0') pe->cmd[i] = ' ';
                    }
                    pe->cmd[cn] = '\0';
                }
            }
            if (!pe->cmd[0]) copy_str(pe->cmd, sizeof(pe->cmd), pe->comm);
        }

        pcm_insert(&g_cur_map, pe);
        count++;
    }
    closedir(d);

    g_proc_count = count;
    proc_cache_map_t tmp = g_prev_map;
    g_prev_map = g_cur_map;
    g_cur_map = tmp;
}

static int cmp_proc_ptr(const void *a, const void *b) {
    const proc_entry_t *pa = *(const proc_entry_t *const *)a;
    const proc_entry_t *pb = *(const proc_entry_t *const *)b;
    int r = 0;
    switch (g_sort_mode) {
        case SORT_CPU:
            r = (pb->cpu_pct > pa->cpu_pct) - (pb->cpu_pct < pa->cpu_pct);
            if (r == 0) r = (pb->mem_b > pa->mem_b) - (pb->mem_b < pa->mem_b);
            break;
        case SORT_MEM:
            r = (pb->mem_b > pa->mem_b) - (pb->mem_b < pa->mem_b);
            if (r == 0) r = (pb->cpu_pct > pa->cpu_pct) - (pb->cpu_pct < pa->cpu_pct);
            break;
        case SORT_PID:
            r = (pa->pid > pb->pid) - (pa->pid < pb->pid);
            break;
        case SORT_NAME:
            r = strcasecmp(pa->comm, pb->comm);
            break;
        case SORT_THREADS:
            r = (pb->threads > pa->threads) - (pb->threads < pa->threads);
            break;
        case SORT_USER:
            r = strcasecmp(pa->user, pb->user);
            break;
        default: break;
    }
    return g_sort_rev ? -r : r;
}

static int tree_pid_lookup(pid_t pid, size_t mask) {
    if (pid <= 0) return -1;
    size_t idx = hash_pid(pid) & mask;
    while (g_tree_pid_map[idx].pid != 0) {
        if (g_tree_pid_map[idx].pid == pid) return g_tree_pid_map[idx].idx;
        idx = (idx + 1) & mask;
    }
    return -1;
}

static void build_tree_fast(int idx, int depth, int *out_cnt) {
    int c = g_tree_head[idx];
    while (c >= 0 && *out_cnt < g_proc_cap) {
        int nxt = g_tree_next[c];
        g_tmp_view[c]->depth = (uint8_t)depth;
        g_tmp_view[c]->tree_last = (nxt < 0);
        g_view[(*out_cnt)++] = g_tmp_view[c];
        if (depth < 10) build_tree_fast(c, depth + 1, out_cnt);
        c = nxt;
    }
}

static void rebuild_proc_view(void) {
    if (g_proc_count == 0) {
        g_view_count = 0;
        g_sel_idx = 0;
        return;
    }
    char filter_low[FILTER_MAX];
    size_t flen = 0;
    if (g_filter[0]) {
        flen = strlen(g_filter);
        if (flen >= sizeof(filter_low)) flen = sizeof(filter_low) - 1;
        for (size_t i = 0; i < flen; i++) {
            filter_low[i] = (char)g_ascii_lower[(unsigned char)g_filter[i]];
        }
        filter_low[flen] = '\0';
    }

    int n = 0;
    for (int i = 0; i < g_proc_count; i++) {
        proc_entry_t *pe = &g_procs[i];
        pe->depth = 0;
        if (flen > 0) {
            char pbuf[16];
            snprintf(pbuf, sizeof(pbuf), "%d", pe->pid);
            if (!str_contains_ci_fast(pe->comm, filter_low, flen) &&
                !str_contains_ci_fast(pe->cmd, filter_low, flen) &&
                !str_contains_ci_fast(pe->user, filter_low, flen) &&
                !str_contains_ci_fast(pbuf, filter_low, flen)) {
                continue;
            }
        }
        g_tmp_view[n++] = pe;
    }
    if (n > 1) qsort(g_tmp_view, (size_t)n, sizeof(proc_entry_t *), cmp_proc_ptr);

    if (g_tree_mode && flen == 0) {
        ensure_tree_cap(n);
        size_t mask = g_tree_pid_cap - 1;
        memset(g_tree_pid_map, 0, g_tree_pid_cap * sizeof(pid_idx_slot_t));
        for (int i = 0; i < n; i++) {
            g_tree_head[i] = -1;
            g_tree_next[i] = -1;
            g_tree_has_parent[i] = 0;
            size_t slot = hash_pid(g_tmp_view[i]->pid) & mask;
            while (g_tree_pid_map[slot].pid != 0) slot = (slot + 1) & mask;
            g_tree_pid_map[slot].pid = g_tmp_view[i]->pid;
            g_tree_pid_map[slot].idx = i;
        }
        for (int i = n - 1; i >= 0; i--) {
            int p_idx = tree_pid_lookup(g_tmp_view[i]->ppid, mask);
            if (p_idx >= 0 && p_idx != i) {
                g_tree_has_parent[i] = 1;
                g_tree_next[i] = g_tree_head[p_idx];
                g_tree_head[p_idx] = i;
            }
        }
        int out_cnt = 0;
        for (int i = 0; i < n && out_cnt < g_proc_cap; i++) {
            if (g_tree_has_parent[i]) continue;
            g_tmp_view[i]->depth = 0;
            g_tmp_view[i]->tree_last = 1;
            g_view[out_cnt++] = g_tmp_view[i];
            build_tree_fast(i, 1, &out_cnt);
        }
        g_view_count = out_cnt;
    } else {
        memcpy(g_view, g_tmp_view, (size_t)n * sizeof(proc_entry_t *));
        g_view_count = n;
    }

    if (g_follow_pid && g_followed_pid > 0) {
        for (int i = 0; i < g_view_count; i++) {
            if (g_view[i]->pid == g_followed_pid) { g_sel_idx = i; break; }
        }
    }
    if (g_sel_idx >= g_view_count) g_sel_idx = g_view_count > 0 ? g_view_count - 1 : 0;
    if (g_sel_idx < 0) g_sel_idx = 0;
}

static void collect_all(double dt) {
    collect_cpu(dt);
    collect_gpus();
    collect_mem();
    collect_disks();
    collect_net(dt);
    collect_procs();
    rebuild_proc_view();
}

static void draw_box(int y, int x, int w, int h, rgb_t border, const char *num, const char *title) {
    if (w < 4 || h < 3) return;
    ob_bg(C_BG);
    for (int r = 0; r < h; r++) {
        ob_move(y + r, x);
        if (r == 0) {
            ob_fg(border);
            ob_str("╭");
            int filled = 1;
            if (title && title[0]) {
                ob_str("─");
                filled++;
                int max_t = w - 4;
                if (num && num[0] && max_t > 1) {
                    ob_fg(C_TITLE);
                    int nw = utf8_width(num);
                    if (nw <= max_t) {
                        ob_str(num);
                        filled += nw;
                        max_t -= nw;
                    }
                }
                if (max_t > 0) {
                    ob_fg(C_TITLE);
                    int tw = utf8_width(title);
                    if (tw > max_t) tw = max_t;
                    ob_str_clip(title, tw);
                    filled += tw;
                }
                ob_fg(border);
            }
            for (; filled < w - 1; filled++) ob_str("─");
            ob_str("╮");
        } else if (r == h - 1) {
            ob_fg(border);
            ob_str("╰");
            for (int c = 1; c < w - 1; c++) ob_str("─");
            ob_str("╯");
        } else {
            ob_fg(border);
            ob_str("│");
            for (int c = 1; c < w - 1; c++) ob_raw(" ", 1);
            ob_str("│");
        }
    }
}

static void draw_bar(int y, int x, int w, double pct) {
    if (w <= 0) return;
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    int filled = (int)((pct / 100.0) * (double)w + 0.5);
    if (pct >= 0.5 && filled == 0) filled = 1;
    if (filled > w) filled = w;
    ob_move(y, x);
    for (int i = 0; i < w; i++) {
        if (i < filled) {
            ob_fg(heat_color(100.0 * (double)(i + 1) / (double)w));
            ob_str("█");
        } else {
            ob_fg(C_DARK_BAR);
            ob_str("─");
        }
    }
}

static void draw_solid_bar(int y, int x, int w, double pct) {
    draw_bar(y, x, w, pct);
}

static double hist_max_visible(const hist_t *h, int samples) {
    double m = 0.0;
    int lim = samples < h->count ? samples : h->count;
    for (int i = 0; i < lim; i++) {
        float v = hist_get_rev(h, i);
        if ((double)v > m) m = (double)v;
    }
    return m;
}

static void draw_braille_graph(int y, int x, int w, int h,
                               const hist_t *hist, double max_val,
                               bool invert, bool use_heat, rgb_t fixed_col) {
    (void)invert;
    if (w <= 0 || h <= 0 || max_val <= 0.0) return;
    int max_px = h * 8;
    for (int r = 0; r < h; r++) {
        ob_move(y + r, x);
        double row_pct = 100.0 * (double)(h - r) / (double)h;
        if (use_heat) ob_fg(heat_color(row_pct));
        else ob_fg(fixed_col);
        int row_bot = (h - 1 - r) * 8;
        for (int c = 0; c < w; c++) {
            int idx = w - 1 - c;
            float v = hist_get_rev(hist, idx);
            int p = (v > 0.0f) ? (int)((v / max_val) * (double)max_px + 0.5) : 0;
            if (v > 0.0f && p == 0) p = 1;
            if (p > max_px) p = max_px;
            int lv = p - row_bot;
            if (lv < 0) lv = 0;
            if (lv > 8) lv = 8;
            ob_block_v(lv);
        }
    }
}

static int draw_badge_hk(int y, int x, int max_x, const char *label, int hk_idx, bool active) {
    int w = utf8_width(label) + 2;
    if (x + w > max_x) return 0;
    ob_move(y, x);
    ob_fg(C_BORDER); ob_str("┐");
    const unsigned char *p = (const unsigned char *)label;
    int idx = 0;
    while (*p) {
        size_t clen = 1;
        if ((*p & 0xE0u) == 0xC0u) clen = 2;
        else if ((*p & 0xF0u) == 0xE0u) clen = 3;
        else if ((*p & 0xF8u) == 0xF0u) clen = 4;
        if (idx == hk_idx) {
            ob_raw("\x1b[1;4m", 6);
            ob_fg(C_WARN);
            ob_raw((const char *)p, clen);
            ob_raw("\x1b[22;24m", 8);
        } else {
            ob_fg(active ? C_TITLE : C_DIM);
            ob_raw((const char *)p, clen);
        }
        p += clen;
        idx++;
    }
    ob_fg(C_BORDER); ob_str("┌");
    return w;
}

static int draw_badge(int y, int x, int max_x, const char *label, bool active) {
    return draw_badge_hk(y, x, max_x, label, -1, active);
}

static void draw_hrule_label(int y, int x, int w, const char *label, rgb_t lc, rgb_t tc) {
    if (w < 2) return;
    int lw = utf8_width(label);
    int left = (w - lw) / 2;
    if (left < 0) left = 0;
    ob_move(y, x);
    ob_fg(lc);
    for (int i = 0; i < left; i++) ob_str("─");
    ob_fg(tc);
    ob_str_clip(label, w - left);
    ob_fg(lc);
    for (int i = left + lw; i < w; i++) ob_str("─");
}

static void render_cpu_panel(int y, int x, int w, int h) {
    draw_box(y, x, w, h, C_BORDER, "¹", "cpu");
    if (w < 40 || h < 5) return;

    int bx = x + 7;
    int bw_lim = x + w / 2 - 5;
    draw_badge_hk(y, bx, bw_lim, "menu", 0, g_mode == MODE_MENU);

    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    char clk[16];
    strftime(clk, sizeof(clk), "%H:%M:%S", tm);
    ob_move(y, x + w / 2 - 4);
    ob_fg(C_TEXT); ob_str(clk);

    char rbuf[40];
    int rl = snprintf(rbuf, sizeof(rbuf), "- %dms +", g_interval_ms);
    int rx = x + w - 2 - rl;
    if (rx > x + w / 2 + 5) {
        ob_move(y, rx);
        ob_fg(C_DIM); ob_str("- ");
        ob_fg(C_TEXT); ob_fmt("%dms", g_interval_ms);
        ob_fg(C_DIM); ob_str(" +");
    }
    if (g_cpu.has_bat && rx - 21 > x + w / 2 + 5) {
        int batx = rx - 21;
        ob_move(y, batx);
        ob_fg(C_ACCENT); ob_str("BAT ");
        ob_fg(C_TEXT); ob_fmt("%3d%% ", g_cpu.bat_pct);
        draw_bar(y, batx + 9, 6, (double)g_cpu.bat_pct);
        ob_move(y, batx + 16);
        ob_fg(C_DIM); ob_fmt("%4.1fW", g_cpu.bat_watts);
    }

    int stats_w = w < 96 ? (w * 54) / 100 : (w * 52) / 100;
    if (stats_w < 38) stats_w = 38;
    if (stats_w > w - 16) stats_w = w - 16;
    int graph_w = w - stats_w - 3;
    int inner_h = h - 2;

    if (graph_w > 6 && inner_h > 2) {
        int gh = inner_h - 1;
        double cmax = hist_max_visible(&g_cpu.hist_total, graph_w);
        double cscale = cmax < 20.0 ? 25.0 : (cmax < 45.0 ? 50.0 : 100.0);
        int top_h = gh / 2;
        if (top_h < 2) top_h = gh;
        draw_braille_graph(y + 1, x + 1, graph_w, top_h,
                           &g_cpu.hist_total, cscale, false, true, C_CPU_LO);
        int my = y + 1 + top_h;
        if (my < y + h - 2) {
            const char *ml = (g_gpu_count > 0 && graph_w >= 16) ? "cpu ─▲▼─ gpu" : "cpu";
            draw_hrule_label(my, x + 1, graph_w, ml, C_BORDER, C_TEXT);
            int bot_h = (y + h - 2) - (my + 1);
            if (bot_h > 0 && g_gpu_count > 0) {
                draw_braille_graph(my + 1, x + 1, graph_w, bot_h,
                                   &g_gpus[0].hist_util, 100.0, false, false, C_PANEL_HI);
            }
        }
        ob_move(y + 1, x + 1);
        ob_fg(C_DIM);
        ob_fmt("%.0f%%", cscale);

        char up[32];
        fmt_uptime(g_cpu.uptime_sec, up, sizeof(up));
        ob_move(y + h - 2, x + 2);
        ob_fg(C_DIM); ob_fmt("up %s", up);
    }

    int sx = x + graph_w + 2;
    char freq_s[24];
    int flen = snprintf(freq_s, sizeof(freq_s), "%.1f GHz", g_cpu.freq_ghz);
    int max_model = stats_w - flen - 5;
    char model_trim[64];
    copy_str(model_trim, sizeof(model_trim), g_cpu.model);
    if (max_model > 4 && (int)strlen(model_trim) > max_model) model_trim[max_model] = '\0';
    draw_box(y + 1, sx, stats_w, inner_h, C_BORDER, "", model_trim);
    ob_move(y + 1, sx + stats_w - flen - 2);
    ob_fg(C_TEXT); ob_str(freq_s);

    int ry = y + 2;
    ob_move(ry, sx + 1);
    ob_fg(C_TITLE); ob_str("CPU ");
    char tail[40];
    if (g_cpu.has_temp && g_cpu.has_power)
        snprintf(tail, sizeof(tail), "%3.0f%% %3.0f°C %4.1fW",
                 g_cpu.total_usage, g_cpu.temp_c, g_cpu.power_w);
    else if (g_cpu.has_temp)
        snprintf(tail, sizeof(tail), "%3.0f%% %3.0f°C",
                 g_cpu.total_usage, g_cpu.temp_c);
    else
        snprintf(tail, sizeof(tail), "%3.0f%%", g_cpu.total_usage);
    int tdisp = utf8_width(tail);
    int bar_w = stats_w - 6 - tdisp;
    if (bar_w > 2) draw_bar(ry, sx + 5, bar_w, g_cpu.total_usage);
    ob_move(ry, sx + stats_w - tdisp - 1);
    ob_fg(heat_color(g_cpu.total_usage)); ob_str_clip(tail, stats_w - 2);

    bool has_gpu_row = (g_gpu_count > 0 && inner_h >= 6);
    int avail_rows = inner_h - 4 - (has_gpu_row ? (g_gpu_count > 1 && inner_h >= 8 ? 2 : 1) : 0);
    if (avail_rows < 1) avail_rows = 1;

    int cols = 1;
    if (g_cpu.num_cores > avail_rows) cols = 2;
    if (g_cpu.num_cores > avail_rows * 2 && stats_w >= 44) cols = 3;
    if (g_cpu.num_cores > avail_rows * 3 && stats_w >= 54) cols = 4;
    int col_w = (stats_w - 2 - (cols - 1)) / cols;
    int shown = 0;
    for (int i = 0; i < g_cpu.num_cores && shown < avail_rows * cols; i++) {
        int col = shown / avail_rows;
        int row = shown % avail_rows;
        int cx = sx + 1 + col * (col_w + 1);
        int cy = ry + 1 + row;
        if (col > 0) {
            ob_move(cy, cx - 1);
            ob_fg(C_BORDER); ob_str("│");
        }
        char lbl[8];
        int lpad = snprintf(lbl, sizeof(lbl), "C%d", i);
        ob_move(cy, cx);
        ob_fg(C_DIM); ob_str(lbl);
        if (lpad < 3) ob_raw(" ", 3 - lpad);
        int lw = lpad > 3 ? lpad : 3;
        double u = g_cpu.cur[i + 1].usage;
        int cbw = col_w - lw - 5;
        if (cbw > 1) draw_bar(cy, cx + lw, cbw, u);
        ob_move(cy, cx + col_w - 4);
        ob_fg(heat_color(u)); ob_fmt("%3.0f%%", u);
        shown++;
    }

    int ly = y + h - 3 - (has_gpu_row ? (g_gpu_count > 1 && inner_h >= 8 ? 2 : 1) : 0);
    if (ly > ry) {
        char la[48];
        int lal = snprintf(la, sizeof(la), "Load avg: %.2f %.2f %.2f", g_cpu.load1, g_cpu.load5, g_cpu.load15);
        int lx = sx + stats_w - lal - 2;
        if (lx > sx + 1) {
            ob_move(ly, lx);
            ob_fg(C_DIM); ob_str(la);
        }
    }

    if (has_gpu_row) {
        int show_g = g_gpu_count > 2 ? 2 : g_gpu_count;
        for (int gi = 0; gi < show_g; gi++) {
            int gy = y + h - 2 - (show_g - gi);
            if (gy <= ry) continue;
            gpu_info_t *g = &g_gpus[gi];
            ob_move(gy, sx + 1);
            ob_fg(C_PANEL_HI); ob_fmt("GPU%d", gi);
            char v_used[16], v_tot[16], gt[64];
            if (g->vram_total > 0) {
                fmt_bytes_short(g->vram_used, v_used, sizeof(v_used));
                fmt_bytes_short(g->vram_total, v_tot, sizeof(v_tot));
                snprintf(gt, sizeof(gt), "%3.0f%% %s/%s %3.0f°C %4.1fW",
                         g->util_pct, v_used, v_tot, g->temp_c, g->power_w);
            } else if (g->temp_c > 0.0) {
                snprintf(gt, sizeof(gt), "%3.0f%% %3.0f°C %4.1fW",
                         g->util_pct, g->temp_c, g->power_w);
            } else {
                snprintf(gt, sizeof(gt), "use -g");
            }
            int gdisp = utf8_width(gt);
            int gbw = stats_w - 7 - gdisp;
            if (gbw > 2) draw_bar(gy, sx + 6, gbw, g->util_pct);
            int gx = sx + stats_w - gdisp - 1;
            if (gx > sx + 6) {
                ob_move(gy, gx);
                ob_fg(C_TEXT); ob_str_clip(gt, stats_w - 7);
            }
        }
    }
}

static void render_single_gpu(int y, int x, int w, int h, int gi) {
    gpu_info_t *g = &g_gpus[gi];
    char title[16];
    snprintf(title, sizeof(title), "gpu%d", gi);
    draw_box(y, x, w, h, C_BORDER, gi == 0 ? "⁵" : "", title);
    if (w < 36 || h < 5) return;

    int stats_w = w < 96 ? (w * 60) / 100 : (w * 50) / 100;
    if (stats_w < 30) stats_w = 30;
    if (stats_w > w - 8) stats_w = w - 2;
    int graph_w = w - stats_w - 3;
    int inner_h = h - 2;

    if (graph_w > 5) {
        double gmax = hist_max_visible(&g->hist_util, graph_w);
        double gscale = gmax < 20.0 ? 25.0 : (gmax < 45.0 ? 50.0 : 100.0);
        draw_braille_graph(y + 1, x + 1, graph_w, inner_h,
                           &g->hist_util, gscale, false, false, C_PANEL_HI);
        ob_move(y + 1, x + 1);
        ob_fg(C_DIM);
        ob_fmt("%.0f%%", gscale);
    }

    int sx = (graph_w > 5) ? (x + graph_w + 2) : (x + 1);
    char clk[20];
    int clkl = snprintf(clk, sizeof(clk), "%u MHz", g->clk_mhz);
    int max_name = stats_w - clkl - 5;
    char gname[64];
    copy_str(gname, sizeof(gname), g->name);
    if (max_name > 4 && (int)strlen(gname) > max_name) gname[max_name] = '\0';
    draw_box(y + 1, sx, stats_w, inner_h, C_BORDER, "", gname);
    if (g->clk_mhz > 0) {
        ob_move(y + 1, sx + stats_w - clkl - 2);
        ob_fg(C_TEXT); ob_str(clk);
    }

    int step = (inner_h >= 6) ? 2 : 1;
    int ry = y + 2;
    bool nv_no_nvml = (!g->is_nvidia && strstr(g->name, "NVIDIA") != NULL && g->vram_total == 0 && g->temp_c <= 0.0);
    if (nv_no_nvml) {
        ob_move(ry, sx + 1);
        ob_fg(C_WARN);
        ob_str_clip("run tm -g for NVIDIA stats", stats_w - 2);
    } else {
        if (ry < y + h - 2) {
            ob_move(ry, sx + 1); ob_fg(C_TITLE); ob_str("GPU ");
            char t[32];
            snprintf(t, sizeof(t), "%3.0f%% %3.0f°C", g->util_pct, g->temp_c);
            int td = utf8_width(t);
            int bw = stats_w - 7 - td;
            if (bw > 2) draw_bar(ry, sx + 5, bw, g->util_pct);
            ob_move(ry, sx + stats_w - td - 1);
            ob_fg(C_TEXT); ob_str_clip(t, stats_w - 6);
            ry += step;
        }
        if (ry < y + h - 2) {
            ob_move(ry, sx + 1); ob_fg(C_DIM); ob_str("PWR ");
            char t[32];
            snprintf(t, sizeof(t), "%4.2fW P:%d", g->power_w, g->pstate);
            int td = utf8_width(t);
            int bw = stats_w - 7 - td;
            if (bw > 2) draw_bar(ry, sx + 5, bw, g->power_w > 0 ? (g->power_w > 100.0 ? 100.0 : g->power_w) : 0);
            ob_move(ry, sx + stats_w - td - 1);
            ob_fg(C_TEXT); ob_str_clip(t, stats_w - 6);
            ry += step;
        }
        if (ry < y + h - 2 && g->vram_total > 0) {
            char vt[16], vu[16];
            fmt_bytes_short(g->vram_total, vt, sizeof(vt));
            fmt_bytes_short(g->vram_used, vu, sizeof(vu));
            ob_move(ry, sx + 1);
            ob_fg(C_DIM); ob_str("VRAM ");
            char vr[32];
            snprintf(vr, sizeof(vr), "%s/%s", vu, vt);
            int vdw = utf8_width(vr);
            int vbw = stats_w - 8 - vdw;
            if (vbw > 2) draw_bar(ry, sx + 6, vbw, g->mem_util_pct);
            ob_move(ry, sx + stats_w - vdw - 1);
            ob_fg(C_TEXT); ob_str_clip(vr, stats_w - 7);
        }
    }
}

static void render_gpu_panel(int y, int x, int w, int h) {
    if (g_gpu_count <= 0 || h < 5) return;
    if (g_gpu_count == 1) {
        render_single_gpu(y, x, w, h, 0);
        return;
    }
    int n = g_gpu_count > 4 ? 4 : g_gpu_count;
    if (w >= n * 44) {
        int gw = w / n;
        for (int i = 0; i < n; i++) {
            int cw = (i == n - 1) ? (w - gw * (n - 1)) : gw;
            render_single_gpu(y, x + i * gw, cw, h, i);
        }
    } else {
        int gh = h / n;
        if (gh < 5) gh = 5;
        for (int i = 0; i < n && y + i * gh + 4 < y + h; i++) {
            int ch = (i == n - 1) ? (h - gh * i) : gh;
            render_single_gpu(y + i * gh, x, w, ch, i);
        }
    }
}

static void draw_mem_row(int y, int x, int w, const char *label,
                         uint64_t kb, double pct) {
    char vs[20];
    fmt_bytes(kb * 1024ULL, vs, sizeof(vs), false);
    int lw = (int)strlen(label);
    int vw = (int)strlen(vs);
    ob_move(y, x);
    ob_fg(C_BORDER); ob_str("─");
    ob_fg(C_TEXT); ob_str(label);
    int dashes = w - lw - vw - 2;
    ob_fg(C_BORDER);
    for (int i = 0; i < dashes; i++) ob_str("─");
    ob_fg(C_TEXT); ob_str_clip(vs, w - lw - 1);

    int b_w = w - 5;
    if (b_w > 2) draw_bar(y + 1, x, b_w, pct);
    ob_move(y + 1, x + w - 4);
    ob_fg(heat_color(pct)); ob_fmt("%3.0f%%", pct);
}

static void render_mem_and_disks(int y, int x, int w, int h) {
    draw_box(y, x, w, h, C_BORDER, "²", "mem");
    if (w < 20 || h < 6) return;

    int disk_w = (w >= 36) ? (w * 54) / 100 : 0;
    int mem_w = (disk_w > 0) ? (w - disk_w - 3) : (w - 2);
    if (mem_w < 16 && disk_w > 0) {
        mem_w = 16;
        disk_w = w - mem_w - 3;
        if (disk_w < 14) { disk_w = 0; mem_w = w - 2; }
    }

    int show_mem_swap = (disk_w < 14 && g_mem.swap_total_kb > 0);
    int n_rows = 4 + show_mem_swap;
    int inner_h = h - 2;
    int spare = inner_h - (1 + n_rows * 2);
    if (spare < 0) spare = 0;
    int top_pad = (spare >= 2) ? 1 : 0;
    int after_tot = (spare - top_pad >= 1) ? 1 : 0;
    int rem_spare = spare - top_pad - after_tot;
    if (rem_spare >= 2 && top_pad == 1) {
        int extra_top = rem_spare / 2;
        if (extra_top > 2) extra_top = 2;
        top_pad += extra_top;
        rem_spare -= extra_top;
    }
    int row_gap = (rem_spare >= n_rows) ? 1 : 0;
    int tot_y = y + 1 + top_pad;

    char tot_s[20];
    fmt_bytes(g_mem.total_kb * 1024ULL, tot_s, sizeof(tot_s), false);
    ob_move(tot_y, x + 1);
    ob_fg(C_TITLE); ob_str("Total:");
    int tx = x + 1 + mem_w - (int)strlen(tot_s);
    if (tx > x + 7) {
        ob_move(tot_y, tx);
        ob_fg(C_ACCENT); ob_str(tot_s);
    }

    uint64_t used_kb = g_mem.total_kb > g_mem.avail_kb ? g_mem.total_kb - g_mem.avail_kb : 0;
    uint64_t cached_kb = g_mem.cached_kb + g_mem.buffers_kb + g_mem.sreclaim_kb;

    int ry = tot_y + 1 + after_tot;
    int step = 2 + row_gap;
    if (ry + 1 < y + h - 1) { draw_mem_row(ry, x + 1, mem_w, "Used", used_kb, g_mem.used_pct); ry += step; }
    if (ry + 1 < y + h - 1) { draw_mem_row(ry, x + 1, mem_w, "Avail", g_mem.avail_kb, g_mem.avail_pct); ry += step; }
    if (ry + 1 < y + h - 1) { draw_mem_row(ry, x + 1, mem_w, "Cache", cached_kb, g_mem.cached_pct); ry += step; }
    if (ry + 1 < y + h - 1) { draw_mem_row(ry, x + 1, mem_w, "Free", g_mem.free_kb, g_mem.free_pct); ry += step; }
    if (show_mem_swap && ry + 1 < y + h - 1) {
        uint64_t sw_used = g_mem.swap_total_kb > g_mem.swap_free_kb ? g_mem.swap_total_kb - g_mem.swap_free_kb : 0;
        draw_mem_row(ry, x + 1, mem_w, "Swap", sw_used, g_mem.swap_pct);
    }

    if (disk_w >= 14) {
        int dx = x + mem_w + 2;
        draw_box(y + 1, dx, disk_w, h - 2, C_BORDER, "", "disks");
        ob_move(y + 1, dx + disk_w - 4);
        ob_fg(C_TITLE); ob_str("io");

        int dy = y + 2;
        for (int i = 0; i < g_disk_count && dy + 2 < y + h - 1; i++) {
            disk_info_t *dk = &g_disks[i];
            char ts[16], us[16], fs[16];
            fmt_bytes_short(dk->total_b, ts, sizeof(ts));
            fmt_bytes_short(dk->used_b, us, sizeof(us));
            fmt_bytes_short(dk->free_b, fs, sizeof(fs));

            ob_move(dy, dx + 1);
            ob_fg(C_BORDER); ob_str("─");
            ob_fg(C_TITLE); ob_str_clip(dk->label, disk_w - 8);
            int dlen = disk_w - 2 - (int)strlen(dk->label) - (int)strlen(ts) - 1;
            ob_fg(C_BORDER);
            for (int k = 0; k < dlen; k++) ob_str("─");
            ob_fg(C_ACCENT); ob_str(ts);
            dy++;

            ob_move(dy, dx + 1);
            ob_fg(C_DIM); ob_str("IO ");
            draw_bar(dy, dx + 4, disk_w - 6, dk->io_pct);
            dy++;

            if (dy < y + h - 1) {
                int bw = disk_w - 4 - (int)strlen(us) - 2;
                ob_move(dy, dx + 1);
                ob_fg(C_TEXT); ob_str("U ");
                if (bw > 2) draw_solid_bar(dy, dx + 3, bw, dk->used_pct);
                ob_move(dy, dx + disk_w - (int)strlen(us) - 1);
                ob_fg(C_TEXT); ob_str(us);
                dy++;
            }
            if (dy < y + h - 1) {
                int bw = disk_w - 4 - (int)strlen(fs) - 2;
                ob_move(dy, dx + 1);
                ob_fg(C_DIM); ob_str("F ");
                if (bw > 2) draw_solid_bar(dy, dx + 3, bw, 100.0 - dk->used_pct);
                ob_move(dy, dx + disk_w - (int)strlen(fs) - 1);
                ob_fg(C_DIM); ob_str(fs);
                dy++;
            }
        }
        if (g_mem.swap_total_kb > 0 && dy + 1 < y + h - 1) {
            char st[16], su[16];
            fmt_bytes_short(g_mem.swap_total_kb * 1024ULL, st, sizeof(st));
            fmt_bytes_short((g_mem.swap_total_kb - g_mem.swap_free_kb) * 1024ULL, su, sizeof(su));
            ob_move(dy, dx + 1);
            ob_fg(C_BORDER); ob_str("─");
            ob_fg(C_TITLE); ob_str("swap");
            int dlen = disk_w - 7 - (int)strlen(st);
            ob_fg(C_BORDER);
            for (int k = 0; k < dlen; k++) ob_str("─");
            ob_fg(C_ACCENT); ob_str(st);
            dy++;
            int bw = disk_w - 4 - (int)strlen(su) - 2;
            ob_move(dy, dx + 1);
            ob_fg(C_TEXT); ob_str("U ");
            if (bw > 2) draw_solid_bar(dy, dx + 3, bw, g_mem.swap_pct);
            ob_move(dy, dx + disk_w - (int)strlen(su) - 1);
            ob_fg(C_TEXT); ob_str(su);
        }
    }
}

static void render_net_panel(int y, int x, int w, int h) {
    draw_box(y, x, w, h, C_BORDER, "³", "net");
    if (g_net_count <= 0) {
        ob_move(y + 1, x + 2);
        ob_fg(C_DIM); ob_str("No network interfaces");
        return;
    }
    net_iface_t *ni = &g_nets[g_net_sel];
    int ifw = utf8_width(ni->name) + 2;
    int rx = x + w - 1 - ifw;
    if (rx > x + 6) {
        draw_badge(y, rx, x + w - 1, ni->name, true);
        if (rx - 6 > x + 8) { rx -= 6; draw_badge_hk(y, rx, x + w - 1, "auto", 0, g_net_auto); }
    }

    int stats_w = (w >= 44) ? 19 : (w - 2);
    if (stats_w > w - 8) stats_w = w - 2;
    int graph_w = w - stats_w - 3;
    int inner_h = h - 2;

    double rx_vis = hist_max_visible(&ni->hist_rx, graph_w > 0 ? graph_w : 16);
    double tx_vis = hist_max_visible(&ni->hist_tx, graph_w > 0 ? graph_w : 16);
    double rx_scale = g_net_auto ? (rx_vis > 256.0 ? rx_vis : 1024.0) : 1048576.0;
    double tx_scale = g_net_auto ? (tx_vis > 256.0 ? tx_vis : 1024.0) : 1048576.0;
    if (g_net_sync) {
        double m = rx_scale > tx_scale ? rx_scale : tx_scale;
        rx_scale = tx_scale = m;
    }

    if (graph_w > 6 && inner_h >= 3) {
        int top_h = (inner_h - 1) / 2;
        int bot_h = inner_h - 1 - top_h;
        if (top_h < 1) top_h = 1;
        if (bot_h < 1) bot_h = 1;
        draw_braille_graph(y + 1, x + 1, graph_w, top_h,
                           &ni->hist_rx, rx_scale, false, false, C_NET_RX);
        draw_hrule_label(y + 1 + top_h, x + 1, graph_w, "▼ dl ─ ▲ ul", C_BORDER, C_DIM);
        draw_braille_graph(y + 2 + top_h, x + 1, graph_w, bot_h,
                           &ni->hist_tx, tx_scale, false, false, C_NET_TX);
        char s1[16], s2[16];
        fmt_bytes_short((uint64_t)rx_scale, s1, sizeof(s1));
        fmt_bytes_short((uint64_t)tx_scale, s2, sizeof(s2));
        ob_move(y + 1, x + 1); ob_fg(C_DIM); ob_fmt("%s/s", s1);
        ob_move(y + 2 + top_h, x + 1); ob_fg(C_DIM); ob_fmt("%s/s", s2);
    }

    int sx = (graph_w > 6) ? (x + graph_w + 2) : (x + 1);
    draw_box(y + 1, sx, stats_w, inner_h, C_BORDER, "", "download");
    if (stats_w > 12) {
        ob_move(y + inner_h, sx + 2);
        ob_fg(C_TITLE); ob_str("upload");
    }

    char rxb[16], rxt[16], rxtot[16], txb[16], txt[16], txtot[16];
    fmt_bytes_short((uint64_t)ni->rx_bps, rxb, sizeof(rxb));
    fmt_bytes_short((uint64_t)ni->rx_top, rxt, sizeof(rxt));
    fmt_bytes_short(ni->rx_bytes, rxtot, sizeof(rxtot));
    fmt_bytes_short((uint64_t)ni->tx_bps, txb, sizeof(txb));
    fmt_bytes_short((uint64_t)ni->tx_top, txt, sizeof(txt));
    fmt_bytes_short(ni->tx_bytes, txtot, sizeof(txtot));

    int max_s = stats_w - 2;
    int block_h = 7;
    int ry = y + 1 + (inner_h > block_h ? (inner_h - block_h) / 2 : 1);
    char ln[64];
    if (ry < y + h - 2) { snprintf(ln, sizeof(ln), "▼ %s/s", rxb); ob_move(ry++, sx + 1); ob_fg(C_NET_RX); ob_str_clip(ln, max_s); }
    if (ry < y + h - 2) { snprintf(ln, sizeof(ln), "Top %s/s", rxt); ob_move(ry++, sx + 1); ob_fg(C_DIM); ob_str_clip(ln, max_s); }
    if (ry < y + h - 2) { snprintf(ln, sizeof(ln), "Tot %s", rxtot); ob_move(ry++, sx + 1); ob_fg(C_TEXT); ob_str_clip(ln, max_s); }
    if (ry < y + h - 2) {
        ob_move(ry++, sx + 1); ob_fg(C_BORDER);
        for (int k = 0; k < max_s; k++) ob_str("─");
    }
    if (ry < y + h - 2) { snprintf(ln, sizeof(ln), "▲ %s/s", txb); ob_move(ry++, sx + 1); ob_fg(C_NET_TX); ob_str_clip(ln, max_s); }
    if (ry < y + h - 2) { snprintf(ln, sizeof(ln), "Top %s/s", txt); ob_move(ry++, sx + 1); ob_fg(C_DIM); ob_str_clip(ln, max_s); }
    if (ry < y + h - 2) { snprintf(ln, sizeof(ln), "Tot %s", txtot); ob_move(ry++, sx + 1); ob_fg(C_TEXT); ob_str_clip(ln, max_s); }
}

static void render_proc_panel(int y, int x, int w, int h) {
    g_proc_y = y; g_proc_x = x; g_proc_w = w; g_proc_h = h;
    draw_box(y, x, w, h, C_BORDER, "⁴", "proc");
    if (w < 30 || h < 5) return;

    char flbl[80];
    if (g_mode == MODE_FILTER) snprintf(flbl, sizeof(flbl), "f %s_", g_filter);
    else if (g_filter[0]) snprintf(flbl, sizeof(flbl), "f %s", g_filter);
    else copy_str(flbl, sizeof(flbl), "filter");
    int bx = x + 7;
    int max_bx = x + w - 1;
    bx += draw_badge_hk(y, bx, max_bx, flbl, 0, g_mode == MODE_FILTER || g_filter[0] != '\0');
    if (g_filter[0] != '\0') bx += draw_badge_hk(y, bx, max_bx, "del", 0, true);

    char sbadge[28];
    snprintf(sbadge, sizeof(sbadge), "◄ %s ►", SORT_NAMES[g_sort_mode]);
    int rx = max_bx - (utf8_width(sbadge) + 2);
    if (rx > bx) {
        draw_badge(y, rx, max_bx, sbadge, true);
        if (rx - 6 > bx) { rx -= 6; draw_badge_hk(y, rx, max_bx, "tree", 2, g_tree_mode); }
        if (rx - 9 > bx) { rx -= 9; draw_badge_hk(y, rx, max_bx, "reverse", 0, g_sort_rev); }
        if (rx - 7 > bx) { rx -= 7; draw_badge_hk(y, rx, max_bx, "pause", 0, g_proc_paused); }
        if (rx - 10 > bx) { rx -= 10; draw_badge_hk(y, rx, max_bx, "per-core", 4, g_per_core); }
    }

    int inner_w = w - 2;
    int c_pid = 6;
    int c_mem = 6;
    int c_cpu = 6;
    int c_usr = (inner_w >= 54) ? 9 : 0;
    int c_thr = (inner_w >= 72) ? 6 : 0;
    int c_prog = (inner_w >= 62) ? 14 : 11;
    int fixed = c_pid + c_prog + c_usr + c_thr + c_mem + c_cpu + 1;
    int c_cmd = inner_w - fixed;
    if (c_cmd < 6) {
        c_cmd = 0;
        c_prog = inner_w - (c_pid + c_usr + c_thr + c_mem + c_cpu + 1);
        if (c_prog < 6) c_prog = 6;
    }

    ob_move(y + 1, x + 1);
    ob_fg(C_TITLE);
    ob_fmt("%*s %-*.*s", c_pid - 1, "Pid:", c_prog - 1, c_prog - 1, "Program:");
    if (c_cmd > 0) ob_fmt(" %-*.*s", c_cmd, c_cmd, "Command:");
    if (c_thr > 0) ob_fmt("%*s", c_thr, "Thr:");
    if (c_usr > 0) ob_fmt(" %-*.*s", c_usr - 1, c_usr - 1, "User:");
    ob_fmt("%*s%*s", c_mem, "MemB", c_cpu, "Cpu%");

    int list_y = y + 2;
    int list_h = h - 3;
    g_proc_list_y = list_y;
    g_proc_list_h = list_h;

    int max_off = g_view_count > list_h ? g_view_count - list_h : 0;
    if (g_follow_sel) {
        if (g_sel_idx < g_scroll_off) g_scroll_off = g_sel_idx;
        if (g_sel_idx >= g_scroll_off + list_h) g_scroll_off = g_sel_idx - list_h + 1;
    }
    if (g_scroll_off > max_off) g_scroll_off = max_off;
    if (g_scroll_off < 0) g_scroll_off = 0;

    for (int r = 0; r < list_h; r++) {
        int idx = g_scroll_off + r;
        ob_move(list_y + r, x + 1);
        if (idx >= g_view_count) break;
        proc_entry_t *pe = g_view[idx];
        bool sel = (idx == g_sel_idx);
        ob_bg(sel ? C_SEL_BG : C_BG);

        char mb[16];
        fmt_bytes_short(pe->mem_b, mb, sizeof(mb));

        char pname[64];
        if (g_tree_mode && pe->depth > 0) {
            int indent = pe->depth > 5 ? 5 : pe->depth;
            snprintf(pname, sizeof(pname), "%*s%s%s", indent - 1, "",
                     pe->tree_last ? "└" : "├", pe->comm);
        } else {
            copy_str(pname, sizeof(pname), pe->comm);
        }

        ob_fg(sel ? C_TEXT : C_DIM);
        ob_fmt("%*d ", c_pid - 1, pe->pid);
        ob_fg(sel ? C_TITLE : C_ACCENT);
        ob_str_clip(pname, c_prog - 1);
        int pgap = (c_prog - 1) - utf8_width(pname);
        for (int k = 0; k < pgap; k++) ob_raw(" ", 1);

        if (c_cmd > 0) {
            ob_raw(" ", 1);
            ob_fg(sel ? C_TEXT : C_DIM);
            ob_str_clip(pe->cmd, c_cmd);
            int cgap = c_cmd - utf8_width(pe->cmd);
            for (int k = 0; k < cgap; k++) ob_raw(" ", 1);
        }
        if (c_thr > 0) { ob_fg(C_DIM); ob_fmt("%*d", c_thr, pe->threads); }
        if (c_usr > 0) {
            ob_raw(" ", 1);
            ob_fg(C_DIM);
            ob_str_clip(pe->user, c_usr - 1);
            int ugap = (c_usr - 1) - utf8_width(pe->user);
            for (int k = 0; k < ugap; k++) ob_raw(" ", 1);
        }
        ob_fg(C_TEXT);
        ob_fmt("%*s", c_mem, mb);
        ob_fg(heat_color(pe->cpu_pct));
        ob_fmt("%*.*f", c_cpu, 1, pe->cpu_pct);
    }
    ob_bg(C_BG);

    if (g_view_count > list_h && list_h > 2) {
        int m_off = g_view_count - list_h;
        int thumb_h = (list_h * list_h) / g_view_count;
        if (thumb_h < 2) thumb_h = 2;
        if (thumb_h > list_h - 1) thumb_h = list_h - 1;
        int track = list_h - thumb_h;
        int thumb_y = (track > 0 && m_off > 0) ? (g_scroll_off * track + m_off / 2) / m_off : 0;
        if (thumb_y < 0) thumb_y = 0;
        if (thumb_y > track) thumb_y = track;
        for (int s = 0; s < list_h; s++) {
            ob_move(list_y + s, x + w - 1);
            if (s >= thumb_y && s < thumb_y + thumb_h) {
                ob_fg(g_dragging_sb ? C_WARN : C_TITLE);
                ob_str("█");
            } else {
                ob_fg(C_DARK_BAR);
                ob_str("┃");
            }
        }
    }

    char cnt_s[24];
    int cl = snprintf(cnt_s, sizeof(cnt_s), " %d/%d ", g_view_count ? g_sel_idx + 1 : 0, g_view_count);
    int hint_max = w - cl - 5;
    if (hint_max > 4 && now_sec() < g_status_until && g_status_msg[0]) {
        ob_move(y + h - 1, x + 2);
        ob_fg(C_WARN);
        ob_str_clip(g_status_msg, hint_max);
    }
    ob_move(y + h - 1, x + w - cl - 2);
    ob_fg(C_TEXT); ob_str(cnt_s);
}

static void render_overlays(void) {
    if (g_mode == MODE_INFO && g_sel_idx < g_view_count) {
        proc_entry_t *pe = g_view[g_sel_idx];
        int ow = 62, oh = 12;
        if (ow > g_cols - 4) ow = g_cols - 4;
        int oy = (g_rows - oh) / 2, ox = (g_cols - ow) / 2;
        char title[48];
        snprintf(title, sizeof(title), " process %d ", pe->pid);
        draw_box(oy, ox, ow, oh, C_BORDER_HI, "", title);
        char mb[24], vb[24];
        fmt_bytes(pe->mem_b, mb, sizeof(mb), false);
        fmt_bytes(pe->vsize_b, vb, sizeof(vb), false);
        int r = oy + 2;
        ob_move(r++, ox + 2); ob_fg(C_TITLE); ob_str("Program: "); ob_fg(C_TEXT); ob_str_clip(pe->comm, ow - 13);
        ob_move(r++, ox + 2); ob_fg(C_TITLE); ob_str("User:    "); ob_fg(C_TEXT); ob_fmt("%s (uid %u)", pe->user, (unsigned)pe->uid);
        ob_move(r++, ox + 2); ob_fg(C_TITLE); ob_str("PPID:    "); ob_fg(C_TEXT); ob_fmt("%d  State:%c  Nice:%d  Thr:%d", pe->ppid, pe->state, pe->nice_val, pe->threads);
        ob_move(r++, ox + 2); ob_fg(C_TITLE); ob_str("CPU:     "); ob_fg(heat_color(pe->cpu_pct)); ob_fmt("%.2f%%", pe->cpu_pct);
        ob_move(r++, ox + 2); ob_fg(C_TITLE); ob_str("Memory:  "); ob_fg(C_TEXT); ob_fmt("RSS %s | Virt %s", mb, vb);
        ob_move(r++, ox + 2); ob_fg(C_TITLE); ob_str("Cmd:");
        ob_move(r++, ox + 2); ob_fg(C_DIM); ob_str_clip(pe->cmd, ow - 4);
        ob_move(oy + oh - 2, ox + 2); ob_fg(C_WARN); ob_str_clip("Esc/Enter close  t term  K kill  s sig  N nice", ow - 4);
    } else if (g_mode == MODE_SIGNALS && g_sel_idx < g_view_count) {
        proc_entry_t *pe = g_view[g_sel_idx];
        int ow = 40, oh = NUM_SIG_ITEMS + 4;
        int oy = (g_rows - oh) / 2, ox = (g_cols - ow) / 2;
        char title[48];
        snprintf(title, sizeof(title), " signal pid %d ", pe->pid);
        draw_box(oy, ox, ow, oh, C_BORDER_HI, "", title);
        for (int i = 0; i < NUM_SIG_ITEMS; i++) {
            ob_move(oy + 2 + i, ox + 2);
            if (i == g_sig_sel) { ob_bg(C_SEL_BG); ob_fg(C_TITLE); }
            else { ob_bg(C_BG); ob_fg(C_TEXT); }
            ob_fmt(" %-14s %-19s ", g_signals[i].name, g_signals[i].desc);
        }
        ob_bg(C_BG);
        ob_move(oy + oh - 2, ox + 2); ob_fg(C_DIM); ob_str("j/k select  Enter send  Esc cancel");
    } else if (g_mode == MODE_NICE && g_sel_idx < g_view_count) {
        proc_entry_t *pe = g_view[g_sel_idx];
        int ow = 40, oh = 6;
        int oy = (g_rows - oh) / 2, ox = (g_cols - ow) / 2;
        draw_box(oy, ox, ow, oh, C_BORDER_HI, "", " renice process ");
        ob_move(oy + 2, ox + 2); ob_fg(C_TEXT); ob_fmt("PID %d (current nice %d)", pe->pid, pe->nice_val);
        ob_move(oy + 3, ox + 2); ob_fg(C_TITLE); ob_fmt("New nice (-20..19): %s_", g_nice_buf);
    } else if (g_mode == MODE_CONFIRM_KILL) {
        int ow = 46, oh = 7;
        if (ow > g_cols - 4) ow = g_cols - 4;
        int oy = (g_rows - oh) / 2, ox = (g_cols - ow) / 2;
        draw_box(oy, ox, ow, oh, C_ACCENT, "", " confirm signal ");
        ob_move(oy + 2, ox + 2);
        ob_fg(C_TEXT);
        ob_fmt("Send %s to PID %d?", g_pending_sig_name, g_pending_pid);
        ob_move(oy + 3, ox + 2);
        ob_fg(C_DIM);
        ob_fmt("Program: ");
        ob_fg(C_TITLE);
        ob_str_clip(g_pending_comm, ow - 13);
        ob_move(oy + 5, ox + 2);
        ob_raw("\x1b[1;4m", 6); ob_fg(C_WARN); ob_str("y"); ob_raw("\x1b[22;24m", 8);
        ob_fg(C_TEXT); ob_str(" / Enter: Yes     ");
        ob_raw("\x1b[1;4m", 6); ob_fg(C_WARN); ob_str("n"); ob_raw("\x1b[22;24m", 8);
        ob_fg(C_TEXT); ob_str(" / Esc: Cancel");
    } else if (g_mode == MODE_MENU) {
        int ow = 58, oh = 19;
        if (ow > g_cols - 4) ow = g_cols - 4;
        if (oh > g_rows - 2) oh = g_rows - 2;
        int oy = (g_rows - oh) / 2, ox = (g_cols - ow) / 2;
        draw_box(oy, ox, ow, oh, C_BORDER_HI, "", " tm menu / btop+vim keys ");
        const char *lines[] = {
            " 1-5         Toggle CPU / MEM / NET / PROC / GPU",
            " +/-         Faster / slower refresh interval",
            " j/k  ↑/↓    Move selection down / up",
            " gg / G      Jump to top / bottom process",
            " ^d/^u       Page down / up",
            " h/l  ←/→    Previous / next sort column",
            " r / e       Reverse sort / toggle tree view",
            " c / Space   Per-core CPU% / pause process list",
            " f or /      Filter processes (Del/Esc clears)",
            " F           Follow selected PID across sorts",
            " Enter / i   Process info overlay",
            " t / d       Terminate (SIGTERM) selected PID",
            " K / x       Kill (SIGKILL) selected PID",
            " s / N       Signal menu / renice selected PID",
            " b / n       Prev / next network interface",
            " a / z / y   NET auto-scale / zero / sync",
            " q / ^C      Quit tm"
        };
        for (int i = 0; i < 17 && oy + 1 + i < oy + oh - 1; i++) {
            ob_move(oy + 1 + i, ox + 1);
            ob_fg(C_TEXT); ob_str_clip(lines[i], ow - 2);
        }
        ob_move(oy + oh - 1, ox + 2);
        ob_fg(C_WARN); ob_str(" Esc/m/o close ");
    }
}

static void render_frame(void) {
    ob_clear();
    ob_bg(C_BG);
    ob_fg(C_TEXT);

    int y = 0;
    int rem_h = g_rows;

    int cpu_h = 0, gpu_h = 0;
    if (g_show_cpu) {
        int want_gpu = (g_gpu_count > 1) ? 2 : (g_gpu_count > 0 ? 1 : 0);
        int want_cores = (g_cpu.num_cores + 3) / 4;
        if (want_cores < 3) want_cores = 3;
        if (g_cols < 110 && g_cpu.num_cores > 12) want_cores = (g_cpu.num_cores + 2) / 3;
        cpu_h = 6 + want_cores + want_gpu;
        if (cpu_h < 9) cpu_h = 9;
        if (cpu_h > 14) cpu_h = 14;
        if (cpu_h > rem_h - 8) cpu_h = rem_h - 8;
    }
    if (g_show_gpu && g_gpu_count > 0) {
        gpu_h = (g_gpu_count > 1 && g_cols < g_gpu_count * 44) ? ((g_rows >= 42) ? 12 : 10) : 7;
        if (cpu_h + gpu_h > rem_h - 10) gpu_h = 0;
    }

    if (cpu_h > 0) { render_cpu_panel(y, 0, g_cols, cpu_h); y += cpu_h; rem_h -= cpu_h; }
    if (gpu_h > 0) { render_gpu_panel(y, 0, g_cols, gpu_h); y += gpu_h; rem_h -= gpu_h; }

    if (g_show_mem || g_show_net) {
        int left_w = g_show_proc ? (g_cols * 46) / 100 : g_cols;
        if (left_w < 38) left_w = g_cols < 38 ? g_cols : 38;
        int proc_x = left_w;
        int proc_w = g_cols - left_w;

        if (g_show_mem && g_show_net) {
            int disk_need = 4;
            for (int di = 0; di < g_disk_count; di++) disk_need += 4;
            if (g_mem.swap_total_kb > 0) disk_need += 2;
            int mem_need = 11;
            int mem_h = disk_need > mem_need ? disk_need : mem_need;
            if (mem_h > rem_h - 8) mem_h = rem_h - 8;
            if (mem_h < 8) mem_h = rem_h / 2;
            int net_h = rem_h - mem_h;
            render_mem_and_disks(y, 0, left_w, mem_h);
            render_net_panel(y + mem_h, 0, left_w, net_h);
        } else if (g_show_mem) {
            render_mem_and_disks(y, 0, left_w, rem_h);
        } else {
            render_net_panel(y, 0, left_w, rem_h);
        }
        if (g_show_proc && proc_w >= 28)
            render_proc_panel(y, proc_x, proc_w, rem_h);
    } else if (g_show_proc) {
        render_proc_panel(y, 0, g_cols, rem_h);
    }

    render_overlays();
    ob_reset();
    screen_present();
    ob_flush();
}

static void request_sig_selected(int sig, const char *sname) {
    if (g_sel_idx < 0 || g_sel_idx >= g_view_count) return;
    g_pending_sig = sig;
    g_pending_pid = g_view[g_sel_idx]->pid;
    copy_str(g_pending_sig_name, sizeof(g_pending_sig_name), sname);
    copy_str(g_pending_comm, sizeof(g_pending_comm), g_view[g_sel_idx]->comm);
    g_mode = MODE_CONFIRM_KILL;
}

static void exec_pending_sig(void) {
    if (g_pending_pid <= 0) return;
    if (kill(g_pending_pid, g_pending_sig) == 0)
        set_status("Sent %s to PID %d", g_pending_sig_name, g_pending_pid);
    else
        set_status("Failed %s PID %d: %s", g_pending_sig_name, g_pending_pid, strerror(errno));
    g_pending_pid = -1;
}

static void sb_metrics(int *thumb_h, int *thumb_y, int *track, int *max_off) {
    *max_off = g_view_count > g_proc_list_h ? g_view_count - g_proc_list_h : 0;
    int th = (g_view_count > 0) ? (g_proc_list_h * g_proc_list_h) / g_view_count : g_proc_list_h;
    if (th < 2) th = 2;
    if (th > g_proc_list_h - 1) th = g_proc_list_h - 1;
    *thumb_h = th;
    *track = g_proc_list_h - th;
    int ty = (*track > 0 && *max_off > 0) ? (g_scroll_off * (*track) + (*max_off) / 2) / (*max_off) : 0;
    if (ty < 0) ty = 0;
    if (ty > *track) ty = *track;
    *thumb_y = ty;
}

static void scroll_to_mouse_y(int ry) {
    if (g_view_count <= g_proc_list_h || g_proc_list_h <= 2) return;
    int thumb_h, thumb_y, track, max_off;
    sb_metrics(&thumb_h, &thumb_y, &track, &max_off);
    if (track <= 0 || max_off <= 0) return;
    int new_ty = (ry - g_proc_list_y) - g_sb_grab_off;
    if (new_ty < 0) new_ty = 0;
    if (new_ty > track) new_ty = track;
    g_scroll_off = (new_ty * max_off + track / 2) / track;
    if (g_scroll_off < 0) g_scroll_off = 0;
    if (g_scroll_off > max_off) g_scroll_off = max_off;
    g_follow_sel = false;
}

static void handle_mouse_event(int btn, int mx, int my, char term) {
    int rx = mx - 1, ry = my - 1;
    if (term == 'm') {
        g_dragging_sb = false;
        return;
    }
    if (btn == 64) {
        if (g_scroll_off > 0) {
            g_scroll_off--;
            g_follow_sel = false;
        }
    } else if (btn == 65) {
        int max_off = g_view_count > g_proc_list_h ? g_view_count - g_proc_list_h : 0;
        if (g_scroll_off < max_off) {
            g_scroll_off++;
            g_follow_sel = false;
        }
    } else if ((btn & 32) && g_dragging_sb) {
        scroll_to_mouse_y(ry);
    } else if (btn == 0 && term == 'M') {
        if (g_view_count > g_proc_list_h &&
            (rx == g_proc_x + g_proc_w - 1 || rx == g_proc_x + g_proc_w - 2) &&
            ry >= g_proc_list_y && ry < g_proc_list_y + g_proc_list_h) {
            int thumb_h, thumb_y, track, max_off;
            sb_metrics(&thumb_h, &thumb_y, &track, &max_off);
            int rel = ry - g_proc_list_y;
            if (rel >= thumb_y && rel < thumb_y + thumb_h) {
                g_sb_grab_off = rel - thumb_y;
            } else {
                g_sb_grab_off = thumb_h / 2;
                scroll_to_mouse_y(ry);
            }
            g_dragging_sb = true;
        } else if (rx >= g_proc_x && rx < g_proc_x + g_proc_w - 2 &&
                   ry >= g_proc_list_y && ry < g_proc_list_y + g_proc_list_h) {
            int idx = g_scroll_off + (ry - g_proc_list_y);
            if (idx >= 0 && idx < g_view_count) {
                g_sel_idx = idx;
                if (g_follow_pid) g_followed_pid = g_view[idx]->pid;
            }
        }
    }
}

static void move_page(int dir) {
    int step = g_proc_list_h > 2 ? g_proc_list_h / 2 : 5;
    g_sel_idx += dir * step;
    if (g_sel_idx < 0) g_sel_idx = 0;
    if (g_sel_idx >= g_view_count) g_sel_idx = g_view_count > 0 ? g_view_count - 1 : 0;
    g_follow_sel = true;
}

static void handle_key_normal(int ch, const char *esc_buf, int esc_len) {
    if (esc_len > 0) {
        g_pending_g = false;
        if (strcmp(esc_buf, "[A") == 0) { if (g_sel_idx > 0) g_sel_idx--; g_follow_sel = true; return; }
        if (strcmp(esc_buf, "[B") == 0) { if (g_sel_idx + 1 < g_view_count) g_sel_idx++; g_follow_sel = true; return; }
        if (strcmp(esc_buf, "[C") == 0) { g_sort_mode = (g_sort_mode + 1) % SORT_COUNT; rebuild_proc_view(); return; }
        if (strcmp(esc_buf, "[D") == 0) { g_sort_mode = (g_sort_mode + SORT_COUNT - 1) % SORT_COUNT; rebuild_proc_view(); return; }
        if (strcmp(esc_buf, "[5~") == 0) { move_page(-1); return; }
        if (strcmp(esc_buf, "[6~") == 0) { move_page(1); return; }
        if (strcmp(esc_buf, "[H") == 0 || strcmp(esc_buf, "[1~") == 0) { g_sel_idx = 0; g_follow_sel = true; return; }
        if (strcmp(esc_buf, "[F") == 0 || strcmp(esc_buf, "[4~") == 0) { g_sel_idx = g_view_count > 0 ? g_view_count - 1 : 0; g_follow_sel = true; return; }
        if (strcmp(esc_buf, "[3~") == 0) { if (g_filter[0]) { g_filter[0] = '\0'; g_filter_len = 0; g_sel_idx = 0; g_scroll_off = 0; rebuild_proc_view(); set_status("Filter cleared"); } return; }
        return;
    }

    if (ch == 'g') {
        if (g_pending_g) { g_sel_idx = 0; g_follow_sel = true; g_pending_g = false; }
        else g_pending_g = true;
        return;
    }
    g_pending_g = false;

    switch (ch) {
        case 'q': case 'Q': case 3: g_running = 0; break;
        case 27: case 'm': case 'o': case '?': g_mode = MODE_MENU; break;
        case 'j': if (g_sel_idx + 1 < g_view_count) g_sel_idx++; g_follow_sel = true; break;
        case 'k': if (g_sel_idx > 0) g_sel_idx--; g_follow_sel = true; break;
        case 'G': g_sel_idx = g_view_count > 0 ? g_view_count - 1 : 0; g_follow_sel = true; break;
        case 4:   move_page(1); break;
        case 21:  move_page(-1); break;
        case 'h': g_sort_mode = (g_sort_mode + SORT_COUNT - 1) % SORT_COUNT; rebuild_proc_view(); break;
        case 'l': g_sort_mode = (g_sort_mode + 1) % SORT_COUNT; rebuild_proc_view(); break;
        case '\r': case '\n': case 'i': if (g_view_count > 0) g_mode = MODE_INFO; break;
        case 'f': case '/': g_mode = MODE_FILTER; break;
        case 'p': case ' ': g_proc_paused = !g_proc_paused; set_status(g_proc_paused ? "Process list paused" : "Process list resumed"); break;
        case 'c': g_per_core = !g_per_core; collect_procs(); rebuild_proc_view(); break;
        case 'r': g_sort_rev = !g_sort_rev; rebuild_proc_view(); break;
        case 'e': g_tree_mode = !g_tree_mode; rebuild_proc_view(); break;
        case 'F':
            g_follow_pid = !g_follow_pid;
            if (g_follow_pid && g_sel_idx < g_view_count) {
                g_followed_pid = g_view[g_sel_idx]->pid;
                set_status("Following PID %d", g_followed_pid);
            } else {
                g_followed_pid = -1;
                set_status("Follow off");
            }
            break;
        case 't': case 'd': request_sig_selected(SIGTERM, "SIGTERM"); break;
        case 'K': case 'x': request_sig_selected(SIGKILL, "SIGKILL"); break;
        case 's': if (g_view_count > 0) { g_sig_sel = 0; g_mode = MODE_SIGNALS; } break;
        case 'N': if (g_view_count > 0) { g_nice_buf[0] = '\0'; g_mode = MODE_NICE; } break;
        case 'b': if (g_net_count > 0) { g_net_sel = (g_net_sel + g_net_count - 1) % g_net_count; g_net_user_picked = true; } break;
        case 'n': if (g_net_count > 0) { g_net_sel = (g_net_sel + 1) % g_net_count; g_net_user_picked = true; } break;
        case 'a': g_net_auto = !g_net_auto; break;
        case 'z': g_net_zero = !g_net_zero; break;
        case 'y': g_net_sync = !g_net_sync; break;
        case '+': case '=':
            g_interval_ms = g_interval_ms <= 200 ? 200 : g_interval_ms - 200;
            set_status("Refresh: %dms", g_interval_ms);
            break;
        case '-': case '_':
            g_interval_ms = g_interval_ms >= 10000 ? 10000 : g_interval_ms + 200;
            set_status("Refresh: %dms", g_interval_ms);
            break;
        case '1': g_show_cpu  = !g_show_cpu;  break;
        case '2': g_show_mem  = !g_show_mem;  break;
        case '3': g_show_net  = !g_show_net;  break;
        case '4': g_show_proc = !g_show_proc; break;
        case '5': g_show_gpu  = !g_show_gpu;  break;
        default: break;
    }
}

static char g_inbuf[512];
static int  g_inlen = 0;

static void dispatch_single_key(unsigned char c) {
    if (g_mode == MODE_FILTER) {
        if (c == '\r' || c == '\n') g_mode = MODE_NORMAL;
        else if (c == 127 || c == 8) {
            if (g_filter_len > 0) g_filter[--g_filter_len] = '\0';
        } else if (c >= 32 && c < 127 && g_filter_len < FILTER_MAX - 1) {
            g_filter[g_filter_len++] = (char)c;
            g_filter[g_filter_len] = '\0';
        }
        g_sel_idx = 0; g_scroll_off = 0;
        rebuild_proc_view();
        return;
    }
    if (g_mode == MODE_SIGNALS) {
        if (c == 'k' && g_sig_sel > 0) g_sig_sel--;
        else if (c == 'j' && g_sig_sel + 1 < NUM_SIG_ITEMS) g_sig_sel++;
        else if (c == '\r' || c == '\n') request_sig_selected(g_signals[g_sig_sel].num, g_signals[g_sig_sel].name);
        else if (c == 'q' || c == 's') g_mode = MODE_NORMAL;
        return;
    }
    if (g_mode == MODE_NICE) {
        if (c == '\r' || c == '\n') {
            int nv = atoi(g_nice_buf);
            if (nv >= -20 && nv <= 19 && g_sel_idx < g_view_count) {
                pid_t pid = g_view[g_sel_idx]->pid;
                if (setpriority(PRIO_PROCESS, (id_t)pid, nv) == 0) set_status("Set nice(%d) = %d", pid, nv);
                else set_status("renice failed: %s", strerror(errno));
            }
            g_mode = MODE_NORMAL;
        } else if (c == 127 || c == 8) {
            size_t l = strlen(g_nice_buf);
            if (l > 0) g_nice_buf[l - 1] = '\0';
        } else if ((isdigit(c) || c == '-') && strlen(g_nice_buf) < 4) {
            size_t l = strlen(g_nice_buf);
            g_nice_buf[l] = (char)c;
            g_nice_buf[l + 1] = '\0';
        }
        return;
    }
    if (g_mode == MODE_INFO) {
        if (c == '\r' || c == '\n' || c == 'q' || c == 'i') g_mode = MODE_NORMAL;
        else if (c == 't' || c == 'd') request_sig_selected(SIGTERM, "SIGTERM");
        else if (c == 'K' || c == 'x') request_sig_selected(SIGKILL, "SIGKILL");
        else if (c == 's') { g_sig_sel = 0; g_mode = MODE_SIGNALS; }
        else if (c == 'N') { g_nice_buf[0] = '\0'; g_mode = MODE_NICE; }
        return;
    }
    if (g_mode == MODE_CONFIRM_KILL) {
        if (c == 'y' || c == 'Y' || c == '\r' || c == '\n') {
            exec_pending_sig();
            g_mode = MODE_NORMAL;
        } else if (c == 'n' || c == 'N' || c == 'q' || c == 'Q') {
            set_status("Cancelled");
            g_mode = MODE_NORMAL;
        }
        return;
    }
    if (g_mode == MODE_MENU) {
        if (c == 'q' || c == 'Q') g_running = 0;
        else g_mode = MODE_NORMAL;
        return;
    }
    handle_key_normal((int)c, "", 0);
}

static void dispatch_csi(const char *esc, int elen) {
    if (g_mode == MODE_SIGNALS) {
        if (elen == 2 && esc[1] == 'A' && g_sig_sel > 0) g_sig_sel--;
        else if (elen == 2 && esc[1] == 'B' && g_sig_sel + 1 < NUM_SIG_ITEMS) g_sig_sel++;
        return;
    }
    if (g_mode == MODE_FILTER && elen == 3 && strcmp(esc, "[3~") == 0) {
        g_filter[0] = '\0'; g_filter_len = 0; g_sel_idx = 0; g_scroll_off = 0;
        g_mode = MODE_NORMAL; rebuild_proc_view(); set_status("Filter cleared");
        return;
    }
    if (g_mode == MODE_NORMAL) handle_key_normal(0, esc, elen);
}

static bool process_input(void) {
    int avail = (int)sizeof(g_inbuf) - 1 - g_inlen;
    if (avail > 0) {
        ssize_t n = read(STDIN_FILENO, g_inbuf + g_inlen, (size_t)avail);
        if (n > 0) g_inlen += (int)n;
        else if (g_inlen == 0) return false;
    }
    g_inbuf[g_inlen] = '\0';

    bool changed = false;
    int pos = 0;
    while (pos < g_inlen) {
        unsigned char c = (unsigned char)g_inbuf[pos];
        if (c == 27) {
            if (pos + 1 >= g_inlen) {
                if (g_inlen == 1) {
                    struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };
                    if (poll(&p, 1, 12) > 0) break;
                    if (g_mode == MODE_FILTER) {
                        g_filter[0] = '\0'; g_filter_len = 0; g_mode = MODE_NORMAL;
                        g_sel_idx = 0; g_scroll_off = 0; rebuild_proc_view();
                    } else if (g_mode != MODE_NORMAL) {
                        g_mode = MODE_NORMAL;
                    } else {
                        g_mode = MODE_MENU;
                    }
                    pos++;
                    changed = true;
                    continue;
                }
                break;
            }
            if (g_inbuf[pos + 1] == '[') {
                int j = pos + 2;
                if (j < g_inlen && g_inbuf[j] == '<') {
                    j++;
                    while (j < g_inlen && (isdigit((unsigned char)g_inbuf[j]) || g_inbuf[j] == ';')) j++;
                    if (j >= g_inlen) break;
                    char term = g_inbuf[j];
                    if (term == 'M' || term == 'm') {
                        int btn = 0, mx = 0, my = 0;
                        if (sscanf(g_inbuf + pos + 3, "%d;%d;%d", &btn, &mx, &my) == 3) {
                            handle_mouse_event(btn, mx, my, term);
                            changed = true;
                        }
                        pos = j + 1;
                        continue;
                    }
                    pos = j + 1;
                    continue;
                }
                while (j < g_inlen && ((unsigned char)g_inbuf[j] < 0x40 || (unsigned char)g_inbuf[j] > 0x7E)) j++;
                if (j >= g_inlen) break;
                char esc[16];
                int elen = j - (pos + 1) + 1;
                if (elen >= (int)sizeof(esc)) elen = (int)sizeof(esc) - 1;
                memcpy(esc, g_inbuf + pos + 1, (size_t)elen);
                esc[elen] = '\0';
                dispatch_csi(esc, elen);
                pos = j + 1;
                changed = true;
                continue;
            }
            pos += 2;
            continue;
        }
        dispatch_single_key(c);
        pos++;
        changed = true;
    }

    if (pos > 0) {
        g_inlen -= pos;
        if (g_inlen > 0) memmove(g_inbuf, g_inbuf + pos, (size_t)g_inlen);
    }
    return changed;
}

static void print_help(const char *prog) {
    fprintf(stderr,
        "tm — fast, minimal C system monitor (btop+vim style)\n"
        "Usage: %s [options]\n"
        "  -d <ms>   Refresh interval in ms (default: 2000, min: 200)\n"
        "  -t        Start with process tree view\n"
        "  -s <col>  Initial sort: cpu, mem, pid, name, threads, user\n"
        "  -g        Enable NVIDIA stats via nvidia-smi (0 extra RAM)\n"
        "  -h        Show this help\n",
        prog);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_help(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            g_interval_ms = atoi(argv[++i]);
            if (g_interval_ms < 200) g_interval_ms = 200;
            if (g_interval_ms > 10000) g_interval_ms = 10000;
        } else if (strcmp(argv[i], "-g") == 0) {
            g_use_nvml = true;
        } else if (strcmp(argv[i], "-t") == 0) {
            g_tree_mode = true;
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            const char *s = argv[++i];
            if (strcmp(s, "cpu") == 0) g_sort_mode = SORT_CPU;
            else if (strcmp(s, "mem") == 0) g_sort_mode = SORT_MEM;
            else if (strcmp(s, "pid") == 0) g_sort_mode = SORT_PID;
            else if (strcmp(s, "name") == 0) g_sort_mode = SORT_NAME;
            else if (strcmp(s, "threads") == 0) g_sort_mode = SORT_THREADS;
            else if (strcmp(s, "user") == 0) g_sort_mode = SORT_USER;
        }
    }

    g_page_size = sysconf(_SC_PAGESIZE);
    if (g_page_size <= 0) g_page_size = 4096;

    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);
    signal(SIGWINCH, on_sigwinch);

    cpu_init_model();
    gpu_init();

    if (!term_init()) {
        fprintf(stderr, "tm: must be run in an interactive TTY\n");
        return 1;
    }

    ensure_proc_cap(128);
    collect_all(0.1);
    g_last_sample_ts = now_sec();
    render_frame();

    struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
    bool first_tick = true;
    bool need_render = false;
    double last_render = now_sec();
    while (g_running) {
        double now = now_sec();
        double cur_int = first_tick ? 0.15 : ((double)g_interval_ms / 1000.0);
        double next_at = g_last_sample_ts + cur_int;
        int timeout_ms = (int)((next_at - now) * 1000.0);
        if (need_render) {
            int rwait = (int)((last_render + 0.010 - now) * 1000.0);
            if (rwait < 0) rwait = 0;
            if (rwait < timeout_ms) timeout_ms = rwait;
        }
        if (timeout_ms < 0) timeout_ms = 0;

        int pr = poll(&pfd, 1, timeout_ms);

        if (g_resized) {
            g_resized = 0;
            term_update_size();
            need_render = true;
        }
        if (pr > 0 && (pfd.revents & POLLIN)) {
            if (process_input()) need_render = true;
            struct pollfd p2 = { .fd = STDIN_FILENO, .events = POLLIN };
            while (poll(&p2, 1, 0) > 0) {
                if (process_input()) need_render = true;
                else break;
            }
        }
        now = now_sec();
        if (now >= g_last_sample_ts + cur_int) {
            first_tick = false;
            double dt = now - g_last_sample_ts;
            g_last_sample_ts = now;
            collect_all(dt);
            need_render = true;
        }
        if (need_render && (now - last_render >= 0.010 || g_mode != MODE_NORMAL)) {
            render_frame();
            last_render = now_sec();
            need_render = false;
        }
    }

    free_all_mem();
    term_restore();
    return 0;
}