#define _GNU_SOURCE   // strcasestr (newlib/glibc chỉ khai báo khi có cờ này)
#include "proxy.h"
#include "net.h"
#include <switch.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/time.h>
#include <stdint.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define PROXY_WORKERS 4
#define PORT_FIRST 28016
#define PROBE_MAX 12          // số đoạn đầu tối đa sẽ dò nội dung để tìm đoạn mồi

static int g_srv = -1;
static int g_port;
static volatile int g_stop;
static Thread g_thr[PROXY_WORKERS];
static int g_thr_ok[PROXY_WORKERS];
static volatile int g_gen;                 // tăng lên mỗi lần huỷ: các lượt tải cũ tự dừng
static volatile int g_client_fd[PROXY_WORKERS];
static char g_ua[256];
#define GEO_APPLY(cu, url) do { char _gp[96]; if (net_geo_proxy((url), _gp, sizeof(_gp))) curl_easy_setopt((cu), CURLOPT_PROXY, _gp); } while (0)
static Mutex g_logmtx;
#define PROXY_LOG "sdmc:/switch/SwitchStream/proxy.log"

void proxy_log_reset(void) {
    mutexLock(&g_logmtx);
    FILE *f = fopen(PROXY_LOG, "w");
    if (f) fclose(f);
    mutexUnlock(&g_logmtx);
}

static void plog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void plog(const char *fmt, ...) {
    mutexLock(&g_logmtx);
    FILE *f = fopen(PROXY_LOG, "a");
    if (f) {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fclose(f);
    }
    mutexUnlock(&g_logmtx);
}
static char g_referer[512];

// ---------------------------------------------------------------------
// Mã hoá / giải mã link
// ---------------------------------------------------------------------
static void pct_encode(const char *src, char *dst, size_t n) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (; *src && j + 4 < n; src++) {
        unsigned char c = (unsigned char)*src;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') dst[j++] = (char)c;
        else { dst[j++] = '%'; dst[j++] = hex[c >> 4]; dst[j++] = hex[c & 15]; }
    }
    dst[j] = '\0';
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void pct_decode(const char *src, size_t len, char *dst, size_t n) {
    size_t j = 0;
    for (size_t i = 0; i < len && j + 1 < n; i++) {
        if (src[i] == '%' && i + 2 < len && hexv(src[i + 1]) >= 0 && hexv(src[i + 2]) >= 0) {
            dst[j++] = (char)(hexv(src[i + 1]) * 16 + hexv(src[i + 2]));
            i += 2;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

void proxy_url(const char *target, char *out, size_t out_size) {
    char enc[2048];
    pct_encode(target, enc, sizeof(enc));
    snprintf(out, out_size, "http://127.0.0.1:%d/u/%s", g_port, enc);
}

// --- Nhớ kiểu Referer hợp lệ cho từng host ---------------------------
// 0 = không gửi Referer, 1 = Referer là origin của chính host, 2 = Referer trang xem (g_referer)
#define HOSTCACHE 32
static struct { char host[128]; int mode; } g_hostref[HOSTCACHE];
static int g_hostref_n;
static Mutex g_hrmtx;

static void host_of(const char *url, char *out, size_t n) {
    out[0] = '\0';
    const char *p = strstr(url, "://");
    if (!p) return;
    p += 3;
    size_t i = 0;
    while (p[i] && p[i] != '/' && p[i] != ':' && i + 1 < n) { out[i] = p[i]; i++; }
    out[i] = '\0';
}

static int host_mode_get(const char *host) {
    int m = -1;
    mutexLock(&g_hrmtx);
    for (int i = 0; i < g_hostref_n; i++)
        if (strcmp(g_hostref[i].host, host) == 0) { m = g_hostref[i].mode; break; }
    mutexUnlock(&g_hrmtx);
    return m;
}

static void host_mode_set(const char *host, int mode) {
    mutexLock(&g_hrmtx);
    for (int i = 0; i < g_hostref_n; i++)
        if (strcmp(g_hostref[i].host, host) == 0) { g_hostref[i].mode = mode; mutexUnlock(&g_hrmtx); return; }
    if (g_hostref_n < HOSTCACHE) {
        snprintf(g_hostref[g_hostref_n].host, sizeof(g_hostref[0].host), "%s", host);
        g_hostref[g_hostref_n].mode = mode;
        g_hostref_n++;
    }
    mutexUnlock(&g_hrmtx);
}

// Dựng chuỗi Referer cho 1 kiểu. Trả 1 nếu có Referer, 0 nếu "không gửi".
static int build_referer(int mode, const char *target, char *out, size_t n) {
    out[0] = '\0';
    if (mode == 1) {
        const char *p = strstr(target, "://");
        const char *slash = p ? strchr(p + 3, '/') : NULL;
        size_t len = slash ? (size_t)(slash - target) + 1 : strlen(target);
        if (len && len < n) { memcpy(out, target, len); out[len] = '\0'; }
        return out[0] ? 1 : 0;
    }
    if (mode == 2 && g_referer[0]) { snprintf(out, n, "%s", g_referer); return 1; }
    return 0;
}

static size_t probe_discard(char *p, size_t s, size_t nm, void *u) {
    (void)p;
    size_t *cnt = (size_t *)u;
    *cnt += s * nm;
    return (*cnt > 2048) ? 0 : s * nm;   // đủ để biết mã trạng thái thì dừng tải
}

// Thử lần lượt các kiểu Referer bằng 1 yêu cầu nhỏ (Range 0-1).
// Trả kiểu đầu tiên cho mã 2xx; không kiểu nào được thì trả 0 (không gửi).
static int probe_host_mode(const char *target) {
    for (int mode = 0; mode <= 2; mode++) {
        if (g_stop) return 0;
        CURL *cu = curl_easy_init();
        if (!cu) return 0;
        struct curl_slist *hdr = NULL;
        char ref[600], tmp[700];
        if (build_referer(mode, target, ref, sizeof(ref))) {
            snprintf(tmp, sizeof(tmp), "Referer: %s", ref);
            hdr = curl_slist_append(hdr, tmp);
        } else if (mode == 2) {
            curl_easy_cleanup(cu);
            continue;                    // kiểu 2 trùng rỗng -> bỏ
        }
        size_t cnt = 0;
        curl_easy_setopt(cu, CURLOPT_URL, target);
        GEO_APPLY(cu, target);
        curl_easy_setopt(cu, CURLOPT_HTTPHEADER, hdr);
        curl_easy_setopt(cu, CURLOPT_USERAGENT, g_ua);
        curl_easy_setopt(cu, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(cu, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(cu, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(cu, CURLOPT_CONNECTTIMEOUT, 8L);
        curl_easy_setopt(cu, CURLOPT_TIMEOUT, 12L);
        curl_easy_setopt(cu, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(cu, CURLOPT_RANGE, "0-1");
        curl_easy_setopt(cu, CURLOPT_WRITEFUNCTION, probe_discard);
        curl_easy_setopt(cu, CURLOPT_WRITEDATA, &cnt);
        CURLcode rc = curl_easy_perform(cu);
        long code = 0;
        curl_easy_getinfo(cu, CURLINFO_RESPONSE_CODE, &code);
        curl_slist_free_all(hdr);
        curl_easy_cleanup(cu);
        if ((rc == CURLE_OK || rc == CURLE_WRITE_ERROR) && code >= 200 && code < 400) {
            plog("[proxy] host %.*s: Referer kieu %d -> HTTP %ld",
                 (int)(strchr(target + 8, '/') ? strchr(target + 8, '/') - target : 40), target, mode, code);
            return mode;
        }
    }
    plog("[proxy] khong kieu Referer nao hop le -> gui khong Referer");
    return 0;
}

// Ghép link tương đối với link gốc (link playlist sau khi theo redirect)
static void resolve_url(const char *base, const char *ref, char *out, size_t n) {
    if (strncmp(ref, "http://", 7) == 0 || strncmp(ref, "https://", 8) == 0) { snprintf(out, n, "%s", ref); return; }
    const char *sch = strstr(base, "://");
    if (!sch) { snprintf(out, n, "%s", ref); return; }
    if (ref[0] == '/' && ref[1] == '/') {                     // //host/path
        snprintf(out, n, "%.*s:%s", (int)(sch - base), base, ref);
        return;
    }
    const char *host_end = strchr(sch + 3, '/');
    if (!host_end) host_end = base + strlen(base);
    if (ref[0] == '/') {                                      // /path
        snprintf(out, n, "%.*s%s", (int)(host_end - base), base, ref);
        return;
    }
    // đường dẫn tương đối: lấy thư mục của base (bỏ ?query)
    const char *q = strchr(base, '?');
    size_t blen = q ? (size_t)(q - base) : strlen(base);
    size_t dir = blen;
    while (dir > (size_t)(host_end - base) && base[dir - 1] != '/') dir--;
    if (dir <= (size_t)(host_end - base)) snprintf(out, n, "%.*s/%s", (int)(host_end - base), base, ref);
    else snprintf(out, n, "%.*s%s", (int)dir, base, ref);
}

// ---------------------------------------------------------------------
// Gửi dữ liệu về mpv
// ---------------------------------------------------------------------
static int send_all(int fd, const char *buf, size_t len) {
    while (len > 0) {
        ssize_t w = send(fd, buf, len, 0);
        if (w <= 0) return -1;
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

typedef struct {
    int fd;
    int gen;
    char target[2048];
    long status;
    char ctype[128];
    long long clen;          // -1 nếu không biết
    char crange[128];
    int accept_ranges;
    int headers_sent;
    int playlist;            // 1 = gom cả playlist để viết lại link
    int strip;               // 0 = chưa xét, 1 = đoạn video bọc ảnh: đang tìm byte 0x47 đầu tiên, 2 = đã cắt xong
    char *buf;
    size_t buf_len, buf_cap;
    int client_gone;
    long long sent;
} Conn;

static int looks_playlist(const Conn *c, const char *data, size_t len) {
    if (strcasestr(c->ctype, "mpegurl")) return 1;
    if (len >= 7 && memcmp(data, "#EXTM3U", 7) == 0) return 1;
    // bỏ ?query khi xét đuôi
    const char *q = strchr(c->target, '?');
    size_t n = q ? (size_t)(q - c->target) : strlen(c->target);
    return n >= 5 && strncasecmp(c->target + n - 5, ".m3u8", 5) == 0;
}

static void send_headers(Conn *c, long long len_override) {
    char h[768];
    long st = c->status ? c->status : 200;
    long long len = len_override >= 0 ? len_override : c->clen;
    int n = snprintf(h, sizeof(h), "HTTP/1.1 %ld %s\r\nConnection: close\r\n", st, st < 300 ? "OK" : "Error");
    if (c->ctype[0]) n += snprintf(h + n, sizeof(h) - n, "Content-Type: %s\r\n", c->ctype);
    if (len >= 0) n += snprintf(h + n, sizeof(h) - n, "Content-Length: %lld\r\n", len);
    if (c->crange[0] && len_override < 0) n += snprintf(h + n, sizeof(h) - n, "Content-Range: %s\r\n", c->crange);
    if ((c->accept_ranges || st == 206) && len_override < 0) n += snprintf(h + n, sizeof(h) - n, "Accept-Ranges: bytes\r\n");
    n += snprintf(h + n, sizeof(h) - n, "\r\n");
    if (send_all(c->fd, h, (size_t)n) != 0) c->client_gone = 1;
    c->headers_sent = 1;
}

// Gọi định kỳ trong lúc curl tải: trả khác 0 để huỷ ngay khi tắt trình phát
static int on_progress(void *p, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
    (void)dt; (void)dn; (void)ut; (void)un;
    Conn *c = (Conn *)p;
    return (g_stop || c->client_gone || c->gen != g_gen) ? 1 : 0;
}

static size_t on_header(char *data, size_t size, size_t nmemb, void *userp) {
    Conn *c = (Conn *)userp;
    size_t len = size * nmemb;
    char line[512];
    size_t l = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
    memcpy(line, data, l);
    line[l] = '\0';
    while (l && (line[l - 1] == '\r' || line[l - 1] == '\n')) line[--l] = '\0';

    if (strncmp(line, "HTTP/", 5) == 0) {                     // dòng trạng thái mới (kể cả sau redirect)
        const char *sp = strchr(line, ' ');
        c->status = sp ? atol(sp + 1) : 0;
        plog("[proxy] may chu goc tra loi: HTTP %ld", c->status);
        c->ctype[0] = c->crange[0] = '\0';
        c->clen = -1;
        c->accept_ranges = 0;
    } else if (strncasecmp(line, "Content-Type:", 13) == 0) {
        const char *v = line + 13; while (*v == ' ') v++;
        snprintf(c->ctype, sizeof(c->ctype), "%s", v);
    } else if (strncasecmp(line, "Content-Length:", 15) == 0) {
        c->clen = atoll(line + 15);
    } else if (strncasecmp(line, "Content-Range:", 14) == 0) {
        const char *v = line + 14; while (*v == ' ') v++;
        snprintf(c->crange, sizeof(c->crange), "%s", v);
    } else if (strncasecmp(line, "Accept-Ranges:", 14) == 0) {
        c->accept_ranges = strcasestr(line, "bytes") != NULL;
    }
    return len;
}

static int bytes_are_image(const unsigned char *b, size_t n);

// Vị trí bắt đầu MPEG-TS thật (byte 0x47 lặp lại mỗi 188 byte), -1 nếu chưa thấy
static long find_ts_sync(const unsigned char *b, size_t n) {
    for (size_t i = 0; i + 376 < n; i++)
        if (b[i] == 0x47 && b[i + 188] == 0x47 && b[i + 376] == 0x47) return (long)i;
    return -1;
}

static int buf_append(Conn *c, const char *data, size_t len) {
    if (c->buf_len + len + 1 > c->buf_cap) {
        size_t cap = (c->buf_cap ? c->buf_cap * 2 : 65536);
        while (cap < c->buf_len + len + 1) cap *= 2;
        if (cap > 16 * 1024 * 1024) return -1;
        char *nb = realloc(c->buf, cap);
        if (!nb) return -1;
        c->buf = nb;
        c->buf_cap = cap;
    }
    memcpy(c->buf + c->buf_len, data, len);
    c->buf_len += len;
    c->buf[c->buf_len] = '\0';
    return 0;
}

static size_t on_body(char *data, size_t size, size_t nmemb, void *userp) {
    Conn *c = (Conn *)userp;
    size_t len = size * nmemb;
    if (g_stop || c->client_gone || c->gen != g_gen) return 0;   // dừng tải
    if (!c->headers_sent && !c->playlist && c->strip == 0) {
        if (looks_playlist(c, data, len)) c->playlist = 1;
        else if (bytes_are_image((const unsigned char *)data, len)) {
            // Vài CDN (Vsmov "tiktok", ...) nối video MPEG-TS sau 1 ảnh PNG nhỏ để
            // chống tải lậu. ffmpeg tưởng là ảnh -> lỗi. Cắt bỏ phần ảnh ở đầu.
            c->strip = 1;
        }
        else send_headers(c, -1);
    }
    if (c->playlist) {
        if (buf_append(c, data, len) != 0) return 0;          // playlist quá lớn
        return len;
    }
    if (c->strip == 1) {
        if (buf_append(c, data, len) != 0) return 0;
        long off = find_ts_sync((const unsigned char *)c->buf, c->buf_len);
        if (off < 0) {
            if (c->buf_len > 4 * 1024 * 1024) return 0;      // không có video trong 4MB đầu
            return len;
        }
        plog("[proxy] doan video boc anh: cat %ld byte dau", off);
        c->clen = -1;                // độ dài đã đổi
        c->crange[0] = '\0';
        c->accept_ranges = 0;
        if (c->status == 206) c->status = 200;
        send_headers(c, -1);
        size_t rest = c->buf_len - (size_t)off;
        if (rest && send_all(c->fd, c->buf + off, rest) != 0) { c->client_gone = 1; return 0; }
        c->sent += (long long)rest;
        c->strip = 2;
        c->buf_len = 0;
        return len;
    }
    if (send_all(c->fd, data, len) != 0) { c->client_gone = 1; return 0; }
    c->sent += (long long)len;
    return len;
}

// --- Dò nội dung đoạn để nhận ra "đoạn mồi" là ẢNH --------------------
typedef struct { unsigned char *buf; size_t cap, len; } HeadBuf;
static size_t head_write(char *p, size_t s, size_t nm, void *u) {
    HeadBuf *st = (HeadBuf *)u;
    size_t n = s * nm;
    size_t room = st->cap > st->len ? st->cap - st->len : 0;
    size_t cp = n < room ? n : room;
    if (cp) { memcpy(st->buf + st->len, p, cp); st->len += cp; }
    return (st->len >= st->cap) ? 0 : n;   // lấy đủ byte đầu thì dừng tải
}

// Lấy vài byte đầu của 1 URL (dùng đúng kiểu Referer của host). Trả số byte lấy được.
static size_t fetch_head_bytes(const char *url, unsigned char *out, size_t want) {
    char host[128];
    host_of(url, host, sizeof(host));
    int rmode = host_mode_get(host);
    if (rmode < 0) { rmode = probe_host_mode(url); host_mode_set(host, rmode); }
    CURL *cu = curl_easy_init();
    if (!cu) return 0;
    struct curl_slist *hdr = NULL;
    char ref[600], tmp[700];
    if (build_referer(rmode, url, ref, sizeof(ref))) {
        snprintf(tmp, sizeof(tmp), "Referer: %s", ref);
        hdr = curl_slist_append(hdr, tmp);
    }
    HeadBuf st = { out, want, 0 };
    curl_easy_setopt(cu, CURLOPT_URL, url);
    GEO_APPLY(cu, url);
    curl_easy_setopt(cu, CURLOPT_HTTPHEADER, hdr);
    curl_easy_setopt(cu, CURLOPT_USERAGENT, g_ua);
    curl_easy_setopt(cu, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(cu, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(cu, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(cu, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(cu, CURLOPT_RANGE, "0-63");
    curl_easy_setopt(cu, CURLOPT_WRITEFUNCTION, head_write);
    curl_easy_setopt(cu, CURLOPT_WRITEDATA, &st);
    curl_easy_perform(cu);
    curl_slist_free_all(hdr);
    curl_easy_cleanup(cu);
    return st.len;
}

// Nhận diện ẢNH qua byte đầu. Video thật (MPEG-TS) bắt đầu 0x47; fMP4 có 'ftyp'.
static int bytes_are_image(const unsigned char *b, size_t n) {
    if (n >= 4 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') return 1;      // PNG
    if (n >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return 1;                   // JPEG
    if (n >= 4 && memcmp(b, "GIF8", 4) == 0) return 1;                                      // GIF
    if (n >= 12 && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WEBP", 4) == 0) return 1;    // WEBP
    if (n >= 2 && b[0] == 'B' && b[1] == 'M') return 1;                                     // BMP
    return 0;
}

// Đếm số đoạn mồi (ảnh) ở đầu playlist media bằng cách dò nội dung thật từng đoạn.
static int count_decoy_images(const char *text, const char *base) {
    int decoy = 0, seen = 0;
    const char *p = text;
    while (*p && seen < PROBE_MAX) {
        const char *e = strchr(p, '\n');
        size_t ll = e ? (size_t)(e - p) : strlen(p);
        char line[2048];
        size_t cl = ll < sizeof(line) - 1 ? ll : sizeof(line) - 1;
        memcpy(line, p, cl); line[cl] = '\0';
        while (cl && (line[cl - 1] == '\r' || line[cl - 1] == ' ')) line[--cl] = '\0';
        if (line[0] && line[0] != '#') {
            seen++;
            if (g_stop) break;
            char url[2048];
            resolve_url(base, line, url, sizeof(url));
            unsigned char hb[64];
            size_t hn = fetch_head_bytes(url, hb, sizeof(hb));
            if (hn >= 2 && bytes_are_image(hb, hn)) decoy++;
            else break;                      // gặp đoạn video thật đầu tiên -> dừng
        }
        if (!e) break;
        p = e + 1;
    }
    return decoy;
}

// Viết lại playlist: mọi link (dòng không bắt đầu bằng # và URI="..." trong thẻ #) -> link qua proxy
static char *rewrite_playlist(const char *text, const char *base, size_t *out_len) {
    // Số đoạn mồi ở đầu: ưu tiên dò theo NỘI DUNG (ảnh vs video). Playlist master
    // (nhiều luồng) và playlist mã hoá AES thì không dò được -> để vòng chính xử lý theo tên.
    int is_master = strstr(text, "EXT-X-STREAM-INF") != NULL;
    int has_key   = strstr(text, "EXT-X-KEY") != NULL;
    // Không bỏ đoạn nào nữa: đoạn bọc ảnh được cắt phần ảnh lúc tải (on_body),
    // đoạn chỉ có ảnh thì trả về rỗng. (Bản cũ dò rồi bỏ đoạn -> Vsmov mất hết video.)
    (void)is_master; (void)has_key;
    int probed = 0;
    int decoy_count = probed ? count_decoy_images(text, base) : 0;
    if (probed) plog("[plist] do noi dung: bo %d doan anh dau", decoy_count);
    // Playlist master có nhiều luồng video (1080/720/480) + nhiều track âm thanh: ffmpeg mở TẤT CẢ
    // cùng lúc -> hết bộ đệm socket của Switch ("No buffer space available") -> track âm thanh
    // không mở được -> phim không có tiếng. Chỉ giữ 1 luồng video (cao nhất <= 720p, nếu không có
    // thì thấp nhất) + bỏ phụ đề rời (ffmpeg không hỗ trợ). Track âm thanh giữ nguyên.
    int prune = 0, chosen = -1, var_i = -1, skip_uri = 0;
    if (is_master) {
        int nv = 0, best = -1, best_h = -1, low = -1, low_h = 1 << 30, all_res = 1;
        for (const char *q = text; (q = strstr(q, "#EXT-X-STREAM-INF")) != NULL; q++, nv++) {
            const char *eol = strchr(q, '\n');
            const char *rs = strstr(q, "RESOLUTION=");
            int w = 0, h = 0;
            if (rs && (!eol || rs < eol) && sscanf(rs + 11, "%dx%d", &w, &h) == 2) {
                if (h <= 720 && h > best_h) { best_h = h; best = nv; }
                if (h < low_h) { low_h = h; low = nv; }
            } else all_res = 0;
        }
        if (nv >= 2 && all_res) { prune = 1; chosen = best >= 0 ? best : low; }
    }
    size_t cap = strlen(text) * 3 + 4096, n = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    char abs_url[2048], pxy[4096];
    const char *p = text;
    size_t extinf_off = (size_t)-1;   // vị trí dòng #EXTINF ngay trước 1 đoạn (để bỏ cả cặp)
    int dropped = 0;
    int seg_idx = 0;                  // thứ tự đoạn (đếm cả đoạn bị bỏ)
    char names[400]; size_t names_n = 0; names[0] = '\0';   // tên vài đoạn đầu để ghi log
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t ll = e ? (size_t)(e - p) : strlen(p);
        char line[4096];
        size_t cl = ll < sizeof(line) - 1 ? ll : sizeof(line) - 1;
        memcpy(line, p, cl);
        line[cl] = '\0';
        while (cl && (line[cl - 1] == '\r' || line[cl - 1] == ' ')) line[--cl] = '\0';

        if (is_master) {
            int skip = 0;
            if (prune && strncmp(line, "#EXT-X-STREAM-INF", 17) == 0) {
                var_i++;
                if (var_i != chosen) { skip = 1; skip_uri = 1; }
            } else if (skip_uri && line[0] && line[0] != '#') {
                skip = 1; skip_uri = 0;
            } else if (strncmp(line, "#EXT-X-MEDIA:", 13) == 0 && strstr(line, "TYPE=SUBTITLES")) {
                skip = 1;
            }
            if (skip) {
                if (!e) break;
                p = e + 1;
                continue;
            }
        }

        char outline[8192];
        if (line[0] == '\0') {
            outline[0] = '\0';
        } else if (line[0] != '#') {
            // ghi tên vài đoạn đầu để dò cấu trúc (xem Log)
            if (seg_idx < 6 && names_n + 40 < sizeof(names)) {
                const char *fn = strrchr(line, '/');
                names_n += (size_t)snprintf(names + names_n, sizeof(names) - names_n, "%s%.36s",
                                            names_n ? " | " : "", fn ? fn + 1 : line);
            }
            // Bỏ đoạn "mồi": vài CDN (Vsmov) chèn ẢNH ở các đoạn đầu khiến ffmpeg tưởng cả
            // phim là ảnh png. Đoạn video thật cùng tên/đuôi nên KHÔNG đoán theo tên: dùng
            // số đoạn mồi đã dò theo nội dung (decoy_count). Playlist mã hoá thì tạm theo tên.
            int drop_this;
            if (probed) {
                drop_this = (seg_idx < decoy_count);
            } else {
                drop_this = 0;
            }
            if (drop_this) {
                if (extinf_off != (size_t)-1) n = extinf_off;   // bỏ luôn dòng #EXTINF đi kèm
                extinf_off = (size_t)-1;
                dropped++;
                seg_idx++;
                if (!e) break;
                p = e + 1;
                continue;
            }
            seg_idx++;
            resolve_url(base, line, abs_url, sizeof(abs_url));
            proxy_url(abs_url, pxy, sizeof(pxy));
            snprintf(outline, sizeof(outline), "%s", pxy);
        } else {
            // thay các URI="..." trong thẻ (khoá AES, playlist phụ đề/âm thanh, map...)
            size_t o = 0;
            const char *s = line;
            const char *u;
            while ((u = strstr(s, "URI=\"")) != NULL && o + 16 < sizeof(outline)) {
                size_t pre = (size_t)(u - s) + 5;
                if (o + pre >= sizeof(outline)) break;
                memcpy(outline + o, s, pre); o += pre;
                const char *q = strchr(u + 5, '"');
                if (!q) { s = u + 5; break; }
                char ref[2048];
                size_t rl = (size_t)(q - (u + 5));
                if (rl >= sizeof(ref)) rl = sizeof(ref) - 1;
                memcpy(ref, u + 5, rl); ref[rl] = '\0';
                resolve_url(base, ref, abs_url, sizeof(abs_url));
                proxy_url(abs_url, pxy, sizeof(pxy));
                o += (size_t)snprintf(outline + o, sizeof(outline) - o, "%s", pxy);
                s = q;                                   // giữ dấu " đóng
            }
            snprintf(outline + o, sizeof(outline) - o, "%s", s);
        }

        // Nhớ vị trí dòng #EXTINF để có thể bỏ cùng đoạn mồi ngay sau nó
        if (strncmp(line, "#EXTINF", 7) == 0) extinf_off = n;
        else extinf_off = (size_t)-1;

        size_t ol = strlen(outline);
        if (n + ol + 2 > cap) {
            cap = (n + ol + 2) * 2;
            char *nb = realloc(out, cap);
            if (!nb) { free(out); return NULL; }
            out = nb;
        }
        memcpy(out + n, outline, ol); n += ol;
        out[n++] = '\n';
        if (!e) break;
        p = e + 1;
    }
    out[n] = '\0';
    *out_len = n;
    plog("[plist] %d doan, bo %d doan moi. Ten dau: %s", seg_idx, dropped, names);
    return out;
}

static void handle_client(int fd) {
    char req[8192];
    size_t got = 0;
    while (got < sizeof(req) - 1) {
        ssize_t r = recv(fd, req + got, sizeof(req) - 1 - got, 0);
        if (r <= 0) break;
        got += (size_t)r;
        req[got] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[got] = '\0';
    if (strncmp(req, "GET /u/", 7) != 0 && strncmp(req, "HEAD /u/", 8) != 0) {
        const char *bad = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(fd, bad, strlen(bad));
        return;
    }
    plog("[proxy] doc yeu cau: %d byte: %.60s", (int)got, req);
    int head = req[0] == 'H';
    const char *path = strstr(req, "/u/") + 3;
    const char *sp = strchr(path, ' ');
    if (!sp) return;

    Conn *c = calloc(1, sizeof(Conn));
    if (!c) return;
    c->fd = fd;
    c->gen = g_gen;
    c->clen = -1;
    pct_decode(path, (size_t)(sp - path), c->target, sizeof(c->target));

    // Chuyển tiếp Range (mpv tua video mp4 bằng Range)
    char range[128] = "";
    const char *rg = strcasestr(req, "\nRange:");
    if (rg) {
        rg += 7;
        while (*rg == ' ') rg++;
        size_t i = 0;
        while (rg[i] && rg[i] != '\r' && rg[i] != '\n' && i + 1 < sizeof(range)) { range[i] = rg[i]; i++; }
        range[i] = '\0';
    }

    CURL *cu = curl_easy_init();
    if (!cu) { free(c); return; }
    struct curl_slist *hdr = NULL;
    char tmp[700];
    // Chọn kiểu Referer đúng cho host này (nhiều CDN phim trả 404/403 nếu Referer sai).
    // Ưu tiên KHÔNG gửi Referer; chỉ gửi nếu host đòi hỏi.
    char host[128];
    host_of(c->target, host, sizeof(host));
    int rmode = host_mode_get(host);
    if (rmode < 0) { rmode = probe_host_mode(c->target); host_mode_set(host, rmode); }
    char refhdr[600];
    if (build_referer(rmode, c->target, refhdr, sizeof(refhdr))) {
        snprintf(tmp, sizeof(tmp), "Referer: %s", refhdr);
        hdr = curl_slist_append(hdr, tmp);
    }
    // Dailymotion CDN trả 403 nếu thiếu Origin (Referer thôi chưa đủ)
    if (strstr(c->target, "dailymotion") || strstr(c->target, "dmcdn.net")) {
        hdr = curl_slist_append(hdr, "Origin: https://www.dailymotion.com");
    }
    if (range[0]) { snprintf(tmp, sizeof(tmp), "Range: %s", range); hdr = curl_slist_append(hdr, tmp); }
    curl_easy_setopt(cu, CURLOPT_URL, c->target);
    GEO_APPLY(cu, c->target);
    curl_easy_setopt(cu, CURLOPT_HTTPHEADER, hdr);
    curl_easy_setopt(cu, CURLOPT_USERAGENT, g_ua);
    curl_easy_setopt(cu, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(cu, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(cu, CURLOPT_LOW_SPEED_LIMIT, 1L);       // không nhận được gì 30 giây -> bỏ
    curl_easy_setopt(cu, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(cu, CURLOPT_NOSIGNAL, 1L);
    char ebuf[CURL_ERROR_SIZE]; ebuf[0] = '\0';
    curl_easy_setopt(cu, CURLOPT_ERRORBUFFER, ebuf);
    curl_easy_setopt(cu, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(cu, CURLOPT_HEADERDATA, c);
    curl_easy_setopt(cu, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(cu, CURLOPT_WRITEDATA, c);
    curl_easy_setopt(cu, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(cu, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(cu, CURLOPT_XFERINFODATA, c);
    if (head) curl_easy_setopt(cu, CURLOPT_NOBODY, 1L);

    plog("[proxy] bat dau tai: %.120s", c->target);
    u64 t0 = armGetSystemTick();
    CURLcode rc = curl_easy_perform(cu);
#if LIBCURL_VERSION_NUM >= 0x073E00
    if (rc == CURLE_COULDNT_RESOLVE_HOST && !c->headers_sent && !c->client_gone) {
        // DNS cua mang khong phan giai duoc (thuong do chan ten mien) -> thu lai voi DNS-over-HTTPS
        plog("[proxy] khong phan giai duoc ten mien -> thu lai bang DoH");
        curl_easy_setopt(cu, CURLOPT_DOH_URL, "https://1.1.1.1/dns-query");
        ebuf[0] = '\0';
        rc = curl_easy_perform(cu);
    }
#endif
    unsigned ms = (unsigned)(armTicksToNs(armGetSystemTick() - t0) / 1000000ULL);
    // rút gọn link trong log: bỏ phần giữa nếu quá dài
    char shown[160];
    size_t tl = strlen(c->target);
    if (tl > 150) snprintf(shown, sizeof(shown), "%.70s...%s", c->target, c->target + tl - 70);
    else snprintf(shown, sizeof(shown), "%s", c->target);

    if (c->playlist && !c->client_gone && c->buf) {
        char *eff = NULL;
        curl_easy_getinfo(cu, CURLINFO_EFFECTIVE_URL, &eff);
        // Ghi phần đầu nội dung playlist vào log để dò cấu trúc (master hay media, segment gì)
        {
            int master = strstr(c->buf, "EXT-X-STREAM-INF") != NULL;
            int nseg = 0;
            for (const char *q = c->buf; (q = strstr(q, "#EXTINF")) != NULL; q++) nseg++;
            plog("[plist] %s | %d segment | %d byte", master ? "MASTER (nhieu luong)" : "MEDIA (list segment)", nseg, (int)c->buf_len);
            char snip[360];
            size_t j = 0;
            for (size_t i = 0; i < c->buf_len && j + 4 < sizeof(snip); i++) {
                char ch = c->buf[i];
                if (ch == '\n') { if (j + 4 < sizeof(snip)) { snip[j++] = ' '; snip[j++] = '|'; snip[j++] = ' '; } }
                else if (ch != '\r') snip[j++] = ch;
            }
            snip[j] = '\0';
            plog("[plist] dau: %.330s", snip);
        }
        size_t nl = 0;
        char *pl = rewrite_playlist(c->buf, eff ? eff : c->target, &nl);
        if (pl) {
            snprintf(c->ctype, sizeof(c->ctype), "application/vnd.apple.mpegurl");
            send_headers(c, (long long)nl);
            if (!c->client_gone) send_all(fd, pl, nl);
            free(pl);
        }
    } else if (!c->headers_sent) {
        if (rc != CURLE_OK && !c->status) c->status = 502;    // lỗi mạng / SSL
        send_headers(c, 0);
    }

    if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR && rc != CURLE_ABORTED_BY_CALLBACK)
        plog("[proxy] error: %s -> curl %d (%s) %s sau %u ms", shown, (int)rc, curl_easy_strerror(rc), ebuf, ms);
    else
        plog("[proxy] %s -> HTTP %ld, %lld byte%s%s, %u ms", shown, c->status, c->playlist ? (long long)c->buf_len : c->sent,
             c->playlist ? " (playlist)" : "", c->client_gone || rc != CURLE_OK ? " (huy)" : "", ms);
    if (c->status >= 400) plog("[proxy] error: may chu tra ve HTTP %ld", c->status);

    curl_slist_free_all(hdr);
    curl_easy_cleanup(cu);
    free(c->buf);
    free(c);
}

// Không chặn vô hạn ở accept(): poll 200ms rồi kiểm tra cờ dừng (đóng socket ở luồng
// khác chưa chắc đánh thức accept() trên Switch -> có thể treo lúc thoát trình phát)
static void worker(void *arg) {
    int idx = (int)(intptr_t)arg;
    while (!g_stop) {
        struct pollfd pf = { .fd = g_srv, .events = POLLIN };
        if (poll(&pf, 1, 200) <= 0) continue;
        int cli = accept(g_srv, NULL, NULL);                 // socket nghe là non-blocking
        if (cli < 0) continue;                               // luồng khác đã nhận kết nối này
        int fl = fcntl(cli, F_GETFL, 0);
        if (fl >= 0) fcntl(cli, F_SETFL, fl & ~O_NONBLOCK);  // kết nối với mpv: chặn bình thường
        struct timeval tv = { 10, 0 };
        setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(cli, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        plog("[proxy] #%d nhan ket noi (t=%u ms)", idx, (unsigned)(armTicksToNs(armGetSystemTick()) / 1000000ULL));
        g_client_fd[idx] = cli;
        handle_client(cli);
        g_client_fd[idx] = -1;
        shutdown(cli, SHUT_RDWR);
        close(cli);
    }
}

int proxy_start(const char *user_agent, const char *referer) {
    snprintf(g_ua, sizeof(g_ua), "%s", user_agent ? user_agent : "Mozilla/5.0");
    snprintf(g_referer, sizeof(g_referer), "%s", referer ? referer : "");
    if (g_srv >= 0) return 0;          // đã chạy sẵn (giữ suốt khi app mở) -> chỉ đổi Referer/UA
    mutexInit(&g_hrmtx);
    mutexInit(&g_logmtx);
    g_stop = 0;
    for (int i = 0; i < PROXY_WORKERS; i++) g_client_fd[i] = -1;

    g_srv = socket(AF_INET, SOCK_STREAM, 0);
    if (g_srv < 0) return -1;
    int yes = 1;
    setsockopt(g_srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int bound = 0;
    for (int port = PORT_FIRST; port < PORT_FIRST + 20; port++) {
        a.sin_port = htons(port);
        if (bind(g_srv, (struct sockaddr *)&a, sizeof(a)) == 0) { g_port = port; bound = 1; break; }
    }
    if (!bound || listen(g_srv, 16) != 0) { close(g_srv); g_srv = -1; return -2; }
    int fl = fcntl(g_srv, F_GETFL, 0);
    if (fl >= 0) fcntl(g_srv, F_SETFL, fl | O_NONBLOCK);

    plog("[proxy] khoi dong tai 127.0.0.1:%d", g_port);
    for (int i = 0; i < PROXY_WORKERS; i++) {
        g_thr_ok[i] = R_SUCCEEDED(threadCreate(&g_thr[i], worker, (void *)(intptr_t)i, NULL, 0x20000, 0x2C, -2));
        if (g_thr_ok[i]) threadStart(&g_thr[i]);
    }
    return 0;
}

void proxy_abort(void) {
    g_gen++;                                            // curl ở mọi lượt tải đang chạy tự huỷ
    for (int i = 0; i < PROXY_WORKERS; i++) {
        int fd = g_client_fd[i];
        if (fd >= 0) shutdown(fd, SHUT_RDWR);           // mpv đang đọc sẽ nhận lỗi ngay
    }
}

void proxy_stop(void) {
    if (g_srv < 0) return;
    g_stop = 1;
    shutdown(g_srv, SHUT_RDWR);
    close(g_srv);
    g_srv = -1;
    for (int i = 0; i < PROXY_WORKERS; i++) {
        if (!g_thr_ok[i]) continue;
        threadWaitForExit(&g_thr[i]);
        threadClose(&g_thr[i]);
        g_thr_ok[i] = 0;
    }
}
