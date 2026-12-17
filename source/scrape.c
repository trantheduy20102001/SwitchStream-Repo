#define _GNU_SOURCE   // memmem
// Nguồn đọc trang web (không có API JSON): HHTQ (hhhtq.team), YanHH3D (yanhh3d.net),
// PhimBom (phimbomchill.com), AnimeHay (animehay.tv / animehayNN.site),
// SieuTamPhim (sieutamphim.cloud, gồm cả mục Yumei-Anime).
// Danh sách / tìm kiếm / chi tiết đọc từ HTML; link video lấy lúc bấm phát (scrape_resolve).
#include "scrape.h"
#include "net.h"
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

typedef enum { SC_NONE = 0, SC_HHTQ, SC_YAN, SC_PHIMBOM, SC_ANIMEHAY, SC_SIEUTAMPHIM } ScKind;

static ScKind kind_of(const char *url) {
    if (!url) return SC_NONE;
    if (strstr(url, "hhhtq.")) return SC_HHTQ;
    if (strstr(url, "yanhh3d.")) return SC_YAN;
    if (strstr(url, "phimbom")) return SC_PHIMBOM;
    if (strstr(url, "animehay")) return SC_ANIMEHAY;
    if (strstr(url, "sieutamphim")) return SC_SIEUTAMPHIM;
    return SC_NONE;
}

int scrape_handles(const char *url) { return kind_of(url) != SC_NONE; }

// ---------------------------------------------------------------- tiện ích HTML
static void origin_of(const char *url, char *out, size_t n) {   // "https://host" (không có / cuối)
    out[0] = '\0';
    const char *p = strstr(url, "://");
    if (!p) return;
    const char *sl = strchr(p + 3, '/');
    size_t len = sl ? (size_t)(sl - url) : strlen(url);
    if (len >= n) len = n - 1;
    memcpy(out, url, len);
    out[len] = '\0';
}

// Bỏ thẻ HTML, giải vài mã &...; và gộp khoảng trắng
static void clean_text(const char *src, size_t len, char *out, size_t n) {
    size_t j = 0;
    int in_tag = 0, sp = 0;
    for (size_t i = 0; i < len && src[i] && j + 1 < n; i++) {
        char c = src[i];
        if (c == '<') { in_tag = 1; continue; }
        if (c == '>') { in_tag = 0; continue; }
        if (in_tag) continue;
        if (c == '&') {
            const char *e = src + i;
            const char *rep = NULL; size_t skip = 0;
            if (!strncmp(e, "&amp;", 5)) { rep = "&"; skip = 5; }
            else if (!strncmp(e, "&quot;", 6)) { rep = "\""; skip = 6; }
            else if (!strncmp(e, "&#039;", 6) || !strncmp(e, "&#39;", 5)) { rep = "'"; skip = e[3] == '0' ? 6 : 5; }
            else if (!strncmp(e, "&lt;", 4)) { rep = "<"; skip = 4; }
            else if (!strncmp(e, "&gt;", 4)) { rep = ">"; skip = 4; }
            else if (!strncmp(e, "&nbsp;", 6)) { rep = " "; skip = 6; }
            if (rep) { size_t rl = strlen(rep); if (j + rl < n) { memcpy(out + j, rep, rl); j += rl; } i += skip - 1; sp = 0; continue; }
        }
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (c == ' ') { if (sp || j == 0) continue; sp = 1; } else sp = 0;
        out[j++] = c;
    }
    while (j && out[j - 1] == ' ') j--;
    out[j] = '\0';
}

// Lấy giá trị thuộc tính attr="..." trong đoạn [s, e)
static int attr_in(const char *s, const char *e, const char *attr, char *out, size_t n) {
    out[0] = '\0';
    char key[48];
    snprintf(key, sizeof(key), "%s=\"", attr);
    size_t kl = strlen(key);
    for (const char *p = s; p + kl < e; p++) {
        if (strncmp(p, key, kl) != 0) continue;
        if (p > s && (isalnum((unsigned char)p[-1]) || p[-1] == '-')) continue;   // tránh khớp data-xxx khi tìm xxx
        const char *v = p + kl;
        const char *q = memchr(v, '"', (size_t)(e - v));
        if (!q) return 0;
        clean_text(v, (size_t)(q - v), out, n);
        return 1;
    }
    return 0;
}

// Nội dung <meta property="og:xxx" content="...">
static void meta_og(const char *html, const char *prop, char *out, size_t n) {
    out[0] = '\0';
    char key[64];
    snprintf(key, sizeof(key), "property=\"%s\"", prop);
    const char *p = strstr(html, key);
    if (!p) return;
    const char *ts = p; while (ts > html && *ts != '<') ts--;
    const char *te = strchr(p, '>');
    if (!te) return;
    attr_in(ts, te, "content", out, n);
}

static int fetch(const char *url, const char *referer, NetBuffer *b) {
    char err[96];
    if (net_get_ex(url, b, referer, 20L, err, sizeof(err)) != 0) { net_buffer_free(b); return -1; }
    return 0;
}

static void absolutize(const char *base_origin, const char *href, char *out, size_t n) {
    if (!strncmp(href, "http", 4)) snprintf(out, n, "%s", href);
    else if (href[0] == '/' && href[1] == '/') snprintf(out, n, "https:%s", href);
    else if (href[0] == '/') snprintf(out, n, "%s%s", base_origin, href);
    else snprintf(out, n, "%s/%s", base_origin, href);
}

static void url_enc(const char *s, char *out, size_t n) {
    size_t j = 0;
    for (; *s && j + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') out[j++] = (char)c;
        else if (c == ' ') out[j++] = '+';
        else j += (size_t)snprintf(out + j, n - j, "%%%02X", c);
    }
    out[j] = '\0';
}

// ---------------------------------------------------------------- HHTQ (MacCMS)
static void hhtq_parse_list(const char *html, const char *org, MovieListPage *out) {
    const char *p = html;
    while ((p = strstr(p, "href=\"/phim/")) != NULL && out->item_count < MAX_ITEMS_PER_PAGE) {
        const char *ts = p; while (ts > html && *ts != '<') ts--;
        const char *te = strchr(p, '>');
        if (!te) break;
        char href[256], title[256], img[512] = "";
        attr_in(ts, te, "href", href, sizeof(href));
        attr_in(ts, te, "title", title, sizeof(title));
        p = te;
        if (!href[0] || !title[0]) continue;
        char abs[512];
        absolutize(org, href, abs, sizeof(abs));
        int dup = -1;
        for (int i = 0; i < out->item_count; i++) if (!strcmp(out->items[i].slug, abs)) { dup = i; break; }
        // ảnh: style="background: url(...)" hoặc data-original="..."
        const char *u = strstr(ts, "url(");
        if (u && u < te) {
            u += 4;
            const char *ue = strchr(u, ')');
            if (ue && ue < te) clean_text(u, (size_t)(ue - u), img, sizeof(img));
        }
        if (!img[0]) attr_in(ts, te, "data-original", img, sizeof(img));
        if (dup >= 0) { if (!out->items[dup].thumb_url[0] && img[0]) snprintf(out->items[dup].thumb_url, 512, "%s", img); continue; }
        MovieSummary *m = &out->items[out->item_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->name, sizeof(m->name), "%s", title);
        snprintf(m->slug, sizeof(m->slug), "%s", abs);
        snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", img);
        snprintf(m->poster_url, sizeof(m->poster_url), "%s", img);
        // nhãn tập: <span class="pic-tag ..."><b>TẬP 169/169 VIETSUB</b></span> ngay sau
        const char *tag = strstr(te, "pic-tag");
        const char *nxt = strstr(te, "href=\"/phim/");
        if (tag && (!nxt || tag < nxt)) {
            const char *b = strchr(tag, '>');
            const char *be = b ? strstr(b, "</span>") : NULL;
            if (b && be) clean_text(b + 1, (size_t)(be - b - 1), m->current_episode, sizeof(m->current_episode));
        }
    }
}

static const char *hhtq_path(const char *path) {
    // Loại 1 Cổ Trang, 2 Hiện Đại, 3 Đam Mỹ, 4 Huyền Huyễn, 5 Viễn Tưởng, 6 Chiếu Rạp
    if (strstr(path, "phim-le")) return "6";
    if (strstr(path, "phim-bo")) return "4";
    if (strstr(path, "tv-shows")) return "2";
    if (strstr(path, "hoat-hinh")) return "5";
    return NULL;   // mới cập nhật -> trang chủ
}

// ---------------------------------------------------------------- YanHH3D
static void yan_parse_list(const char *html, MovieListPage *out) {
    const char *p = html;
    while ((p = strstr(p, "class=\"flw-item\"")) != NULL && out->item_count < MAX_ITEMS_PER_PAGE) {
        const char *next = strstr(p + 10, "class=\"flw-item\"");
        const char *end = next ? next : p + strlen(p);
        char href[256] = "", title[256] = "", img[512] = "", tick[64] = "";
        const char *im = strstr(p, "<img");
        if (im && im < end) {
            const char *ie = strchr(im, '>');
            if (ie) { attr_in(im, ie, "data-src", img, sizeof(img)); if (!img[0]) attr_in(im, ie, "src", img, sizeof(img)); attr_in(im, ie, "alt", title, sizeof(title)); }
        }
        const char *a = strstr(p, "film-poster-ahref");
        if (a && a < end) {
            const char *ts = a; while (ts > p && *ts != '<') ts--;
            const char *te = strchr(a, '>');
            if (te) { attr_in(ts, te, "href", href, sizeof(href)); if (!title[0]) attr_in(ts, te, "title", title, sizeof(title)); }
        }
        const char *t = strstr(p, "tick-rate\">");
        if (t && t < end) { t += 11; const char *tz = strchr(t, '<'); if (tz) clean_text(t, (size_t)(tz - t), tick, sizeof(tick)); }
        p = end;
        if (!href[0] || !title[0]) continue;
        MovieSummary *m = &out->items[out->item_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->name, sizeof(m->name), "%s", title);
        snprintf(m->slug, sizeof(m->slug), "%s", href);
        snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", img);
        snprintf(m->poster_url, sizeof(m->poster_url), "%s", img);
        snprintf(m->current_episode, sizeof(m->current_episode), "%s", tick);
    }
}

static const char *yan_path(const char *path) {
    if (strstr(path, "phim-le")) return "phim-le";
    if (strstr(path, "phim-bo")) return "hoat-hinh-3d";
    if (strstr(path, "tv-shows")) return "dang-chieu";
    if (strstr(path, "hoat-hinh")) return "hoat-hinh-2d";
    return "moi-cap-nhat";
}

// ---------------------------------------------------------------- PhimBom (phimbomchill.com)
// Trang chủ dạng WordPress: thẻ <div class="bsx"><a href=".../phim/{slug}" title="...">
static void phimbom_parse_list(const char *html, MovieListPage *out) {
    const char *p = html;
    while ((p = strstr(p, "class=\"bsx\"")) != NULL && out->item_count < MAX_ITEMS_PER_PAGE) {
        const char *next = strstr(p + 10, "class=\"bsx\"");
        const char *end = next ? next : p + strlen(p);
        char href[512] = "", title[256] = "", img[512] = "", vie[256] = "";
        const char *a = strstr(p, "<a href=\"");
        if (a && a < end) {
            const char *te = strchr(a, '>');
            if (te) { attr_in(a, te, "href", href, sizeof(href)); attr_in(a, te, "title", title, sizeof(title)); }
        }
        const char *im = strstr(p, "<img");
        if (im && im < end) {
            const char *ie = strchr(im, '>');
            if (ie) { attr_in(im, ie, "data-src", img, sizeof(img)); if (!img[0]) attr_in(im, ie, "src", img, sizeof(img)); }
        }
        const char *vn = strstr(p, "vie-name");
        if (vn && vn < end) {
            const char *s = strchr(vn, '>');
            const char *e = s ? strstr(s, "</p>") : NULL;
            if (s && e) clean_text(s + 1, (size_t)(e - s - 1), vie, sizeof(vie));
        }
        p = end;
        if (!href[0]) continue;
        MovieSummary *m = &out->items[out->item_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->name, sizeof(m->name), "%s", vie[0] ? vie : title);
        snprintf(m->slug, sizeof(m->slug), "%s", href);
        snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", img);
        snprintf(m->poster_url, sizeof(m->poster_url), "%s", img);
    }
}

static const char *phimbom_path(const char *path) {
    if (strstr(path, "phim-bo") || strstr(path, "tv-shows")) return "the-loai/phim-truyen-hinh";
    if (strstr(path, "hoat-hinh")) return "the-loai/phim-hoat-hinh";
    return "danh-sach/phim-moi";
}

// ---------------------------------------------------------------- AnimeHay (animehayNN.site)
// Trang chủ/chuyên mục: <a href=".../thong-tin-phim/{slug}.html" class="mc__link" title="...">
static void animehay_parse_list(const char *html, MovieListPage *out) {
    const char *p = html;
    while ((p = strstr(p, "class=\"mc__link\"")) != NULL && out->item_count < MAX_ITEMS_PER_PAGE) {
        const char *ts = p; while (ts > html && *ts != '<') ts--;
        const char *te = strchr(p, '>');
        if (!te) break;
        const char *blockend = strstr(te, "mc__name");
        const char *end = blockend ? blockend : te;
        char href[512] = "", title[256] = "", img[512] = "";
        attr_in(ts, te, "href", href, sizeof(href));
        attr_in(ts, te, "title", title, sizeof(title));
        const char *im = strstr(te, "<img");
        if (im && im < end) {
            const char *ie = strchr(im, '>');
            if (ie) { attr_in(im, ie, "src", img, sizeof(img)); if (!img[0]) attr_in(im, ie, "data-src", img, sizeof(img)); }
        }
        p = end;
        if (!href[0]) continue;
        MovieSummary *m = &out->items[out->item_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->name, sizeof(m->name), "%s", title);
        snprintf(m->slug, sizeof(m->slug), "%s", href);
        snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", img);
        snprintf(m->poster_url, sizeof(m->poster_url), "%s", img);
    }
}

static const char *animehay_path(const char *path) {
    if (strstr(path, "hoat-hinh")) return "hoat-hinh-trung-quoc";
    return "phim-moi-cap-nhap";
}

// ---------------------------------------------------------------- SieuTamPhim (sieutamphim.cloud)
// Trang tổng hợp WordPress (nhiều nguồn TM/VS, có cả mục "Yumei-Anime"):
// <div class="item"><a href=".../xem-phim/{slug}/"><div class="tag-content">...trạng thái...</div>
// <img ... alt="Ten"><div class="info"><div class="title-movies"><h2>Ten</h2></div></div></a></div>
static void sieutamphim_parse_list(const char *html, MovieListPage *out) {
    const char *p = html;
    while ((p = strstr(p, "class=\"item\"")) != NULL && out->item_count < MAX_ITEMS_PER_PAGE) {
        const char *next = strstr(p + 10, "class=\"item\"");
        const char *end = next ? next : p + strlen(p);
        char href[512] = "", title[256] = "", img[512] = "", status[128] = "";
        const char *a = strstr(p, "<a href=\"");
        if (a && a < end) {
            const char *te = strchr(a, '>');
            if (te) attr_in(a, te, "href", href, sizeof(href));
        }
        const char *im = strstr(p, "<img");
        if (im && im < end) {
            const char *ie = strchr(im, '>');
            if (ie) { attr_in(im, ie, "src", img, sizeof(img)); attr_in(im, ie, "alt", title, sizeof(title)); }
        }
        if (!title[0]) {
            const char *h2 = strstr(p, "<h2>");
            if (h2 && h2 < end) { const char *he = strstr(h2, "</h2>"); if (he) clean_text(h2 + 4, (size_t)(he - h2 - 4), title, sizeof(title)); }
        }
        const char *tc = strstr(p, "tag-content");
        if (tc && tc < end) {
            const char *s = strchr(tc, '>'); const char *e = s ? strstr(s, "</div>") : NULL;
            if (s && e) clean_text(s + 1, (size_t)(e - s - 1), status, sizeof(status));
        }
        p = end;
        if (!href[0] || !title[0]) continue;
        MovieSummary *m = &out->items[out->item_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->name, sizeof(m->name), "%s", title);
        snprintf(m->slug, sizeof(m->slug), "%s", href);
        snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", img);
        snprintf(m->poster_url, sizeof(m->poster_url), "%s", img);
        snprintf(m->current_episode, sizeof(m->current_episode), "%s", status);
    }
}

// Mục "Yumei-Anime" (hoạt hình) nằm ở trang thẻ riêng; còn lại dùng trang chủ (tổng hợp)
static const char *sieutamphim_path(const char *path) {
    if (strstr(path, "hoat-hinh")) return "tu-khoa/yumei-anime/";
    return NULL;
}

// ---------------------------------------------------------------- danh sách / tìm kiếm
static int list_from(const char *url, ScKind k, const char *org, MovieListPage *out, int page) {
    NetBuffer b;
    memset(out, 0, sizeof(*out));
    if (fetch(url, NULL, &b) != 0) return -1;
    switch (k) {
        case SC_HHTQ:        hhtq_parse_list(b.data, org, out); break;
        case SC_PHIMBOM:     phimbom_parse_list(b.data, out); break;
        case SC_ANIMEHAY:    animehay_parse_list(b.data, out); break;
        case SC_SIEUTAMPHIM: sieutamphim_parse_list(b.data, out); break;
        default:             yan_parse_list(b.data, out); break;
    }
    net_buffer_free(&b);
    out->current_page = page;
    out->total_page = out->item_count > 0 ? page + 1 : page;   // không biết tổng: cho phép thử trang sau
    out->total_items = out->item_count;
    if (out->item_count == 0) net_log("[scrape] khong doc duoc phim nao tu %s", url);
    return out->item_count > 0 ? 0 : -1;
}

int scrape_list(const char *base, const char *path, int page, MovieListPage *out) {
    ScKind k = kind_of(base);
    char org[256], url[768];
    origin_of(base, org, sizeof(org));
    if (page < 1) page = 1;
    if (k == SC_HHTQ) {
        const char *t = hhtq_path(path ? path : "");
        if (!t) {
            if (page > 1) { memset(out, 0, sizeof(*out)); out->current_page = page; out->total_page = page - 1; return 0; }
            snprintf(url, sizeof(url), "%s/", org);
        } else snprintf(url, sizeof(url), "%s/show/%s--------%d---/", org, t, page);
    } else if (k == SC_PHIMBOM) {
        const char *t = phimbom_path(path ? path : "");
        if (page <= 1) snprintf(url, sizeof(url), "%s/%s", org, t);
        else snprintf(url, sizeof(url), "%s/%s?page=%d", org, t, page);
    } else if (k == SC_ANIMEHAY) {
        const char *t = animehay_path(path ? path : "");
        if (page <= 1) snprintf(url, sizeof(url), "%s/%s", org, t);
        else snprintf(url, sizeof(url), "%s/%s?page=%d", org, t, page);
    } else if (k == SC_SIEUTAMPHIM) {
        if (page > 1) { memset(out, 0, sizeof(*out)); out->current_page = page; out->total_page = page - 1; return 0; }
        const char *t = sieutamphim_path(path ? path : "");
        snprintf(url, sizeof(url), "%s/%s", org, t ? t : "");
    } else {
        snprintf(url, sizeof(url), "%s/%s?page=%d", org, yan_path(path ? path : ""), page);
    }
    return list_from(url, k, org, out, page);
}

int scrape_search(const char *base, const char *keyword, int page, MovieListPage *out) {
    ScKind k = kind_of(base);
    char org[256], url[768], enc[400];
    origin_of(base, org, sizeof(org));
    url_enc(keyword, enc, sizeof(enc));
    if (page < 1) page = 1;
    if (k == SC_HHTQ) {
        if (page == 1) snprintf(url, sizeof(url), "%s/vod/search/?wd=%s", org, enc);
        else snprintf(url, sizeof(url), "%s/vod/search/page/%d/wd/%s/", org, page, enc);
    } else if (k == SC_PHIMBOM) {
        snprintf(url, sizeof(url), "%s/tim-kiem/%s.html", org, enc);
    } else if (k == SC_ANIMEHAY) {
        snprintf(url, sizeof(url), "%s/tim-kiem/%s.html", org, enc);
    } else if (k == SC_SIEUTAMPHIM) {
        if (page > 1) { memset(out, 0, sizeof(*out)); out->current_page = page; out->total_page = page - 1; return 0; }
        snprintf(url, sizeof(url), "%s/?s=%s", org, enc);
    } else {
        snprintf(url, sizeof(url), "%s/search?keysearch=%s&page=%d", org, enc, page);
    }
    return list_from(url, k, org, out, page);
}

// ---------------------------------------------------------------- chi tiết
typedef struct { int no; char href[512]; } EpTmp;

static int ep_cmp(const void *a, const void *b) { return ((const EpTmp *)a)->no - ((const EpTmp *)b)->no; }

static void add_server(MovieDetail *out, const char *name, EpTmp *eps, int n) {
    if (n <= 0 || out->server_count >= MAX_EPISODE_SERVERS) return;
    qsort(eps, (size_t)n, sizeof(EpTmp), ep_cmp);
    EpisodeServer *sv = &out->servers[out->server_count++];
    snprintf(sv->server_name, sizeof(sv->server_name), "%s", name);
    sv->item_count = 0;
    for (int i = 0; i < n && sv->item_count < MAX_EPISODES; i++) {
        EpisodeItem *it = &sv->items[sv->item_count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->name, sizeof(it->name), "Tập %d", eps[i].no);
        snprintf(it->slug, sizeof(it->slug), "tap-%d", eps[i].no);
        snprintf(it->embed, sizeof(it->embed), "%s", eps[i].href);   // trang xem tập: lấy link lúc phát
    }
}

// Dò xem trang có thật sự ghi "Vietsub"/"Phụ đề" và/hoặc "Thuyết minh"/"Lồng tiếng" không,
// thay vì gán cứng "Vietsub / Thuyết minh" cho MỌI phim (trước đây làm người xem tưởng phim
// nào cũng có cả 2 kiểu, trong khi trang chỉ cung cấp scrape được ĐÚNG 1 server/1 kiểu).
static void detect_language(const char *html, char *out, size_t n) {
    int has_vs = strcasestr(html, "vietsub") != NULL || strstr(html, "phụ đề") != NULL ||
                 strstr(html, "Phụ Đề") != NULL || strstr(html, "Phụ đề") != NULL;
    int has_tm = strstr(html, "thuyết minh") != NULL || strstr(html, "Thuyết Minh") != NULL ||
                 strstr(html, "Thuyết minh") != NULL || strstr(html, "lồng tiếng") != NULL ||
                 strstr(html, "Lồng Tiếng") != NULL || strstr(html, "Lồng tiếng") != NULL;
    if (has_vs && has_tm) snprintf(out, n, "Vietsub / Thuyết minh");
    else if (has_tm) snprintf(out, n, "Thuyết minh");
    else if (has_vs) snprintf(out, n, "Vietsub");
    else out[0] = '\0';   // không chắc -> để trống, đỡ hơn báo sai
}

static void fill_common(const char *html, const char *url, MovieDetail *out) {
    char t[256];
    meta_og(html, "og:title", t, sizeof(t));
    if (!out->name[0]) snprintf(out->name, sizeof(out->name), "%s", t);
    meta_og(html, "og:description", out->description, sizeof(out->description));
    meta_og(html, "og:image", out->poster_url, sizeof(out->poster_url));
    snprintf(out->thumb_url, sizeof(out->thumb_url), "%s", out->poster_url);
    snprintf(out->slug, sizeof(out->slug), "%s", url);
    detect_language(html, out->language, sizeof(out->language));
}

static int hhtq_detail(const char *url, MovieDetail *out) {
    char org[256];
    origin_of(url, org, sizeof(org));
    NetBuffer b;
    if (fetch(url, NULL, &b) != 0) return -1;
    const char *h1 = strstr(b.data, "<h1");
    if (h1) { const char *s = strchr(h1, '>'); const char *e = s ? strstr(s, "</h1>") : NULL;
              if (s && e) clean_text(s + 1, (size_t)(e - s - 1), out->name, sizeof(out->name)); }
    fill_common(b.data, url, out);

    static EpTmp eps[3][MAX_EPISODES];
    int cnt[3] = {0, 0, 0};
    const char *p = b.data;
    while ((p = strstr(p, "href=\"/xem/")) != NULL) {
        const char *q = strchr(p + 6, '"');
        if (!q) break;
        char href[256];
        size_t l = (size_t)(q - (p + 6));
        if (l >= sizeof(href)) { p = q; continue; }
        memcpy(href, p + 6, l); href[l] = '\0';
        p = q;
        const char *sv = strstr(href, "-sv"), *ep = strstr(href, "-ep");
        if (!sv || !ep) continue;
        int s = atoi(sv + 3), e = atoi(ep + 3);
        if (s < 1 || s > 3 || e < 1) continue;
        char abs[512];
        absolutize(org, href, abs, sizeof(abs));
        int dup = 0;
        for (int i = 0; i < cnt[s - 1]; i++) if (eps[s - 1][i].no == e) { dup = 1; break; }
        if (dup || cnt[s - 1] >= MAX_EPISODES) continue;
        eps[s - 1][cnt[s - 1]].no = e;
        snprintf(eps[s - 1][cnt[s - 1]].href, 512, "%s", abs);
        cnt[s - 1]++;
    }
    net_buffer_free(&b);
    const char *names[3] = { "Server 1", "Server 2", "Server 3" };
    for (int s = 0; s < 3; s++) add_server(out, names[s], eps[s], cnt[s]);
    if (out->servers[0].item_count) snprintf(out->current_episode, sizeof(out->current_episode), "%d tập", out->servers[0].item_count);
    return out->server_count > 0 ? 0 : -1;
}

static int yan_collect_eps(const char *html, EpTmp *eps, int max) {
    int n = 0;
    const char *p = html;
    while ((p = strstr(p, "ep-item")) != NULL && n < max) {
        const char *ts = p; while (ts > html && *ts != '<') ts--;
        const char *te = strchr(p, '>');
        if (!te) break;
        char href[512], title[32];
        attr_in(ts, te, "href", href, sizeof(href));
        attr_in(ts, te, "title", title, sizeof(title));
        p = te;
        if (!href[0] || strstr(href, "/sever2/")) continue;
        int no = atoi(title);
        if (no <= 0) { const char *t = strstr(href, "/tap-"); if (t) no = atoi(t + 5); }
        if (no <= 0) continue;
        int dup = 0;
        for (int i = 0; i < n; i++) if (eps[i].no == no) { dup = 1; break; }
        if (dup) continue;
        eps[n].no = no;
        snprintf(eps[n].href, sizeof(eps[n].href), "%s", href);
        n++;
    }
    return n;
}

static int yan_detail(const char *url, MovieDetail *out) {
    NetBuffer b;
    if (fetch(url, NULL, &b) != 0) return -1;
    fill_common(b.data, url, out);
    int has_vs = strstr(b.data, "/sever2/") != NULL;
    // Trang phim chỉ có nút "Xem": danh sách tập nằm ở trang xem tập
    char first[512] = "";
    const char *p = b.data;
    while ((p = strstr(p, "href=\"")) != NULL) {
        p += 6;
        const char *q = strchr(p, '"');
        if (!q) break;
        if ((size_t)(q - p) < sizeof(first) && memmem(p, (size_t)(q - p), "/tap-", 5) && !memmem(p, (size_t)(q - p), "/sever2/", 8)) {
            memcpy(first, p, (size_t)(q - p)); first[q - p] = '\0';
            break;
        }
        p = q;
    }
    net_buffer_free(&b);
    if (!first[0]) { net_log("[scrape] YanHH3D: khong thay link tap trong %s", url); return -1; }

    NetBuffer e;
    if (fetch(first, url, &e) != 0) return -1;
    static EpTmp eps[MAX_EPISODES];
    int n = yan_collect_eps(e.data, eps, MAX_EPISODES);
    net_buffer_free(&e);
    if (n <= 0) return -1;
    add_server(out, "Thuyết Minh", eps, n);
    if (has_vs) {
        static EpTmp vs[MAX_EPISODES];
        char org[256];
        origin_of(first, org, sizeof(org));
        for (int i = 0; i < n; i++) {
            vs[i].no = eps[i].no;
            const char *path = eps[i].href + strlen(org);
            snprintf(vs[i].href, sizeof(vs[i].href), "%s/sever2%s", org, path);
        }
        add_server(out, "Vietsub", vs, n);
    }
    snprintf(out->current_episode, sizeof(out->current_episode), "%d tập", n);
    return 0;
}

// PhimBom: trang /phim/{slug} chỉ có nút "Xem" (link /xem-phim/{slug}-{hash}).
// Trang xem có: danh sách tập <a data-episode-id="X" href="...">N</a>
// và danh sách server (nút onClick="load_server(ID,EPID)">NHÃN</span>).
// Lấy sẵn ID server ưu tiên (HLS/FEB/GPS) rồi ghép thẳng link ajax m3u8 cho từng tập
// (embed = link ajax luôn, đỡ phải mở lại trang xem tập lúc phát).
static int phimbom_pick_server(const char *html, int *out_id) {
    static const char *prefer[] = { "HLS", "FEB", "GPS" };
    for (int pi = 0; pi < 3; pi++) {
        const char *p = html;
        while ((p = strstr(p, "load_server(")) != NULL) {
            int id = 0, epid = 0;
            if (sscanf(p, "load_server(%d,%d)", &id, &epid) == 2) {
                const char *gt = strchr(p, '>');
                const char *close = gt ? strstr(gt, "</span>") : NULL;
                if (gt && close) {
                    char lbl[32];
                    clean_text(gt + 1, (size_t)(close - gt - 1), lbl, sizeof(lbl));
                    if (!strcmp(lbl, prefer[pi])) { *out_id = id; return 1; }
                }
            }
            p += 12;
        }
    }
    const char *p = strstr(html, "load_server(");
    if (p) { int id = 0, epid = 0; if (sscanf(p, "load_server(%d,%d)", &id, &epid) == 2) { *out_id = id; return 1; } }
    return 0;
}

static int phimbom_detail(const char *slug, MovieDetail *out) {
    NetBuffer b;
    if (fetch(slug, NULL, &b) != 0) return -1;
    fill_common(b.data, slug, out);

    // Tìm link "/xem-phim/..." trong trang /phim/{slug}
    char watch[512] = "";
    const char *p = strstr(b.data, "/xem-phim/");
    if (p) {
        const char *s = p; while (s > b.data && *s != '"') s--;
        if (*s == '"') s++;
        const char *e = strchr(p, '"');
        if (e && (size_t)(e - s) < sizeof(watch)) { memcpy(watch, s, (size_t)(e - s)); watch[e - s] = '\0'; }
    }
    net_buffer_free(&b);
    if (!watch[0]) { net_log("[scrape] PhimBom: khong thay link xem phim trong %s", slug); return -1; }

    NetBuffer w;
    if (fetch(watch, NULL, &w) != 0) return -1;
    int svid = 3;   // mặc định HLS nếu không tìm được danh sách server
    phimbom_pick_server(w.data, &svid);
    char host[256];
    origin_of(watch, host, sizeof(host));

    static EpTmp eps[MAX_EPISODES];
    int n = 0;
    const char *q = w.data;
    while ((q = strstr(q, "data-episode-id=\"")) != NULL && n < MAX_EPISODES) {
        const char *ts = q; while (ts > w.data && *ts != '<') ts--;
        const char *te = strchr(q, '>');
        if (!te) break;
        char epid[32] = "";
        attr_in(ts, te, "data-episode-id", epid, sizeof(epid));
        const char *close = strstr(te, "</a>");
        char label[32] = "";
        if (close) clean_text(te + 1, (size_t)(close - te - 1), label, sizeof(label));
        q = te;
        if (!epid[0]) continue;
        int no = atoi(label);
        if (no <= 0) no = n + 1;
        int dup = 0;
        for (int i = 0; i < n; i++) if (eps[i].no == no) { dup = 1; break; }
        if (dup) continue;
        snprintf(eps[n].href, sizeof(eps[n].href), "%s/ajax/server/load?episodeID=%s&episodeSV=%d", host, epid, svid);
        eps[n].no = no;
        n++;
    }
    net_buffer_free(&w);
    if (n == 0) { net_log("[scrape] PhimBom: khong thay tap trong %s", watch); return -1; }
    add_server(out, "PhimBom", eps, n);
    snprintf(out->current_episode, sizeof(out->current_episode), "%d tập", n);
    return 0;
}

// AnimeHay: trang /thong-tin-phim/{slug}.html có sẵn danh sách tập
// <a href=".../xem-phim/{slug}-tap-N-{epid}.html" class="aim-ep-btn..." data-id="{epid}" data-no="{N}">
// embed = link trang xem tập; lúc phát mới mở ra lấy server "AHS" (mở, không mã hoá)
// rồi lấy M3U8_URL trong trang đó. Server "HY" là Abyss (mã hoá) -> bỏ qua.
static int animehay_detail(const char *slug, MovieDetail *out) {
    NetBuffer b;
    if (fetch(slug, NULL, &b) != 0) return -1;
    fill_common(b.data, slug, out);

    static EpTmp eps[MAX_EPISODES];
    int n = 0;
    const char *p = b.data;
    while ((p = strstr(p, "aim-ep-btn")) != NULL && n < MAX_EPISODES) {
        const char *ts = p; while (ts > b.data && *ts != '<') ts--;
        const char *te = strchr(p, '>');
        if (!te) break;
        char href[512] = "", noS[16] = "";
        attr_in(ts, te, "href", href, sizeof(href));
        attr_in(ts, te, "data-no", noS, sizeof(noS));
        p = te;
        if (!href[0]) continue;
        int no = atoi(noS);
        if (no <= 0) continue;
        int dup = 0;
        for (int i = 0; i < n; i++) if (eps[i].no == no) { dup = 1; break; }
        if (dup) continue;
        eps[n].no = no;
        snprintf(eps[n].href, sizeof(eps[n].href), "%s", href);
        n++;
    }
    net_buffer_free(&b);
    if (n == 0) { net_log("[scrape] AnimeHay: khong thay tap trong %s", slug); return -1; }
    add_server(out, "AnimeHay", eps, n);
    snprintf(out->current_episode, sizeof(out->current_episode), "%d tập", n);
    return 0;
}

// SieuTamPhim: trang /xem-phim/{slug}/ có nút "Xem Phim" (class="watch-movie") trỏ tới
// tap-1-{server}. Trang xem tập có danh sách server (server-dropdown-item, href tap-1-{server})
// và danh sách tập (ep-card-item, data-ep="N", href đầy đủ cho server đang chọn).
// Server "HX" (href chứa -hx-server) đi qua short.ink -> Hydrax/Abyss (mã hoá) -> bỏ qua,
// chỉ dùng server khác (vd "KP", link m3u8 mở, xem scrape_resolve).
static int sieutamphim_pick_watch_page(NetBuffer *first, const char *first_url, char *chosen_url, size_t chosen_sz) {
    if (!strstr(first_url, "-hx-server")) { snprintf(chosen_url, chosen_sz, "%s", first_url); return 1; }
    const char *p = strstr(first->data, "server-dropdown-item");
    while (p) {
        const char *ts = p; while (ts > first->data && *ts != '<') ts--;
        const char *te = strchr(p, '>');
        if (!te) break;
        char href[512] = "";
        attr_in(ts, te, "href", href, sizeof(href));
        if (href[0] && !strstr(href, "-hx-server")) { snprintf(chosen_url, chosen_sz, "%s", href); return 1; }
        p = strstr(te, "server-dropdown-item");
    }
    return 0;
}

static int sieutamphim_detail(const char *url, MovieDetail *out) {
    NetBuffer b;
    if (fetch(url, NULL, &b) != 0) return -1;
    fill_common(b.data, url, out);

    char watch[512] = "";
    const char *wm = strstr(b.data, "watch-movie");
    if (wm) {
        const char *a = strstr(wm, "<a href=\"");
        if (a) { const char *te = strchr(a, '>'); if (te) attr_in(a, te, "href", watch, sizeof(watch)); }
    }
    net_buffer_free(&b);
    if (!watch[0]) { net_log("[scrape] SieuTamPhim: khong thay nut Xem Phim trong %s", url); return -1; }

    NetBuffer w;
    if (fetch(watch, NULL, &w) != 0) return -1;
    char chosen[512] = "";
    int have = sieutamphim_pick_watch_page(&w, watch, chosen, sizeof(chosen));
    if (!have) { net_buffer_free(&w); net_log("[scrape] SieuTamPhim: chi co server Hydrax (HX) trong %s -> bo qua", watch); return -1; }

    NetBuffer w2;
    int have_w2 = 0;
    const char *epdata = w.data;
    if (strcmp(chosen, watch) != 0) {
        net_buffer_free(&w);
        if (fetch(chosen, NULL, &w2) != 0) return -1;
        epdata = w2.data;
        have_w2 = 1;
    }

    static EpTmp eps[MAX_EPISODES];
    int n = 0;
    const char *p = epdata;
    while ((p = strstr(p, "ep-card-item")) != NULL && n < MAX_EPISODES) {
        const char *ts = p; while (ts > epdata && *ts != '<') ts--;
        const char *te = strchr(p, '>');
        if (!te) break;
        char href[512] = "", noS[16] = "";
        attr_in(ts, te, "href", href, sizeof(href));
        attr_in(ts, te, "data-ep", noS, sizeof(noS));
        p = te;
        if (!href[0]) continue;
        int no = atoi(noS);
        if (no <= 0 && noS[0]) no = n + 1;       // phim lẻ: data-ep="Full" (không phải số) -> coi là tập 1
        if (no <= 0) continue;
        int dup = 0;
        for (int i = 0; i < n; i++) if (eps[i].no == no) { dup = 1; break; }
        if (dup) continue;
        eps[n].no = no;
        snprintf(eps[n].href, sizeof(eps[n].href), "%s", href);
        n++;
    }
    if (have_w2) net_buffer_free(&w2); else net_buffer_free(&w);
    if (n == 0) { net_log("[scrape] SieuTamPhim: khong thay tap trong %s", chosen); return -1; }
    add_server(out, "SieuTamPhim", eps, n);
    snprintf(out->current_episode, sizeof(out->current_episode), "%d tập", n);
    return 0;
}

int scrape_detail(const char *base, const char *slug, MovieDetail *out) {
    (void)base;
    memset(out, 0, sizeof(*out));
    ScKind k = kind_of(slug);
    if (k == SC_NONE) k = kind_of(base);
    int rc;
    switch (k) {
        case SC_HHTQ:        rc = hhtq_detail(slug, out); break;
        case SC_PHIMBOM:     rc = phimbom_detail(slug, out); break;
        case SC_ANIMEHAY:    rc = animehay_detail(slug, out); break;
        case SC_SIEUTAMPHIM: rc = sieutamphim_detail(slug, out); break;
        default:             rc = yan_detail(slug, out); break;
    }
    if (rc != 0) net_log("[scrape] khong doc duoc chi tiet %s", slug);
    return rc;
}

// ---------------------------------------------------------------- link video lúc phát
static int dailymotion_m3u8(const char *player_url, char *out, size_t n) {
    char id[64] = "";
    const char *v = strstr(player_url, "video=");
    if (v) v += 6; else if ((v = strstr(player_url, "/video/")) != NULL) v += 7;
    if (!v) return 0;
    size_t i = 0;
    while (v[i] && isalnum((unsigned char)v[i]) && i + 1 < sizeof(id)) { id[i] = v[i]; i++; }
    id[i] = '\0';
    if (!id[0]) return 0;
    char url[256];
    snprintf(url, sizeof(url), "https://www.dailymotion.com/player/metadata/video/%s", id);
    NetBuffer b;
    if (fetch(url, "https://www.dailymotion.com/", &b) != 0) return 0;
    int ok = 0;
    json_error_t je;
    json_t *root = json_loads(b.data, 0, &je);
    if (root) {
        json_t *auto_ = json_object_get(json_object_get(root, "qualities"), "auto");
        json_t *u = json_object_get(json_array_get(auto_, 0), "url");
        if (json_is_string(u)) { snprintf(out, n, "%s", json_string_value(u)); ok = 1; }
        else net_log("[scrape] Dailymotion %s: khong co link (video bi xoa/chan?)", id);
        json_decref(root);
    }
    net_buffer_free(&b);
    return ok;
}

// archive.org: trang /embed/ID -> lấy file .mp4 lớn nhất qua API /metadata/ID -> link /download/
static void path_enc(const char *s, char *o, size_t n) {
    size_t j = 0;
    for (; *s && j + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == ' ') { o[j++] = '%'; o[j++] = '2'; o[j++] = '0'; }
        else if (c == '#' || c == '?' || c == '%') j += (size_t)snprintf(o + j, n - j, "%%%02X", c);
        else o[j++] = (char)c;
    }
    o[j] = '\0';
}

static int archive_org_mp4(const char *embed_url, char *out, size_t n) {
    const char *p = strstr(embed_url, "/embed/");
    if (!p) return 0;
    char id[256];
    snprintf(id, sizeof(id), "%s", p + 7);
    char *q = strpbrk(id, "/?#");
    if (q) *q = '\0';
    char meta[400];
    snprintf(meta, sizeof(meta), "https://archive.org/metadata/%s", id);
    NetBuffer b;
    if (fetch(meta, NULL, &b) != 0) return 0;
    int ok = 0;
    json_error_t je;
    json_t *root = json_loads(b.data, 0, &je);
    if (root) {
        json_t *files = json_object_get(root, "files");
        const char *best = NULL;
        unsigned long long bestsize = 0;
        for (size_t i = 0; i < json_array_size(files); i++) {
            json_t *f = json_array_get(files, i);
            const char *name = json_string_value(json_object_get(f, "name"));
            if (!name) continue;
            size_t L = strlen(name);
            if (L < 5 || strcasecmp(name + L - 4, ".mp4") != 0) continue;   // chỉ file .mp4
            if (strstr(name, ".thumbs/")) continue;
            const char *sz = json_string_value(json_object_get(f, "size"));
            unsigned long long sv = sz ? strtoull(sz, NULL, 10) : 0;
            if (!best || sv > bestsize) { best = name; bestsize = sv; }   // file lớn nhất = phim đầy đủ
        }
        if (best) {
            char ide[300], fe[400];
            path_enc(id, ide, sizeof(ide));
            path_enc(best, fe, sizeof(fe));
            snprintf(out, n, "https://archive.org/download/%s/%s", ide, fe);
            ok = 1;
        }
        json_decref(root);
    }
    net_buffer_free(&b);
    return ok;
}

static int hhtq_resolve(const char *page, char *out, size_t n, char *ref, size_t rn) {
    NetBuffer b;
    char org[256];
    origin_of(page, org, sizeof(org));
    if (fetch(page, org, &b) != 0) return 0;
    int ok = 0;
    const char *p = strstr(b.data, "player_aaaa=");
    if (p) {
        p = strchr(p, '{');
        const char *e = p ? strstr(p, "</script>") : NULL;
        if (p && e) {
            while (e > p && *e != '}') e--;
            json_error_t je;
            json_t *root = json_loadb(p, (size_t)(e - p + 1), 0, &je);
            const char *u = root ? json_string_value(json_object_get(root, "url")) : NULL;
            if (u && strstr(u, "archive.org/embed/")) {
                ok = archive_org_mp4(u, out, n);          // kho mở, link mp4 thẳng
                if (ok && ref) ref[0] = '\0';
            } else if (u && strstr(u, "dailymotion")) {
                ok = dailymotion_m3u8(u, out, n);
                if (ok && ref) snprintf(ref, rn, "https://www.dailymotion.com/");
            } else if (u && (strstr(u, ".m3u8") || strstr(u, ".mp4"))) {
                snprintf(out, n, "%s", u); ok = 1;
                if (ref) snprintf(ref, rn, "%s/", org);
            } else {
                net_log("[scrape] HHTQ: server nay dung trinh phat khong ho tro (%s) -> doi server (L/R)", u ? u : "?");
            }
            if (root) json_decref(root);
        }
    }
    net_buffer_free(&b);
    return ok;
}

static int yan_resolve(const char *page, char *out, size_t n, char *ref, size_t rn) {
    NetBuffer b;
    char org[256];
    origin_of(page, org, sizeof(org));
    if (fetch(page, org, &b) != 0) return 0;
    int ok = 0;
    // các nút server: data-src="https://.../xxx.m3u8" (thật ra là trang player; luồng ở /stream)
    const char *p = b.data;
    while ((p = strstr(p, "data-src=\"")) != NULL) {
        p += 10;
        const char *q = strchr(p, '"');
        if (!q) break;
        size_t l = (size_t)(q - p);
        if (l < n - 8 && memmem(p, l, ".m3u8", 5) && !strncmp(p, "http", 4)) {
            memcpy(out, p, l); out[l] = '\0';
            if (!strstr(out, "/stream")) strcat(out, "/stream");
            ok = 1;
            break;
        }
        p = q;
    }
    net_buffer_free(&b);
    if (ok && ref) snprintf(ref, rn, "%s/", org);
    if (!ok) net_log("[scrape] YanHH3D: khong thay link m3u8 trong %s", page);
    return ok;
}

// PhimBom: embed đã LÀ link ajax/server/load, GET thẳng và đọc "file: "..."" trong JS trả về
static int phimbom_resolve(const char *page, char *out, size_t n, char *ref, size_t rn) {
    NetBuffer b;
    if (fetch(page, NULL, &b) != 0) return 0;
    int ok = 0;
    const char *p = strstr(b.data, "file:");
    if (p) {
        p = strchr(p, '"');
        if (p) {
            p++;
            const char *q = strchr(p, '"');
            if (q && (size_t)(q - p) < n) { memcpy(out, p, (size_t)(q - p)); out[q - p] = '\0'; ok = 1; }
        }
    }
    net_buffer_free(&b);
    if (ok && ref) ref[0] = '\0';
    if (!ok) net_log("[scrape] PhimBom: khong thay m3u8 trong %s", page);
    return ok;
}

// AnimeHay: embed = trang xem tập -> tìm server "AHS" (mở) -> mở trang đó -> lấy M3U8_URL
static int animehay_resolve(const char *page, char *out, size_t n, char *ref, size_t rn) {
    NetBuffer b;
    if (fetch(page, NULL, &b) != 0) return 0;
    char embed[512] = "";
    const char *p = strstr(b.data, "'AHS': '");
    if (p) {
        p += 8;
        const char *q = strchr(p, '\'');
        if (q && (size_t)(q - p) < sizeof(embed)) { memcpy(embed, p, (size_t)(q - p)); embed[q - p] = '\0'; }
    }
    net_buffer_free(&b);
    if (!embed[0]) { net_log("[scrape] AnimeHay: khong co server mo (AHS) trong %s (co the chi co Abyss)", page); return 0; }

    NetBuffer e;
    if (fetch(embed, NULL, &e) != 0) return 0;
    int ok = 0;
    const char *m = strstr(e.data, "M3U8_URL");
    if (m) {
        m = strchr(m, '"');
        if (m) {
            m++;
            const char *me = strchr(m, '"');
            if (me && (size_t)(me - m) < n) { memcpy(out, m, (size_t)(me - m)); out[me - m] = '\0'; ok = 1; }
        }
    }
    net_buffer_free(&e);
    if (ok && ref) ref[0] = '\0';
    if (!ok) net_log("[scrape] AnimeHay: khong thay M3U8_URL trong %s", embed);
    return ok;
}

// base64 chuẩn (giải mã) + ROT13, dùng để gỡ link video của SieuTamPhim
// (trang JS mã hoá embed.php bằng base64, rồi embed.php trả m3u8 thật qua
// base64(rot13(url)) trong <meta name="player-payload" content="...">).
static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static void b64_decode(const char *in, char *out, size_t outsz) {
    size_t j = 0;
    int vals[4], vi = 0;
    for (const char *p = in; *p && *p != '=' && j + 3 < outsz; p++) {
        int v = b64_val(*p);
        if (v < 0) continue;
        vals[vi++] = v;
        if (vi == 4) {
            out[j++] = (char)((vals[0] << 2) | (vals[1] >> 4));
            out[j++] = (char)((vals[1] << 4) | (vals[2] >> 2));
            out[j++] = (char)((vals[2] << 6) | vals[3]);
            vi = 0;
        }
    }
    if (vi >= 2 && j + 1 < outsz) {
        out[j++] = (char)((vals[0] << 2) | (vals[1] >> 4));
        if (vi >= 3 && j + 1 < outsz) out[j++] = (char)((vals[1] << 4) | (vals[2] >> 2));
    }
    out[j] = '\0';
}

static void rot13_decode(char *s) {
    for (; *s; s++) {
        if (*s >= 'a' && *s <= 'z') *s = (char)('a' + (*s - 'a' + 13) % 26);
        else if (*s >= 'A' && *s <= 'Z') *s = (char)('A' + (*s - 'A' + 13) % 26);
    }
}

// embed = trang xem tập. Trang này có biến JS "encodedUrl" (base64 của đường dẫn
// embed.php?url=TOKEN cùng origin). Mở embed.php đó ra, lấy <meta name="player-payload"
// content="..."> rồi giải mã base64+rot13 để ra link m3u8 thật. Nếu kết quả là
// short.ink/abysscdn/hydrax (Hydrax/Abyss qua link rút gọn) thì bỏ qua, không trả về.
static int sieutamphim_resolve(const char *page, char *out, size_t n, char *ref, size_t rn) {
    NetBuffer b;
    if (fetch(page, NULL, &b) != 0) return 0;
    char rel[512] = "";
    const char *p = strstr(b.data, "encodedUrl = \"");
    if (p) {
        p += 14;
        const char *q = strchr(p, '"');
        if (q) {
            char tmp[700];
            size_t l = (size_t)(q - p);
            if (l >= sizeof(tmp)) l = sizeof(tmp) - 1;
            memcpy(tmp, p, l); tmp[l] = '\0';
            b64_decode(tmp, rel, sizeof(rel));
        }
    }
    net_buffer_free(&b);
    if (!rel[0]) { net_log("[scrape] SieuTamPhim: khong thay encodedUrl trong %s", page); return 0; }

    char org[256], embed_url[800];
    origin_of(page, org, sizeof(org));
    absolutize(org, rel, embed_url, sizeof(embed_url));

    NetBuffer e;
    if (fetch(embed_url, page, &e) != 0) return 0;
    char payload[700] = "";
    const char *mp = strstr(e.data, "name=\"player-payload\"");
    if (mp) {
        const char *ts = mp; while (ts > e.data && *ts != '<') ts--;
        const char *te = strchr(mp, '>');
        if (te) attr_in(ts, te, "content", payload, sizeof(payload));
    }
    net_buffer_free(&e);
    if (!payload[0]) { net_log("[scrape] SieuTamPhim: khong thay player-payload trong %s", embed_url); return 0; }

    char decoded[700] = "";
    b64_decode(payload, decoded, sizeof(decoded));
    rot13_decode(decoded);
    if (!decoded[0]) return 0;
    if (strstr(decoded, "short.ink") || strstr(decoded, "abysscdn") || strstr(decoded, "hydrax")) {
        net_log("[scrape] SieuTamPhim: link tra ve la Hydrax/rut gon (%s) -> bo qua", decoded);
        return 0;
    }
    // Vai phim tra ve link khong phai m3u8/mp4 truc tiep ma la 1 trang embed KHAC:
    // - bysewihe.com: domain lap lai lien tuc qua 1 sub-domain random khac (vd
    //   fpgvjbo5k8c8rd.org) kem script "pow" (proof-of-work) chong bot truoc khi lo link
    //   that -> cung 1 kieu CDN nguy trang nhu Hydrax/Abyss, khong dung tay vao.
    // - blogger.com/video.g: can phien dang nhap Google + chay JS cua Blogger de doi lay
    //   link googlevideo.com co chu ky rieng -> ngoai kha nang cua scraper HTML don gian.
    // Ca 2 truong hop nay bo qua o day cho sach (log ro + tra ve 0) thay vi dua thang
    // trang HTML cho mpv (mpv se bao loi kho hieu "unrecognized file format").
    if (strstr(decoded, "bysewihe.com") || strstr(decoded, "blogger.com/video.g") || strstr(decoded, "/video.g?")) {
        net_log("[scrape] SieuTamPhim: server dung embed khong giai ma duoc (%s) -> bo qua", decoded);
        return 0;
    }
    snprintf(out, n, "%s", decoded);
    if (ref) ref[0] = '\0';
    return 1;
}

int scrape_resolve(const char *page, char *out, size_t n, char *ref_out, size_t ref_size) {
    out[0] = '\0';
    switch (kind_of(page)) {
        case SC_HHTQ:        return hhtq_resolve(page, out, n, ref_out, ref_size);
        case SC_PHIMBOM:     return phimbom_resolve(page, out, n, ref_out, ref_size);
        case SC_ANIMEHAY:    return animehay_resolve(page, out, n, ref_out, ref_size);
        case SC_YAN:         return yan_resolve(page, out, n, ref_out, ref_size);
        case SC_SIEUTAMPHIM: return sieutamphim_resolve(page, out, n, ref_out, ref_size);
        default: return 0;
    }
}
