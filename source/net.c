#include "net.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <stdio.h>
#include <stdarg.h>

#define NET_LOG "sdmc:/switch/SwitchStream/net.log"

// SwitchStream dùng libcurl (switch-curl) để gọi API và tải ảnh qua HTTPS.
// Trước khi gọi bất kỳ hàm net_* nào, Switch phải đã có kết nối WiFi
// (nifmInitialize được libnx tự lo khi ứng dụng khởi động với mạng sẵn có).

static size_t write_cb(void *contents, size_t size, size_t nmemb, void *userp) {
    size_t realsize = size * nmemb;
    NetBuffer *buf = (NetBuffer *)userp;

    char *ptr = realloc(buf->data, buf->size + realsize + 1);
    if (!ptr) return 0; // báo lỗi cho curl (out of memory)

    buf->data = ptr;
    memcpy(&(buf->data[buf->size]), contents, realsize);
    buf->size += realsize;
    buf->data[buf->size] = '\0';
    return realsize;
}

int net_init(void) {
    // Mặc định libnx chỉ có 3 "phiên" mạng cho cả app: mỗi lệnh mạng đang chờ (recv,
    // poll, accept...) chiếm 1 phiên -> luồng ảnh, API, proxy, mpv phải xếp hàng chờ nhau
    // (chậm, có lúc kẹt). Tăng số phiên + bộ đệm nhận lớn hơn cho tải video.
    // Bản trước thử num_bsd_sessions=24 + sb_efficiency=8 nhưng làm app phát video LỖI
    // NGAY LẬP TỨC (proxy cục bộ không trả lời) -> nghi config quá lớn khiến
    // socketInitialize() thất bại và tự rớt về socketInitializeDefault() (mặc định chỉ
    // 3 phiên, TỆ HƠN cả trước khi sửa). Lùi về 16 phiên (giá trị đã có app Switch khác
    // dùng ổn định cho streaming mạng) và bỏ sb_efficiency (giữ mặc định) cho an toàn;
    // có ghi log rõ socketInitialize có thành công hay bị rớt về mặc định hay không để
    // lần sau xác nhận được chắc chắn nguyên nhân.
    SocketInitConfig cfg = *socketGetDefaultInitConfig();
    cfg.num_bsd_sessions    = 16;
    cfg.tcp_rx_buf_size     = 0x10000;   // = mặc định: log mpv báo "No buffer space available" (ENOBUFS) khi phát HLS nhiều track -> mỗi socket giữ ít bộ đệm hơn để chứa được nhiều socket cùng lúc (tổng bộ nhớ giữ nguyên)
    cfg.tcp_rx_buf_max_size = 0x100000;
    cfg.tcp_tx_buf_max_size = 0x40000;
    Result sock_rc = socketInitialize(&cfg);
    int sock_fallback = 0;
    if (R_FAILED(sock_rc)) { socketInitializeDefault(); sock_fallback = 1; }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    FILE *f = fopen(NET_LOG, "w");   // mỗi lần mở app ghi log mới
    if (f) {
        if (sock_fallback)
            fprintf(f, "[net] CANH BAO: socketInitialize(cfg tuy chinh) THAT BAI (rc=0x%x) -> da rot ve socketInitializeDefault (mac dinh, chi 3 phien mang)\n", sock_rc);
        else
            fprintf(f, "[net] socketInitialize OK: num_bsd_sessions=%d\n", cfg.num_bsd_sessions);
        fclose(f);
    }
    return 0;
}

void net_exit(void) {
    curl_global_cleanup();
    socketExit();
}

// Mỗi luồng giữ 1 handle curl và dùng lại: kết nối tới cùng máy chủ được giữ mở,
// không phải bắt tay SSL lại cho từng ảnh / từng lượt gọi API (rất chậm trên Switch).
static __thread CURL *t_curl;
static __thread char t_proxy[96];      // proxy Singapore cho lần gọi hiện tại ("" = đi thẳng)

// UA giống trình duyệt (như CloudStream dùng). Một số máy chủ sau Cloudflare (vd phimapi.com)
// chặn UA lạ kiểu "homebrew"; nếu bị 403/503 thì thử lại bằng UA thứ hai.
const char *NET_UA_BROWSER =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
static const char *NET_UA_ALT = "okhttp/4.12.0";
static Mutex g_netlog_mtx;

void net_log(const char *fmt, ...) {
    mutexLock(&g_netlog_mtx);
    FILE *f = fopen(NET_LOG, "a");
    if (f) {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fclose(f);
    }
    mutexUnlock(&g_netlog_mtx);
}

static int do_get_once(const char *url, NetBuffer *out, long timeout_s, const char *ua,
                       const char *referer, long *http_out, char *errbuf, size_t errn);

// ---------------------------------------------------------------------
// Proxy Singapore cho KKPhim (máy chủ chỉ cho IP VN/SG). Danh sách lấy từ
// ProxyScrape/free-proxy-list; người dùng tự chọn 1 proxy trong Cài đặt, lưu vào file.
// ---------------------------------------------------------------------
#define GEO_LIST_URL "https://cdn.jsdelivr.net/gh/proxyscrape/free-proxy-list@main/proxies/countries/sg/data.txt"
#define GEO_FILE     "sdmc:/switch/SwitchStream/geoproxy.txt"
#define GEO_TEST_URL "https://phimapi.com/danh-sach/phim-moi-cap-nhat?page=1"

static Mutex g_geo_mtx;
static char  g_geo_proxy[96];
static int   g_geo_loaded;
static volatile int g_geo_all;   // nguồn đang chọn là KKPhim -> MỌI yêu cầu (cả CDN video như kvp1202.com) đi qua proxy

static int geo_host_wanted(const char *url) {
    return url && (strstr(url, "phimapi.com") || strstr(url, "phimimg.com") || strstr(url, "kkphim") || strstr(url, "kvp1202"));
}

// "ip:port" / "http://ip:port" / "socks5://ip:port" -> dạng curl hiểu được
static void geo_normalize(const char *line, char *out, size_t n) {
    char t[96]; size_t k = 0;
    while (*line == ' ' || *line == '\t') line++;
    while (line[k] && line[k] != '\r' && line[k] != '\n' && line[k] != ' ' && k + 1 < sizeof(t)) { t[k] = line[k]; k++; }
    t[k] = '\0';
    if (!k) { out[0] = '\0'; return; }
    if (strncmp(t, "socks5://", 9) == 0) snprintf(out, n, "socks5h://%s", t + 9);   // DNS qua proxy
    else if (strstr(t, "://")) snprintf(out, n, "%s", t);
    else snprintf(out, n, "http://%s", t);
}

static void geo_load_locked(void) {
    if (g_geo_loaded) return;
    g_geo_loaded = 1;
    FILE *f = fopen(GEO_FILE, "r");
    if (!f) return;
    char line[128] = "";
    if (fgets(line, sizeof(line), f)) geo_normalize(line, g_geo_proxy, sizeof(g_geo_proxy));
    fclose(f);
}

typedef struct { char d[64]; size_t n; } GeoHead;
static size_t geo_head_cb(char *p, size_t s, size_t nm, void *u) {
    GeoHead *h = (GeoHead *)u;
    size_t t = s * nm;
    size_t room = sizeof(h->d) - 1 - h->n;
    size_t c = t < room ? t : room;
    memcpy(h->d + h->n, p, c);
    h->n += c;
    h->d[h->n] = '\0';
    return h->n >= 32 ? 0 : t;        // đủ để nhận biết JSON thì dừng tải
}

int net_geo_test(const char *proxy) {
    CURL *cu = curl_easy_init();
    if (!cu) return 0;
    GeoHead h; memset(&h, 0, sizeof(h));
    curl_easy_setopt(cu, CURLOPT_URL, GEO_TEST_URL);
    curl_easy_setopt(cu, CURLOPT_PROXY, proxy);
    curl_easy_setopt(cu, CURLOPT_USERAGENT, NET_UA_BROWSER);
    curl_easy_setopt(cu, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(cu, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(cu, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(cu, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(cu, CURLOPT_WRITEFUNCTION, geo_head_cb);
    curl_easy_setopt(cu, CURLOPT_WRITEDATA, &h);
    CURLcode rc = curl_easy_perform(cu);
    long code = 0;
    curl_easy_getinfo(cu, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(cu);
    int ok = (rc == CURLE_OK || rc == CURLE_WRITE_ERROR) && code == 200 && (h.d[0] == '{' || h.d[0] == '[');
    net_log("[geo] thu %s -> %s (curl %d, HTTP %ld)", proxy, ok ? "OK" : "khong dung duoc", (int)rc, code);
    return ok;
}

#define GEO_GOOD_FILE "sdmc:/switch/SwitchStream/geogood.txt"
#define GEO_LIST_VN   "https://cdn.jsdelivr.net/gh/proxyscrape/free-proxy-list@main/proxies/countries/vn/data.txt"
#define GEO_LIST_SG2  "https://raw.githubusercontent.com/iplocate/free-proxy-list/main/countries/SG/proxies.txt"

// Tải 1 danh sách proxy (mỗi dòng ip:port hoặc giao_thuc://ip:port) và nối vào out, bỏ trùng.
static int geo_append_list(const char *list_url, const char *tag, char (*out)[96], char (*cty)[4], int n, int max) {
    NetBuffer lb = { 0 };
    lb.data = malloc(1); lb.size = 0; lb.data[0] = '\0';
    CURL *cu = curl_easy_init();
    if (!cu) { net_buffer_free(&lb); return n; }
    curl_easy_setopt(cu, CURLOPT_URL, list_url);
    curl_easy_setopt(cu, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(cu, CURLOPT_WRITEDATA, (void *)&lb);
    curl_easy_setopt(cu, CURLOPT_USERAGENT, NET_UA_BROWSER);
    curl_easy_setopt(cu, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(cu, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(cu, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(cu, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(cu, CURLOPT_NOSIGNAL, 1L);
    CURLcode rc = curl_easy_perform(cu);
    long code = 0;
    curl_easy_getinfo(cu, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(cu);
    if (rc != CURLE_OK || code != 200) {
        net_log("[geo] khong tai duoc %s (curl %d, HTTP %ld)", list_url, (int)rc, code);
        net_buffer_free(&lb);
        return n;
    }
    int before = n;
    for (const char *p = lb.data; *p && n < max; ) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len > 6) {
            char tmp[96];
            geo_normalize(p, tmp, sizeof(tmp));
            int dup = 0;
            for (int i = 0; i < n; i++) if (strcmp(out[i], tmp) == 0) { dup = 1; break; }
            if (tmp[0] && !dup) { snprintf(out[n], 96, "%s", tmp); snprintf(cty[n], 4, "%s", tag); n++; }
        }
        p = e ? e + 1 : p + len;
    }
    net_buffer_free(&lb);
    net_log("[geo] %s: +%d proxy", list_url, n - before);
    return n;
}

void net_geo_save_list(char (*out)[96], char (*cty)[4], int n) {
    if (n <= 0) { remove(GEO_GOOD_FILE); return; }
    FILE *f = fopen(GEO_GOOD_FILE, "w");
    if (!f) return;
    for (int i = 0; i < n; i++) fprintf(f, "%s %s\n", cty[i], out[i]);
    fclose(f);
}

void net_geo_reset_list(void) { remove(GEO_GOOD_FILE); }

// Proxy Singapore them san (tu spys.one), chi them 1 lan (co file danh dau). App tu loc bo cai chet.
#define GEO_EXTRA_MARK "sdmc:/switch/SwitchStream/.geo_extra_v1"
static const char *const GEO_EXTRA[] = {
    "http://31.57.178.255:8181",
    "http://31.57.178.195:8080",
    "http://82.41.42.243:8080",
    "http://188.166.179.50:3128",
    "http://62.146.235.7:8080",
    "http://82.41.42.140:8181",
    "http://165.22.99.36:8017",
    "http://43.160.246.46:3128",
    "http://138.2.64.185:8118",
    "http://165.22.99.36:8013",
    "http://165.22.99.36:8008",
    "http://62.146.235.9:8080",
    "http://15.235.140.52:3128",
    "http://178.128.223.15:3128",
    "http://51.79.142.230:38414",
    "http://31.57.178.211:8080",
    "http://168.107.86.167:8888",
    "http://165.22.99.36:8002",
    "http://168.138.180.28:8118",
    "http://185.250.38.211:3128",
    "http://47.84.179.9:3128",
    "http://129.150.39.242:8118",
    "http://129.212.233.244:3128",
    "http://15.235.156.238:3128",
    "http://129.150.39.185:3128",
    "http://158.178.245.95:3128",
    "socks5h://150.109.12.48:30000",
    "socks5h://43.156.199.142:1080",
    "socks5h://43.156.152.110:1080",
    "socks5h://167.71.204.247:9050"
};
static int g_geo_extra_added;

int net_geo_extra_added(void) { int v = g_geo_extra_added; g_geo_extra_added = 0; return v; }

static int geo_add_extras(char (*out)[96], char (*cty)[4], int n, int max) {
    FILE *m = fopen(GEO_EXTRA_MARK, "r");
    if (m) { fclose(m); return n; }
    int before = n;
    for (size_t k = 0; k < sizeof(GEO_EXTRA) / sizeof(GEO_EXTRA[0]); k++) {
        int dup = 0;
        for (int i = 0; i < n; i++) if (strcmp(out[i], GEO_EXTRA[k]) == 0) { dup = 1; break; }
        if (!dup && n < max) { snprintf(out[n], 96, "%s", GEO_EXTRA[k]); snprintf(cty[n], 4, "SG"); n++; }
    }
    FILE *w = fopen(GEO_EXTRA_MARK, "w");
    if (w) { fputs("1\n", w); fclose(w); }
    g_geo_extra_added = 1;
    net_log("[geo] them %d proxy san co (spys.one)", n - before);
    return n;
}

// Danh sách đã lọc (chỉ gồm proxy từng chạy được) nếu có; không thì tải mới:
// Singapore (ProxyScrape + iplocate) và Việt Nam (ProxyScrape). cty = "SG" / "VN".
int net_geo_list(char (*out)[96], char (*cty)[4], int max) {
    int n = 0;
    FILE *f = fopen(GEO_GOOD_FILE, "r");
    if (f) {
        char line[160];
        while (n < max && fgets(line, sizeof(line), f)) {
            char c[8], p[96];
            if (sscanf(line, "%7s %95s", c, p) == 2) { snprintf(cty[n], 4, "%s", c); snprintf(out[n], 96, "%s", p); n++; }
        }
        fclose(f);
        if (n > 0) {
            n = geo_add_extras(out, cty, n, max);
            net_geo_save_list(out, cty, n);
            net_log("[geo] dung danh sach da loc: %d proxy", n);
            return n;
        }
    }
    n = geo_append_list(GEO_LIST_URL, "SG", out, cty, n, max);
    n = geo_append_list(GEO_LIST_SG2, "SG", out, cty, n, max);
    n = geo_append_list(GEO_LIST_VN, "VN", out, cty, n, max);
    n = geo_add_extras(out, cty, n, max);
    net_log("[geo] tong cong %d proxy", n);
    return n;
}

// Thử từng proxy, chỉ giữ cái mở được KKPhim (xoá cái chết), lưu file. cb(i,n,proxy,ok,kept):
// gọi trước mỗi lần thử với ok=-1 (trả khác 0 = dừng, giữ nguyên phần chưa thử) và sau đó với kết quả.
int net_geo_filter(char (*out)[96], char (*cty)[4], int n, int (*cb)(int, int, const char *, int, int)) {
    int kept = 0;
    for (int i = 0; i < n; i++) {
        if (cb && cb(i, n, out[i], -1, kept)) {
            for (int j = i; j < n; j++, kept++) {
                if (kept != j) { snprintf(out[kept], 96, "%s", out[j]); snprintf(cty[kept], 4, "%s", cty[j]); }
            }
            break;
        }
        // proxy LAN/nhap tay (cty "LAN") luon giu lai, khong tu xoa du test that bai
        int ok = (strcmp(cty[i], "LAN") == 0) ? 1 : net_geo_test(out[i]);
        if (cb) cb(i, n, out[i], ok, kept);
        if (ok) {
            if (kept != i) { snprintf(out[kept], 96, "%s", out[i]); snprintf(cty[kept], 4, "%s", cty[i]); }
            kept++;
        }
    }
    net_geo_save_list(out, cty, kept);
    net_log("[geo] loc xong: giu %d/%d proxy", kept, n);
    return kept;
}

void net_geo_set(const char *proxy) {
    mutexLock(&g_geo_mtx);
    g_geo_loaded = 1;
    snprintf(g_geo_proxy, sizeof(g_geo_proxy), "%s", proxy ? proxy : "");
    if (g_geo_proxy[0]) {
        FILE *f = fopen(GEO_FILE, "w");
        if (f) { fprintf(f, "%s\n", g_geo_proxy); fclose(f); }
    } else {
        remove(GEO_FILE);
    }
    mutexUnlock(&g_geo_mtx);
    net_log("[geo] da chon proxy: %s", g_geo_proxy[0] ? g_geo_proxy : "(tat)");
}

void net_geo_current(char *out, size_t n) {
    mutexLock(&g_geo_mtx);
    geo_load_locked();
    snprintf(out, n, "%s", g_geo_proxy);
    mutexUnlock(&g_geo_mtx);
}

void net_geo_follow_source(const char *base_url) {
    g_geo_all = (base_url && strstr(base_url, "phimapi.com")) ? 1 : 0;
}

int net_geo_proxy(const char *url, char *out, size_t n) {
    if (!geo_host_wanted(url)) {
        // nguon khac KKPhim (Xem20, Onflix, NguonC, GitHub...) khong bao gio di qua proxy
        if (!url || !g_geo_all || strstr(url, "xem20") || strstr(url, "onflix") || strstr(url, "nguonc") ||
            strstr(url, "github") || strstr(url, "tutien")) return 0;
    }
    mutexLock(&g_geo_mtx);
    geo_load_locked();
    int ok = g_geo_proxy[0] != '\0';
    if (ok) snprintf(out, n, "%s", g_geo_proxy);
    mutexUnlock(&g_geo_mtx);
    return ok;
}

static int do_get_t(const char *url, NetBuffer *out, int is_binary, long timeout_s, char *errbuf, size_t errn) {
    return net_get_ex(url, out, NULL, timeout_s, errbuf, errn) ;
    (void)is_binary;
}

static int net_get_ex_inner(const char *url, NetBuffer *out, const char *referer, long timeout_s, char *errbuf, size_t errn) {
    long code = 0;
    char e1[96] = "";
    int rc = do_get_once(url, out, timeout_s, NET_UA_BROWSER, referer, &code, e1, sizeof(e1));
    if (rc == -2 && code == 0) {
        // Lỗi SSL/kết nối: thường do kết nối cũ trong cache đã hỏng hoặc bộ nhớ socket
        // của Switch bị giữ quá nhiều -> bỏ handle cũ (đóng hết kết nối) rồi thử lại 1 lần
        if (t_curl) { curl_easy_cleanup(t_curl); t_curl = NULL; }
        net_buffer_free(out);
        rc = do_get_once(url, out, timeout_s, NET_UA_BROWSER, referer, &code, e1, sizeof(e1));
    }
    if (rc != 0 && (code == 403 || code == 503 || code == 429)) {
        net_buffer_free(out);
        rc = do_get_once(url, out, timeout_s, NET_UA_ALT, referer, &code, e1, sizeof(e1));
    }
    if (rc != 0) net_log("[net] LOI %s -> %s", url, e1);
    if (errbuf) snprintf(errbuf, errn, "%s", e1);
    return rc;
}

int net_get_ex(const char *url, NetBuffer *out, const char *referer, long timeout_s, char *errbuf, size_t errn) {
    char px[96];
    int has = net_geo_proxy(url, px, sizeof(px));
    // Ảnh KKPhim (phimimg.com): thử đi thẳng trước (nhanh hơn nhiều so với proxy free), lỗi mới qua proxy
    int direct_first = has && strstr(url, "phimimg.com") != NULL;
    snprintf(t_proxy, sizeof(t_proxy), "%s", (has && !direct_first) ? px : "");
    int rc = net_get_ex_inner(url, out, referer, timeout_s, errbuf, errn);
    if (rc != 0 && direct_first) {
        net_buffer_free(out);
        snprintf(t_proxy, sizeof(t_proxy), "%s", px);
        rc = net_get_ex_inner(url, out, referer, timeout_s, errbuf, errn);
    }
    t_proxy[0] = '\0';
    return rc;
}

static int do_get_once(const char *url, NetBuffer *out, long timeout_s, const char *ua,
                       const char *referer, long *http_out, char *errbuf, size_t errn) {
    *http_out = 0;
    out->data = malloc(1);
    out->size = 0;
    out->data[0] = '\0';

    if (!t_curl) t_curl = curl_easy_init();
    CURL *curl = t_curl;
    if (!curl) return -1;
    curl_easy_reset(curl);                 // xoá tuỳ chọn cũ, VẪN giữ kết nối đang mở
    if (t_proxy[0]) curl_easy_setopt(curl, CURLOPT_PROXY, t_proxy);   // proxy Singapore (KKPhim)

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void *)out);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/json, text/html;q=0.9, */*;q=0.8");
    hdrs = curl_slist_append(hdrs, "Accept-Language: vi-VN,vi;q=0.9,en;q=0.8");
    if (referer && referer[0]) {
        char rh[600];
        snprintf(rh, sizeof(rh), "Referer: %s", referer);
        hdrs = curl_slist_append(hdrs, rh);
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");   // nhận gzip nếu máy chủ hỗ trợ (JSON nhẹ hơn nhiều)
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    // Mỗi luồng chỉ giữ tối đa 1 kết nối rảnh (mặc định 5). Nhiều kết nối HTTPS
    // rảnh chiếm hết bộ nhớ socket của Switch -> mọi kết nối mới lỗi "SSL connect error".
    curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 1L);
    static __thread char ebuf[CURL_ERROR_SIZE];
    ebuf[0] = '\0';
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, ebuf);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    // Chưa đóng gói CA bundle riêng: tắt verify để tránh lỗi "SSL cert" trên
    // một số bản romfs CA chưa chuẩn. Khi ổn định, nên bật lại verify = 1L
    // và nhúng cacert.pem vào romfs (CURLOPT_CAINFO).
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL);
    curl_slist_free_all(hdrs);
    *http_out = http_code;
    // không cleanup: giữ handle (và kết nối) cho lần sau của luồng này

    if (res != CURLE_OK) {
        if (errbuf) snprintf(errbuf, errn, "curl %d (%s) %.60s", (int)res, curl_easy_strerror(res), ebuf);
        return -2;
    }
    if (http_code < 200 || http_code >= 300) {
        if (errbuf) snprintf(errbuf, errn, "HTTP %ld", http_code);
        return -3;
    }
    if (errbuf) snprintf(errbuf, errn, "HTTP %ld", http_code);
    return 0;
}

static int do_get(const char *url, NetBuffer *out, int is_binary) {
    return do_get_t(url, out, is_binary, 20L, NULL, 0);
}

int net_get_timeout(const char *url, NetBuffer *out, long timeout_s, char *errbuf, size_t errn) {
    return do_get_t(url, out, 1, timeout_s, errbuf, errn);
}

int net_get(const char *url, NetBuffer *out) {
    return do_get(url, out, 0);
}

int net_get_binary(const char *url, NetBuffer *out) {
    return do_get(url, out, 1);
}

// Xem20 cần đăng nhập (cookie phiên) nên dùng 1 CURL handle riêng (không đụng t_curl dùng
// chung ở trên) + bật cookie engine qua file trên thẻ nhớ. Ít gọi (chỉ lúc đăng nhập / mở
// trang phim của nguồn này) nên không cần giữ kết nối lâu dài như net_get_ex.
int net_request_cookie(const char *url, const char *post_fields, NetBuffer *out,
                        const char *referer, const char *cookiefile, long timeout_s,
                        char *errbuf, size_t errn, char *out_eff_url, size_t eff_url_n) {
    out->data = malloc(1);
    out->size = 0;
    out->data[0] = '\0';
    if (out_eff_url && eff_url_n) out_eff_url[0] = '\0';

    CURL *curl = curl_easy_init();
    if (!curl) { if (errbuf) snprintf(errbuf, errn, "khong khoi tao duoc curl"); return -1; }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void *)out);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, NET_UA_BROWSER);
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: text/html,application/xhtml+xml,*/*;q=0.8");
    hdrs = curl_slist_append(hdrs, "Accept-Language: vi-VN,vi;q=0.9,en;q=0.8");
    char refhdr[700];
    if (referer && referer[0]) {
        snprintf(refhdr, sizeof(refhdr), "Referer: %s", referer);
        hdrs = curl_slist_append(hdrs, refhdr);
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    if (cookiefile && cookiefile[0]) {
        curl_easy_setopt(curl, CURLOPT_COOKIEFILE, cookiefile);   // đọc cookie đã lưu (nếu có)
        // Chi ghi cookie khi dang nhap (POST / trang /login) -> cac request danh sach chay song song
        // nhan phien "khach" se khong ghi de phien dang nhap.
        // KHONG dung CURLOPT_COOKIEJAR: libcurl ghi file tam roi rename de len file cu, tren the SD (FAT)
        // lenh rename de len file co san bi loi -> cookie dang nhap khong bao gio duoc luu (file giu cookie khach).
        // Thay vao do tu ghi file bang CURLINFO_COOKIELIST sau khi request xong.
    }
    if (post_fields) curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_fields);
    char ebuf[CURL_ERROR_SIZE]; ebuf[0] = '\0';
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, ebuf);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    if (out_eff_url && eff_url_n) {
        char *eff = NULL;
        curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff);
        if (eff) snprintf(out_eff_url, eff_url_n, "%s", eff);
    }
    if (cookiefile && cookiefile[0] && (post_fields || strstr(url, "/login"))) {
        struct curl_slist *cl = NULL;
        curl_easy_getinfo(curl, CURLINFO_COOKIELIST, &cl);
        FILE *cf = fopen(cookiefile, "w");     // "w" cat ngan file cu roi ghi lai -> luon thanh cong
        int cnt = 0;
        if (cf) {
            fputs("# Netscape HTTP Cookie File\n", cf);
            for (struct curl_slist *it = cl; it; it = it->next) { fprintf(cf, "%s\n", it->data); cnt++; }
            fclose(cf);
        }
        net_log("[net] ghi cookie: %d dong -> %s", cnt, cf ? "OK" : "LOI mo file");
        curl_slist_free_all(cl);
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        if (errbuf) snprintf(errbuf, errn, "curl %d (%s) %.60s", (int)res, curl_easy_strerror(res), ebuf);
        net_log("[net] LOI(cookie) %s -> curl %d (%s) %.60s", url, (int)res, curl_easy_strerror(res), ebuf);
        return -2;
    }
    if (code < 200 || code >= 400) {
        if (errbuf) snprintf(errbuf, errn, "HTTP %ld", code);
        net_log("[net] LOI(cookie) %s -> HTTP %ld", url, code);
        return -3;
    }
    if (errbuf) snprintf(errbuf, errn, "HTTP %ld", code);
    return 0;
}

void net_buffer_free(NetBuffer *buf) {
    if (buf && buf->data) {
        free(buf->data);
        buf->data = NULL;
        buf->size = 0;
    }
}
