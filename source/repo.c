#include "repo.h"
#include "net.h"
#include "iptv.h"
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#define REPO_DIR  "sdmc:/switch/SwitchStream"
#define REPO_FILE REPO_DIR "/repos.json"

static void ensure_dir(void) {
    mkdir("sdmc:/switch", 0777);
    mkdir(REPO_DIR, 0777);
}

static void today(char *out, size_t n) {
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    if (tm) strftime(out, n, "%d/%m/%Y", tm);
    else snprintf(out, n, "-");
}

static void set_str(char *dst, size_t n, json_t *obj, const char *key) {
    json_t *v = json_object_get(obj, key);
    if (v && json_is_string(v)) snprintf(dst, n, "%s", json_string_value(v));
}

// Bỏ dấu "/" thừa ở cuối base_url để ghép endpoint không bị "//"
static void trim_slash(char *s) {
    size_t l = strlen(s);
    while (l > 0 && s[l - 1] == '/') s[--l] = '\0';
}

static int file_exists(const char *path) { FILE *f = fopen(path, "r"); if (f) { fclose(f); return 1; } return 0; }
static void seed_web_shortcuts(RepoList *list);
static int has_any_web(const RepoList *list);
static int migrate_strip_web_prefix(RepoList *list);

static void set_defaults(RepoList *list) {
    memset(list, 0, sizeof(*list));
    repo_add(list, "NguonC", "https://phim.nguonc.com/api");
    seed_web_shortcuts(list);
    snprintf(list->items[0].repo_name, sizeof(list->items[0].repo_name), "Mặc định");
}

void repo_load(RepoList *list) {
    memset(list, 0, sizeof(*list));

    json_error_t jerr;
    json_t *root = json_load_file(REPO_FILE, 0, &jerr);
    if (!root || !json_is_array(root)) {
        if (root) json_decref(root);
        set_defaults(list);
        repo_save(list);
        return;
    }

    size_t n = json_array_size(root);
    for (size_t i = 0; i < n && list->count < MAX_REPOS; i++) {
        json_t *item = json_array_get(root, i);
        RepoEntry *r = &list->items[list->count];
        memset(r, 0, sizeof(*r));
        set_str(r->name, sizeof(r->name), item, "name");
        set_str(r->base_url, sizeof(r->base_url), item, "base_url");
        set_str(r->repo_name, sizeof(r->repo_name), item, "repo_name");
        set_str(r->install_url, sizeof(r->install_url), item, "install_url");
        set_str(r->added, sizeof(r->added), item, "added");
        json_t *jen = json_object_get(item, "enabled");
        r->enabled = jen ? json_is_true(jen) : 0;
        if (r->base_url[0]) list->count++;
    }
    json_decref(root);

    if (list->count == 0) { set_defaults(list); repo_save(list); return; }
    if (migrate_strip_web_prefix(list)) repo_save(list);
    if (!has_any_web(list)) { seed_web_shortcuts(list); repo_save(list); }
    // Thêm lại KKPhim đúng 1 lần (dùng kèm proxy Singapore); xoá đi thì không tự thêm lại
    if (!file_exists("sdmc:/switch/SwitchStream/.kk_added")) {
        int has_kk = 0;
        for (int i = 0; i < list->count; i++) if (strstr(list->items[i].base_url, "phimapi.com")) has_kk = 1;
        if (!has_kk && list->count < MAX_REPOS) repo_add(list, "KKPhim", "https://phimapi.com");
        FILE *mk = fopen("sdmc:/switch/SwitchStream/.kk_added", "w");
        if (mk) fclose(mk);
        repo_save(list);
    }
    if (!repo_get_active(list)) list->items[0].enabled = 1;
}

int repo_save(const RepoList *list) {
    ensure_dir();
    json_t *root = json_array();
    for (int i = 0; i < list->count; i++) {
        const RepoEntry *r = &list->items[i];
        json_t *item = json_object();
        json_object_set_new(item, "name", json_string(r->name));
        json_object_set_new(item, "base_url", json_string(r->base_url));
        json_object_set_new(item, "repo_name", json_string(r->repo_name));
        json_object_set_new(item, "install_url", json_string(r->install_url));
        json_object_set_new(item, "added", json_string(r->added));
        json_object_set_new(item, "enabled", r->enabled ? json_true() : json_false());
        json_array_append_new(root, item);
    }
    int rc = json_dump_file(root, REPO_FILE, JSON_INDENT(2));
    json_decref(root);
    return rc;
}

int repo_add(RepoList *list, const char *name, const char *base_url) {
    if (list->count >= MAX_REPOS) return -1;
    RepoEntry *r = &list->items[list->count];
    memset(r, 0, sizeof(*r));
    snprintf(r->name, sizeof(r->name), "%s", name);
    snprintf(r->base_url, sizeof(r->base_url), "%s", base_url);
    trim_slash(r->base_url);
    today(r->added, sizeof(r->added));
    r->enabled = (list->count == 0) ? 1 : 0;
    list->count++;
    return 0;
}

void repo_remove(RepoList *list, int index) {
    if (index < 0 || index >= list->count) return;
    int was_active = list->items[index].enabled;
    for (int i = index; i < list->count - 1; i++) list->items[i] = list->items[i + 1];
    list->count--;
    if (was_active && list->count > 0) list->items[0].enabled = 1;
}

// Dọn các nguồn "web:" cũ còn sót lại trên máy (từ hồi app còn tính năng "mở
// bằng trình duyệt Switch" cho Xem20/Onflix/...). Tính năng đó đã bị bỏ hẳn,
// không còn chỗ nào trong app xử lý tiền tố "web:" nữa -> các nguồn này giờ
// chỉ sinh ra link hỏng kiểu "web:https://onflix.lat/..." khi tải (lỗi curl
// "URL using bad/illegal format"). Bỏ tiền tố "web:" để nguồn dùng được URL
// thật; nếu đã có sẵn 1 nguồn thật trùng base_url (vd Xem20/Onflix đã được
// thêm làm nguồn thật) thì xoá bớt bản "(web)" cũ cho khỏi trùng lặp.
static int migrate_strip_web_prefix(RepoList *list) {
    int changed = 0;
    for (int i = 0; i < list->count; i++) {
        RepoEntry *r = &list->items[i];
        if (strncmp(r->base_url, "web:", 4) != 0) continue;

        char real[sizeof(r->base_url)];
        snprintf(real, sizeof(real), "%s", r->base_url + 4);

        int dup = -1;
        for (int j = 0; j < list->count; j++) {
            if (j == i) continue;
            if (strcmp(list->items[j].base_url, real) == 0) { dup = j; break; }
        }
        if (dup >= 0) {
            int was_active = r->enabled;
            repo_remove(list, i);
            if (was_active) list->items[dup].enabled = 1;
            i--; // mảng đã dồn lại 1 vị trí sau khi xoá phần tử i
            changed = 1;
            continue;
        }

        snprintf(r->base_url, sizeof(r->base_url), "%s", real);
        size_t nl = strlen(r->name);
        if (nl > 6 && strcmp(r->name + nl - 6, " (web)") == 0) r->name[nl - 6] = '\0';
        changed = 1;
    }
    return changed;
}

void repo_set_active(RepoList *list, int index) {
    if (index < 0 || index >= list->count) return;
    for (int i = 0; i < list->count; i++) list->items[i].enabled = (i == index);
}

const RepoEntry *repo_get_active(const RepoList *list) {
    for (int i = 0; i < list->count; i++)
        if (list->items[i].enabled) return &list->items[i];
    return list->count > 0 ? &list->items[0] : NULL;
}

static int find_by_base(const RepoList *list, const char *base_url) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", base_url);
    trim_slash(tmp);
    for (int i = 0; i < list->count; i++)
        if (strcmp(list->items[i].base_url, tmp) == 0) return i;
    return -1;
}

// Thêm/cập nhật 1 nguồn từ manifest. Trả về 1 nếu là nguồn mới.
static int upsert_source(RepoList *list, const char *name, const char *base_url,
                         const char *repo_name, const char *install_url) {
    int idx = find_by_base(list, base_url);
    if (idx < 0) {
        if (repo_add(list, name, base_url) != 0) return 0;
        idx = list->count - 1;
        RepoEntry *r = &list->items[idx];
        snprintf(r->repo_name, sizeof(r->repo_name), "%s", repo_name);
        snprintf(r->install_url, sizeof(r->install_url), "%s", install_url);
        return 1;
    }
    RepoEntry *r = &list->items[idx];
    snprintf(r->name, sizeof(r->name), "%s", name);
    snprintf(r->repo_name, sizeof(r->repo_name), "%s", repo_name);
    snprintf(r->install_url, sizeof(r->install_url), "%s", install_url);
    today(r->added, sizeof(r->added));
    return 0;
}

// Lối tắt "mở bằng trình duyệt Switch" cho các trang phát bằng player mã hóa
// (Abyss/Hydrax/GDPlayer...) mà app không lấy được link mở. base_url dạng
// "web:<url>"; khi chọn, app mở trang trong trình duyệt hệ thống của Switch.
// App không còn mở trình duyệt Switch nữa -> "lối tắt web" (chỉ mở bằng trình duyệt) đã bỏ.
// Các nguồn dưới đây đã XÁC NHẬN không thể xem được thật trong app (không còn trình duyệt
// để chữa cháy nữa), nên bỏ hẳn khỏi danh sách:
//  - RoPhim, Danet: chỉ dùng Hydrax/Abyss (mã hoá) -> không thể giải mã (vi phạm nguyên tắc đạo đức)
//  - Animet: domain cũ hay bị redirect qua trang quảng cáo, không ổn định
//  - FshareTV: trang xem phim (/w/...) bị Cloudflare chặn (403 "Just a moment..."), không đọc được
//    bằng HTTP thường (đã kiểm tra trực tiếp)
//  - HHPanda: trình phát (streamfree.vip) load mãi không xong kể cả mở bằng trình duyệt thật
//    (không phải do mạng app, có thể do bot-protection) -> không lấy được link thật
//  - NguonC (web): trùng với nguồn "NguonC" (API) đã có sẵn trong KNOWN_SOURCES -> thừa
//  - PhimHDC, HDVNN: domain hiện tại chỉ là trang "đổi tên miền", trỏ sang domain khác hay đổi
//    -> không hardcode được ổn định
//  - BluPhim: domain không vào được (die)
//  - Onflix: ĐÃ thêm lại thành nguồn thật (xem onflix.c) — list/tìm kiếm qua API JSON mở
//    (k8s.onflixcdn.com), chi tiết + link m3u8 lấy từ trang xem phim -> xem KNOWN_SOURCES bên dưới
// Các nguồn còn lại (LauPhimHay, Anime47, HoatHinh3D) CHƯA kiểm tra xong (đang investigate dở thì
// mất kết nối trình duyệt) -> tạm thời bỏ khỏi danh sách luôn (không còn trình duyệt để xem tạm),
// sẽ thêm lại dưới dạng nguồn thật (list/detail/resolve riêng) sau khi kiểm tra xong từng cái.
static const struct { const char *name; const char *url; } WEB_SHORTCUTS[] = {
    { "_placeholder_", NULL },   // mảng không được để rỗng; seed_web_shortcuts bỏ qua url NULL
};

static int has_any_web(const RepoList *list) {
    for (int i = 0; i < list->count; i++)
        if (strncmp(list->items[i].base_url, "web:", 4) == 0) return 1;
    return 0;
}

// Thêm lối tắt web nếu danh sách chưa có cái nào (seed một lần). Không ghi đè
// hay xoá nguồn người dùng đã có.
static void seed_web_shortcuts(RepoList *list) {
    if (has_any_web(list)) return;
    for (size_t i = 0; i < sizeof(WEB_SHORTCUTS)/sizeof(WEB_SHORTCUTS[0]); i++) {
        if (!WEB_SHORTCUTS[i].url) continue;   // mục giữ chỗ (xem ghi chú ở khai báo mảng)
        if (list->count >= MAX_REPOS) break;
        char base[256];
        snprintf(base, sizeof(base), "web:%s", WEB_SHORTCUTS[i].url);
        upsert_source(list, WEB_SHORTCUTS[i].name, base, "Trang web", "");
    }
}


// ---------------------------------------------------------------------
// Tải link (đi qua link rút gọn) và hiểu cả định dạng repo của CloudStream
// ---------------------------------------------------------------------

// Nguồn đã có sẵn trong app. Plugin CloudStream (.cs3) là code Android, Switch
// không chạy được, nên app nhận diện plugin theo tên rồi dùng API tương ứng.
static const struct { const char *key, *name, *base; } KNOWN_SOURCES[] = {
    { "nguonc",   "NguonC",   "https://phim.nguonc.com/api" },
    // KKPhim: máy chủ chỉ cho IP VN/SG -> chọn proxy Singapore trong Cài đặt (xem net.c, net_geo_*)
    { "kkphim",   "KKPhim",   "https://phimapi.com" },
    { "hhtq",     "HHTQ",     "https://hhhtq.team" },
    { "yanhh3d",  "YanHH3D",  "https://yanhh3d.net" },
    // OPhim (ophim1.com / ophim.live) đã ngừng hoạt động 12/2026 -> bỏ
    { "vsmov",    "Vsmov",    "https://vsmov.com/api" },
    // API JSON mở riêng của TuTienTV, không mã hoá (xem tutien.c)
    { "tutien",   "TuTienTV", "https://api.tutien.com.vn" },
    // Đọc thẳng trang (không API): PhimBom, AnimeHay, SieuTamPhim (gồm cả Yumei-Anime)
    // — server HX của SieuTamPhim là Hydrax (mã hoá) -> tự bỏ qua trong scrape.c, chỉ dùng server mở
    { "phimbom",     "PhimBom",     "https://phimbomchill.com" },
    { "animehay",    "AnimeHay",    "https://animehay17.site" },
    { "sieutamphim", "SieuTamPhim", "https://www.sieutamphim.cloud" },
    // Xem20: cần đăng nhập tài khoản mới xem được (xem app.c/main.c hỏi đăng nhập khi chọn
    // nguồn này) -> không phải Hydrax, xem được thật (xem xem20.c)
    { "xem20",       "Xem20",       "https://xem20.net" },
    // Onflix: trang Next.js (SPA) nhưng có API JSON mở cho danh sách + link m3u8 nhúng sẵn
    // trong trang xem phim -> xem được thật, không cần trình duyệt (xem onflix.c)
    { "onflix",      "Onflix",      "https://onflix.lat" },
};
#define N_KNOWN (int)(sizeof(KNOWN_SOURCES) / sizeof(KNOWN_SOURCES[0]))

static void lower_copy(char *dst, size_t n, const char *src) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < n; i++) {
        char c = src[i];
        dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    dst[i] = '\0';
}

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Trang HTML trung gian của link rút gọn: tìm link đích (meta refresh,
// location.href = "...", hoặc link .json đầu tiên). Trả về 1 nếu tìm thấy.
static int find_redirect_in_html(const char *html, char *out, size_t n) {
    char low[8192];
    lower_copy(low, sizeof(low), html);
    const char *keys[] = { "url=", "location.href", "location.replace(", "window.location", ".json" };
    for (int k = 0; k < 5; k++) {
        const char *p = strstr(low, keys[k]);
        if (!p) continue;
        if (k == 4) {   // lùi về đầu chuỗi http của link .json
            const char *q = p;
            while (q > low && strncmp(q, "http", 4) != 0 && q[-1] != '"' && q[-1] != '\'') q--;
            if (strncmp(q, "http", 4) != 0) continue;
            p = q;
        } else {
            p = strstr(p, "http");
            if (!p || p - low > 200 + (long)strlen(keys[k])) continue;
        }
        size_t off = (size_t)(p - low), len = 0;
        while (html[off + len] && !is_space(html[off + len]) && html[off + len] != '"' &&
               html[off + len] != '\'' && html[off + len] != '<' && html[off + len] != '>' &&
               html[off + len] != ')' && html[off + len] != ';' && len + 1 < n) len++;
        if (len < 10) continue;
        memcpy(out, html + off, len);
        out[len] = '\0';
        // &amp; trong HTML -> &
        char *a;
        while ((a = strstr(out, "&amp;")) != NULL) memmove(a + 1, a + 5, strlen(a + 5) + 1);
        return 1;
    }
    return 0;
}

// Tải 1 link và đọc JSON. Nếu link rút gọn trả về trang HTML thay vì
// chuyển hướng thẳng, đi theo link đích trong trang (tối đa 3 lần).
static json_t *fetch_json(const char *url_in, char *err, size_t errn) {
    char url[512];
    snprintf(url, sizeof(url), "%s", url_in);
    for (int hop = 0; hop < 4; hop++) {
        NetBuffer buf;
        char e[96] = "";
        if (net_get_timeout(url, &buf, 20L, e, sizeof(e)) != 0 || buf.size == 0) {
            net_buffer_free(&buf);
            snprintf(err, errn, "Không tải được link (%s)", e[0] ? e : "mạng/URL");
            return NULL;
        }
        const char *p = buf.data;
        if (p[0] == '\xEF' && p[1] == '\xBB' && p[2] == '\xBF') p += 3;   // BOM UTF-8
        while (is_space(*p)) p++;
        if (*p == '{' || *p == '[') {
            json_error_t jerr;
            json_t *root = json_loads(p, 0, &jerr);
            net_buffer_free(&buf);
            if (!root) snprintf(err, errn, "JSON lỗi ở dòng %d", jerr.line);
            return root;
        }
        char next[512];
        int ok = find_redirect_in_html(buf.data, next, sizeof(next));
        net_buffer_free(&buf);
        if (!ok || strcmp(next, url) == 0) break;
        snprintf(url, sizeof(url), "%s", next);
    }
    snprintf(err, errn, "Link không trỏ tới file JSON repository");
    return NULL;
}

// 1 plugin CloudStream -> nguồn của app. Trả về 1 nếu nhận diện được.
static int map_plugin(json_t *pl, char *name, size_t nn, char *base, size_t bn) {
    // Plugin có ghi sẵn base_url (repo tự làm cho cả 2 app) -> dùng luôn
    char b[256] = "";
    set_str(b, sizeof(b), pl, "base_url");
    char nm[64] = "";
    set_str(nm, sizeof(nm), pl, "name");
    if (b[0]) {
        snprintf(name, nn, "%s", nm[0] ? nm : "Nguồn");
        snprintf(base, bn, "%s", b);
        return 1;
    }
    char hay[600], tmp[256];
    lower_copy(hay, sizeof(hay), nm);
    set_str(tmp, sizeof(tmp), pl, "internalName");
    strncat(hay, " ", sizeof(hay) - strlen(hay) - 1);
    lower_copy(hay + strlen(hay), sizeof(hay) - strlen(hay), tmp);
    tmp[0] = '\0';
    set_str(tmp, sizeof(tmp), pl, "url");
    strncat(hay, " ", sizeof(hay) - strlen(hay) - 1);
    lower_copy(hay + strlen(hay), sizeof(hay) - strlen(hay), tmp);
    for (int k = 0; k < N_KNOWN; k++) {
        if (strstr(hay, KNOWN_SOURCES[k].key)) {
            snprintf(name, nn, "%s", KNOWN_SOURCES[k].name);
            snprintf(base, bn, "%s", KNOWN_SOURCES[k].base);
            return 1;
        }
    }
    return 0;
}

// Duyệt 1 mảng plugin (nội dung plugins.json của CloudStream)
static void apply_plugin_array(RepoList *list, json_t *arr, const char *repo_name, const char *url,
                               int *added, int *total, int *skipped) {
    for (size_t i = 0; i < json_array_size(arr); i++) {
        json_t *pl = json_array_get(arr, i);
        if (!json_is_object(pl)) continue;
        char name[64], base[256];
        if (!map_plugin(pl, name, sizeof(name), base, sizeof(base))) { (*skipped)++; continue; }
        // trùng nguồn (vd 2 plugin cùng ra KKPhim) chỉ tính 1 lần
        *added += upsert_source(list, name, base, repo_name, url);
        (*total)++;
    }
}

// Tải + áp dụng 1 manifest. Trả về số nguồn mới (>=0) hoặc <0 nếu lỗi.
// Hiểu 3 kiểu:
//   1) SwitchStream: { "name", "base_url" } hoặc { "name", "sources": [...] }
//   2) CloudStream repo.json: { "name", "pluginLists": [ "https://.../plugins.json" ] }
//   3) CloudStream plugins.json: [ { "name", "internalName", "url", ... } ]
// Link là danh sách kênh IPTV (.m3u / Xtream get.php)? -> thêm thành 1 nguồn "iptv:<link>"
static int try_iptv(RepoList *list, const char *url, int *out_total, char *msg, size_t msg_size) {
    NetBuffer b;
    char e[96];
    if (net_get_timeout(url, &b, 30L, e, sizeof(e)) != 0) { net_buffer_free(&b); return -100; }
    int is = iptv_is_playlist(b.data);
    int nch = 0;
    if (is) for (const char *p = b.data; (p = strstr(p, "#EXTINF")) != NULL; p += 7) nch++;
    net_buffer_free(&b);
    if (!is) return -100;
    char base[256], name[64], host[64] = "";
    snprintf(base, sizeof(base), "iptv:%s", url);
    const char *h = strstr(url, "://");
    if (h) { h += 3; size_t l = strcspn(h, "/:?"); if (l >= sizeof(host)) l = sizeof(host) - 1; memcpy(host, h, l); host[l] = '\0'; }
    snprintf(name, sizeof(name), "IPTV %s", host);
    int added = upsert_source(list, name, base, "IPTV", url);
    iptv_reload();
    *out_total = 1;
    snprintf(msg, msg_size, "Đã thêm IPTV \"%s\": %d kênh", name, nch);
    return added;
}

static int apply_manifest(RepoList *list, const char *url, int *out_total, char *msg, size_t msg_size) {
    *out_total = 0;
    if (strncmp(url, "web:", 4) == 0 || strncmp(url, "WEB:", 4) == 0) {
        const char *u = url + 4;
        while (*u == ' ') u++;
        char full[256];
        if (strncmp(u, "http", 4) == 0) snprintf(full, sizeof(full), "%s", u);
        else snprintf(full, sizeof(full), "https://%s", u);
        char base[256]; snprintf(base, sizeof(base), "web:%s", full);
        const char *h = strstr(full, "://"); h = h ? h + 3 : full;
        char name[64]; snprintf(name, sizeof(name), "%.*s (web)", (int)strcspn(h, "/"), h);
        int a = upsert_source(list, name, base, "Trang web", "");
        *out_total = 1;
        snprintf(msg, msg_size, a ? "Đã thêm lối tắt web \"%s\"" : "Lối tắt web \"%s\" đã có", name);
        return a;
    }
    {
        int r = try_iptv(list, url, out_total, msg, msg_size);
        if (r != -100) return r;
    }
    char err[128] = "";
    json_t *root = fetch_json(url, err, sizeof(err));
    if (!root) { snprintf(msg, msg_size, "%s", err); return -1; }

    char repo_name[64] = "Repository";
    int added = 0, skipped = 0;

    if (json_is_array(root)) {
        apply_plugin_array(list, root, repo_name, url, &added, out_total, &skipped);
    } else if (json_is_object(root)) {
        set_str(repo_name, sizeof(repo_name), root, "name");
        json_t *sources = json_object_get(root, "sources");
        json_t *plists  = json_object_get(root, "pluginLists");
        char base[256] = "";
        set_str(base, sizeof(base), root, "base_url");

        if (json_is_array(sources)) {
            for (size_t i = 0; i < json_array_size(sources); i++) {
                json_t *s = json_array_get(sources, i);
                char name[64] = "", b[256] = "";
                set_str(name, sizeof(name), s, "name");
                set_str(b, sizeof(b), s, "base_url");
                if (!name[0] || !b[0]) continue;
                added += upsert_source(list, name, b, repo_name, url);
                (*out_total)++;
            }
        } else if (base[0]) {
            added += upsert_source(list, repo_name, base, repo_name, url);
            (*out_total)++;
        } else if (json_is_array(plists)) {
            for (size_t i = 0; i < json_array_size(plists); i++) {
                json_t *u = json_array_get(plists, i);
                if (!json_is_string(u)) continue;
                char e2[128];
                json_t *arr = fetch_json(json_string_value(u), e2, sizeof(e2));
                if (!arr) continue;
                if (json_is_array(arr))
                    apply_plugin_array(list, arr, repo_name, url, &added, out_total, &skipped);
                json_decref(arr);
            }
        }
    }
    json_decref(root);

    if (*out_total == 0) {
        if (skipped > 0)
            snprintf(msg, msg_size, "Repo CloudStream có %d plugin nhưng chưa nguồn nào chạy được trên Switch", skipped);
        else
            snprintf(msg, msg_size, "File thiếu \"base_url\", \"sources\" hoặc \"pluginLists\"");
        return -3;
    }
    if (skipped > 0)
        snprintf(msg, msg_size, "\"%s\": %d nguồn (%d mới), bỏ qua %d plugin không hỗ trợ",
                 repo_name, *out_total, added, skipped);
    else
        snprintf(msg, msg_size, "\"%s\": %d nguồn (%d mới)", repo_name, *out_total, added);
    return added;
}

int repo_install_from_url(RepoList *list, const char *install_url, char *out_msg, size_t out_msg_size) {
    out_msg[0] = '\0';
    char url[300];
    // Link rút gọn kiểu "bom.so/abc" -> thêm https:// (curl sẽ tự đi theo redirect)
    if (strncmp(install_url, "web:", 4) == 0 || strncmp(install_url, "WEB:", 4) == 0)
        snprintf(url, sizeof(url), "%s", install_url);   // lối tắt web: giữ nguyên
    else if (strstr(install_url, "://")) snprintf(url, sizeof(url), "%s", install_url);
    else snprintf(url, sizeof(url), "https://%s", install_url);

    int total = 0;
    int rc = apply_manifest(list, url, &total, out_msg, out_msg_size);
    if (rc >= 0) repo_save(list);
    return rc;
}

int repo_refresh_all(RepoList *list, char *out_msg, size_t out_msg_size) {
    char urls[MAX_REPOS][256];
    int nurl = 0;
    for (int i = 0; i < list->count; i++) {
        const char *u = list->items[i].install_url;
        if (!u[0]) continue;
        int dup = 0;
        for (int k = 0; k < nurl; k++) if (strcmp(urls[k], u) == 0) { dup = 1; break; }
        if (!dup) snprintf(urls[nurl++], 256, "%s", u);
    }
    if (nurl == 0) {
        snprintf(out_msg, out_msg_size, "Chưa có repository nào cài từ link để làm mới");
        return 0;
    }
    int ok = 0, added = 0;
    char tmp[128];
    for (int k = 0; k < nurl; k++) {
        int total = 0;
        int rc = apply_manifest(list, urls[k], &total, tmp, sizeof(tmp));
        if (rc >= 0) { ok++; added += rc; }
    }
    repo_save(list);
    snprintf(out_msg, out_msg_size, "Đã làm mới %d/%d repository, %d nguồn mới", ok, nurl, added);
    return ok;
}
