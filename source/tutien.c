// TuTienTV (api.tutien.com.vn): API JSON mở riêng, không mã hoá (xem repo.c KNOWN_SOURCES).
// Ảnh: đường dẫn tương đối "/thumbnail/..." -> ghép host ảnh riêng.
// Tập phim: trường m3u8Url2 là link m3u8 ĐẦY ĐỦ; m3u8Url là đường dẫn tương đối
// (ghép host "x3.tutien.com.vn") dùng khi không có m3u8Url2.
#include "tutien.h"
#include "net.h"
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define TUTIEN_IMG_HOST "https://img.tutien.com.vn"
#define TUTIEN_VID_HOST "https://x3.tutien.com.vn"

int tutien_handles(const char *base) { return base && strstr(base, "tutien.com.vn") != NULL; }

#define TUTIEN_MAX_AUDIO_TRACKS 4

// Đọc playlist.m3u8 "master" (link tập phim) và liệt kê các track âm thanh riêng
// (dòng "#EXT-X-MEDIA:TYPE=AUDIO,...,NAME="...") theo ĐÚNG thứ tự xuất hiện —
// thứ tự này khớp với số "aid" (1, 2, ...) mà mpv sẽ gán khi phát link này, nên
// dùng thẳng (track thứ i trong file -> aid = i+1) để ép chọn đúng track.
// Trả về số track tìm thấy (0 nếu không đọc được / không phải playlist có track riêng).
static int tutien_probe_audio_tracks(const char *m3u8_url, char names[][64], int max_tracks) {
    NetBuffer buf;
    if (net_get(m3u8_url, &buf) != 0) { net_buffer_free(&buf); return 0; }
    int n = 0;
    const char *p = buf.data;
    while (p && *p && n < max_tracks) {
        const char *line = strstr(p, "#EXT-X-MEDIA:");
        if (!line) break;
        const char *eol = strchr(line, '\n');
        size_t linelen = eol ? (size_t)(eol - line) : strlen(line);
        p = line + linelen;
        // Chỉ lấy dòng khai báo track AUDIO, bỏ qua SUBTITLES/VIDEO/CLOSED-CAPTIONS
        char linebuf[512];
        size_t cl = linelen < sizeof(linebuf) - 1 ? linelen : sizeof(linebuf) - 1;
        memcpy(linebuf, line, cl);
        linebuf[cl] = '\0';
        if (!strstr(linebuf, "TYPE=AUDIO")) continue;
        const char *name = strstr(linebuf, "NAME=\"");
        if (!name) continue;
        name += 6;
        const char *end = strchr(name, '"');
        if (!end) continue;
        size_t nl = (size_t)(end - name);
        if (nl >= sizeof(names[0])) nl = sizeof(names[0]) - 1;
        memcpy(names[n], name, nl);
        names[n][nl] = '\0';
        if (names[n][0]) n++;
    }
    net_buffer_free(&buf);
    return n;
}

static void set_str(char *dst, size_t n, json_t *obj, const char *key) {
    dst[0] = '\0';
    if (!obj) return;
    json_t *v = json_object_get(obj, key);
    if (!v) return;
    if (json_is_string(v)) snprintf(dst, n, "%s", json_string_value(v));
    else if (json_is_integer(v)) snprintf(dst, n, "%lld", (long long)json_integer_value(v));
    else if (json_is_real(v)) snprintf(dst, n, "%g", json_real_value(v));
}

static int get_bool(json_t *obj, const char *key) {
    json_t *v = obj ? json_object_get(obj, key) : NULL;
    return v && json_is_true(v);
}

static int get_int(json_t *obj, const char *key) {
    json_t *v = obj ? json_object_get(obj, key) : NULL;
    return v ? (int)json_integer_value(v) : 0;
}

// Ảnh dạng "/thumbnail/xxx.jpg" -> ghép host ảnh; đã là link đầy đủ thì giữ nguyên
static void set_img(char *dst, size_t n, json_t *obj, const char *key) {
    char tmp[512] = "";
    set_str(tmp, sizeof(tmp), obj, key);
    if (!tmp[0]) { dst[0] = '\0'; return; }
    if (strncmp(tmp, "http", 4) == 0) { snprintf(dst, n, "%s", tmp); return; }
    snprintf(dst, n, "%s%s%s", TUTIEN_IMG_HOST, tmp[0] == '/' ? "" : "/", tmp);
}

static void fill_summary(json_t *item, MovieSummary *m) {
    memset(m, 0, sizeof(*m));
    set_str(m->name, sizeof(m->name), item, "title");
    if (!m->name[0]) set_str(m->name, sizeof(m->name), item, "name");
    set_str(m->original_name, sizeof(m->original_name), item, "originalTitle");
    set_str(m->slug, sizeof(m->slug), item, "slug");
    // API tra ve "thumbnailUrl1" (anh ngang 1280x720) va "thumbnailUrl2" (anh doc 400x600,
    // dung lam poster) -> KHONG phai "thumbnail"/"poster" nhu code cu doan (do sai ten -> rong
    // -> app hien icon vo thay vi anh that).
    set_img(m->thumb_url, sizeof(m->thumb_url), item, "thumbnailUrl1");
    set_img(m->poster_url, sizeof(m->poster_url), item, "thumbnailUrl2");
    if (!m->poster_url[0]) snprintf(m->poster_url, sizeof(m->poster_url), "%s", m->thumb_url);

    int ep_no = 0;
    json_t *ep = json_object_get(item, "episode");
    if (ep) ep_no = get_int(ep, "episodeNumber");
    if (!ep_no) ep_no = get_int(item, "episodeNumber");
    if (get_bool(item, "complete")) {
        if (ep_no > 0) snprintf(m->current_episode, sizeof(m->current_episode), "Full (%d tập)", ep_no);
        else snprintf(m->current_episode, sizeof(m->current_episode), "Full");
    } else if (ep_no > 0) {
        snprintf(m->current_episode, sizeof(m->current_episode), "Tập %d", ep_no);
    }
}

// Mảng phim có thể nằm trần {"data":[...]}/{"success":true,"data":[...]} hoặc chính root là mảng
static json_t *extract_array(json_t *root) {
    if (json_is_array(root)) return root;
    json_t *data = json_object_get(root, "data");
    if (json_is_array(data)) return data;
    return NULL;
}

static int fetch_list(const char *url, int page, MovieListPage *out) {
    memset(out, 0, sizeof(*out));
    NetBuffer buf;
    if (net_get(url, &buf) != 0) { net_buffer_free(&buf); return -1; }
    json_error_t jerr;
    json_t *root = json_loads(buf.data, 0, &jerr);
    net_buffer_free(&buf);
    if (!root) return -1;
    json_t *arr = extract_array(root);
    if (!arr) { json_decref(root); return -1; }
    size_t n = json_array_size(arr);
    for (size_t i = 0; i < n && out->item_count < MAX_ITEMS_PER_PAGE; i++) {
        fill_summary(json_array_get(arr, i), &out->items[out->item_count]);
        if (out->items[out->item_count].slug[0]) out->item_count++;
    }
    json_decref(root);
    out->current_page = page;
    // API không trả tổng số trang: còn phim thì cho thử trang sau, hết thì dừng lại
    out->total_page = out->item_count > 0 ? page + 1 : (page > 1 ? page - 1 : page);
    out->total_items = out->item_count;
    return out->item_count > 0 ? 0 : -1;
}

int tutien_list(const char *base, const char *path, int page, MovieListPage *out) {
    char url[512];
    if (page < 1) page = 1;
    if (path && (strstr(path, "danh-sach") || strstr(path, "the-loai"))) {
        // Trang không phân trang riêng: chỉ có ở trang 1
        if (page > 1) { memset(out, 0, sizeof(*out)); out->current_page = page; out->total_page = page - 1; return 0; }
        snprintf(url, sizeof(url), "%s/rankings/views-weekly", base);
    } else {
        snprintf(url, sizeof(url), "%s/movies?page=%d", base, page);
    }
    return fetch_list(url, page, out);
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

int tutien_search(const char *base, const char *keyword, int page, MovieListPage *out) {
    char enc[400], url[768];
    url_enc(keyword, enc, sizeof(enc));
    snprintf(url, sizeof(url), "%s/search-movies?q=%s", base, enc);
    return fetch_list(url, page, out);
}

int tutien_detail(const char *base, const char *slug, MovieDetail *out) {
    memset(out, 0, sizeof(*out));
    char url[512];
    snprintf(url, sizeof(url), "%s/movie/%s", base, slug);
    NetBuffer buf;
    if (net_get(url, &buf) != 0) { net_buffer_free(&buf); return -1; }
    json_error_t jerr;
    json_t *root = json_loads(buf.data, 0, &jerr);
    net_buffer_free(&buf);
    if (!root) return -1;
    json_t *data = json_object_get(root, "data");
    if (!json_is_object(data)) data = root;

    set_str(out->name, sizeof(out->name), data, "title");
    set_str(out->original_name, sizeof(out->original_name), data, "originalTitle");
    snprintf(out->slug, sizeof(out->slug), "%s", slug);
    set_str(out->description, sizeof(out->description), data, "description");
    set_img(out->thumb_url, sizeof(out->thumb_url), data, "thumbnailUrl1");
    set_img(out->poster_url, sizeof(out->poster_url), data, "thumbnailUrl2");
    if (!out->poster_url[0]) snprintf(out->poster_url, sizeof(out->poster_url), "%s", out->thumb_url);
    snprintf(out->language, sizeof(out->language), "Vietsub / Thuyết minh");

    json_t *episodes = json_object_get(data, "episodes");
    if (json_is_array(episodes)) {
        size_t n = json_array_size(episodes);
        EpisodeServer *sv = &out->servers[0];
        memset(sv, 0, sizeof(*sv));
        snprintf(sv->server_name, sizeof(sv->server_name), "TuTienTV");
        for (size_t i = 0; i < n && sv->item_count < MAX_EPISODES; i++) {
            json_t *e = json_array_get(episodes, i);
            int no = get_int(e, "episodeNumber");
            char m3u8_2[512] = "", m3u8_rel[512] = "";
            set_str(m3u8_2, sizeof(m3u8_2), e, "m3u8Url2");
            set_str(m3u8_rel, sizeof(m3u8_rel), e, "m3u8Url");
            if (!m3u8_2[0] && !m3u8_rel[0]) continue;
            EpisodeItem *it = &sv->items[sv->item_count++];
            memset(it, 0, sizeof(*it));
            snprintf(it->name, sizeof(it->name), "Tập %d", no > 0 ? no : (int)(i + 1));
            snprintf(it->slug, sizeof(it->slug), "tap-%d", no > 0 ? no : (int)(i + 1));
            if (m3u8_2[0]) snprintf(it->m3u8, sizeof(it->m3u8), "%s", m3u8_2);
            else snprintf(it->m3u8, sizeof(it->m3u8), "%s%s%s", TUTIEN_VID_HOST, m3u8_rel[0] == '/' ? "" : "/", m3u8_rel);
        }
        if (sv->item_count > 0) {
            out->server_count = 1;
            snprintf(out->current_episode, sizeof(out->current_episode), "%d tập", sv->item_count);

            // TuTienTV nhúng chung nhiều track âm thanh (vd Vietsub/Thuyết minh) trong
            // CÙNG 1 link m3u8 (xem log mpv: "audio/track_0", "audio/track_1"), không
            // phải 2 server riêng như các nguồn khác. Dò track thật trong tập đầu tiên;
            // nếu có từ 2 track trở lên thì tách thành nhiều "server" giống hệt danh
            // sách tập, chỉ khác audio_track, để dùng lại UI đổi server (nút Y) có sẵn.
            // Dò lỗi/không có track riêng -> giữ nguyên 1 server như cũ (không đổi gì).
            char tnames[TUTIEN_MAX_AUDIO_TRACKS][64];
            int tn = tutien_probe_audio_tracks(sv->items[0].m3u8, tnames, TUTIEN_MAX_AUDIO_TRACKS);
            if (tn >= 2 && tn <= MAX_EPISODE_SERVERS) {
                for (int t = 0; t < tn; t++) {
                    EpisodeServer *dst = &out->servers[t];
                    if (t > 0) *dst = *sv;
                    snprintf(dst->server_name, sizeof(dst->server_name), "%s", tnames[t][0] ? tnames[t] : "TuTienTV");
                    for (int e = 0; e < dst->item_count; e++) dst->items[e].audio_track = t + 1;
                }
                out->server_count = tn;
            }
        }
    }
    json_decref(root);
    return out->server_count > 0 ? 0 : -1;
}
