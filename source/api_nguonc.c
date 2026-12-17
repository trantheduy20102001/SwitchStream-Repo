// Đọc API phim. Hỗ trợ 2 kiểu, TỰ NHẬN BIẾT theo từng nguồn (base_url):
//  - Kiểu NguonC : {base}/films/..., {base}/film/{slug}, tập có "embed"
//  - Kiểu OPhim  : {base}/v1/api/danh-sach/..., {base}/phim/{slug}, tập có "link_m3u8"
//                  (KKPhim phimapi.com, OPhim, Vsmov... ảnh có thể là đường dẫn tương đối)
// Lần đầu gọi 1 nguồn: thử kiểu NguonC trước, lỗi thì thử kiểu OPhim, rồi nhớ lại kết quả.

#include "api_nguonc.h"
#include "scrape.h"
#include "iptv.h"
#include "tutien.h"
#include "onflix.h"
#include "xem20.h"
#include "net.h"
#include <switch.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef enum { KIND_UNKNOWN = 0, KIND_NGUONC, KIND_OPHIM } ApiKind;

// ---------------------------------------------------------------------
// Nhớ kiểu API + CDN ảnh của từng nguồn (gọi từ nhiều luồng -> có khoá)
// ---------------------------------------------------------------------
#define KIND_SLOTS 32
static struct { char base[256]; ApiKind kind; char cdn[256]; } g_kinds[KIND_SLOTS];
static Mutex g_kmtx;   // = 0 sẵn (static) là trạng thái "chưa khoá" của libnx

static ApiKind kind_get(const char *base, char *cdn_out, size_t cdn_size) {
    ApiKind k = KIND_UNKNOWN;
    if (cdn_out) cdn_out[0] = '\0';
    mutexLock(&g_kmtx);
    for (int i = 0; i < KIND_SLOTS; i++) {
        if (g_kinds[i].base[0] && strcmp(g_kinds[i].base, base) == 0) {
            k = g_kinds[i].kind;
            if (cdn_out) snprintf(cdn_out, cdn_size, "%s", g_kinds[i].cdn);
            break;
        }
    }
    mutexUnlock(&g_kmtx);
    // Nguồn đã biết chắc kiểu OPhim: khỏi thử đường dẫn kiểu NguonC (đỡ 1 lượt gọi hỏng)
    if (k == KIND_UNKNOWN && (strstr(base, "phimapi.com") || strstr(base, "vsmov.com"))) k = KIND_OPHIM;
    return k;
}

static void kind_set(const char *base, ApiKind kind, const char *cdn) {
    mutexLock(&g_kmtx);
    int slot = -1;
    for (int i = 0; i < KIND_SLOTS; i++) {
        if (g_kinds[i].base[0] && strcmp(g_kinds[i].base, base) == 0) { slot = i; break; }
        if (slot < 0 && !g_kinds[i].base[0]) slot = i;
    }
    if (slot < 0) slot = 0;
    snprintf(g_kinds[slot].base, sizeof(g_kinds[slot].base), "%s", base);
    if (kind != KIND_UNKNOWN) g_kinds[slot].kind = kind;
    if (cdn && cdn[0]) snprintf(g_kinds[slot].cdn, sizeof(g_kinds[slot].cdn), "%s", cdn);
    mutexUnlock(&g_kmtx);
}

// ---------------------------------------------------------------------
// Tiện ích JSON
// ---------------------------------------------------------------------
static void copy_str(char *dst, size_t dst_size, json_t *obj, const char *key) {
    dst[0] = '\0';
    if (!obj) return;
    json_t *item = json_object_get(obj, key);
    if (!item) return;
    if (json_is_string(item)) snprintf(dst, dst_size, "%s", json_string_value(item));
    else if (json_is_integer(item)) snprintf(dst, dst_size, "%lld", (long long)json_integer_value(item));
    else if (json_is_real(item)) snprintf(dst, dst_size, "%g", json_real_value(item));
}

// Lấy key đầu tiên có giá trị trong danh sách tên (các API đặt tên khác nhau)
static void copy_any(char *dst, size_t n, json_t *obj, const char *k1, const char *k2) {
    copy_str(dst, n, obj, k1);
    if (!dst[0] && k2) copy_str(dst, n, obj, k2);
}

// Nối mảng chuỗi / mảng object {name} thành "A, B, C"
static void join_names(json_t *v, char *dst, size_t n) {
    dst[0] = '\0';
    if (json_is_string(v)) { snprintf(dst, n, "%s", json_string_value(v)); return; }
    if (!json_is_array(v)) return;
    for (size_t i = 0; i < json_array_size(v); i++) {
        json_t *e = json_array_get(v, i);
        const char *s = NULL;
        if (json_is_string(e)) s = json_string_value(e);
        else if (json_is_object(e)) { json_t *nm = json_object_get(e, "name"); if (json_is_string(nm)) s = json_string_value(nm); }
        if (!s || !s[0]) continue;
        size_t len = strlen(dst);
        snprintf(dst + len, n - len, "%s%s", len ? ", " : "", s);
    }
}

// Bỏ thẻ HTML (<p>, <br>...) và vài ký tự &...; trong mô tả phim
static void strip_html(char *s) {
    char *r = s, *w = s;
    int in_tag = 0;
    while (*r) {
        if (*r == '<') { in_tag = 1; r++; continue; }
        if (*r == '>') { in_tag = 0; r++; continue; }
        if (in_tag) { r++; continue; }
        if (*r == '&') {
            const struct { const char *e; char c; } ents[] = {
                { "&nbsp;", ' ' }, { "&amp;", '&' }, { "&quot;", '"' }, { "&#39;", '\'' }, { "&lt;", '<' }, { "&gt;", '>' } };
            int done = 0;
            for (size_t i = 0; i < sizeof(ents) / sizeof(ents[0]); i++) {
                size_t l = strlen(ents[i].e);
                if (strncmp(r, ents[i].e, l) == 0) { *w++ = ents[i].c; r += l; done = 1; break; }
            }
            if (done) continue;
        }
        *w++ = *r++;
    }
    *w = '\0';
}

// Gộp xuống dòng / tab / nhiều dấu cách thành 1 dấu cách, bỏ cách ở 2 đầu
// (vd server_name của Vsmov: "Vietsub\r\n          #1" -> "Vietsub #1")
static void squash_spaces(char *s) {
    char *r = s, *w = s;
    int space = 0;
    while (*r == ' ' || *r == '\t' || *r == '\r' || *r == '\n') r++;
    for (; *r; r++) {
        if (*r == ' ' || *r == '\t' || *r == '\r' || *r == '\n') { space = 1; continue; }
        if (space && w != s) *w++ = ' ';
        space = 0;
        *w++ = *r;
    }
    *w = '\0';
}

// Ảnh dạng đường dẫn tương đối -> ghép CDN
static void fix_image(char *url, size_t n, const char *cdn) {
    if (!url[0] || strncmp(url, "http", 4) == 0 || !cdn || !cdn[0]) return;
    char tmp[512];
    const char *p = url[0] == '/' ? url + 1 : url;
    size_t cl = strlen(cdn);
    int cdn_slash = cl && cdn[cl - 1] == '/';
    if (strchr(p, '/') || strstr(cdn, "/uploads/"))
        snprintf(tmp, sizeof(tmp), "%s%s%s", cdn, cdn_slash ? "" : "/", p);     // vd upload/vod/abc.jpg
    else
        snprintf(tmp, sizeof(tmp), "%s%suploads/movies/%s", cdn, cdn_slash ? "" : "/", p); // kiểu OPhim: chỉ tên file
    snprintf(url, n, "%s", tmp);
}

// CDN mặc định khi API không nói (dựa theo tên miền nguồn)
static void default_cdn(const char *base, char *out, size_t n) {
    if (strstr(base, "phimapi.com")) { snprintf(out, n, "https://phimimg.com"); return; }
    if (strstr(base, "ophim")) { snprintf(out, n, "https://img.ophim.live"); return; }
    // scheme://host của base_url
    const char *p = strstr(base, "://");
    if (!p) { out[0] = '\0'; return; }
    const char *slash = strchr(p + 3, '/');
    size_t len = slash ? (size_t)(slash - base) : strlen(base);
    if (len >= n) len = n - 1;
    memcpy(out, base, len);
    out[len] = '\0';
}

// percent-encode cho query string (tiếng Việt UTF-8)
static void url_encode(const char *src, char *dst, size_t dst_size) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 4 < dst_size; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') dst[j++] = (char)c;
        else if (c == ' ') dst[j++] = '+';
        else { dst[j++] = '%'; dst[j++] = hex[(c >> 4) & 0xF]; dst[j++] = hex[c & 0xF]; }
    }
    dst[j] = '\0';
}

static int status_ok(json_t *root) {
    json_t *st = json_object_get(root, "status");
    if (!st) return 1;                                   // không có status: coi như được
    if (json_is_true(st)) return 1;
    if (json_is_string(st)) {
        const char *s = json_string_value(st);
        return strcmp(s, "success") == 0 || strcmp(s, "true") == 0;
    }
    return 0;
}

static void parse_summary(json_t *item, MovieSummary *m, const char *cdn) {
    memset(m, 0, sizeof(*m));
    copy_str(m->name, sizeof(m->name), item, "name");
    copy_any(m->original_name, sizeof(m->original_name), item, "original_name", "origin_name");
    copy_str(m->slug, sizeof(m->slug), item, "slug");
    copy_str(m->thumb_url, sizeof(m->thumb_url), item, "thumb_url");
    copy_str(m->poster_url, sizeof(m->poster_url), item, "poster_url");
    copy_any(m->current_episode, sizeof(m->current_episode), item, "current_episode", "episode_current");
    copy_str(m->quality, sizeof(m->quality), item, "quality");
    copy_any(m->language, sizeof(m->language), item, "language", "lang");
    copy_any(m->description, sizeof(m->description), item, "description", "content");
    strip_html(m->description);
    fix_image(m->thumb_url, sizeof(m->thumb_url), cdn);
    fix_image(m->poster_url, sizeof(m->poster_url), cdn);
}

// Đọc mọi dạng danh sách:
//   NguonC: {status, paginate{current_page,total_page,total_items}, items[]}
//   OPhim cũ: {status, items[], pagination{currentPage,totalPages,totalItems}, pathImage}
//   OPhim v1: {status, data{items[], params{pagination{...}}, APP_DOMAIN_CDN_IMAGE}}
static int parse_list_page(const char *json_text, MovieListPage *out, const char *base) {
    memset(out, 0, sizeof(*out));
    json_error_t jerr;
    json_t *root = json_loads(json_text, 0, &jerr);
    if (!root) return -1;
    if (!json_is_object(root) || !status_ok(root)) { json_decref(root); return -2; }

    json_t *holder = root;
    json_t *data = json_object_get(root, "data");
    if (json_is_object(data) && json_is_array(json_object_get(data, "items"))) holder = data;
    json_t *items = json_object_get(holder, "items");
    if (!json_is_array(items)) { json_decref(root); return -3; }

    // CDN ảnh
    char cdn[256] = "";
    copy_str(cdn, sizeof(cdn), holder, "APP_DOMAIN_CDN_IMAGE");
    if (!cdn[0]) copy_str(cdn, sizeof(cdn), root, "pathImage");
    if (cdn[0]) kind_set(base, KIND_UNKNOWN, cdn);
    else { kind_get(base, cdn, sizeof(cdn)); if (!cdn[0]) default_cdn(base, cdn, sizeof(cdn)); }

    // Phân trang
    json_t *pg = json_object_get(root, "paginate");
    if (pg) {
        json_t *v;
        if ((v = json_object_get(pg, "current_page"))) out->current_page = (int)json_integer_value(v);
        if ((v = json_object_get(pg, "total_page")))   out->total_page   = (int)json_integer_value(v);
        if ((v = json_object_get(pg, "total_items")))  out->total_items  = (int)json_integer_value(v);
    } else {
        pg = json_object_get(root, "pagination");
        if (!pg) { json_t *params = json_object_get(holder, "params"); if (params) pg = json_object_get(params, "pagination"); }
        if (pg) {
            json_t *v;
            if ((v = json_object_get(pg, "currentPage"))) out->current_page = (int)json_integer_value(v);
            if ((v = json_object_get(pg, "totalPages")))  out->total_page   = (int)json_integer_value(v);
            if ((v = json_object_get(pg, "totalItems")))  out->total_items  = (int)json_integer_value(v);
        }
    }

    size_t n = json_array_size(items);
    for (size_t i = 0; i < n && out->item_count < MAX_ITEMS_PER_PAGE; i++) {
        parse_summary(json_array_get(items, i), &out->items[out->item_count], cdn);
        if (out->items[out->item_count].slug[0]) out->item_count++;
    }
    if (out->total_page == 0 && out->item_count > 0) out->total_page = 1;
    json_decref(root);
    return 0;
}

static int fetch_list(const char *url, const char *base, MovieListPage *out) {
    NetBuffer buf;
    if (net_get(url, &buf) != 0) { net_buffer_free(&buf); memset(out, 0, sizeof(*out)); return -1; }
    int rc = parse_list_page(buf.data, out, base);
    net_buffer_free(&buf);
    return rc;
}

// ---------------------------------------------------------------------
// Đổi đường dẫn kiểu NguonC sang kiểu OPhim
// ---------------------------------------------------------------------
static const struct { const char *nguonc, *ophim; } GENRE_MAP[] = {
    { "phim-hai", "hai-huoc" }, { "phim-nhac", "am-nhac" }, { "lang-man", "tinh-cam" },
    { "khoa-hoc-vien-tuong", "vien-tuong" }, { "gia-tuong", "than-thoai" }, { "gay-can", "hanh-dong" },
};

#define MAX_TRY 4

// Base kết thúc bằng "/api" (vd https://vsmov.com/api): đường dẫn không có tiền tố /v1/api.
// Base là tên miền gốc (vd https://phimapi.com): ưu tiên /v1/api/... (kiểu KKPhim).
static int base_is_api_root(const char *base) {
    size_t n = strlen(base);
    return n >= 4 && strcmp(base + n - 4, "/api") == 0;
}

// Ghép 2 dạng đường dẫn (có/không /v1/api) theo thứ tự ưu tiên của nguồn
static int add_pair(char out[][256], int n, const char *plain, int api_root) {
    if (api_root) {
        snprintf(out[n++], 256, "%s", plain);
        snprintf(out[n++], 256, "/v1/api%s", plain);
    } else {
        snprintf(out[n++], 256, "/v1/api%s", plain);
        snprintf(out[n++], 256, "%s", plain);
    }
    return n;
}

// Danh sách đường dẫn kiểu OPhim để thử lần lượt (tối đa MAX_TRY)
static int ophim_paths(const char *base, const char *path, char out[MAX_TRY][256]) {
    int r = base_is_api_root(base);
    char plain[256];
    if (strcmp(path, "phim-moi-cap-nhat") == 0) {
        // KKPhim: /danh-sach/phim-moi-cap-nhat ở gốc trả ảnh đầy đủ -> ưu tiên
        snprintf(out[0], 256, "/danh-sach/phim-moi-cap-nhat");
        snprintf(out[1], 256, "/v1/api/danh-sach/phim-moi-cap-nhat");
        return 2;
    }
    if (strncmp(path, "nam-phat-hanh/", 14) == 0) {
        int n = 0;
        snprintf(plain, sizeof(plain), "/nam-phat-hanh/%s", path + 14);
        n = add_pair(out, n, plain, r);
        snprintf(plain, sizeof(plain), "/nam/%s", path + 14);
        return add_pair(out, n, plain, r);
    }
    if (strncmp(path, "the-loai/", 9) == 0) {
        const char *g = path + 9;
        for (size_t i = 0; i < sizeof(GENRE_MAP) / sizeof(GENRE_MAP[0]); i++)
            if (strcmp(g, GENRE_MAP[i].nguonc) == 0) { g = GENRE_MAP[i].ophim; break; }
        snprintf(plain, sizeof(plain), "/the-loai/%s", g);
        int n = add_pair(out, 0, plain, r);
        if (strcmp(g, "hoat-hinh") == 0) {         // "Hoạt hình" ở OPhim còn là 1 danh sách
            snprintf(plain, sizeof(plain), "/danh-sach/hoat-hinh");
            n = add_pair(out, n, plain, r);
        }
        return n;
    }
    snprintf(plain, sizeof(plain), "/%s", path);  // danh-sach/phim-bo, quoc-gia/han-quoc...
    return add_pair(out, 0, plain, r);
}

static int ophim_list(const char *base, const char *path, int page, MovieListPage *out) {
    char ps[MAX_TRY][256], url[768];
    int n = ophim_paths(base, path, ps);
    for (int i = 0; i < n; i++) {
        snprintf(url, sizeof(url), "%s%s?page=%d", base, ps[i], page);
        if (fetch_list(url, base, out) == 0 && out->item_count > 0) return 0;
    }
    return -1;
}

// ---------------------------------------------------------------------
// API công khai
// ---------------------------------------------------------------------
int api_get_list(const char *base_url, const char *path, int page, MovieListPage *out) {
    if (iptv_handles(base_url)) return iptv_list(base_url, path, page, out);
    if (tutien_handles(base_url)) return tutien_list(base_url, path, page, out);
    if (onflix_handles(base_url)) return onflix_list(base_url, path, page, out);
    if (xem20_handles(base_url)) return xem20_list(base_url, path, page, out);
    if (scrape_handles(base_url)) return scrape_list(base_url, path, page, out);
    ApiKind k = kind_get(base_url, NULL, 0);
    char url[768];
    if (k != KIND_OPHIM) {
        snprintf(url, sizeof(url), "%s/films/%s?page=%d", base_url, path, page);
        int rc = fetch_list(url, base_url, out);
        if (rc == 0) { if (k == KIND_UNKNOWN) kind_set(base_url, KIND_NGUONC, NULL); return 0; }
        if (k == KIND_NGUONC) return rc;
    }
    int rc = ophim_list(base_url, path, page, out);
    if (rc == 0 && k == KIND_UNKNOWN) kind_set(base_url, KIND_OPHIM, NULL);
    return rc;
}

int api_get_latest(const char *base_url, int page, MovieListPage *out) {
    return api_get_list(base_url, "phim-moi-cap-nhat", page, out);
}

int api_get_by_category(const char *base_url, const char *category_slug, int page, MovieListPage *out) {
    char path[256];
    snprintf(path, sizeof(path), "danh-sach/%s", category_slug);
    return api_get_list(base_url, path, page, out);
}

int api_search(const char *base_url, const char *keyword, int page, MovieListPage *out) {
    if (iptv_handles(base_url)) return iptv_search(base_url, keyword, page, out);
    if (tutien_handles(base_url)) return tutien_search(base_url, keyword, page, out);
    if (onflix_handles(base_url)) return onflix_search(base_url, keyword, page, out);
    if (xem20_handles(base_url)) return xem20_search(base_url, keyword, page, out);
    if (scrape_handles(base_url)) return scrape_search(base_url, keyword, page, out);
    char enc[512], url[1024];
    url_encode(keyword, enc, sizeof(enc));
    ApiKind k = kind_get(base_url, NULL, 0);
    if (k != KIND_OPHIM) {
        snprintf(url, sizeof(url), "%s/films/search?keyword=%s&page=%d", base_url, enc, page);
        if (fetch_list(url, base_url, out) == 0) { if (k == KIND_UNKNOWN) kind_set(base_url, KIND_NGUONC, NULL); return 0; }
        if (k == KIND_NGUONC) return -1;
    }
    const char *order[2] = { "/v1/api/tim-kiem", "/tim-kiem" };
    if (base_is_api_root(base_url)) { order[0] = "/tim-kiem"; order[1] = "/v1/api/tim-kiem"; }
    for (int i = 0; i < 2; i++) {
        snprintf(url, sizeof(url), "%s%s?keyword=%s&page=%d", base_url, order[i], enc, page);
        if (fetch_list(url, base_url, out) == 0) { kind_set(base_url, KIND_OPHIM, NULL); return 0; }
    }
    return -1;
}

// Nhóm category kiểu NguonC: {"1":{"group":{"name":"Thể loại"},"list":[...]}, ...}
static void parse_category_group(json_t *grp, MovieDetail *out) {
    json_t *g = json_object_get(grp, "group");
    json_t *gname = g ? json_object_get(g, "name") : NULL;
    if (!gname || !json_is_string(gname)) return;
    const char *n = json_string_value(gname);
    json_t *list = json_object_get(grp, "list");
    if (strcmp(n, "Thể loại") == 0)      join_names(list, out->genres, sizeof(out->genres));
    else if (strcmp(n, "Năm") == 0)      join_names(list, out->year, sizeof(out->year));
    else if (strcmp(n, "Quốc gia") == 0) join_names(list, out->country, sizeof(out->country));
}

static void parse_episodes(json_t *episodes, MovieDetail *out) {
    if (!json_is_array(episodes)) return;
    for (size_t si = 0; si < json_array_size(episodes) && out->server_count < MAX_EPISODE_SERVERS; si++) {
        json_t *server = json_array_get(episodes, si);
        EpisodeServer *es = &out->servers[out->server_count];
        memset(es, 0, sizeof(*es));
        copy_str(es->server_name, sizeof(es->server_name), server, "server_name");
        squash_spaces(es->server_name);
        json_t *sitems = json_object_get(server, "items");
        if (!sitems) sitems = json_object_get(server, "server_data");
        if (!json_is_array(sitems)) continue;
        for (size_t ei = 0; ei < json_array_size(sitems) && es->item_count < MAX_EPISODES; ei++) {
            json_t *ep = json_array_get(sitems, ei);
            EpisodeItem *e = &es->items[es->item_count];
            memset(e, 0, sizeof(*e));
            copy_str(e->name, sizeof(e->name), ep, "name");
            squash_spaces(e->name);
            copy_str(e->slug, sizeof(e->slug), ep, "slug");
            copy_any(e->embed, sizeof(e->embed), ep, "embed", "link_embed");
            copy_any(e->m3u8, sizeof(e->m3u8), ep, "m3u8", "link_m3u8");
            if (e->name[0] || e->m3u8[0] || e->embed[0]) es->item_count++;
        }
        if (es->item_count > 0) out->server_count++;
    }
}

static int parse_detail(const char *text, const char *base, MovieDetail *out) {
    memset(out, 0, sizeof(*out));
    json_error_t jerr;
    json_t *root = json_loads(text, 0, &jerr);
    if (!root) return -2;
    json_t *movie = json_object_get(root, "movie");
    if (!status_ok(root) || !json_is_object(movie)) { json_decref(root); return -3; }

    char cdn[256] = "";
    kind_get(base, cdn, sizeof(cdn));
    if (!cdn[0]) default_cdn(base, cdn, sizeof(cdn));

    copy_str(out->name, sizeof(out->name), movie, "name");
    copy_any(out->original_name, sizeof(out->original_name), movie, "original_name", "origin_name");
    copy_str(out->slug, sizeof(out->slug), movie, "slug");
    copy_any(out->description, sizeof(out->description), movie, "description", "content");
    strip_html(out->description);
    copy_str(out->thumb_url, sizeof(out->thumb_url), movie, "thumb_url");
    copy_str(out->poster_url, sizeof(out->poster_url), movie, "poster_url");
    fix_image(out->thumb_url, sizeof(out->thumb_url), cdn);
    fix_image(out->poster_url, sizeof(out->poster_url), cdn);
    copy_any(out->total_episodes, sizeof(out->total_episodes), movie, "total_episodes", "episode_total");
    copy_any(out->current_episode, sizeof(out->current_episode), movie, "current_episode", "episode_current");
    copy_str(out->quality, sizeof(out->quality), movie, "quality");
    copy_any(out->language, sizeof(out->language), movie, "language", "lang");
    copy_str(out->time, sizeof(out->time), movie, "time");

    // Đạo diễn / diễn viên: NguonC là chuỗi, OPhim là mảng
    json_t *v;
    if ((v = json_object_get(movie, "director"))) join_names(v, out->director, sizeof(out->director));
    if ((v = json_object_get(movie, "casts"))) join_names(v, out->casts, sizeof(out->casts));
    else if ((v = json_object_get(movie, "actor"))) join_names(v, out->casts, sizeof(out->casts));
    if (strcmp(out->director, "Đang cập nhật") == 0) out->director[0] = '\0';
    if (strcmp(out->casts, "Đang cập nhật") == 0) out->casts[0] = '\0';

    json_t *category = json_object_get(movie, "category");
    if (json_is_object(category)) {                       // NguonC
        const char *key; json_t *grp;
        json_object_foreach(category, key, grp) { parse_category_group(grp, out); }
    } else if (json_is_array(category)) {
        if (json_array_size(category) > 0 && json_object_get(json_array_get(category, 0), "group")) {
            for (size_t i = 0; i < json_array_size(category); i++) parse_category_group(json_array_get(category, i), out);
        } else {
            join_names(category, out->genres, sizeof(out->genres));   // OPhim: [{name}]
        }
    }
    if (!out->country[0] && (v = json_object_get(movie, "country"))) join_names(v, out->country, sizeof(out->country));
    if (!out->year[0]) copy_str(out->year, sizeof(out->year), movie, "year");

    // Tập phim: NguonC trong movie.episodes, OPhim ở ngoài (root.episodes)
    json_t *eps = json_object_get(movie, "episodes");
    if (!json_is_array(eps)) eps = json_object_get(root, "episodes");
    parse_episodes(eps, out);

    json_decref(root);
    return 0;
}

static int fetch_detail(const char *url, const char *base, MovieDetail *out) {
    NetBuffer buf;
    if (net_get(url, &buf) != 0) { net_buffer_free(&buf); return -1; }
    int rc = parse_detail(buf.data, base, out);
    net_buffer_free(&buf);
    return rc;
}

int api_get_detail(const char *base_url, const char *slug, MovieDetail *out) {
    if (iptv_handles(base_url)) return iptv_detail(base_url, slug, out);
    if (tutien_handles(base_url)) return tutien_detail(base_url, slug, out);
    if (onflix_handles(base_url)) return onflix_detail(base_url, slug, out);
    if (xem20_handles(base_url)) return xem20_detail(base_url, slug, out);
    if (scrape_handles(base_url) || scrape_handles(slug)) return scrape_detail(base_url, slug, out);
    ApiKind k = kind_get(base_url, NULL, 0);
    char url[768];
    if (k != KIND_OPHIM) {
        snprintf(url, sizeof(url), "%s/film/%s", base_url, slug);
        if (fetch_detail(url, base_url, out) == 0) { if (k == KIND_UNKNOWN) kind_set(base_url, KIND_NGUONC, NULL); return 0; }
        if (k == KIND_NGUONC) return -1;
    }
    snprintf(url, sizeof(url), "%s/phim/%s", base_url, slug);
    int rc = fetch_detail(url, base_url, out);
    if (rc == 0 && k == KIND_UNKNOWN) kind_set(base_url, KIND_OPHIM, NULL);
    return rc;
}
