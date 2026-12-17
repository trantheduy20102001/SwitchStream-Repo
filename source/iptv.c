// Nguồn IPTV / Xtream: đọc danh sách kênh .m3u (Xtream: link get.php?username=..&password=..&type=m3u_plus)
// base_url của nguồn có dạng "iptv:<link m3u>". Mỗi kênh hiện như 1 "phim" có 1 tập phát trực tiếp.
#include "iptv.h"
#include "net.h"
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    char name[128];
    char logo[256];
    char group[64];
    char url[512];
    char ref[200];
} Channel;

#define MAX_GROUPS 64

static Mutex g_mtx;
static int g_mtx_init;
static char g_loaded[600];          // link m3u đang có trong bộ nhớ
static Channel *g_ch;
static int g_n, g_cap;
static char g_groups[MAX_GROUPS][64];
static int g_ngroups;

int iptv_handles(const char *base) { return base && !strncmp(base, "iptv:", 5); }

static void lock(void) {
    if (!g_mtx_init) { mutexInit(&g_mtx); g_mtx_init = 1; }
    mutexLock(&g_mtx);
}

// giá trị attr="..." trong dòng #EXTINF
static void ext_attr(const char *line, const char *attr, char *out, size_t n) {
    out[0] = '\0';
    char key[40];
    snprintf(key, sizeof(key), "%s=\"", attr);
    const char *p = strstr(line, key);
    if (!p) return;
    p += strlen(key);
    const char *q = strchr(p, '"');
    if (!q) return;
    size_t l = (size_t)(q - p);
    if (l >= n) l = n - 1;
    memcpy(out, p, l);
    out[l] = '\0';
}

static void trim(char *s) {
    size_t l = strlen(s);
    while (l && (s[l - 1] == '\r' || s[l - 1] == ' ' || s[l - 1] == '\t')) s[--l] = '\0';
    size_t i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

static void add_group(const char *g) {
    for (int i = 0; i < g_ngroups; i++) if (!strcmp(g_groups[i], g)) return;
    if (g_ngroups < MAX_GROUPS) snprintf(g_groups[g_ngroups++], 64, "%s", g);
}

static void parse_m3u(char *text) {
    g_n = 0;
    g_ngroups = 0;
    Channel cur;
    int have = 0;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim(line);
        if (!line[0]) continue;
        if (!strncmp(line, "#EXTINF", 7)) {
            memset(&cur, 0, sizeof(cur));
            have = 1;
            ext_attr(line, "tvg-logo", cur.logo, sizeof(cur.logo));
            ext_attr(line, "group-title", cur.group, sizeof(cur.group));
            // tên kênh: sau dấu phẩy cuối cùng nằm ngoài dấu ngoặc kép
            const char *comma = NULL;
            int inq = 0;
            for (const char *p = line; *p; p++) {
                if (*p == '"') inq = !inq;
                else if (*p == ',' && !inq) comma = p;
            }
            if (comma) snprintf(cur.name, sizeof(cur.name), "%s", comma + 1);
            trim(cur.name);
            if (!cur.name[0]) ext_attr(line, "tvg-name", cur.name, sizeof(cur.name));
            if (!cur.group[0]) snprintf(cur.group, sizeof(cur.group), "Khác");
        } else if (!strncmp(line, "#EXTVLCOPT:http-referrer=", 25) || !strncmp(line, "#EXTVLCOPT:http-referer=", 24)) {
            if (have) snprintf(cur.ref, sizeof(cur.ref), "%s", strchr(line, '=') + 1);
        } else if (!strncmp(line, "#EXTGRP:", 8)) {
            if (have) { snprintf(cur.group, sizeof(cur.group), "%s", line + 8); trim(cur.group); }
        } else if (line[0] != '#') {
            if (!have) continue;
            have = 0;
            if (strncmp(line, "http", 4) != 0) continue;              // chỉ phát được link http/https
            // link có "|Referer=..." kiểu Kodi
            char *bar = strchr(line, '|');
            if (bar) {
                char *r = strstr(bar, "Referer=");
                if (!r) r = strstr(bar, "referer=");
                if (r && !cur.ref[0]) { snprintf(cur.ref, sizeof(cur.ref), "%s", r + 8); char *amp = strchr(cur.ref, '&'); if (amp) *amp = '\0'; }
                *bar = '\0';
            }
            snprintf(cur.url, sizeof(cur.url), "%s", line);
            if (!cur.name[0]) snprintf(cur.name, sizeof(cur.name), "Kênh %d", g_n + 1);
            if (g_n >= g_cap) {
                int nc = g_cap ? g_cap * 2 : 512;
                if (nc > 8000) nc = 8000;
                if (g_n >= nc) break;
                Channel *nb = realloc(g_ch, sizeof(Channel) * (size_t)nc);
                if (!nb) break;
                g_ch = nb;
                g_cap = nc;
            }
            g_ch[g_n++] = cur;
            add_group(cur.group);
        }
    }
}

// Nạp danh sách (giữ trong bộ nhớ, chỉ tải lại khi đổi nguồn). Gọi khi đã lock.
static int ensure_loaded(const char *base) {
    const char *url = base + 5;
    if (!strcmp(g_loaded, url) && g_n > 0) return 0;
    NetBuffer b;
    char err[96];
    if (net_get_timeout(url, &b, 30L, err, sizeof(err)) != 0) {
        net_buffer_free(&b);
        net_log("[iptv] khong tai duoc danh sach %s (%s)", url, err);
        return -1;
    }
    parse_m3u(b.data);
    net_buffer_free(&b);
    snprintf(g_loaded, sizeof(g_loaded), "%s", url);
    if (g_n == 0) net_log("[iptv] danh sach %s khong co kenh nao phat duoc", url);
    return g_n > 0 ? 0 : -1;
}

void iptv_reload(void) {
    lock();
    g_loaded[0] = '\0';
    mutexUnlock(&g_mtx);
}

static void fill_summary(int i, MovieSummary *m) {
    memset(m, 0, sizeof(*m));
    snprintf(m->name, sizeof(m->name), "%s", g_ch[i].name);
    snprintf(m->slug, sizeof(m->slug), "iptv-ch:%d", i);
    snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", g_ch[i].logo);
    snprintf(m->poster_url, sizeof(m->poster_url), "%s", g_ch[i].logo);
    snprintf(m->current_episode, sizeof(m->current_episode), "%s", g_ch[i].group);
    snprintf(m->quality, sizeof(m->quality), "LIVE");
    snprintf(m->language, sizeof(m->language), "Trực tiếp");
}

// ánh xạ các mục của app sang nhóm kênh: mới cập nhật = tất cả, các mục khác = nhóm thứ k
static int group_for_path(const char *path) {
    if (!path) return -1;
    if (strstr(path, "phim-bo")) return 0;
    if (strstr(path, "phim-le")) return 1;
    if (strstr(path, "tv-shows")) return 2;
    if (strstr(path, "hoat-hinh")) return 3;
    return -1;
}

static void page_out(int *idx, int n, int page, MovieListPage *out) {
    memset(out, 0, sizeof(*out));
    if (page < 1) page = 1;
    int start = (page - 1) * MAX_ITEMS_PER_PAGE;
    for (int k = start; k < n && out->item_count < MAX_ITEMS_PER_PAGE; k++) fill_summary(idx[k], &out->items[out->item_count++]);
    out->current_page = page;
    out->total_items = n;
    out->total_page = (n + MAX_ITEMS_PER_PAGE - 1) / MAX_ITEMS_PER_PAGE;
}

int iptv_list(const char *base, const char *path, int page, MovieListPage *out) {
    lock();
    if (ensure_loaded(base) != 0) { mutexUnlock(&g_mtx); memset(out, 0, sizeof(*out)); return -1; }
    int *idx = malloc(sizeof(int) * (size_t)g_n);
    int n = 0;
    int gi = group_for_path(path);
    const char *grp = (gi >= 0 && gi < g_ngroups) ? g_groups[gi] : NULL;
    if (gi >= 0 && !grp) { free(idx); mutexUnlock(&g_mtx); memset(out, 0, sizeof(*out)); out->current_page = page; return 0; }
    for (int i = 0; i < g_n; i++) if (!grp || !strcmp(g_ch[i].group, grp)) idx[n++] = i;
    page_out(idx, n, page, out);
    free(idx);
    mutexUnlock(&g_mtx);
    return 0;
}

static void lower_ascii(const char *s, char *o, size_t n) {
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) o[i] = (char)tolower((unsigned char)s[i]);
    o[i] = '\0';
}

int iptv_search(const char *base, const char *keyword, int page, MovieListPage *out) {
    lock();
    if (ensure_loaded(base) != 0) { mutexUnlock(&g_mtx); memset(out, 0, sizeof(*out)); return -1; }
    char kw[128], nm[200];
    lower_ascii(keyword, kw, sizeof(kw));
    int *idx = malloc(sizeof(int) * (size_t)g_n);
    int n = 0;
    for (int i = 0; i < g_n; i++) {
        lower_ascii(g_ch[i].name, nm, sizeof(nm));
        char gr[80];
        lower_ascii(g_ch[i].group, gr, sizeof(gr));
        if (strstr(nm, kw) || strstr(gr, kw)) idx[n++] = i;
    }
    page_out(idx, n, page, out);
    free(idx);
    mutexUnlock(&g_mtx);
    return 0;
}

int iptv_detail(const char *base, const char *slug, MovieDetail *out) {
    memset(out, 0, sizeof(*out));
    if (strncmp(slug, "iptv-ch:", 8) != 0) return -1;
    int i = atoi(slug + 8);
    lock();
    if (ensure_loaded(base) != 0 || i < 0 || i >= g_n) { mutexUnlock(&g_mtx); return -1; }
    Channel *c = &g_ch[i];
    snprintf(out->name, sizeof(out->name), "%s", c->name);
    snprintf(out->slug, sizeof(out->slug), "%s", slug);
    snprintf(out->poster_url, sizeof(out->poster_url), "%s", c->logo);
    snprintf(out->thumb_url, sizeof(out->thumb_url), "%s", c->logo);
    snprintf(out->genres, sizeof(out->genres), "%s", c->group);
    snprintf(out->quality, sizeof(out->quality), "LIVE");
    snprintf(out->language, sizeof(out->language), "Trực tiếp");
    snprintf(out->current_episode, sizeof(out->current_episode), "Đang phát");
    snprintf(out->description, sizeof(out->description), "Kênh truyền hình trực tiếp · Nhóm: %s", c->group);
    out->server_count = 1;
    EpisodeServer *sv = &out->servers[0];
    snprintf(sv->server_name, sizeof(sv->server_name), "Trực tiếp");
    sv->item_count = 1;
    snprintf(sv->items[0].name, sizeof(sv->items[0].name), "Xem kênh");
    snprintf(sv->items[0].slug, sizeof(sv->items[0].slug), "live");
    snprintf(sv->items[0].m3u8, sizeof(sv->items[0].m3u8), "%s", c->url);
    mutexUnlock(&g_mtx);
    return 0;
}

int iptv_referer_for(const char *url, char *out, size_t n) {
    out[0] = '\0';
    lock();
    for (int i = 0; i < g_n; i++) {
        if (!strcmp(g_ch[i].url, url)) {
            if (g_ch[i].ref[0]) snprintf(out, n, "%s", g_ch[i].ref);
            break;
        }
    }
    mutexUnlock(&g_mtx);
    return out[0] != '\0';
}

int iptv_is_playlist(const char *text) {
    if (!text) return 0;
    const char *p = text;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    while (*p == ' ' || *p == '\r' || *p == '\n' || *p == '\t') p++;
    if (strncmp(p, "#EXTM3U", 7) != 0) return 0;
    // playlist video HLS (1 phim) có #EXT-X-TARGETDURATION / #EXT-X-STREAM-INF: không phải danh sách kênh
    if (strstr(p, "#EXT-X-TARGETDURATION") || strstr(p, "#EXT-X-STREAM-INF")) return 0;
    return strstr(p, "#EXTINF") != NULL;
}
