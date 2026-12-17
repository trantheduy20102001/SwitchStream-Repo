// Onflix (onflix.lat): trang Next.js (App Router) client-render bằng JS -> libcurl đọc HTML thường
// sẽ không thấy nội dung (danh sách phim nạp bằng fetch() phía JS).
// Giải pháp dùng 2 nguồn dữ liệu KHÁC NHAU của chính trang này:
//  1) Danh sách/tìm kiếm: trang có sẵn 1 API JSON mở, không mã hoá, không cần đăng nhập, tại
//     "k8s.onflixcdn.com/api/movies" (và "/api/search?q=..."). Đây là API thật của trang, lấy được
//     y hệt dữ liệu trang chủ hiển thị.
//  2) Chi tiết + link xem: trang chi tiết (/phim/{slug}) cũng là SPA nên không có mô tả/diễn viên
//     dạng text thường, nhưng CÓ 1 link "<a href=.../xem-phim/{slug}/...">" (tập đầu tiên) render
//     sẵn trong HTML (không cần JS). Mở tiếp trang "xem phim" đó thì toàn bộ danh sách server + tập
//     kèm link m3u8 (đã phát hiện: link m3u8 thật ra là qua proxy "ss.onflixstream.site/playlist?url=
//     <base64 link gốc>") được Next.js nhúng sẵn trong HTML dưới dạng JSON đã escape, nằm trong các
//     thẻ <script>self.__next_f.push([1,"...."])</script> (cơ chế "RSC flight" của Next.js dùng để
//     client hydrate lại mà không phải gọi API lần 2) -> bóc chuỗi này ra là có NGAY link m3u8 của
//     MỌI server + MỌI tập trong 1 lần tải trang, không cần giả JS, không cần gọi lại cho từng tập.
//
// Lưu ý: "ss.onflixstream.site" không kiểm tra được từ môi trường investigate (bị proxy mạng ở đây
// chặn, không liên quan tới mạng thật của máy Switch) -> cần người dùng thử phát thật trên máy, nếu
// không phát được thì gửi lại net.log/mpv.log để kiểm tra tiếp (có thể cần Referer, hoặc chặn theo
// vùng/IP).
#include "onflix.h"
#include "net.h"
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define ONFLIX_API "https://k8s.onflixcdn.com/api"

int onflix_handles(const char *base) { return base && strstr(base, "onflix.lat") != NULL; }

// ---------------------------------------------------------------- tiện ích chung
static void set_str(char *dst, size_t n, json_t *obj, const char *key) {
    dst[0] = '\0';
    if (!obj) return;
    json_t *v = json_object_get(obj, key);
    if (!v) return;
    if (json_is_string(v)) snprintf(dst, n, "%s", json_string_value(v));
    else if (json_is_integer(v)) snprintf(dst, n, "%lld", (long long)json_integer_value(v));
    else if (json_is_real(v)) snprintf(dst, n, "%g", json_real_value(v));
}

static int get_int(json_t *obj, const char *key) {
    json_t *v = obj ? json_object_get(obj, key) : NULL;
    return v ? (int)json_integer_value(v) : 0;
}

static void url_enc(const char *s, char *out, size_t n) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (; *s && j + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[j++] = (char)c;
        else if (c == ' ') out[j++] = '+';
        else { out[j++] = '%'; out[j++] = hex[(c >> 4) & 0xF]; out[j++] = hex[c & 0xF]; }
    }
    out[j] = '\0';
}

// ---------------------------------------------------------------- danh sách / tìm kiếm (API JSON)
static void fill_summary(json_t *item, MovieSummary *m) {
    memset(m, 0, sizeof(*m));
    set_str(m->name, sizeof(m->name), item, "title");
    set_str(m->original_name, sizeof(m->original_name), item, "original_title");
    set_str(m->slug, sizeof(m->slug), item, "slug");
    set_str(m->poster_url, sizeof(m->poster_url), item, "poster_url");
    set_str(m->thumb_url, sizeof(m->thumb_url), item, "thumb_url");
    if (!m->thumb_url[0]) snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", m->poster_url);
    set_str(m->quality, sizeof(m->quality), item, "quality");
    set_str(m->language, sizeof(m->language), item, "lang");
    set_str(m->current_episode, sizeof(m->current_episode), item, "episode_current");
}

static int fetch_list_api(const char *url, int page, MovieListPage *out) {
    memset(out, 0, sizeof(*out));
    NetBuffer buf;
    if (net_get(url, &buf) != 0) { net_log("[onflix] danh sach loi mang: %s", url); net_buffer_free(&buf); return -1; }
    json_error_t jerr;
    json_t *root = json_loads(buf.data, 0, &jerr);
    if (!root) { net_log("[onflix] danh sach khong phai JSON (%d byte): %.80s | %s", (int)buf.size, buf.data, url); net_buffer_free(&buf); return -1; }
    net_buffer_free(&buf);
    json_t *data = json_object_get(root, "data");
    if (!json_is_array(data)) { net_log("[onflix] danh sach thieu mang data: %s", url); json_decref(root); return -1; }
    size_t n = json_array_size(data);
    for (size_t i = 0; i < n && out->item_count < MAX_ITEMS_PER_PAGE; i++) {
        fill_summary(json_array_get(data, i), &out->items[out->item_count]);
        if (out->items[out->item_count].slug[0]) out->item_count++;
    }
    json_t *pg = json_object_get(root, "pagination");
    out->current_page = page;
    out->total_page = pg ? get_int(pg, "total_pages") : (out->item_count > 0 ? page + 1 : page);
    out->total_items = pg ? get_int(pg, "total_items") : out->item_count;
    json_decref(root);
    if (out->item_count == 0) net_log("[onflix] danh sach rong (%d muc, page %d): %s", (int)n, page, url);
    return out->item_count > 0 ? 0 : -1;
}

int onflix_list(const char *base, const char *path, int page, MovieListPage *out) {
    (void)base;
    char url[640];
    // API that: phim-bo / phim-le loc theo "type"; the loai khac (hoat-hinh, tv-shows...) loc theo "category" (slug)
    const char *cat = NULL;
    if (path) {
        cat = strstr(path, "danh-sach/");
        if (cat) cat += strlen("danh-sach/");
        else { cat = strstr(path, "the-loai/"); if (cat) cat += strlen("the-loai/"); }
    }
    if (cat && cat[0]) {
        char enc[200];
        url_enc(cat, enc, sizeof(enc));
        const char *key = (strcmp(cat, "phim-bo") == 0 || strcmp(cat, "phim-le") == 0) ? "type" : "category";
        snprintf(url, sizeof(url), ONFLIX_API "/movies?limit=%d&page=%d&%s=%s", MAX_ITEMS_PER_PAGE, page, key, enc);
    } else {
        snprintf(url, sizeof(url), ONFLIX_API "/movies?limit=%d&page=%d", MAX_ITEMS_PER_PAGE, page);
    }
    return fetch_list_api(url, page, out);
}

int onflix_search(const char *base, const char *keyword, int page, MovieListPage *out) {
    (void)base;
    char enc[400], url[768];
    url_enc(keyword, enc, sizeof(enc));
    snprintf(url, sizeof(url), ONFLIX_API "/search?q=%s&limit=%d&page=%d", enc, MAX_ITEMS_PER_PAGE, page);
    return fetch_list_api(url, page, out);
}

// ---------------------------------------------------------------- chi tiết + link xem (RSC flight)
// Nối toàn bộ nội dung các đoạn <script>self.__next_f.push([1,"...."])</script> trong HTML lại
// thành MỘT chuỗi JS đã giải mã (un-escape \" \\ \/ \n \t \uXXXX). Next.js có thể chia 1 khối dữ
// liệu dài ra nhiều lần push() liên tiếp -> nối hết lại rồi mới tìm/parse JSON sẽ chắc ăn hơn là
// chỉ đọc 1 đoạn push() đơn lẻ (đã gặp trường hợp bị cắt giữa chừng khi chỉ đọc 1 đoạn).
static char *decode_all_next_f(const char *html) {
    const char *tag = "self.__next_f.push([1,\"";
    size_t taglen = strlen(tag);
    size_t cap = 65536, len = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    const char *p = html;
    while ((p = strstr(p, tag)) != NULL) {
        const char *cs = p + taglen;
        const char *q = cs;
        while (*q) {
            if (*q == '\\' && q[1]) { q += 2; continue; }
            if (*q == '"') break;
            q++;
        }
        if (!*q) break;
        size_t raw_len = (size_t)(q - cs);
        if (len + raw_len + 16 > cap) {
            cap = (len + raw_len + 16) * 2;
            char *grown = realloc(out, cap);
            if (!grown) { free(out); return NULL; }
            out = grown;
        }
        size_t j = len;
        for (size_t i = 0; i < raw_len; i++) {
            char c = cs[i];
            if (c == '\\' && i + 1 < raw_len) {
                char nx = cs[i + 1];
                if (nx == '"') { out[j++] = '"'; i++; }
                else if (nx == '\\') { out[j++] = '\\'; i++; }
                else if (nx == '/') { out[j++] = '/'; i++; }
                else if (nx == 'n') { out[j++] = '\n'; i++; }
                else if (nx == 't') { out[j++] = '\t'; i++; }
                else if (nx == 'r') { i++; }
                else if (nx == 'u' && i + 5 < raw_len) {
                    char hex[5] = { cs[i+2], cs[i+3], cs[i+4], cs[i+5], 0 };
                    unsigned cp = (unsigned)strtoul(hex, NULL, 16);
                    if (cp < 0x80) out[j++] = (char)cp;
                    else if (cp < 0x800) { out[j++] = (char)(0xC0 | (cp >> 6)); out[j++] = (char)(0x80 | (cp & 0x3F)); }
                    else { out[j++] = (char)(0xE0 | (cp >> 12)); out[j++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[j++] = (char)(0x80 | (cp & 0x3F)); }
                    i += 5;
                } else { out[j++] = nx; i++; }
            } else {
                out[j++] = c;
            }
        }
        len = j;
        p = q + 1;
    }
    out[len] = '\0';
    return out;
}

// Tìm "episodes":[ ... ] (mảng cân bằng ngoặc vuông, có tính cả chuỗi bên trong) và parse bằng jansson
static json_t *extract_episodes_array(const char *s) {
    const char *k = strstr(s, "\"episodes\":");
    if (!k) return NULL;
    const char *b = strchr(k, '[');
    if (!b) return NULL;
    int depth = 0, in_str = 0, esc = 0;
    const char *p = b, *end = NULL;
    for (; *p; p++) {
        char c = *p;
        if (in_str) {
            if (esc) esc = 0;
            else if (c == '\\') esc = 1;
            else if (c == '"') in_str = 0;
            continue;
        }
        if (c == '"') { in_str = 1; continue; }
        if (c == '[') depth++;
        else if (c == ']') { depth--; if (depth == 0) { end = p; break; } }
    }
    if (!end) return NULL;
    size_t len = (size_t)(end - b + 1);
    char *buf = malloc(len + 1);
    if (!buf) return NULL;
    memcpy(buf, b, len);
    buf[len] = '\0';
    json_error_t jerr;
    json_t *arr = json_loads(buf, 0, &jerr);
    free(buf);
    return arr;
}

int onflix_detail(const char *base, const char *slug, MovieDetail *out) {
    memset(out, 0, sizeof(*out));
    snprintf(out->slug, sizeof(out->slug), "%s", slug);

    // 1) Metadata: lấy nhanh/sạch qua API JSON (không có mô tả/diễn viên, nhưng có đủ ảnh/tên/năm/...)
    char api_url[512];
    snprintf(api_url, sizeof(api_url), ONFLIX_API "/movies?slug=%s", slug);
    NetBuffer mbuf;
    if (net_get(api_url, &mbuf) == 0) {
        json_error_t jerr;
        json_t *root = json_loads(mbuf.data, 0, &jerr);
        if (root) {
            json_t *data = json_object_get(root, "data");
            // API co the bo qua tham so slug va tra ve danh sach chung -> phai chon dung phim theo slug
            json_t *item = NULL;
            if (json_is_array(data)) {
                size_t di, dn = json_array_size(data);
                for (di = 0; di < dn; di++) {
                    json_t *it = json_array_get(data, di);
                    json_t *sj = json_object_get(it, "slug");
                    if (json_is_string(sj) && strcmp(json_string_value(sj), slug) == 0) { item = it; break; }
                }
                if (!item) net_log("[onflix] API khong tra ve dung slug %s (%d muc)", slug, (int)dn);
            } else if (json_is_object(data)) {
                json_t *sj = json_object_get(data, "slug");
                if (json_is_string(sj) && strcmp(json_string_value(sj), slug) == 0) item = data;
            }
            if (item) {
                set_str(out->name, sizeof(out->name), item, "title");
                set_str(out->original_name, sizeof(out->original_name), item, "original_title");
                set_str(out->poster_url, sizeof(out->poster_url), item, "poster_url");
                set_str(out->thumb_url, sizeof(out->thumb_url), item, "thumb_url");
                if (!out->thumb_url[0]) snprintf(out->thumb_url, sizeof(out->thumb_url), "%s", out->poster_url);
                set_str(out->genres, sizeof(out->genres), item, "categories");
                set_str(out->year, sizeof(out->year), item, "year");
                set_str(out->quality, sizeof(out->quality), item, "quality");
                set_str(out->language, sizeof(out->language), item, "lang");
            }
            json_decref(root);
        }
    }
    net_buffer_free(&mbuf);

    // 2) Trang chi tiết: chỉ cần tìm href của tập đầu tiên (render sẵn, không cần JS) + mô tả qua
    //    thẻ <meta property="og:description"> (SEO nên luôn render tĩnh, khác với nội dung chính).
    char detail_url[512];
    snprintf(detail_url, sizeof(detail_url), "%s/phim/%s", base, slug);
    NetBuffer dbuf;
    char watch_path[256] = "";
    if (net_get(detail_url, &dbuf) == 0) {
        char needle[300];
        snprintf(needle, sizeof(needle), "/xem-phim/%s/", slug);
        const char *h = strstr(dbuf.data, needle);
        if (h) {
            const char *q = strchr(h, '"');
            size_t wl = q ? (size_t)(q - h) : strlen(h);
            if (wl >= sizeof(watch_path)) wl = sizeof(watch_path) - 1;
            memcpy(watch_path, h, wl);
            watch_path[wl] = '\0';
        }
        if (!out->name[0]) {
            const char *tk = "property=\"og:title\" content=\"";
            const char *tp = strstr(dbuf.data, tk);
            if (tp) { tp += strlen(tk); const char *te = strchr(tp, '"');
                if (te) { size_t tl = (size_t)(te - tp); if (tl >= sizeof(out->name)) tl = sizeof(out->name) - 1; memcpy(out->name, tp, tl); out->name[tl] = '\0'; } }
        }
        if (!out->poster_url[0]) {
            const char *ik = "property=\"og:image\" content=\"";
            const char *ip = strstr(dbuf.data, ik);
            if (ip) { ip += strlen(ik); const char *ie = strchr(ip, '"');
                if (ie) { size_t il = (size_t)(ie - ip); if (il >= sizeof(out->poster_url)) il = sizeof(out->poster_url) - 1; memcpy(out->poster_url, ip, il); out->poster_url[il] = '\0';
                          snprintf(out->thumb_url, sizeof(out->thumb_url), "%s", out->poster_url); } }
        }
        const char *og_key = "property=\"og:description\" content=\"";
        const char *og = strstr(dbuf.data, og_key);
        if (og) {
            og += strlen(og_key);
            const char *qe = strchr(og, '"');
            if (qe) {
                size_t dl = (size_t)(qe - og);
                if (dl >= sizeof(out->description)) dl = sizeof(out->description) - 1;
                memcpy(out->description, og, dl);
                out->description[dl] = '\0';
            }
        }
    }
    net_buffer_free(&dbuf);
    if (!watch_path[0]) {
        // Không có tập nào (phim "Sắp chiếu"): vẫn hiện thông tin phim, chỉ là chưa có gì để xem
        if (out->name[0]) { snprintf(out->current_episode, sizeof(out->current_episode), "Chưa có tập (sắp chiếu)"); return 0; }
        net_log("[onflix] khong tim duoc tap nao trong %s", detail_url);
        return -1;
    }

    // 3) Trang xem phim: bóc JSON "episodes" nhúng sẵn -> có link m3u8 của MỌI server + MỌI tập.
    char watch_url[560];
    snprintf(watch_url, sizeof(watch_url), "%s%s", base, watch_path);
    NetBuffer wbuf;
    if (net_get(watch_url, &wbuf) != 0) { net_log("[onflix] khong tai duoc trang xem: %s", watch_url); net_buffer_free(&wbuf); return -1; }
    char *full = decode_all_next_f(wbuf.data);
    int wsize = (int)wbuf.size;
    net_buffer_free(&wbuf);
    if (!full) return -1;
    json_t *eps = extract_episodes_array(full);
    free(full);
    if (!eps || !json_is_array(eps)) { net_log("[onflix] khong boc duoc episodes (%d byte): %s", wsize, watch_url); if (eps) json_decref(eps); return -1; }

    size_t n = json_array_size(eps);
    for (size_t i = 0; i < n && out->server_count < MAX_EPISODE_SERVERS; ) {
        json_t *e0 = json_array_get(eps, i);
        char sname[64];
        set_str(sname, sizeof(sname), e0, "server_name");
        EpisodeServer *sv = &out->servers[out->server_count];
        memset(sv, 0, sizeof(*sv));
        snprintf(sv->server_name, sizeof(sv->server_name), "%s", sname[0] ? sname : "Onflix");
        for (; i < n && sv->item_count < MAX_EPISODES; i++) {
            json_t *e = json_array_get(eps, i);
            char cur[64];
            set_str(cur, sizeof(cur), e, "server_name");
            if (strcmp(cur, sname) != 0) break;
            char epname[32] = "";
            set_str(epname, sizeof(epname), e, "name");
            char m3u8[512] = "", embed[512] = "";
            set_str(m3u8, sizeof(m3u8), e, "link_m3u8");
            set_str(embed, sizeof(embed), e, "link_embed");
            if (!m3u8[0] && !embed[0]) continue;
            EpisodeItem *it = &sv->items[sv->item_count++];
            memset(it, 0, sizeof(*it));
            snprintf(it->name, sizeof(it->name), "Tập %s", epname[0] ? epname : "?");
            snprintf(it->slug, sizeof(it->slug), "%s", epname[0] ? epname : "1");
            snprintf(it->m3u8, sizeof(it->m3u8), "%s", m3u8);
            snprintf(it->embed, sizeof(it->embed), "%s", embed);
        }
        if (sv->item_count > 0) out->server_count++;
    }
    json_decref(eps);
    if (out->server_count == 0) return -1;
    if (!out->name[0]) snprintf(out->name, sizeof(out->name), "%s", slug);
    snprintf(out->current_episode, sizeof(out->current_episode), "%d server", out->server_count);
    return 0;
}
