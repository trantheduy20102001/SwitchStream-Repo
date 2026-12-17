// SwitchStream - homebrew Nintendo Switch xem phim online
// Giao diện theo ảnh mẫu (sidebar tím, banner phim nổi bật, các hàng phim),
// chức năng theo kiểu CloudStream: nhiều repository/nguồn, danh mục, khám
// phá, tìm kiếm, yêu thích, lịch sử + xem tiếp, cài đặt, tự cập nhật.

#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_image.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdarg.h>
#include <time.h>
#include <ctype.h>

#include "net.h"
#include "api_nguonc.h"
#include "repo.h"
#include "store.h"
#include "player.h"
#include "iptv.h"
#include "proxy.h"
#include "ui.h"
#include "imgcache.h"
#include "jobs.h"
#include "input.h"
#include "update.h"
#include "version.h"
#include "xem20.h"

#ifdef SS_PREVIEW
int preview_frame(SDL_Renderer *r);
#endif

#define INSTALL_PATH "sdmc:/switch/SwitchStream/SwitchStream.nro"
#define FONT_PATH    "romfs:/fonts/app.ttf"

#define SCREEN_W 1280
#define SCREEN_H 720
#define SIDEBAR_W 230
#define CX 250                 // mép trái vùng nội dung
#define CW 1010                // bề rộng vùng nội dung
#define CT 86                  // mép trên vùng nội dung (dưới thanh tìm kiếm)
#define CB 682                 // mép dưới vùng nội dung (trên thanh gợi ý nút)
#define HINT_Y 690

#define CARD_W 150
#define CARD_H 225

// ======================================================================
// Trạng thái chung
// ======================================================================
typedef enum { SCR_HOME, SCR_GRID, SCR_EXPLORE, SCR_SETTINGS, SCR_DETAIL, SCR_NONE = -1 } Screen;
typedef enum { AREA_SIDEBAR, AREA_TOP, AREA_CONTENT } Area;

typedef enum { NAV_HOME, NAV_EXPLORE, NAV_SERIES, NAV_MOVIE, NAV_TVSHOW, NAV_CARTOON,
               NAV_FAV, NAV_HISTORY, NAV_SETTINGS, NAV_COUNT } NavId;

static const struct { const char *label, *icon, *path, *alt; } NAV[NAV_COUNT] = {
    { "Trang chủ", "home",     NULL, NULL },
    { "Khám phá",  "explore",  NULL, NULL },
    { "Phim bộ",   "series",   "danh-sach/phim-bo", NULL },
    { "Phim lẻ",   "movie",    "danh-sach/phim-le", NULL },
    { "TV Shows",  "tvshow",   "danh-sach/tv-shows", NULL },
    { "Hoạt hình", "cartoon",  "the-loai/hoat-hinh", "danh-sach/hoat-hinh" },
    { "Yêu thích", "heart",    NULL, NULL },
    { "Lịch sử",   "history",  NULL, NULL },
    { "Cài đặt",   "settings", NULL, NULL },
};

enum { TAG_ROW = 100, TAG_GRID = 200, TAG_DETAIL = 300, TAG_UPDATE = 400 };

static SDL_Renderer *R;
static SDL_Rect g_main_clip = { SIDEBAR_W, CT - 6, SCREEN_W - SIDEBAR_W, CB - CT + 6 };
static bool g_running = true;
static Screen g_screen = SCR_HOME;
static Area g_area = AREA_CONTENT;
static int g_nav_sel = NAV_HOME;       // mục sidebar đang trỏ
static int g_nav_current = NAV_HOME;   // mục sidebar đang mở
static int g_top_sel = 0;              // 0 = ô tìm kiếm, 1 = nút repository

static RepoList g_repos;
static char g_base[256];               // base_url của nguồn đang dùng
static SavedList g_fav, g_hist;

static UpdateInfo g_update;
static int g_update_state;             // 0 chưa kiểm tra, 1 đang kiểm tra, 2 xong
static char g_last_keyword[128];

static char g_toast[200];
static Uint32 g_toast_until;

static SDL_Texture *g_logo;
static SDL_Texture *g_logo_big;

static void toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void toast(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_toast, sizeof(g_toast), fmt, ap);
    va_end(ap);
    g_toast_until = SDL_GetTicks() + 3500;
}

static float lerpf(float a, float b, float k) {
    float d = b - a;
    if (d > -0.5f && d < 0.5f) return b;
    return a + d * k;
}

static const char *thumb_of(const MovieSummary *m) { return m->thumb_url[0] ? m->thumb_url : m->poster_url; }
static const char *poster_of(const MovieSummary *m) { return m->poster_url[0] ? m->poster_url : m->thumb_url; }

// ======================================================================
// Trang chủ
// ======================================================================
#define HOME_ROWS 5
#define ROW_MAX_ITEMS 20
#define HERO_COUNT 5
#define HERO_H 300
#define ROWS_Y0 (HERO_H + 22)
#define ROW_H 300
#define ROW_STRIDE 166

typedef struct {
    const char *title, *icon, *path, *alt;
    MovieListPage *page;
    int state;          // 0 đang tải, 1 xong, 2 lỗi
    int tried_alt;
    int col;
    float sx, sx_target;
} HomeRow;

static HomeRow g_rows[HOME_ROWS] = {
    { "Phim hot hôm nay",  "fire", "phim-moi-cap-nhat",  NULL },
    { "Phim bộ mới",       "star", "danh-sach/phim-bo",  NULL },
    { "Phim lẻ mới",       "star", "danh-sach/phim-le",  NULL },
    { "Hoạt hình nổi bật", "star", "the-loai/hoat-hinh", "danh-sach/hoat-hinh" },
    { "TV Shows",          "star", "danh-sach/tv-shows", NULL },
};
static int g_home_gen;
static int g_home_focus;         // 0 = banner, 1..HOME_ROWS = hàng phim
static int g_hero;
static Uint32 g_hero_next;
static float g_home_scroll, g_home_scroll_target;

static int row_items(const HomeRow *r) {
    if (r->state != 1 || !r->page) return 0;
    return r->page->item_count < ROW_MAX_ITEMS ? r->page->item_count : ROW_MAX_ITEMS;
}
static int row_slots(const HomeRow *r) { return r->state == 1 ? row_items(r) + 1 : 1; } // +1 ô "Xem thêm"
static int hero_count(void) {
    int n = row_items(&g_rows[0]);
    return n < HERO_COUNT ? n : HERO_COUNT;
}

static void home_reload(void) {
    g_home_gen++;
    jobs_drop_pending();   // đổi nguồn: dọn việc cũ còn chờ để nguồn mới không bị nghẽn ô/luồng
    for (int i = 0; i < HOME_ROWS; i++) {
        free(g_rows[i].page);
        g_rows[i].page = NULL;
        g_rows[i].state = 0;
        g_rows[i].tried_alt = 0;
        g_rows[i].col = 0;
        g_rows[i].sx = g_rows[i].sx_target = 0;
        jobs_submit(JOB_LIST, TAG_ROW + i, g_home_gen, g_base, g_rows[i].path, 1);
    }
    g_hero = 0;
    g_hero_next = SDL_GetTicks() + 7000;
}

// ======================================================================
// Lưới phim (danh mục / tìm kiếm / yêu thích / lịch sử)
// ======================================================================
typedef enum { GRID_API, GRID_SEARCH, GRID_FAV, GRID_HIST } GridKind;

typedef struct {
    MovieSummary m;
    char base[256];
    char badge[64];
} GridItem;

#define GRID_COLS 6
#define GRID_GAP ((CW - GRID_COLS * CARD_W) / (GRID_COLS - 1))
#define GRID_ROW_H (CARD_H + 26)
#define GRID_MAX 600

static struct {
    GridKind kind;
    char title[128];
    char path[256];
    char alt[256];
    int tried_alt;
    GridItem *items;
    int count;
    int page, total_page, total_items;
    int loading, failed;
    int sel;
    float scroll, scroll_target;
    Screen parent;
    int gen;
} g_grid;

static void grid_reset(GridKind kind, const char *title, Screen parent) {
    g_grid.kind = kind;
    snprintf(g_grid.title, sizeof(g_grid.title), "%s", title);
    g_grid.path[0] = g_grid.alt[0] = '\0';
    g_grid.tried_alt = 0;
    g_grid.count = 0;
    g_grid.page = g_grid.total_page = g_grid.total_items = 0;
    g_grid.loading = g_grid.failed = 0;
    g_grid.sel = 0;
    g_grid.scroll = g_grid.scroll_target = 0;
    g_grid.parent = parent;
    g_grid.gen++;
    if (!g_grid.items) g_grid.items = calloc(GRID_MAX, sizeof(GridItem));
}

static void grid_request_page(int page) {
    g_grid.loading = 1;
    if (g_grid.kind == GRID_SEARCH)
        jobs_submit(JOB_SEARCH, TAG_GRID, g_grid.gen, g_base, g_grid.path, page);
    else
        jobs_submit(JOB_LIST, TAG_GRID, g_grid.gen, g_base, g_grid.path, page);
}

static void grid_open_api(const char *title, const char *path, const char *alt, Screen parent) {
    grid_reset(GRID_API, title, parent);
    snprintf(g_grid.path, sizeof(g_grid.path), "%s", path);
    if (alt) snprintf(g_grid.alt, sizeof(g_grid.alt), "%s", alt);
    grid_request_page(1);
    g_screen = SCR_GRID;
    g_area = AREA_CONTENT;
}

static void grid_open_search(const char *keyword) {
    char title[160];
    snprintf(title, sizeof(title), "Kết quả cho \"%s\"", keyword);
    grid_reset(GRID_SEARCH, title, SCR_NONE);
    snprintf(g_grid.path, sizeof(g_grid.path), "%s", keyword);
    grid_request_page(1);
    g_screen = SCR_GRID;
    g_area = AREA_CONTENT;
}

static void grid_fill_saved(void) {
    const SavedList *src = g_grid.kind == GRID_FAV ? &g_fav : &g_hist;
    g_grid.count = 0;
    for (int i = 0; i < src->count && i < GRID_MAX; i++) {
        GridItem *gi = &g_grid.items[g_grid.count++];
        memset(gi, 0, sizeof(*gi));
        snprintf(gi->m.name, sizeof(gi->m.name), "%s", src->items[i].name);
        snprintf(gi->m.slug, sizeof(gi->m.slug), "%s", src->items[i].slug);
        snprintf(gi->m.thumb_url, sizeof(gi->m.thumb_url), "%s", src->items[i].thumb_url);
        snprintf(gi->base, sizeof(gi->base), "%s", src->items[i].base_url);
        if (g_grid.kind == GRID_HIST && src->items[i].ep_name[0])
            snprintf(gi->badge, sizeof(gi->badge), "Đang xem: %s", src->items[i].ep_name);
    }
    g_grid.total_items = g_grid.count;
    if (g_grid.sel >= g_grid.count) g_grid.sel = g_grid.count ? g_grid.count - 1 : 0;
}

static void grid_open_saved(GridKind kind) {
    grid_reset(kind, kind == GRID_FAV ? "Yêu thích" : "Lịch sử xem", SCR_NONE);
    grid_fill_saved();
    g_screen = SCR_GRID;
    g_area = AREA_CONTENT;
}

static void grid_append(const MovieListPage *p) {
    for (int i = 0; i < p->item_count && g_grid.count < GRID_MAX; i++) {
        // bỏ phim trùng slug (trang sau đôi khi lặp lại phim vừa cập nhật)
        int dup = 0;
        for (int k = 0; k < g_grid.count; k++)
            if (strcmp(g_grid.items[k].m.slug, p->items[i].slug) == 0) { dup = 1; break; }
        if (dup) continue;
        GridItem *gi = &g_grid.items[g_grid.count++];
        memset(gi, 0, sizeof(*gi));
        gi->m = p->items[i];
        snprintf(gi->base, sizeof(gi->base), "%s", g_base);
    }
}

// ======================================================================
// Khám phá (thể loại / quốc gia / năm)
// ======================================================================
typedef struct { const char *label; const char *path; } Chip;

static const Chip GENRES[] = {
    {"Hành động","the-loai/hanh-dong"}, {"Phiêu lưu","the-loai/phieu-luu"}, {"Hoạt hình","the-loai/hoat-hinh"},
    {"Hài","the-loai/phim-hai"}, {"Hình sự","the-loai/hinh-su"}, {"Tài liệu","the-loai/tai-lieu"},
    {"Chính kịch","the-loai/chinh-kich"}, {"Gia đình","the-loai/gia-dinh"}, {"Giả tưởng","the-loai/gia-tuong"},
    {"Lịch sử","the-loai/lich-su"}, {"Kinh dị","the-loai/kinh-di"}, {"Nhạc","the-loai/phim-nhac"},
    {"Bí ẩn","the-loai/bi-an"}, {"Lãng mạn","the-loai/lang-man"}, {"Viễn tưởng","the-loai/khoa-hoc-vien-tuong"},
    {"Gây cấn","the-loai/gay-can"}, {"Chiến tranh","the-loai/chien-tranh"}, {"Tâm lý","the-loai/tam-ly"},
    {"Tình cảm","the-loai/tinh-cam"}, {"Cổ trang","the-loai/co-trang"}, {"Miền Tây","the-loai/mien-tay"},
};
static const Chip COUNTRIES[] = {
    {"Âu Mỹ","quoc-gia/au-my"}, {"Hàn Quốc","quoc-gia/han-quoc"}, {"Trung Quốc","quoc-gia/trung-quoc"},
    {"Nhật Bản","quoc-gia/nhat-ban"}, {"Thái Lan","quoc-gia/thai-lan"}, {"Việt Nam","quoc-gia/viet-nam"},
    {"Đài Loan","quoc-gia/dai-loan"}, {"Hồng Kông","quoc-gia/hong-kong"}, {"Ấn Độ","quoc-gia/an-do"},
    {"Anh","quoc-gia/anh"}, {"Pháp","quoc-gia/phap"}, {"Quốc gia khác","quoc-gia/quoc-gia-khac"},
};
#define N_GENRES ((int)(sizeof(GENRES) / sizeof(GENRES[0])))
#define N_COUNTRIES ((int)(sizeof(COUNTRIES) / sizeof(COUNTRIES[0])))
#define N_YEARS 12
static char g_year_label[N_YEARS][16], g_year_path[N_YEARS][40];
#define N_CHIPS (N_GENRES + N_COUNTRIES + N_YEARS)

static int g_ex_sel;
static float g_ex_scroll, g_ex_scroll_target;
static SDL_Rect g_ex_rects[N_CHIPS];   // vị trí chip (chưa trừ cuộn) để di chuyển theo hướng

static void explore_init(void) {
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    int y = tm ? tm->tm_year + 1900 : 2026;
    for (int i = 0; i < N_YEARS; i++) {
        snprintf(g_year_label[i], sizeof(g_year_label[i]), "%d", y - i);
        snprintf(g_year_path[i], sizeof(g_year_path[i]), "nam-phat-hanh/%d", y - i);
    }
}

static void chip_get(int i, const char **label, const char **path) {
    if (i < N_GENRES) { *label = GENRES[i].label; *path = GENRES[i].path; return; }
    i -= N_GENRES;
    if (i < N_COUNTRIES) { *label = COUNTRIES[i].label; *path = COUNTRIES[i].path; return; }
    i -= N_COUNTRIES;
    *label = g_year_label[i]; *path = g_year_path[i];
}

// Di chuyển theo hướng giữa các ô có vị trí bất kỳ: chọn ô gần nhất phía đó
static int spatial_next(const SDL_Rect *rc, int n, int cur, Action dir) {
    int cx = rc[cur].x + rc[cur].w / 2, cy = rc[cur].y + rc[cur].h / 2;
    int best = -1;
    long best_score = 0;
    for (int i = 0; i < n; i++) {
        if (i == cur) continue;
        int x = rc[i].x + rc[i].w / 2, y = rc[i].y + rc[i].h / 2;
        int dx = x - cx, dy = y - cy;
        long main_d, side_d;
        switch (dir) {
        case ACT_LEFT:  if (dx >= -4) continue; main_d = -dx; side_d = labs(dy); break;
        case ACT_RIGHT: if (dx <= 4)  continue; main_d = dx;  side_d = labs(dy); break;
        case ACT_UP:    if (dy >= -4) continue; main_d = -dy; side_d = labs(dx); break;
        case ACT_DOWN:  if (dy <= 4)  continue; main_d = dy;  side_d = labs(dx); break;
        default: continue;
        }
        long score = main_d + side_d * 3;
        if (best < 0 || score < best_score) { best = i; best_score = score; }
    }
    return best;
}

// ======================================================================
// Chi tiết phim
// ======================================================================
#define EP_W 108
#define EP_H 42
#define EP_GAP 10
#define EP_X 50
#define EP_COLS ((SCREEN_W - 2 * EP_X + EP_GAP) / (EP_W + EP_GAP))
#define EP_Y 470

static struct {
    MovieSummary from;
    char base[256];
    MovieDetail *d;
    int loading, failed;
    int zone;            // 0 = nút, 1 = server, 2 = tập
    int btn;             // 0 = xem, 1 = yêu thích
    int server, ep;
    int resume;          // 1 nếu có lịch sử để "xem tiếp"
    float ep_scroll, ep_scroll_target;
    Screen parent;
    Area parent_area;
    int gen;
} g_det;

static void detail_open(const MovieSummary *m, const char *base) {
    free(g_det.d);
    g_det.d = NULL;
    g_det.from = *m;
    snprintf(g_det.base, sizeof(g_det.base), "%s", base && base[0] ? base : g_base);
    g_det.loading = 1;
    g_det.failed = 0;
    g_det.zone = 0;
    g_det.btn = 0;
    g_det.server = g_det.ep = 0;
    g_det.resume = 0;
    g_det.ep_scroll = g_det.ep_scroll_target = 0;
    if (g_screen != SCR_DETAIL) { g_det.parent = g_screen; g_det.parent_area = g_area; }
    g_det.gen++;
    jobs_submit(JOB_DETAIL, TAG_DETAIL, g_det.gen, g_det.base, m->slug, 0);
    g_screen = SCR_DETAIL;
}

static void detail_apply_history(void) {
    int hi = store_find(&g_hist, g_det.from.slug);
    if (hi < 0 || !g_det.d) return;
    const SavedItem *h = &g_hist.items[hi];
    if (h->ep_server >= 0 && h->ep_server < g_det.d->server_count &&
        h->ep_index >= 0 && h->ep_index < g_det.d->servers[h->ep_server].item_count) {
        g_det.server = h->ep_server;
        g_det.ep = h->ep_index;
        g_det.resume = 1;
    }
}

static void detail_toggle_fav(void) {
    int i = store_find(&g_fav, g_det.from.slug);
    if (i >= 0) {
        store_remove(&g_fav, i);
        toast("Đã bỏ khỏi Yêu thích");
    } else {
        SavedItem s;
        memset(&s, 0, sizeof(s));
        const char *name = g_det.d && g_det.d->name[0] ? g_det.d->name : g_det.from.name;
        const char *thumb = g_det.d && g_det.d->thumb_url[0] ? g_det.d->thumb_url : thumb_of(&g_det.from);
        snprintf(s.slug, sizeof(s.slug), "%s", g_det.from.slug);
        snprintf(s.name, sizeof(s.name), "%s", name);
        snprintf(s.thumb_url, sizeof(s.thumb_url), "%s", thumb);
        snprintf(s.base_url, sizeof(s.base_url), "%s", g_det.base);
        store_put(&g_fav, &s);
        toast("Đã thêm vào Yêu thích");
    }
    store_save(&g_fav, "favorites");
}

static void save_history(int server, int ep, const char *ep_name, double pos, double dur) {
    SavedItem s;
    memset(&s, 0, sizeof(s));
    snprintf(s.slug, sizeof(s.slug), "%s", g_det.from.slug);
    snprintf(s.name, sizeof(s.name), "%s", g_det.d->name[0] ? g_det.d->name : g_det.from.name);
    snprintf(s.thumb_url, sizeof(s.thumb_url), "%s", g_det.d->thumb_url[0] ? g_det.d->thumb_url : thumb_of(&g_det.from));
    snprintf(s.base_url, sizeof(s.base_url), "%s", g_det.base);
    snprintf(s.ep_name, sizeof(s.ep_name), "%s", ep_name);
    s.ep_server = server;
    s.ep_index = ep;
    s.pos = pos;
    s.dur = dur;
    store_put(&g_hist, &s);
    store_save(&g_hist, "history");
}

// Vị trí đã xem của đúng tập này (để xem tiếp), 0 nếu chưa xem / đã gần hết
static double resume_pos(int server, int ep) {
    int hi = store_find(&g_hist, g_det.from.slug);
    if (hi < 0) return 0;
    const SavedItem *h = &g_hist.items[hi];
    if (h->ep_server != server || h->ep_index != ep) return 0;
    if (h->dur > 0 && h->pos > h->dur - 60) return 0;   // đã xem gần hết -> xem lại từ đầu
    return h->pos > 5 ? h->pos : 0;
}

static void draw_message_screen(const char *title, const char *line1, const char *line2);

static void detail_play(int server, int ep) {
    if (!g_det.d || server >= g_det.d->server_count) return;

    // Phát liên tục: hết tập / ZR -> tập sau, ZL -> tập trước, Y -> đổi server
    while (server >= 0 && server < g_det.d->server_count &&
           ep >= 0 && ep < g_det.d->servers[server].item_count) {
        EpisodeServer *sv = &g_det.d->servers[server];
        EpisodeItem *it = &sv->items[ep];
        const char *url = NULL;
        static char from_embed[1200];
        static char play_ref[300];
        static char sub_link[800];
        play_ref[0] = '\0';
        sub_link[0] = '\0';
        if (strncmp(it->m3u8, "http", 4) == 0) url = it->m3u8;           // trường m3u8 có link -> dùng luôn
        else if (pv_is_direct_link(it->embed)) url = it->embed;
        else if (pv_link_from_embed(it->embed, from_embed, sizeof(from_embed))) {
            url = from_embed;
            pv_origin_of(it->embed, play_ref, sizeof(play_ref));        // vd Vsmov: Referer là trang player
            // Vsmov để phụ đề tiếng Việt thành file .vtt riêng trong trang player
            draw_message_screen("Đang tìm phụ đề...", it->embed, NULL);
            if (!pv_find_subtitle(it->embed, sub_link, sizeof(sub_link))) sub_link[0] = '\0';
        }
        else if (it->embed[0]) {
            // Mở trang player (đúng Referer) để tìm link m3u8 bên trong (vd NguonC streamc.xyz)
            draw_message_screen("Đang lấy link video...", it->embed, NULL);
            if (pv_resolve_embed(it->embed, from_embed, sizeof(from_embed), play_ref, sizeof(play_ref)))
                url = from_embed;
        }
        if (!url) {
            if (it->embed[0]) toast("Không lấy được link video từ trang nhúng của nguồn này (xem net.log / embed.log).");
            else toast("Tập này không có link xem");
            return;
        }

        double start = resume_pos(server, ep);
        save_history(server, ep, it->name, start, 0);
        g_det.server = server;
        g_det.ep = ep;
        g_det.resume = 1;

        char sub[160];
        snprintf(sub, sizeof(sub), "%s  ·  %s%s", sv->server_name, isdigit((unsigned char)it->name[0]) ? "Tập " : "", it->name);
        PvSession ps;
        memset(&ps, 0, sizeof(ps));
        ps.url = url;
        if (!play_ref[0] && iptv_handles(g_base)) iptv_referer_for(url, play_ref, sizeof(play_ref));   // Referer riêng của kênh IPTV
        ps.referer = play_ref[0] ? play_ref : NULL;
        ps.sub_url = sub_link[0] ? sub_link : NULL;
        ps.title = g_det.d->name[0] ? g_det.d->name : g_det.from.name;
        ps.subtitle = sub;
        ps.start = start;
        ps.has_next = ep + 1 < sv->item_count;
        ps.can_switch = g_det.d->server_count > 1;
        ps.audio_track = it->audio_track;
        PvResult r = pv_play(R, &ps);

        save_history(server, ep, it->name, ps.out_pos > 0 ? ps.out_pos : start, ps.out_dur);
        if (r == PV_ERROR) { toast("%s", ps.err[0] ? ps.err : "Không phát được video"); return; }
        if (r == PV_NEXT) { ep++; continue; }
        if (r == PV_PREV) { if (ep > 0) { ep--; continue; } return; }
        if (r == PV_SWITCH) {
            int ns = g_det.d->server_count;
            server = (server + 1) % ns;                                   // sang server kế tiếp
            if (ep >= g_det.d->servers[server].item_count) ep = 0;        // server mới ít tập hơn -> về tập 1
            toast("Server: %s", g_det.d->servers[server].server_name);
            continue;
        }
        return;
    }
}

// Cài đặt > Phát link trực tiếp: thử trình phát với 1 link bất kỳ
static void play_direct_link(void);

// ======================================================================
// Panel Quản lý Repository (giống ảnh mẫu)
// ======================================================================
static bool g_repo_open;
static int g_repo_sel;
static int g_repo_scroll;
#define REPO_VISIBLE 4

// Khai báo trước (định nghĩa thật ở dưới, sau prompt_keyboard/prompt_password) để
// apply_active_source() gọi được: Xem20 cần đăng nhập tài khoản mới xem được phim, nên
// khi người dùng vừa chọn nguồn này (và chưa có phiên đăng nhập) thì hỏi tài khoản/mật khẩu
// ngay tại đây.
static void xem20_login_flow(void);

static void apply_active_source(void) {
    const RepoEntry *a = repo_get_active(&g_repos);
    snprintf(g_base, sizeof(g_base), "%s", a ? a->base_url : "");
    net_geo_follow_source(g_base);
    if (a && xem20_handles(a->base_url) && !xem20_logged_in() && !xem20_auto_login()) xem20_login_flow();
    home_reload();
}

// ======================================================================
// Bàn phím hệ thống
// ======================================================================
static void prompt_keyboard(const char *header, const char *guide, const char *initial, char *buf, size_t buf_size) {
    SwkbdConfig kbd;
    buf[0] = '\0';
    if (R_FAILED(swkbdCreate(&kbd, 0))) return;
    swkbdConfigMakePresetDefault(&kbd);
    if (header) swkbdConfigSetHeaderText(&kbd, header);
    if (guide) swkbdConfigSetGuideText(&kbd, guide);
    swkbdConfigSetInitialText(&kbd, initial ? initial : "");
    Result rc = swkbdShow(&kbd, buf, buf_size);
    swkbdClose(&kbd);
    if (R_FAILED(rc)) buf[0] = '\0';
}

// Giống prompt_keyboard() nhưng ẩn ký tự gõ (dùng cho mật khẩu).
static void prompt_password(const char *header, const char *guide, char *buf, size_t buf_size) {
    SwkbdConfig kbd;
    buf[0] = '\0';
    if (R_FAILED(swkbdCreate(&kbd, 0))) return;
    swkbdConfigMakePresetPassword(&kbd);
    if (header) swkbdConfigSetHeaderText(&kbd, header);
    if (guide) swkbdConfigSetGuideText(&kbd, guide);
    Result rc = swkbdShow(&kbd, buf, buf_size);
    swkbdClose(&kbd);
    if (R_FAILED(rc)) buf[0] = '\0';
}

// Xem20 bắt buộc đăng nhập tài khoản mới xem được phim -> hỏi tài khoản/mật khẩu ngay khi
// người dùng chọn nguồn này (gọi từ apply_active_source()). Bỏ qua nếu người dùng huỷ (để
// trống tài khoản) - vẫn vào được danh sách phim (NẾU trang cho xem công khai), chỉ là
// bấm xem sẽ báo lỗi và có thể đăng nhập lại sau bằng cách chọn lại nguồn Xem20.
static void xem20_login_flow(void) {
    char user[128];
    prompt_keyboard("Đăng nhập Xem20", "Tài khoản (Xem20 bắt buộc đăng nhập mới xem được phim)", "", user, sizeof(user));
    if (!user[0]) return;
    char pass[128];
    prompt_password("Đăng nhập Xem20", "Mật khẩu", pass, sizeof(pass));
    if (!pass[0]) return;
    char err[160] = "";
    if (xem20_login(user, pass, err, sizeof(err)) == 0) toast("Đăng nhập Xem20 thành công!");
    else toast("Đăng nhập Xem20 thất bại: %s", err);
}

static void do_search(void) {
    char kw[128];
    prompt_keyboard("Tìm kiếm phim", "Nhập tên phim (tiếng Việt hoặc tên gốc)", g_last_keyword, kw, sizeof(kw));
    if (!kw[0]) return;
    snprintf(g_last_keyword, sizeof(g_last_keyword), "%s", kw);
    g_nav_current = -1;
    grid_open_search(kw);
}

// Hiện file log của trình phát (sdmc:/switch/SwitchStream/mpv.log) ngay trên Switch.
// Ưu tiên các dòng cảnh báo/lỗi; lên/xuống để cuộn, B để thoát.
static void show_player_log(void) {
    FILE *f = fopen("sdmc:/switch/SwitchStream/mpv.log", "r");
    if (!f) { toast("Chưa có log. Hãy thử phát 1 video trước."); return; }
    enum { MAXL = 400 };
    static char lines[MAXL][200];
    int n = 0;
    char buf[1024];
    while (fgets(buf, sizeof(buf), f) && n < MAXL) {
        size_t l = strlen(buf);
        while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
        if (!l) continue;
        // bỏ bớt dòng thông tin thường, giữ dòng lỗi/cảnh báo, URL, ffmpeg, stream, kết luận
        bool keep = strstr(buf, "error") || strstr(buf, "warn") || strstr(buf, "fatal") || strstr(buf, "URL:") ||
                    strstr(buf, "Referer") || strstr(buf, "=>") || strstr(buf, "[ffmpeg") || strstr(buf, "[stream") ||
                    strstr(buf, "[demux") || strstr(buf, "[lavf") || strstr(buf, "Opening") || strstr(buf, "http") ||
                    strstr(buf, "Kiem tra") || strstr(buf, "Proxy");
        if (!keep) continue;
        snprintf(lines[n++], sizeof(lines[0]), "%s", buf);
    }
    fclose(f);
    // nối thêm log của proxy (từng lượt tải: link, mã HTTP, lỗi curl)
    FILE *pf = fopen("sdmc:/switch/SwitchStream/proxy.log", "r");
    if (pf) {
        if (n < MAXL) snprintf(lines[n++], sizeof(lines[0]), "=> ---- Proxy ----");
        while (fgets(buf, sizeof(buf), pf) && n < MAXL) {
            size_t l = strlen(buf);
            while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
            if (l) snprintf(lines[n++], sizeof(lines[0]), "%s", buf);
        }
        fclose(pf);
    }
    int top = n > 22 ? n - 22 : 0;   // mặc định xem cuối log
    for (;;) {
        if (!appletMainLoop()) return;
        SDL_Event e;
        while (SDL_PollEvent(&e)) input_event(&e);
        input_update();
        Action a;
        bool quit = false;
        while ((a = input_next()) != ACT_NONE) {
            if (a == ACT_B || a == ACT_PLUS || a == ACT_A) quit = true;
            if (a == ACT_UP && top > 0) top--;
            if (a == ACT_DOWN && top < n - 1) top++;
            if (a == ACT_L) top = top > 20 ? top - 20 : 0;
            if (a == ACT_R) top = top + 20 < n ? top + 20 : (n ? n - 1 : 0);
        }
        if (quit) return;
        ui_begin_frame();
        SDL_SetRenderDrawColor(R, COL_BG.r, COL_BG.g, COL_BG.b, 255);
        SDL_RenderClear(R);
        ui_text(FONT_TITLE, "Log trình phát", 40, 20, COL_TEXT);
        char info[64];
        snprintf(info, sizeof(info), "%d dòng  ·  dòng %d", n, n ? top + 1 : 0);
        ui_text_right(FONT_SMALL, info, SCREEN_W - 40, 30, COL_TEXT_DIM);
        for (int i = 0; i < 24 && top + i < n; i++) {
            const char *ln = lines[top + i];
            RGBA c = COL_TEXT_DIM;
            if (strstr(ln, "error") || strstr(ln, "fatal") || strstr(ln, "=>")) c = COL_RED;
            else if (strstr(ln, "Kiem tra")) c = COL_GREEN;
            else if (strstr(ln, "warn")) c = COL_BADGE;
            else if (strstr(ln, "URL:")) c = COL_ACCENT_L;
            ui_text_clip(FONT_TINY, ln, 40, 72 + i * 25, SCREEN_W - 80, c);
        }
        int hx = ui_button_hint(40, HINT_Y, "^v", "Cuộn");
        hx = ui_button_hint(hx, HINT_Y, "L/R", "Cuộn nhanh");
        ui_button_hint(hx, HINT_Y, "B", "Đóng");
        SDL_RenderPresent(R);
    }
}


// Cài đặt > Proxy VN / Singapore: chọn proxy cho KKPhim.
// A = thử rồi dùng (không mở được KKPhim thì xoá khỏi danh sách), X = dùng luôn không thử,
// Y = thử TẤT CẢ rồi chỉ giữ proxy dùng được, - = tải lại danh sách mới, B thoát.
static void proxy_picker_msg(const char *m1, const char *m2) {
    ui_begin_frame();
    SDL_SetRenderDrawColor(R, COL_BG.r, COL_BG.g, COL_BG.b, 255);
    SDL_RenderClear(R);
    ui_text(FONT_TITLE, "Proxy VN / Singapore (KKPhim)", 40, 20, COL_TEXT);
    ui_text(FONT_BODY, m1, 40, 100, COL_TEXT_DIM);
    if (m2 && m2[0]) ui_text_clip(FONT_SMALL, m2, 40, 150, SCREEN_W - 80, COL_ACCENT_L);
    SDL_RenderPresent(R);
}

static int proxy_filter_cb(int i, int n, const char *proxy, int ok, int kept) {
    if (ok != -1) return 0;
    char m1[120];
    snprintf(m1, sizeof(m1), "Đang thử %d/%d  ·  dùng được: %d  ·  nhấn B để dừng", i + 1, n, kept);
    proxy_picker_msg(m1, proxy);
    SDL_Event e;
    while (SDL_PollEvent(&e)) input_event(&e);
    input_update();
    Action a;
    int cancel = 0;
    while ((a = input_next()) != ACT_NONE) if (a == ACT_B) cancel = 1;
    return cancel;
}

// Doi/chon proxy xong -> tu tai lai trang chu neu nguon dang chon la KKPhim
static void kk_reload_after_proxy(void) {
    if (strstr(g_base, "phimapi.com")) home_reload();
}

static void show_proxy_picker(void) {
    enum { MAXP = 200, VIS = 15 };
    static char list[MAXP][96];
    static char cty[MAXP][4];
    proxy_picker_msg("Đang tải danh sách proxy...", "");
    int n = net_geo_list(list, cty, MAXP);
    {   // proxy chạy trên máy tính (VPN) trong mạng WiFi nhà: luôn có sẵn đầu danh sách (sửa IP bằng nút ZL nếu đổi)
        static const char *LAN_PROXY = "http://192.168.219.102:8888";
        int has = 0;
        for (int i = 0; i < n; i++) if (strcmp(list[i], LAN_PROXY) == 0) { has = 1; break; }
        if (!has && n < MAXP) {
            memmove(list[1], list[0], (size_t)n * sizeof(list[0]));
            memmove(cty[1], cty[0], (size_t)n * sizeof(cty[0]));
            snprintf(list[0], 96, "%s", LAN_PROXY);
            snprintf(cty[0], 4, "LAN");
            n++;
        }
    }
    char cur[96];
    net_geo_current(cur, sizeof(cur));
    char status[200] = "";
    if (net_geo_extra_added() && n > 0) {   // vua them proxy moi -> tu loc bo cai khong dung duoc
        n = net_geo_filter(list, cty, n, proxy_filter_cb);
        snprintf(status, sizeof(status), "Đã thêm proxy mới và lọc: giữ %d proxy dùng được", n);
    }
    int sel = 0, top = 0;
    for (int i = 0; i < n; i++) if (cur[0] && strcmp(list[i], cur) == 0) { sel = i + 1; break; }
    if (sel >= VIS) top = sel - VIS + 1;
    for (;;) {
        if (!appletMainLoop()) return;
        SDL_Event e;
        while (SDL_PollEvent(&e)) input_event(&e);
        input_update();
        Action a;
        bool quit = false;
        while ((a = input_next()) != ACT_NONE) {
            int total = n + 1;                   // hàng 0 = "Tắt proxy"
            if (a == ACT_B || a == ACT_PLUS) quit = true;
            if (a == ACT_UP && sel > 0) sel--;
            if (a == ACT_DOWN && sel < total - 1) sel++;
            if (a == ACT_L) sel = sel > VIS ? sel - VIS : 0;
            if (a == ACT_R) sel = sel + VIS < total ? sel + VIS : total - 1;
            if (a == ACT_Y) {
                if (n > 0) {
                    n = net_geo_filter(list, cty, n, proxy_filter_cb);
                    sel = 0; top = 0;
                    snprintf(status, sizeof(status), "Đã lọc: giữ %d proxy dùng được (đã xoá proxy chết)", n);
                }
            }
            if (a == ACT_MINUS) {
                net_geo_reset_list();
                proxy_picker_msg("Đang tải lại danh sách proxy...", "");
                n = net_geo_list(list, cty, MAXP);
                sel = 0; top = 0;
                snprintf(status, sizeof(status), "Đã tải lại: %d proxy", n);
            }
            if (a == ACT_ZL) {
                // Nhập proxy thủ công, vd proxy chạy trên máy tính (VPN) trong mạng WiFi nhà: 192.168.1.5:8888
                char in[96];
                prompt_keyboard("Proxy thủ công", "Nhập ip:port (vd 192.168.1.5:8888) hoặc socks5://ip:port", "", in, sizeof(in));
                if (in[0] && n < MAXP) {
                    char norm[96];
                    if (strstr(in, "://")) snprintf(norm, sizeof(norm), "%s", in);
                    else snprintf(norm, sizeof(norm), "http://%s", in);
                    memmove(list[1], list[0], (size_t)n * sizeof(list[0]));
                    memmove(cty[1], cty[0], (size_t)n * sizeof(cty[0]));
                    n++;
                    snprintf(list[0], 96, "%s", norm);
                    snprintf(cty[0], 4, "LAN");
                    net_geo_save_list(list, cty, n);
                    net_geo_set(norm);
                    kk_reload_after_proxy();
                    snprintf(cur, sizeof(cur), "%s", norm);
                    sel = 1; top = 0;
                    snprintf(status, sizeof(status), "Đã thêm và dùng: %s (nhấn A để thử)", norm);
                }
            }
            if (a == ACT_A || a == ACT_X) {
                if (sel == 0) {
                    net_geo_set("");
                    kk_reload_after_proxy();
                    cur[0] = '\0';
                    snprintf(status, sizeof(status), "Đã tắt proxy (đi thẳng)");
                } else if (a == ACT_X) {
                    net_geo_set(list[sel - 1]);
                    kk_reload_after_proxy();
                    snprintf(cur, sizeof(cur), "%s", list[sel - 1]);
                    snprintf(status, sizeof(status), "Đã chọn (chưa thử): %s", list[sel - 1]);
                } else {
                    proxy_picker_msg("Đang thử proxy với KKPhim (tối đa ~15 giây)...", list[sel - 1]);
                    if (net_geo_test(list[sel - 1])) {
                        net_geo_set(list[sel - 1]);
                        kk_reload_after_proxy();
                        snprintf(cur, sizeof(cur), "%s", list[sel - 1]);
                        snprintf(status, sizeof(status), "OK - đã dùng proxy này, đang tải lại KKPhim");
                    } else {
                        // không dùng được -> xoá khỏi danh sách
                        int k = sel - 1;
                        for (int j = k; j < n - 1; j++) { snprintf(list[j], 96, "%s", list[j + 1]); snprintf(cty[j], 4, "%s", cty[j + 1]); }
                        n--;
                        net_geo_save_list(list, cty, n);
                        if (sel > n) sel = n;
                        snprintf(status, sizeof(status), "Proxy này không dùng được -> đã xoá khỏi danh sách");
                    }
                }
            }
        }
        if (quit) return;
        int total = n + 1;
        if (sel < top) top = sel;
        if (sel >= top + VIS) top = sel - VIS + 1;
        ui_begin_frame();
        SDL_SetRenderDrawColor(R, COL_BG.r, COL_BG.g, COL_BG.b, 255);
        SDL_RenderClear(R);
        ui_text(FONT_TITLE, "Proxy VN / Singapore (KKPhim)", 40, 20, COL_TEXT);
        char info[160];
        snprintf(info, sizeof(info), "%d proxy  ·  đang dùng: %s", n, cur[0] ? cur : "tắt");
        ui_text_right(FONT_SMALL, info, SCREEN_W - 40, 30, COL_TEXT_DIM);
        if (n == 0) ui_text(FONT_SMALL, "Danh sách trống. Nhấn - để tải lại danh sách mới. B để thoát.", 40, 76, COL_BADGE);
        for (int i = 0; i < VIS && top + i < total; i++) {
            int idx = top + i, y = 84 + i * 33;
            bool f = (idx == sel);
            if (f) ui_rounded_rect(30, y - 2, SCREEN_W - 60, 31, 8, COL_PANEL_3);
            if (idx == 0) {
                ui_text(FONT_SMALL, "Tắt proxy (đi thẳng)", 46, y, cur[0] ? COL_TEXT : COL_GREEN);
            } else {
                bool in_use = cur[0] && strcmp(list[idx - 1], cur) == 0;
                ui_text(FONT_SMALL, cty[idx - 1], 46, y, COL_ACCENT_L);
                ui_text_clip(FONT_SMALL, list[idx - 1], 100, y, 700, in_use ? COL_GREEN : COL_TEXT);
                if (in_use) ui_text(FONT_SMALL, "đang dùng", 830, y, COL_GREEN);
            }
        }
        if (status[0]) ui_text_clip(FONT_SMALL, status, 40, 640, SCREEN_W - 80, COL_ACCENT_L);
        int hx = ui_button_hint(40, HINT_Y, "A", "Thử & dùng");
        hx = ui_button_hint(hx, HINT_Y, "X", "Dùng luôn");
        hx = ui_button_hint(hx, HINT_Y, "Y", "Lọc hết");
        hx = ui_button_hint(hx, HINT_Y, "-", "Tải lại");
        hx = ui_button_hint(hx, HINT_Y, "ZL", "Nhập tay");
        ui_button_hint(hx, HINT_Y, "B", "Đóng");
        SDL_RenderPresent(R);
    }
}

static void play_direct_link(void) {
    static char last[512] = "https://";
    char url[512];
    prompt_keyboard("Phát link trực tiếp", "Dán link video .m3u8 hoặc .mp4", last, url, sizeof(url));
    if (!url[0] || strcmp(url, "https://") == 0) return;
    snprintf(last, sizeof(last), "%s", url);
    if (strncmp(url, "http", 4) != 0) { toast("Link phải bắt đầu bằng http:// hoặc https://"); return; }
    PvSession ps;
    memset(&ps, 0, sizeof(ps));
    ps.url = url;
    ps.title = "Link trực tiếp";
    ps.subtitle = url;
    if (pv_play(R, &ps) == PV_ERROR) toast("%s", ps.err[0] ? ps.err : "Không phát được video");
}

// ======================================================================
// Cập nhật app
// ======================================================================
static void draw_message_screen(const char *title, const char *line1, const char *line2) {
    ui_begin_frame();
    SDL_SetRenderDrawColor(R, COL_BG.r, COL_BG.g, COL_BG.b, 255);
    SDL_RenderClear(R);
    if (g_logo_big) { SDL_Rect d = { SCREEN_W / 2 - 48, 200, 96, 96 }; SDL_RenderCopy(R, g_logo_big, NULL, &d); }
    ui_text_center(FONT_TITLE, title, SCREEN_W / 2, 320, COL_TEXT);
    if (line1) ui_text_center(FONT_BODY, line1, SCREEN_W / 2, 370, COL_TEXT_DIM);
    if (line2) ui_text_center(FONT_SMALL, line2, SCREEN_W / 2, 410, COL_TEXT_MUTE);
    SDL_RenderPresent(R);
}

static void do_update_flow(void) {
    if (!g_update.available) return;
    char l1[96];
    snprintf(l1, sizeof(l1), "Đang tải SwitchStream v%s...", g_update.latest_version);
    draw_message_screen("Đang cập nhật", l1, "Đừng tắt máy trong lúc tải");
    int rc = update_download_and_install(g_update.download_url, INSTALL_PATH);
    if (rc == 0) draw_message_screen("Cập nhật xong!", "Nhấn nút bất kỳ để thoát, rồi mở lại app để dùng bản mới.", NULL);
    else draw_message_screen("Cập nhật thất bại", "Kiểm tra mạng rồi thử lại sau. Nhấn nút bất kỳ để tiếp tục.", NULL);

    // Chờ 1 lần bấm nút
    for (;;) {
        if (!appletMainLoop()) { g_running = false; return; }
        SDL_Event e;
        bool pressed = false;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_JOYBUTTONDOWN || e.type == SDL_KEYDOWN) pressed = true;
            if (e.type == SDL_QUIT) { g_running = false; return; }
        }
        if (pressed) break;
        SDL_Delay(16);
    }
    while (input_next() != ACT_NONE) {}
    if (rc == 0) g_running = false;   // thoát để người dùng mở lại bản mới
}

// ======================================================================
// Cài đặt
// ======================================================================
enum { SET_REPO, SET_DIRECT, SET_PROXY, SET_XEM20, SET_XEM20_OUT, SET_LOG, SET_UPDATE, SET_CLEAR_HIST, SET_CLEAR_FAV, SET_ABOUT, SET_COUNT };
static int g_set_sel;
static int g_set_confirm = -1;       // mục đang chờ bấm A lần 2 để xác nhận xoá
static Uint32 g_set_confirm_until;

// ======================================================================
// VẼ
// ======================================================================
// Các nguồn đặt ảnh dọc/ngang ở thumb_url hay poster_url không thống nhất.
// Chọn theo hình dạng THẬT của ảnh: portrait=true -> cần ảnh dọc (thẻ phim),
// false -> cần ảnh ngang (banner, nền). Chỉ tải ảnh thứ 2 khi ảnh đầu sai dạng.
// Mỗi nguồn để ảnh dọc ở thumb_url hoặc poster_url. Học dần theo ảnh đã tải:
// >0: thumb_url hay là ảnh dọc, <0: poster_url hay là ảnh dọc. Đổi nguồn thì học lại.
static int g_thumb_portrait_score;
static char g_score_base[256];

static void learn_orientation(bool thumb_is_portrait) {
    if (strcmp(g_score_base, g_base) != 0) { snprintf(g_score_base, sizeof(g_score_base), "%s", g_base); g_thumb_portrait_score = 0; }
    if (thumb_is_portrait && g_thumb_portrait_score < 20) g_thumb_portrait_score++;
    if (!thumb_is_portrait && g_thumb_portrait_score > -20) g_thumb_portrait_score--;
}

// Chọn ảnh đúng hình dạng: portrait=true -> ảnh dọc (thẻ phim), false -> ảnh ngang
// (banner, nền). a = thumb_url, b = poster_url. Chỉ tải ảnh thứ 2 khi chưa biết/ảnh đầu sai dạng.
static SDL_Texture *pick_image(const char *thumb, const char *poster, bool portrait, int max_dim, const char **used) {
    bool same_base = strcmp(g_score_base, g_base) == 0;
    int score = same_base ? g_thumb_portrait_score : 0;
    // thứ tự thử: theo điều đã học được
    bool thumb_first = portrait ? (score >= 0) : (score < 0);
    if (score == 0) thumb_first = portrait;                       // chưa biết: ảnh dọc thường là thumb
    const char *a = thumb_first ? thumb : poster;
    const char *b = thumb_first ? poster : thumb;
    if (!a || !a[0]) { a = b; b = NULL; }
    if (used) *used = a;
    SDL_Texture *t = img_get(a, max_dim);
    if (!t) return NULL;
    int w, h;
    SDL_QueryTexture(t, NULL, NULL, &w, &h);
    bool is_portrait = h > w;
    if (a == thumb && w != h) learn_orientation(is_portrait);
    else if (a == poster && w != h && thumb && thumb[0]) learn_orientation(!is_portrait);
    if (is_portrait == portrait || !b || !b[0] || strcmp(a, b) == 0) return t;
    // sai dạng: chỉ tải ảnh kia khi đã chắc chắn nguồn này để ngược (tránh tải đôi mọi ảnh)
    SDL_Texture *t2 = img_get(b, max_dim);
    if (t2) {
        SDL_QueryTexture(t2, NULL, NULL, &w, &h);
        if ((h > w) == portrait) { if (used) *used = b; return t2; }
    }
    return t;
}

static void draw_card(int x, int y, int w, int h, const char *img, const char *img2, const char *name,
                      const char *badge, const char *sub, bool focused, RGBA bg) {
    SDL_Texture *t = pick_image(img, img2, true, 360, &img);
    if (t) {
        ui_image_cover(t, x, y, w, h, 255);
    } else {
        ui_rounded_rect(x, y, w, h, 12, COL_PANEL_2);
        ui_icon("movie", x + w / 2 - 20, y + h / 2 - 34, 40, COL_TEXT_MUTE);
        if (!img_failed(img)) ui_spinner(x + w / 2, y + h / 2 + 30, 10, COL_TEXT_MUTE);
    }
    // phủ tối phần dưới để chữ dễ đọc
    ui_gradient_v(x, y + h - 96, w, 96, rgba_a(COL_BLACK, 0), rgba_a(COL_BLACK, 230));
    ui_text_clip(FONT_SMALL, name, x + 10, y + h - 54, w - 20, COL_WHITE);

    int bx = x + 10, by = y + h - 28;
    if (badge && badge[0]) {
        int bw, bh;
        ui_text_size(FONT_TINY, badge, &bw, &bh);
        if (bw > 60) bw = 60;
        ui_rounded_rect(bx, by, bw + 12, 20, 5, COL_BADGE);
        ui_text_clip(FONT_TINY, badge, bx + 6, by + (20 - bh) / 2, 60, COL_BLACK);
        bx += bw + 18;
    }
    if (sub && sub[0]) ui_text_clip(FONT_TINY, sub, bx, by + 2, x + w - 8 - bx, COL_TEXT_DIM);

    ui_round_corners(x, y, w, h, bg);
    if (focused) {
        ui_rounded_border(x - 5, y - 5, w + 10, h + 10, 16, 3, COL_ACCENT);
        ui_rounded_border(x - 7, y - 7, w + 14, h + 14, 18, 2, rgba_a(COL_ACCENT, 90));
    }
}

static void draw_more_tile(int x, int y, bool focused) {
    ui_rounded_rect(x, y, CARD_W, CARD_H, 12, focused ? COL_PANEL_3 : COL_PANEL);
    ui_circle(x + CARD_W / 2, y + CARD_H / 2 - 18, 28, rgba_a(COL_ACCENT, 60));
    ui_icon("explore", x + CARD_W / 2 - 16, y + CARD_H / 2 - 34, 32, COL_ACCENT_L);
    ui_text_center(FONT_SMALL, "Xem thêm", x + CARD_W / 2, y + CARD_H / 2 + 22, COL_TEXT);
    if (focused) ui_rounded_border(x - 5, y - 5, CARD_W + 10, CARD_H + 10, 16, 3, COL_ACCENT);
}

static void draw_sidebar(void) {
    ui_fill_rect(0, 0, SIDEBAR_W, SCREEN_H, COL_SIDEBAR);
    if (g_logo) { SDL_Rect d = { 18, 20, 46, 46 }; SDL_RenderCopy(R, g_logo, NULL, &d); }
    int w = ui_text(FONT_TITLE, "Switch", 72, 26, COL_TEXT);
    ui_text(FONT_TITLE, "Stream", 72 + w, 26, COL_ACCENT_L);

    for (int i = 0; i < NAV_COUNT; i++) {
        int x = 14, y = 96 + i * 58, iw = SIDEBAR_W - 28, ih = 50;
        bool current = (i == g_nav_current);
        bool focused = (g_area == AREA_SIDEBAR && i == g_nav_sel);
        if (current) ui_rounded_rect(x, y, iw, ih, 14, COL_ACCENT);
        else if (focused) ui_rounded_rect(x, y, iw, ih, 14, COL_PANEL_3);
        if (focused) ui_rounded_border(x - 3, y - 3, iw + 6, ih + 6, 16, 2, COL_WHITE);
        RGBA tc = (current || focused) ? COL_WHITE : COL_TEXT_DIM;
        ui_icon(NAV[i].icon, x + 16, y + 12, 26, tc);
        ui_text(FONT_BODY, NAV[i].label, x + 56, y + (ih - ui_font_h(FONT_BODY)) / 2, tc);
    }

    char ver[48];
    snprintf(ver, sizeof(ver), "v%s", APP_VERSION);
    ui_text(FONT_TINY, ver, 22, SCREEN_H - 34, COL_TEXT_MUTE);
    if (g_update.available) {
        char nv[64];
        snprintf(nv, sizeof(nv), "Có bản v%s", g_update.latest_version);
        ui_rounded_rect(70, SCREEN_H - 38, 140, 24, 12, COL_ACCENT_2);
        ui_text_center(FONT_TINY, nv, 140, SCREEN_H - 35, COL_WHITE);
    }
}

static void draw_wifi(int x, int y) {
    // 4 vạch sóng theo cường độ WiFi
    static u32 strength = 0;
    static bool ok = false;
    static Uint32 next_check = 0;
    if (SDL_GetTicks() >= next_check) {
        NifmInternetConnectionType type;
        NifmInternetConnectionStatus st;
        u32 s = 0;
        ok = R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &s, &st)) &&
             st == NifmInternetConnectionStatus_Connected;
        strength = ok ? s : 0;
        next_check = SDL_GetTicks() + 1000;
    }
    for (int i = 0; i < 4; i++) {
        int bh = 6 + i * 5;
        RGBA c = (ok && (int)strength >= i) ? COL_TEXT : COL_TEXT_MUTE;
        ui_rounded_rect(x + i * 7, y + 22 - bh, 5, bh, 2, c);
    }
}

static void draw_topbar(void) {
    // Ô tìm kiếm
    int sx = 304, sy = 18, sw = 500, sh = 52;
    bool fs = (g_area == AREA_TOP && g_top_sel == 0);
    ui_rounded_rect(sx, sy, sw, sh, 26, fs ? COL_PANEL_3 : COL_PANEL);
    if (fs) ui_rounded_border(sx - 3, sy - 3, sw + 6, sh + 6, 29, 2, COL_ACCENT);
    ui_icon("search", sx + 20, sy + 13, 26, COL_TEXT_DIM);
    ui_text_clip(FONT_BODY, g_last_keyword[0] ? g_last_keyword : "Tìm kiếm phim...", sx + 60,
                 sy + (sh - ui_font_h(FONT_BODY)) / 2, sw - 80, g_last_keyword[0] ? COL_TEXT : COL_TEXT_DIM);

    // Nút Repository (mảnh ghép) + tên nguồn đang dùng
    int px = sx + sw + 18;
    bool fr = (g_area == AREA_TOP && g_top_sel == 1) || g_repo_open;
    ui_rounded_rect(px, sy, 52, 52, 26, fr ? COL_ACCENT : COL_PANEL);
    if (g_area == AREA_TOP && g_top_sel == 1) ui_rounded_border(px - 3, sy - 3, 58, 58, 29, 2, COL_WHITE);
    ui_icon("puzzle", px + 13, sy + 13, 26, fr ? COL_WHITE : COL_ACCENT_L);
    const RepoEntry *a = repo_get_active(&g_repos);
    if (a) {
        ui_text(FONT_TINY, "Nguồn", px + 64, sy + 6, COL_TEXT_MUTE);
        ui_text_clip(FONT_SMALL, a->name, px + 64, sy + 24, 150, COL_TEXT);
    }

    // WiFi + đồng hồ
    char clock[16] = "--:--";
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    if (tm) strftime(clock, sizeof(clock), "%H:%M", tm);
    ui_text_right(FONT_TITLE, clock, SCREEN_W - 24, 26, COL_TEXT);
    int cw, chh;
    ui_text_size(FONT_TITLE, clock, &cw, &chh);
    draw_wifi(SCREEN_W - 24 - cw - 46, 30);
}

static void draw_hero(int y) {
    int n = hero_count();
    int x = CX, w = CW, h = HERO_H;
    bool focused = (g_area == AREA_CONTENT && g_home_focus == 0);
    if (n == 0) {
        ui_rounded_rect(x, y, w, h, 18, COL_PANEL);
        if (g_rows[0].state == 0) ui_spinner(x + w / 2, y + h / 2, 22, COL_ACCENT);
        else ui_text_center(FONT_BODY, "Không tải được phim. Kiểm tra mạng hoặc đổi nguồn (nút Y).",
                            x + w / 2, y + h / 2 - 12, COL_TEXT_DIM);
        return;
    }
    const MovieSummary *m = &g_rows[0].page->items[g_hero % n];
    SDL_Texture *t = pick_image(m->thumb_url, m->poster_url, false, 960, NULL);
    if (t) ui_image_cover(t, x, y, w, h, 255);
    else ui_rounded_rect(x, y, w, h, 18, COL_PANEL);
    ui_gradient_h(x, y, w * 2 / 3, h, rgba_a(COL_BG, 245), rgba_a(COL_BG, 0));
    ui_gradient_v(x, y + h - 120, w, 120, rgba_a(COL_BG, 0), rgba_a(COL_BG, 200));

    ui_text_clip(FONT_HERO, m->name, x + 40, y + 46, 620, COL_WHITE);
    const char *sub = m->original_name[0] ? m->original_name : "";
    ui_text_clip(FONT_BODY, sub, x + 42, y + 106, 600, COL_TEXT);

    // badge chất lượng / tập
    int bx = x + 42, by = y + 146;
    if (m->quality[0]) {
        int bw, bh;
        ui_text_size(FONT_TINY, m->quality, &bw, &bh);
        ui_rounded_rect(bx, by, bw + 14, 24, 6, COL_BADGE);
        ui_text(FONT_TINY, m->quality, bx + 7, by + (24 - bh) / 2, COL_BLACK);
        bx += bw + 24;
    }
    if (m->current_episode[0]) ui_text_clip(FONT_SMALL, m->current_episode, bx, by + 1, 300, COL_TEXT_DIM);

    // nút Xem ngay
    int btx = x + 40, bty = y + 206, btw = 190, bth = 54;
    ui_rounded_rect(btx, bty, btw, bth, 14, COL_WHITE);
    ui_icon("play", btx + 26, bty + 15, 24, COL_BG);
    ui_text(FONT_BODY, "Xem ngay", btx + 62, bty + (bth - ui_font_h(FONT_BODY)) / 2, COL_BG);
    if (focused) ui_rounded_border(btx - 5, bty - 5, btw + 10, bth + 10, 18, 3, COL_ACCENT);

    // chấm chuyển trang
    int total = n * 16;
    int dx = x + w / 2 - total / 2;
    for (int i = 0; i < n; i++) {
        if (i == g_hero % n) ui_rounded_rect(dx, y + h - 22, 24, 8, 4, COL_ACCENT);
        else ui_circle(dx + 4, y + h - 18, 4, rgba_a(COL_WHITE, 120));
        dx += (i == g_hero % n) ? 32 : 16;
    }
    ui_round_corners(x, y, w, h, COL_BG);
    if (focused) ui_rounded_border(x - 4, y - 4, w + 8, h + 8, 20, 2, rgba_a(COL_ACCENT, 160));
}

static void draw_home(void) {
    int y0 = CT - (int)g_home_scroll;
    if (y0 + HERO_H > CT - 10) draw_hero(y0);

    for (int r = 0; r < HOME_ROWS; r++) {
        HomeRow *row = &g_rows[r];
        int ry = y0 + ROWS_Y0 + r * ROW_H;
        if (ry > CB || ry + ROW_H < CT) continue;
        bool row_focus = (g_area == AREA_CONTENT && g_home_focus == r + 1);

        ui_icon(row->icon, CX, ry + 6, 28, COL_WHITE);
        ui_text(FONT_TITLE, row->title, CX + 38, ry + 4, row_focus ? COL_WHITE : COL_TEXT);
        ui_text_right(FONT_SMALL, "Xem thêm  >", CX + CW, ry + 12, COL_TEXT_DIM);

        int cy = ry + 50;
        if (row->state == 0) {
            for (int i = 0; i < 6; i++) ui_rounded_rect(CX + i * ROW_STRIDE, cy, CARD_W, CARD_H, 12, COL_PANEL);
            ui_spinner(CX + CW / 2, cy + CARD_H / 2, 18, COL_ACCENT);
            continue;
        }
        if (row->state == 2) {
            ui_rounded_rect(CX, cy, CW, 80, 14, row_focus ? COL_PANEL_3 : COL_PANEL);
            ui_text(FONT_BODY, "Không tải được hàng này. Nhấn A để thử lại.", CX + 24, cy + 26, COL_TEXT_DIM);
            if (row_focus) ui_rounded_border(CX - 4, cy - 4, CW + 8, 88, 18, 3, COL_ACCENT);
            continue;
        }

        // Cắt ngang vùng nội dung để thẻ trượt không tràn sang sidebar
        SDL_Rect clip = { CX - 10, CT - 6, CW + 30, CB - CT + 6 };
        SDL_RenderSetClipRect(R, &clip);
        int n = row_items(row);
        for (int i = 0; i <= n; i++) {
            int cx = CX + i * ROW_STRIDE - (int)row->sx;
            if (cx + CARD_W < CX - 20 || cx > CX + CW + 20) continue;
            bool f = row_focus && row->col == i;
            if (i == n) { draw_more_tile(cx, cy, f); continue; }
            const MovieSummary *m = &row->page->items[i];
            draw_card(cx, cy, CARD_W, CARD_H, m->thumb_url, m->poster_url, m->name, m->quality, m->current_episode, f, COL_BG);
        }
        SDL_RenderSetClipRect(R, &g_main_clip);
    }
}

static void draw_grid(void) {
    int y0 = CT - (int)g_grid.scroll;
    // Tiêu đề
    ui_text_clip(FONT_TITLE, g_grid.title, CX, y0 + 6, 700, COL_TEXT);
    char info[96] = "";
    if (g_grid.kind == GRID_API || g_grid.kind == GRID_SEARCH) {
        if (g_grid.total_items) snprintf(info, sizeof(info), "%d phim", g_grid.total_items);
    } else {
        snprintf(info, sizeof(info), "%d phim", g_grid.count);
    }
    ui_text_right(FONT_SMALL, info, CX + CW, y0 + 14, COL_TEXT_DIM);

    int gy = y0 + 56;
    if (g_grid.count == 0) {
        if (g_grid.loading) ui_spinner(CX + CW / 2, CT + 220, 24, COL_ACCENT);
        else {
            const char *msg = "Không có phim nào.";
            if (g_grid.kind == GRID_FAV) msg = "Chưa có phim yêu thích. Mở 1 phim rồi nhấn Y để thêm.";
            else if (g_grid.kind == GRID_HIST) msg = "Chưa xem phim nào.";
            else if (g_grid.failed) msg = "Không tải được danh sách. Nhấn A để thử lại.";
            ui_text_center(FONT_BODY, msg, CX + CW / 2, CT + 200, COL_TEXT_DIM);
        }
        return;
    }
    for (int i = 0; i < g_grid.count; i++) {
        int col = i % GRID_COLS, row = i / GRID_COLS;
        int x = CX + col * (CARD_W + GRID_GAP);
        int y = gy + row * GRID_ROW_H;
        if (y > CB || y + CARD_H < CT - 10) continue;
        GridItem *gi = &g_grid.items[i];
        bool f = (g_area == AREA_CONTENT && g_grid.sel == i);
        const char *sub = gi->badge[0] ? gi->badge : gi->m.current_episode;
        draw_card(x, y, CARD_W, CARD_H, gi->m.thumb_url, gi->m.poster_url, gi->m.name, gi->m.quality, sub, f, COL_BG);
    }
    if (g_grid.loading) {
        int rows = (g_grid.count + GRID_COLS - 1) / GRID_COLS;
        int ly = gy + rows * GRID_ROW_H + 20;
        if (ly < CB) ui_spinner(CX + CW / 2, ly + 10, 16, COL_ACCENT);
    }
}

static void explore_layout(void) {
    // Tính vị trí chip (toạ độ trước khi trừ cuộn), mỗi nhóm có tiêu đề riêng
    int cols = 5, cw = 186, ch = 54, gap = (CW - cols * cw) / (cols - 1);
    int y = 60, idx = 0;
    int counts[3] = { N_GENRES, N_COUNTRIES, N_YEARS };
    for (int s = 0; s < 3; s++) {
        y += 44;                                    // chỗ cho tiêu đề nhóm
        for (int i = 0; i < counts[s]; i++, idx++) {
            g_ex_rects[idx].x = CX + (i % cols) * (cw + gap);
            g_ex_rects[idx].y = y + (i / cols) * (ch + 14);
            g_ex_rects[idx].w = cw;
            g_ex_rects[idx].h = ch;
        }
        y += ((counts[s] + cols - 1) / cols) * (ch + 14) + 20;
    }
}

static void draw_explore(void) {
    int off = CT - (int)g_ex_scroll;
    ui_text(FONT_TITLE, "Khám phá", CX, off + 6, COL_TEXT);
    const char *heads[3] = { "Thể loại", "Quốc gia", "Năm phát hành" };
    int starts[3] = { 0, N_GENRES, N_GENRES + N_COUNTRIES };
    for (int s = 0; s < 3; s++) {
        int hy = g_ex_rects[starts[s]].y - 40 + off;
        ui_text(FONT_BODY, heads[s], CX, hy, COL_ACCENT_L);
    }
    for (int i = 0; i < N_CHIPS; i++) {
        SDL_Rect rc = g_ex_rects[i];
        rc.y += off;
        if (rc.y > CB || rc.y + rc.h < CT) continue;
        bool f = (g_area == AREA_CONTENT && g_ex_sel == i);
        const char *label, *path;
        chip_get(i, &label, &path);
        ui_rounded_rect(rc.x, rc.y, rc.w, rc.h, 14, f ? COL_ACCENT : COL_PANEL);
        ui_text_center(FONT_BODY, label, rc.x + rc.w / 2, rc.y + (rc.h - ui_font_h(FONT_BODY)) / 2, COL_TEXT);
        if (f) ui_rounded_border(rc.x - 4, rc.y - 4, rc.w + 8, rc.h + 8, 18, 2, COL_WHITE);
    }
}

static void draw_settings(void) {
    ui_text(FONT_TITLE, "Cài đặt", CX, CT + 6, COL_TEXT);
    const RepoEntry *a = repo_get_active(&g_repos);
    char sub[SET_COUNT][200];
    snprintf(sub[SET_REPO], 200, "Đang dùng: %s  ·  %d nguồn đã cài", a ? a->name : "-", g_repos.count);
    if (g_update_state == 1) snprintf(sub[SET_UPDATE], 200, "Đang kiểm tra...");
    else if (g_update.available) snprintf(sub[SET_UPDATE], 200, "Có bản mới v%s — nhấn A để cập nhật", g_update.latest_version);
    else if (g_update.error[0]) snprintf(sub[SET_UPDATE], 200, "Bản hiện tại v%s  ·  %s", APP_VERSION, g_update.error);
    else snprintf(sub[SET_UPDATE], 200, "Bạn đang dùng bản mới nhất (v%s)", APP_VERSION);
    snprintf(sub[SET_CLEAR_HIST], 200, "%d phim trong lịch sử", g_hist.count);
    snprintf(sub[SET_CLEAR_FAV], 200, "%d phim yêu thích", g_fav.count);
    snprintf(sub[SET_LOG], 200, "Xem lỗi của lần phát video gần nhất (gửi ảnh này để dò lỗi)");
    snprintf(sub[SET_DIRECT], 200, "Dán link video .m3u8 / .mp4 để xem thử bằng trình phát của app");
    { char cur[96]; net_geo_current(cur, sizeof(cur));
      if (cur[0]) snprintf(sub[SET_PROXY], 200, "Đang dùng: %s  ·  chỉ áp dụng cho KKPhim", cur);
      else snprintf(sub[SET_PROXY], 200, "Đang tắt  ·  nhấn A để chọn proxy VN/Singapore từ danh sách (dùng cho KKPhim)"); }
    snprintf(sub[SET_XEM20], 200, xem20_logged_in() ? (xem20_has_account() ? "Đã đăng nhập (đã lưu tài khoản, tự đăng nhập lại)  ·  nhấn A để đổi tài khoản" : "Đã đăng nhập  ·  nhấn A để đăng nhập lại / đổi tài khoản") : "Chưa đăng nhập  ·  nhấn A để nhập tài khoản và mật khẩu Xem20");
    snprintf(sub[SET_XEM20_OUT], 200, (xem20_logged_in() || xem20_has_account()) ? "Nhấn A để đăng xuất và xoá tài khoản Xem20 đã lưu" : "Chưa đăng nhập Xem20");
    snprintf(sub[SET_ABOUT], 200, "SwitchStream v%s  ·  Dữ liệu phim lấy từ các nguồn bạn cài", APP_VERSION);
    bool confirming = g_set_confirm >= 0 && SDL_GetTicks() < g_set_confirm_until;
    if (confirming) snprintf(sub[g_set_confirm], 200, "Nhấn A lần nữa để xác nhận xoá");

    const char *titles[SET_COUNT] = { "Quản lý Repository", "Phát link trực tiếp", "Proxy VN / Singapore (KKPhim)", "Đăng nhập Xem20", "Đăng xuất Xem20", "Xem log trình phát", "Kiểm tra cập nhật", "Xoá lịch sử xem",
                                      "Xoá danh sách yêu thích", "Giới thiệu" };
    const char *icons[SET_COUNT] = { "puzzle", "play", "explore", "puzzle", "trash", "info", "download", "trash", "heart", "info" };
    for (int i = 0; i < SET_COUNT; i++) {
        int x = CX, y = CT + 52 + i * 58, w = CW, h = 52;
        bool f = (g_area == AREA_CONTENT && g_set_sel == i);
        ui_rounded_rect(x, y, w, h, 16, f ? COL_PANEL_3 : COL_PANEL);
        if (f) ui_rounded_border(x - 3, y - 3, w + 6, h + 6, 19, 2, COL_ACCENT);
        ui_icon(icons[i], x + 22, y + 12, 28, (i == SET_UPDATE && g_update.available) ? COL_ACCENT_L : COL_TEXT);
        ui_text(FONT_BODY, titles[i], x + 72, y + 3, COL_TEXT);
        RGBA sc = (confirming && g_set_confirm == i) ? COL_RED : COL_TEXT_DIM;
        ui_text_clip(FONT_SMALL, sub[i], x + 72, y + 28, w - 100, sc);
    }
}

static void draw_chip(int *x, int y, const char *text, RGBA bg, RGBA fg) {
    if (!text || !text[0]) return;
    int w, h;
    ui_text_size(FONT_SMALL, text, &w, &h);
    if (w > 260) w = 260;
    ui_rounded_rect(*x, y, w + 20, 30, 8, bg);
    ui_text_clip(FONT_SMALL, text, *x + 10, y + (30 - h) / 2, 260, fg);
    *x += w + 30;
}

static void draw_detail(void) {
    MovieDetail *d = g_det.d;
    const char *name = d && d->name[0] ? d->name : g_det.from.name;
    const char *orig = d && d->original_name[0] ? d->original_name : g_det.from.original_name;
    const char *poster = d && d->poster_url[0] ? d->poster_url : poster_of(&g_det.from);
    const char *thumb = d && d->thumb_url[0] ? d->thumb_url : thumb_of(&g_det.from);

    // Nền: ảnh phim mờ tối
    SDL_Texture *bg = pick_image(thumb, poster, false, 960, NULL);
    if (bg) ui_image_cover(bg, 0, 0, SCREEN_W, SCREEN_H, 255);
    ui_fill_rect(0, 0, SCREEN_W, SCREEN_H, rgba_a(COL_BG, 205));
    ui_gradient_h(0, 0, SCREEN_W, SCREEN_H, rgba_a(COL_BG, 250), rgba_a(COL_BG, 120));
    ui_gradient_v(0, 380, SCREEN_W, SCREEN_H - 380, rgba_a(COL_BG, 120), rgba_a(COL_BG, 255));

    // Poster
    int px = 50, py = 50, pw = 240, ph = 360;
    SDL_Texture *pt = pick_image(thumb, poster, true, 360, NULL);
    if (pt) ui_image_cover(pt, px, py, pw, ph, 255);
    else { ui_rounded_rect(px, py, pw, ph, 14, COL_PANEL_2); ui_icon("movie", px + pw / 2 - 24, py + ph / 2 - 24, 48, COL_TEXT_MUTE); }
    ui_rounded_border(px, py, pw, ph, 12, 1, rgba_a(COL_WHITE, 40));

    int ix = 330, iw = SCREEN_W - ix - 50;
    ui_text_clip(FONT_HERO, name, ix, 44, iw, COL_WHITE);
    ui_text_clip(FONT_BODY, orig, ix, 102, iw, COL_TEXT_DIM);

    int cx = ix;
    if (d) {
        draw_chip(&cx, 140, d->quality, COL_BADGE, COL_BLACK);
        draw_chip(&cx, 140, d->language, COL_ACCENT_2, COL_WHITE);
        draw_chip(&cx, 140, d->year, COL_PANEL_3, COL_TEXT);
        draw_chip(&cx, 140, d->current_episode, COL_PANEL_3, COL_TEXT);
        draw_chip(&cx, 140, d->time, COL_PANEL_3, COL_TEXT);

        char line[700];
        int ly = 182;
        if (d->genres[0]) { snprintf(line, sizeof(line), "Thể loại: %s", d->genres); ui_text_clip(FONT_SMALL, line, ix, ly, iw, COL_TEXT); ly += 26; }
        if (d->country[0]) { snprintf(line, sizeof(line), "Quốc gia: %s", d->country); ui_text_clip(FONT_SMALL, line, ix, ly, iw, COL_TEXT); ly += 26; }
        if (d->casts[0]) { snprintf(line, sizeof(line), "Diễn viên: %s", d->casts); ui_text_clip(FONT_SMALL, line, ix, ly, iw, COL_TEXT_DIM); ly += 26; }
        ui_text_wrap(FONT_SMALL, d->description, ix, ly + 6, iw, (ly < 230) ? 4 : 3, 24, COL_TEXT_DIM);
    } else if (g_det.loading) {
        ui_spinner(ix + 20, 170, 16, COL_ACCENT);
    } else if (g_det.failed) {
        ui_text(FONT_BODY, "Không tải được thông tin phim. Nhấn A để thử lại.", ix, 160, COL_RED);
    }

    // Nút (cột thông tin, ngang đáy poster)
    int by = 354;
    px = ix;
    bool fz = (g_det.zone == 0);
    char play_label[96] = "Xem ngay";
    if (g_det.resume && d && g_det.server < d->server_count && g_det.ep < d->servers[g_det.server].item_count)
        snprintf(play_label, sizeof(play_label), "Xem tiếp: %s", d->servers[g_det.server].items[g_det.ep].name);
    int pw2, ph2;
    ui_text_size(FONT_BODY, play_label, &pw2, &ph2);
    int b1w = pw2 + 90 > 220 ? pw2 + 90 : 220;
    ui_rounded_rect(px, by, b1w, 56, 14, COL_ACCENT);
    ui_icon("play", px + 26, by + 16, 24, COL_WHITE);
    ui_text(FONT_BODY, play_label, px + 62, by + (56 - ph2) / 2, COL_WHITE);
    if (fz && g_det.btn == 0) ui_rounded_border(px - 5, by - 5, b1w + 10, 66, 18, 3, COL_WHITE);

    bool fav = store_find(&g_fav, g_det.from.slug) >= 0;
    int b2x = px + b1w + 18, b2w = 210;
    ui_rounded_rect(b2x, by, b2w, 56, 14, COL_PANEL_2);
    ui_icon("heart", b2x + 22, by + 16, 24, fav ? COL_RED : COL_TEXT);
    ui_text(FONT_BODY, fav ? "Đã yêu thích" : "Yêu thích", b2x + 58, by + (56 - ph2) / 2, COL_TEXT);
    if (fz && g_det.btn == 1) ui_rounded_border(b2x - 5, by - 5, b2w + 10, 66, 18, 3, COL_WHITE);

    // Server + tập
    if (!d) return;
    if (d->server_count == 0) {
        ui_text(FONT_BODY, "Phim chưa có tập nào để xem.", EP_X, EP_Y, COL_TEXT_DIM);
        return;
    }
    int sx = EP_X;
    for (int s = 0; s < d->server_count; s++) {
        int w, h;
        ui_text_size(FONT_SMALL, d->servers[s].server_name[0] ? d->servers[s].server_name : "Server", &w, &h);
        bool sel = (s == g_det.server);
        bool f = (g_det.zone == 1 && sel);
        ui_rounded_rect(sx, 434, w + 28, 34, 17, sel ? COL_ACCENT_2 : COL_PANEL);
        ui_text(FONT_SMALL, d->servers[s].server_name[0] ? d->servers[s].server_name : "Server", sx + 14, 434 + (34 - h) / 2, COL_TEXT);
        if (f) ui_rounded_border(sx - 3, 431, w + 34, 40, 20, 2, COL_WHITE);
        sx += w + 40;
    }

    EpisodeServer *sv = &d->servers[g_det.server];
    SDL_Rect clip = { 0, EP_Y + 8, SCREEN_W, CB - EP_Y - 8 };
    SDL_RenderSetClipRect(R, &clip);
    for (int i = 0; i < sv->item_count; i++) {
        int col = i % EP_COLS, row = i / EP_COLS;
        int x = EP_X + col * (EP_W + EP_GAP);
        int y = EP_Y + 16 + row * (EP_H + EP_GAP) - (int)g_det.ep_scroll;
        if (y > CB || y + EP_H < EP_Y) continue;
        bool f = (g_det.zone == 2 && g_det.ep == i);
        bool watched = g_det.resume && i == g_det.ep;
        ui_rounded_rect(x, y, EP_W, EP_H, 10, f ? COL_ACCENT : (watched ? COL_PANEL_3 : COL_PANEL));
        ui_text_clip(FONT_SMALL, sv->items[i].name, x + 10, y + (EP_H - ui_font_h(FONT_SMALL)) / 2, EP_W - 20,
                     COL_TEXT);
        if (f) ui_rounded_border(x - 3, y - 3, EP_W + 6, EP_H + 6, 13, 2, COL_WHITE);
    }
    SDL_RenderSetClipRect(R, NULL);
}

static void draw_repo_panel(void) {
    ui_fill_rect(0, 0, SCREEN_W, SCREEN_H, rgba_a(COL_BLACK, 130));
    int x = 800, y = 80, w = 455;
    int n = g_repos.count;
    int shown = n < REPO_VISIBLE ? n : REPO_VISIBLE;
    int h = 250 + shown * 68 + 70;
    ui_rounded_rect(x, y, w, h, 20, COL_PANEL);
    ui_rounded_border(x, y, w, h, 20, 1, rgba_a(COL_WHITE, 30));

    ui_icon("puzzle", x + 24, y + 22, 30, COL_ACCENT_L);
    ui_text(FONT_TITLE, "Quản lý Repository", x + 66, y + 20, COL_ACCENT_L);

    int iy = y + 74;
    // 0: Thêm Repository
    bool f0 = (g_repo_sel == 0);
    ui_rounded_rect(x + 18, iy, w - 36, 54, 12, f0 ? rgba_a(COL_ACCENT, 70) : COL_PANEL_2);
    if (f0) ui_rounded_border(x + 18, iy, w - 36, 54, 12, 2, COL_ACCENT);
    ui_icon("plus", x + 36, iy + 15, 24, COL_TEXT);
    ui_text(FONT_BODY, "Thêm Repository", x + 76, iy + (54 - ui_font_h(FONT_BODY)) / 2, COL_TEXT);
    iy += 62;
    // 1: Thêm link nhanh
    bool f1 = (g_repo_sel == 1);
    ui_rounded_rect(x + 18, iy, w - 36, 58, 12, f1 ? rgba_a(COL_ACCENT, 70) : COL_PANEL);
    if (f1) ui_rounded_border(x + 18, iy, w - 36, 58, 12, 2, COL_ACCENT);
    ui_icon("link", x + 36, iy + 17, 24, COL_TEXT);
    ui_text(FONT_BODY, "Thêm link nhanh", x + 76, iy + 6, COL_TEXT);
    ui_text(FONT_TINY, "Link repo / rút gọn / danh sách IPTV .m3u, vd: bit.ly/switchstream", x + 76, iy + 34, COL_TEXT_DIM);
    iy += 70;

    ui_fill_rect(x + 24, iy, w - 48, 1, rgba_a(COL_WHITE, 30));
    iy += 12;
    ui_text(FONT_SMALL, "Danh sách hiện có", x + 24, iy, COL_TEXT_DIM);
    iy += 30;

    for (int k = 0; k < shown; k++) {
        int i = g_repo_scroll + k;
        if (i >= n) break;
        const RepoEntry *r = &g_repos.items[i];
        bool f = (g_repo_sel == 2 + i);
        ui_rounded_rect(x + 18, iy, w - 36, 60, 12, f ? COL_PANEL_3 : COL_PANEL);
        if (f) ui_rounded_border(x + 18, iy, w - 36, 60, 12, 2, COL_ACCENT);
        ui_icon(r->enabled ? "check" : "circle", x + 32, iy + 16, 28, COL_WHITE);
        ui_text_clip(FONT_BODY, r->name, x + 74, iy + 6, w - 150, COL_TEXT);
        char sub[160];
        snprintf(sub, sizeof(sub), "%s  ·  Cập nhật: %s", r->repo_name[0] ? r->repo_name : "Repository",
                 r->added[0] ? r->added : "-");
        ui_text_clip(FONT_TINY, sub, x + 74, iy + 36, w - 150, COL_TEXT_DIM);
        ui_icon("dots", x + w - 56, iy + 16, 28, COL_TEXT_DIM);
        iy += 68;
    }
    if (n > REPO_VISIBLE) {
        char more[48];
        snprintf(more, sizeof(more), "%d/%d", (g_repo_sel >= 2 && g_repo_sel < 2 + n) ? g_repo_sel - 1 : 0, n);
        ui_text_right(FONT_TINY, more, x + w - 24, y + 236, COL_TEXT_MUTE);
    }

    // Làm mới
    bool fr = (g_repo_sel == 2 + n);
    ui_rounded_rect(x + 18, iy + 4, w - 36, 50, 14, fr ? COL_ACCENT : COL_PANEL_2);
    int lw, lh;
    ui_text_size(FONT_BODY, "Làm mới", &lw, &lh);
    int lx = x + w / 2 - (lw + 34) / 2;
    ui_icon("refresh", lx, iy + 16, 24, COL_TEXT);
    ui_text(FONT_BODY, "Làm mới", lx + 34, iy + 4 + (50 - lh) / 2, COL_TEXT);
    if (fr) ui_rounded_border(x + 18, iy + 4, w - 36, 50, 14, 2, COL_WHITE);
}

static void draw_hints(void) {
    int x = g_screen == SCR_DETAIL ? 50 : CX;
    if (g_screen != SCR_DETAIL) ui_fill_rect(SIDEBAR_W, HINT_Y - 6, SCREEN_W - SIDEBAR_W, SCREEN_H - HINT_Y + 6, COL_BG);
    if (g_repo_open) {
        x = ui_button_hint(x, HINT_Y, "A", "Chọn");
        x = ui_button_hint(x, HINT_Y, "X", "Xoá nguồn");
        x = ui_button_hint(x, HINT_Y, "B", "Đóng");
        return;
    }
    x = ui_button_hint(x, HINT_Y, "A", "Chọn");
    x = ui_button_hint(x, HINT_Y, "B", "Quay lại");
    if (g_screen == SCR_DETAIL) {
        x = ui_button_hint(x, HINT_Y, "Y", "Yêu thích");
        x = ui_button_hint(x, HINT_Y, "L/R", "Đổi server");
    } else {
        if (g_screen == SCR_GRID && (g_grid.kind == GRID_FAV || g_grid.kind == GRID_HIST))
            x = ui_button_hint(x, HINT_Y, "X", "Xoá phim");
        else
            x = ui_button_hint(x, HINT_Y, "X", "Tìm kiếm");
        x = ui_button_hint(x, HINT_Y, "Y", "Repository");
    }
    if (g_update.available) x = ui_button_hint(x, HINT_Y, "-", "Cập nhật app");
    ui_button_hint(x, HINT_Y, "+", "Thoát");
}

static void draw_toast(void) {
    if (!g_toast[0] || SDL_GetTicks() > g_toast_until) return;
    int w, h;
    ui_text_size(FONT_BODY, g_toast, &w, &h);
    if (w > 900) w = 900;
    int x = SCREEN_W / 2 - (w + 48) / 2 + (g_screen == SCR_DETAIL ? 0 : SIDEBAR_W / 2), y = 600;
    ui_rounded_rect(x, y, w + 48, h + 24, (h + 24) / 2, rgba_a(COL_PANEL_3, 245));
    ui_rounded_border(x, y, w + 48, h + 24, (h + 24) / 2, 1, COL_ACCENT);
    ui_text_clip(FONT_BODY, g_toast, x + 24, y + 12, 900, COL_TEXT);
}

// ======================================================================
// XỬ LÝ NÚT
// ======================================================================
static void open_nav(int id) {
    g_nav_current = id;
    g_nav_sel = id;
    switch (id) {
    case NAV_HOME: g_screen = SCR_HOME; break;
    case NAV_EXPLORE: g_screen = SCR_EXPLORE; break;
    case NAV_FAV: grid_open_saved(GRID_FAV); break;
    case NAV_HISTORY: grid_open_saved(GRID_HIST); break;
    case NAV_SETTINGS: g_screen = SCR_SETTINGS; g_set_sel = 0; break;
    default: grid_open_api(NAV[id].label, NAV[id].path, NAV[id].alt, SCR_NONE); break;
    }
    g_area = AREA_CONTENT;
}

static void open_repo_panel(void) {
    g_repo_open = true;
    g_repo_sel = 0;
    g_repo_scroll = 0;
}

static void handle_repo(Action a) {
    int n = g_repos.count;
    int last = 2 + n;
    switch (a) {
    case ACT_UP: if (g_repo_sel > 0) g_repo_sel--; break;
    case ACT_DOWN: if (g_repo_sel < last) g_repo_sel++; break;
    case ACT_B: case ACT_Y: g_repo_open = false; break;
    case ACT_X:
        if (g_repo_sel >= 2 && g_repo_sel < 2 + n) {
            if (n <= 1) { toast("Phải giữ lại ít nhất 1 nguồn"); break; }
            char nm[64];
            snprintf(nm, sizeof(nm), "%s", g_repos.items[g_repo_sel - 2].name);
            int was_active = g_repos.items[g_repo_sel - 2].enabled;
            repo_remove(&g_repos, g_repo_sel - 2);
            repo_save(&g_repos);
            toast("Đã xoá nguồn \"%s\"", nm);
            if (g_repo_sel > 1 + g_repos.count) g_repo_sel = 1 + g_repos.count;
            if (was_active) apply_active_source();
        }
        break;
    case ACT_A:
        if (g_repo_sel == 0 || g_repo_sel == 1) {
            char url[256], msg[160];
            if (g_repo_sel == 0)
                prompt_keyboard("Thêm Repository", "Dán link cài đặt Repository (URL file JSON)", "https://", url, sizeof(url));
            else
                prompt_keyboard("Thêm link nhanh", "Link repo, link rút gọn hoặc link IPTV/Xtream (.m3u, get.php)", "", url, sizeof(url));
            if (!url[0] || strcmp(url, "https://") == 0) break;
            draw_message_screen("Đang cài Repository...", url, NULL);
            int rc = repo_install_from_url(&g_repos, url, msg, sizeof(msg));
            toast("%s", msg);
            (void)rc;
        } else if (g_repo_sel < 2 + n) {
            int i = g_repo_sel - 2;
            if (!g_repos.items[i].enabled) {
                repo_set_active(&g_repos, i);
                repo_save(&g_repos);
                apply_active_source();
                toast("Đang dùng nguồn \"%s\"", g_repos.items[i].name);
                g_repo_open = false;
                g_screen = SCR_HOME; g_nav_current = g_nav_sel = NAV_HOME; g_area = AREA_CONTENT; g_home_focus = 0;
            }
        } else {
            char msg[160];
            draw_message_screen("Đang làm mới Repository...", NULL, NULL);
            repo_refresh_all(&g_repos, msg, sizeof(msg));
            toast("%s", msg);
        }
        break;
    default: break;
    }
    // giữ dòng đang chọn trong khung nhìn
    if (g_repo_sel >= 2 && g_repo_sel < 2 + n) {
        int i = g_repo_sel - 2;
        if (i < g_repo_scroll) g_repo_scroll = i;
        if (i >= g_repo_scroll + REPO_VISIBLE) g_repo_scroll = i - REPO_VISIBLE + 1;
    }
}

static void handle_sidebar(Action a) {
    switch (a) {
    case ACT_UP:
        if (g_nav_sel > 0) g_nav_sel--;
        else { g_area = AREA_TOP; g_top_sel = 0; }
        break;
    case ACT_DOWN: if (g_nav_sel < NAV_COUNT - 1) g_nav_sel++; break;
    case ACT_A: open_nav(g_nav_sel); break;
    case ACT_RIGHT:
        if (g_nav_sel != g_nav_current) open_nav(g_nav_sel);
        else g_area = AREA_CONTENT;
        break;
    default: break;
    }
}

static void handle_top(Action a) {
    switch (a) {
    case ACT_LEFT:
        if (g_top_sel > 0) g_top_sel--;
        else { g_area = AREA_SIDEBAR; g_nav_sel = g_nav_current >= 0 ? g_nav_current : 0; }
        break;
    case ACT_RIGHT: if (g_top_sel < 1) g_top_sel++; break;
    case ACT_DOWN: case ACT_B: g_area = AREA_CONTENT; break;
    case ACT_A:
        if (g_top_sel == 0) do_search();
        else open_repo_panel();
        break;
    default: break;
    }
}

static void to_sidebar(void) {
    g_area = AREA_SIDEBAR;
    g_nav_sel = g_nav_current >= 0 ? g_nav_current : 0;
}

static void handle_home(Action a) {
    int nh = hero_count();
    if (g_home_focus == 0) {
        switch (a) {
        case ACT_LEFT:
            if (g_hero > 0 && nh > 0) { g_hero--; g_hero_next = SDL_GetTicks() + 9000; }
            else to_sidebar();
            break;
        case ACT_RIGHT: if (nh > 0) { g_hero = (g_hero + 1) % nh; g_hero_next = SDL_GetTicks() + 9000; } break;
        case ACT_UP: g_area = AREA_TOP; g_top_sel = 0; break;
        case ACT_DOWN: g_home_focus = 1; break;
        case ACT_A: if (nh > 0) detail_open(&g_rows[0].page->items[g_hero % nh], g_base); break;
        case ACT_B: to_sidebar(); break;
        default: break;
        }
        return;
    }
    HomeRow *row = &g_rows[g_home_focus - 1];
    int slots = row_slots(row);
    switch (a) {
    case ACT_LEFT:
        if (row->col > 0) row->col--;
        else to_sidebar();
        break;
    case ACT_RIGHT: if (row->col < slots - 1) row->col++; break;
    case ACT_UP: g_home_focus--; break;
    case ACT_DOWN: if (g_home_focus < HOME_ROWS) g_home_focus++; break;
    case ACT_B: to_sidebar(); break;
    case ACT_A:
        if (row->state == 2) {
            row->state = 0;
            jobs_submit(JOB_LIST, TAG_ROW + (g_home_focus - 1), g_home_gen, g_base, row->path, 1);
        } else if (row->state == 1) {
            if (row->col < row_items(row)) detail_open(&row->page->items[row->col], g_base);
            else {
                g_nav_current = -1;
                grid_open_api(row->title, row->path, row->alt, SCR_HOME);
            }
        }
        break;
    default: break;
    }
}

static void handle_grid(Action a) {
    int n = g_grid.count;
    switch (a) {
    case ACT_LEFT:
        if (n && g_grid.sel % GRID_COLS > 0) g_grid.sel--;
        else to_sidebar();
        break;
    case ACT_RIGHT: if (g_grid.sel + 1 < n && (g_grid.sel + 1) % GRID_COLS != 0) g_grid.sel++; break;
    case ACT_UP:
        if (g_grid.sel >= GRID_COLS) g_grid.sel -= GRID_COLS;
        else { g_area = AREA_TOP; g_top_sel = 0; }
        break;
    case ACT_DOWN:
        if (g_grid.sel + GRID_COLS < n) g_grid.sel += GRID_COLS;
        else if (n && g_grid.sel / GRID_COLS < (n - 1) / GRID_COLS) g_grid.sel = n - 1;   // hàng cuối thiếu ô
        break;
    case ACT_A:
        if (n) detail_open(&g_grid.items[g_grid.sel].m, g_grid.items[g_grid.sel].base);
        else if (g_grid.failed && (g_grid.kind == GRID_API || g_grid.kind == GRID_SEARCH)) { g_grid.failed = 0; grid_request_page(1); }
        break;
    case ACT_X:
        if (g_grid.kind == GRID_FAV || g_grid.kind == GRID_HIST) {
            if (!n) break;
            SavedList *L = g_grid.kind == GRID_FAV ? &g_fav : &g_hist;
            int i = store_find(L, g_grid.items[g_grid.sel].m.slug);
            if (i >= 0) {
                store_remove(L, i);
                store_save(L, g_grid.kind == GRID_FAV ? "favorites" : "history");
                toast("Đã xoá khỏi %s", g_grid.kind == GRID_FAV ? "Yêu thích" : "Lịch sử");
            }
            grid_fill_saved();
        } else {
            do_search();
        }
        break;
    case ACT_B:
        if (g_grid.parent != SCR_NONE) {
            g_screen = g_grid.parent;
            g_nav_current = g_nav_sel = (g_screen == SCR_EXPLORE) ? NAV_EXPLORE : NAV_HOME;
            g_area = AREA_CONTENT;
        } else {
            to_sidebar();
        }
        break;
    default: break;
    }
    // gần cuối danh sách -> tải trang tiếp
    if ((g_grid.kind == GRID_API || g_grid.kind == GRID_SEARCH) && !g_grid.loading &&
        g_grid.page < g_grid.total_page && g_grid.count < GRID_MAX &&
        g_grid.sel >= g_grid.count - GRID_COLS * 2) {
        grid_request_page(g_grid.page + 1);
    }
}

static void handle_explore(Action a) {
    switch (a) {
    case ACT_LEFT: case ACT_RIGHT: case ACT_UP: case ACT_DOWN: {
        int nx = spatial_next(g_ex_rects, N_CHIPS, g_ex_sel, a);
        if (nx >= 0) g_ex_sel = nx;
        else if (a == ACT_LEFT) to_sidebar();
        else if (a == ACT_UP) { g_area = AREA_TOP; g_top_sel = 0; }
        break;
    }
    case ACT_A: {
        const char *label, *path;
        chip_get(g_ex_sel, &label, &path);
        char title[96];
        snprintf(title, sizeof(title), "%s", label);
        if (g_ex_sel >= N_GENRES + N_COUNTRIES) snprintf(title, sizeof(title), "Phim năm %s", label);
        grid_open_api(title, path, NULL, SCR_EXPLORE);
        break;
    }
    case ACT_B: to_sidebar(); break;
    default: break;
    }
}

static void handle_settings(Action a) {
    switch (a) {
    case ACT_UP:
        if (g_set_sel > 0) g_set_sel--;
        else { g_area = AREA_TOP; g_top_sel = 0; }
        g_set_confirm = -1;
        break;
    case ACT_DOWN: if (g_set_sel < SET_COUNT - 1) g_set_sel++; g_set_confirm = -1; break;
    case ACT_LEFT: case ACT_B: to_sidebar(); break;
    case ACT_A:
        switch (g_set_sel) {
        case SET_REPO: open_repo_panel(); break;
        case SET_DIRECT: play_direct_link(); break;
        case SET_PROXY: show_proxy_picker(); break;
        case SET_XEM20: xem20_login_flow(); break;
        case SET_XEM20_OUT:
            if (xem20_logged_in() || xem20_has_account()) { xem20_logout(); toast("Đã đăng xuất Xem20"); }
            else toast("Chưa đăng nhập Xem20");
            break;
        case SET_LOG: show_player_log(); break;
        case SET_UPDATE:
            if (g_update.available) do_update_flow();
            else if (g_update_state != 1) {
                g_update_state = 1;
                memset(&g_update, 0, sizeof(g_update));
                jobs_submit(JOB_UPDATE, TAG_UPDATE, 0, NULL, NULL, 0);
            }
            break;
        case SET_CLEAR_HIST: case SET_CLEAR_FAV:
            if (g_set_confirm == g_set_sel && SDL_GetTicks() < g_set_confirm_until) {
                if (g_set_sel == SET_CLEAR_HIST) { store_clear(&g_hist); store_save(&g_hist, "history"); toast("Đã xoá lịch sử xem"); }
                else { store_clear(&g_fav); store_save(&g_fav, "favorites"); toast("Đã xoá danh sách yêu thích"); }
                g_set_confirm = -1;
            } else {
                g_set_confirm = g_set_sel;
                g_set_confirm_until = SDL_GetTicks() + 3000;
            }
            break;
        default: break;
        }
        break;
    default: break;
    }
}


// (Đã bỏ tính năng "mở trang gốc bằng trình duyệt Switch" theo yêu cầu — mọi nguồn giờ
// phải xem được thật trong app, không còn dùng trình duyệt hệ thống làm phương án chữa cháy.)

static void handle_detail(Action a) {
    MovieDetail *d = g_det.d;
    int nsv = d ? d->server_count : 0;
    int nep = (d && nsv) ? d->servers[g_det.server].item_count : 0;
    switch (a) {
    case ACT_B: {
        g_screen = g_det.parent == SCR_NONE ? SCR_HOME : g_det.parent;
        g_area = g_det.parent_area;
        if (g_screen == SCR_GRID && (g_grid.kind == GRID_FAV || g_grid.kind == GRID_HIST)) grid_fill_saved();
        return;
    }
    case ACT_Y: detail_toggle_fav(); return;
    case ACT_L: case ACT_ZL:
        if (g_det.server > 0) { g_det.server--; g_det.ep = 0; g_det.resume = 0; g_det.ep_scroll_target = 0; }
        return;
    case ACT_R: case ACT_ZR:
        if (g_det.server < nsv - 1) { g_det.server++; g_det.ep = 0; g_det.resume = 0; g_det.ep_scroll_target = 0; }
        return;
    default: break;
    }

    if (g_det.zone == 0) {
        switch (a) {
        case ACT_LEFT: g_det.btn = 0; break;
        case ACT_RIGHT: g_det.btn = 1; break;
        case ACT_DOWN: if (nsv > 0) g_det.zone = nsv > 1 ? 1 : 2; break;
        case ACT_A:
            if (g_det.failed) { g_det.failed = 0; g_det.loading = 1; jobs_submit(JOB_DETAIL, TAG_DETAIL, g_det.gen, g_det.base, g_det.from.slug, 0); }
            else if (g_det.btn == 1) detail_toggle_fav();
            else if (nep > 0) detail_play(g_det.server, g_det.ep);
            else if (!g_det.loading) toast("Phim chưa có tập nào");
            break;
        default: break;
        }
    } else if (g_det.zone == 1) {
        switch (a) {
        case ACT_LEFT: if (g_det.server > 0) { g_det.server--; g_det.ep = 0; g_det.resume = 0; } break;
        case ACT_RIGHT: if (g_det.server < nsv - 1) { g_det.server++; g_det.ep = 0; g_det.resume = 0; } break;
        case ACT_UP: g_det.zone = 0; break;
        case ACT_DOWN: case ACT_A: if (nep > 0) g_det.zone = 2; break;
        default: break;
        }
    } else {
        switch (a) {
        case ACT_LEFT: if (g_det.ep % EP_COLS > 0) g_det.ep--; break;
        case ACT_RIGHT: if (g_det.ep + 1 < nep && (g_det.ep + 1) % EP_COLS != 0) g_det.ep++; break;
        case ACT_UP:
            if (g_det.ep >= EP_COLS) g_det.ep -= EP_COLS;
            else g_det.zone = nsv > 1 ? 1 : 0;
            break;
        case ACT_DOWN:
            if (g_det.ep + EP_COLS < nep) g_det.ep += EP_COLS;
            else if (g_det.ep / EP_COLS < (nep - 1) / EP_COLS) g_det.ep = nep - 1;
            break;
        case ACT_A: detail_play(g_det.server, g_det.ep); break;
        default: break;
        }
    }
}

static void handle_action(Action a) {
    if (a == ACT_PLUS) { g_running = false; return; }
    if (a == ACT_MINUS) { if (g_update.available) do_update_flow(); return; }
    if (g_repo_open) { handle_repo(a); return; }
    if (g_screen == SCR_DETAIL) { handle_detail(a); return; }

    // Phím tắt dùng chung (không áp dụng khi đang ở lưới Yêu thích/Lịch sử vì X = xoá)
    if (a == ACT_Y) { open_repo_panel(); return; }
    if (a == ACT_X && !(g_screen == SCR_GRID && g_area == AREA_CONTENT &&
                        (g_grid.kind == GRID_FAV || g_grid.kind == GRID_HIST))) { do_search(); return; }

    if (g_area == AREA_SIDEBAR) { handle_sidebar(a); return; }
    if (g_area == AREA_TOP) { handle_top(a); return; }
    switch (g_screen) {
    case SCR_HOME: handle_home(a); break;
    case SCR_GRID: handle_grid(a); break;
    case SCR_EXPLORE: handle_explore(a); break;
    case SCR_SETTINGS: handle_settings(a); break;
    default: break;
    }
}

// ======================================================================
// Kết quả từ luồng nền
// ======================================================================
static void handle_job(Job *j) {
    if (j->tag >= TAG_ROW && j->tag < TAG_ROW + HOME_ROWS) {
        if (j->gen != g_home_gen) return;
        HomeRow *row = &g_rows[j->tag - TAG_ROW];
        if (j->rc == 0 && j->list && j->list->item_count > 0) {
            free(row->page);
            row->page = j->list;
            j->list = NULL;          // giữ lại, không để jobs_free giải phóng
            row->state = 1;
        } else if (row->alt && !row->tried_alt) {
            row->tried_alt = 1;
            jobs_submit(JOB_LIST, j->tag, g_home_gen, g_base, row->alt, 1);
        } else {
            row->state = 2;
        }
    } else if (j->tag == TAG_GRID) {
        if (j->gen != g_grid.gen) return;
        g_grid.loading = 0;
        if (j->rc == 0 && j->list) {
            if (j->list->item_count == 0 && j->page == 1 && g_grid.alt[0] && !g_grid.tried_alt) {
                g_grid.tried_alt = 1;
                snprintf(g_grid.path, sizeof(g_grid.path), "%s", g_grid.alt);
                grid_request_page(1);
                return;
            }
            grid_append(j->list);
            g_grid.page = j->page;
            g_grid.total_page = j->list->total_page;
            g_grid.total_items = j->list->total_items;
        } else if (j->page == 1 && g_grid.alt[0] && !g_grid.tried_alt) {
            g_grid.tried_alt = 1;
            snprintf(g_grid.path, sizeof(g_grid.path), "%s", g_grid.alt);
            grid_request_page(1);
        } else if (j->page == 1) {
            g_grid.failed = 1;
        } else {
            toast("Không tải được trang %d", j->page);
            g_grid.total_page = g_grid.page;   // ngừng tải tiếp
        }
    } else if (j->tag == TAG_DETAIL) {
        if (j->gen != g_det.gen) return;
        g_det.loading = 0;
        if (j->rc == 0 && j->detail) {
            free(g_det.d);
            g_det.d = j->detail;
            j->detail = NULL;
            detail_apply_history();
        } else {
            g_det.failed = 1;
        }
    } else if (j->tag == TAG_UPDATE) {
        g_update = j->update;
        g_update_state = 2;
        if (g_update.available) toast("Có bản cập nhật v%s — nhấn (-) để cập nhật", g_update.latest_version);
    }
}

// ======================================================================
// Hoạt ảnh cuộn
// ======================================================================
static void update_scroll(void) {
    // Trang chủ: cuộn dọc theo hàng đang chọn, cuộn ngang theo thẻ đang chọn
    if (g_home_focus == 0) g_home_scroll_target = 0;
    else g_home_scroll_target = ROWS_Y0 + (g_home_focus - 1) * ROW_H - 16;
    float max_scroll = ROWS_Y0 + HOME_ROWS * ROW_H - (CB - CT);
    if (g_home_scroll_target > max_scroll) g_home_scroll_target = max_scroll;
    if (g_home_scroll_target < 0) g_home_scroll_target = 0;
    g_home_scroll = lerpf(g_home_scroll, g_home_scroll_target, 0.25f);

    for (int r = 0; r < HOME_ROWS; r++) {
        HomeRow *row = &g_rows[r];
        float left = row->col * ROW_STRIDE;
        if (left < row->sx_target) row->sx_target = left;
        if (left + CARD_W > row->sx_target + CW) row->sx_target = left + CARD_W - CW;
        if (row->sx_target < 0) row->sx_target = 0;
        row->sx = lerpf(row->sx, row->sx_target, 0.25f);
    }

    // Lưới
    int grow = g_grid.sel / GRID_COLS;
    float gtop = 56 + grow * GRID_ROW_H;
    float view = CB - CT;
    if (gtop - g_grid.scroll_target < 56) g_grid.scroll_target = gtop - 56;
    if (gtop + CARD_H - g_grid.scroll_target > view - 10) g_grid.scroll_target = gtop + CARD_H - view + 10;
    if (g_grid.sel < GRID_COLS) g_grid.scroll_target = 0;
    if (g_grid.scroll_target < 0) g_grid.scroll_target = 0;
    g_grid.scroll = lerpf(g_grid.scroll, g_grid.scroll_target, 0.25f);

    // Khám phá
    SDL_Rect rc = g_ex_rects[g_ex_sel];
    float ry = rc.y;                    // toạ độ trong vùng nội dung (chưa trừ cuộn)
    if (ry - g_ex_scroll_target < 60) g_ex_scroll_target = ry - 100;
    if (ry + rc.h - g_ex_scroll_target > view - 10) g_ex_scroll_target = ry + rc.h - view + 10;
    if (g_ex_scroll_target < 0) g_ex_scroll_target = 0;
    g_ex_scroll = lerpf(g_ex_scroll, g_ex_scroll_target, 0.25f);

    // Danh sách tập
    int erow = g_det.ep / EP_COLS;
    float etop2 = erow * (EP_H + EP_GAP);
    float eview = CB - EP_Y - 24;
    if (etop2 < g_det.ep_scroll_target) g_det.ep_scroll_target = etop2;
    if (etop2 + EP_H > g_det.ep_scroll_target + eview) g_det.ep_scroll_target = etop2 + EP_H - eview;
    g_det.ep_scroll = lerpf(g_det.ep_scroll, g_det.ep_scroll_target, 0.3f);

    // Banner tự chuyển
    int nh = hero_count();
    if (nh > 1 && SDL_GetTicks() > g_hero_next && !(g_screen == SCR_HOME && input_recent(4000) && g_home_focus == 0)) {
        g_hero = (g_hero + 1) % nh;
        g_hero_next = SDL_GetTicks() + 7000;
    }
}

// ======================================================================
// Chặn chế độ Applet (mở từ Album): chỉ cho chạy ở chế độ Full RAM
// ======================================================================
static void draw_step(int n, int y, const char *text) {
    char num[4];
    snprintf(num, sizeof(num), "%d", n);
    ui_circle(400, y + 14, 16, COL_ACCENT);
    ui_text_center(FONT_SMALL, num, 400, y + 14 - ui_font_h(FONT_SMALL) / 2, COL_WHITE);
    ui_text(FONT_BODY, text, 432, y + 14 - ui_font_h(FONT_BODY) / 2, COL_TEXT);
}

static void applet_mode_screen(void) {
    while (appletMainLoop()) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) return;
            input_event(&e);
        }
        input_update();
        Action a;
        while ((a = input_next()) != ACT_NONE)
            if (a == ACT_PLUS || a == ACT_B || a == ACT_A) return;

        ui_begin_frame();
        SDL_SetRenderDrawColor(R, COL_BG.r, COL_BG.g, COL_BG.b, 255);
        SDL_RenderClear(R);
        ui_rounded_rect(340, 110, 600, 470, 24, COL_PANEL);
        if (g_logo) { SDL_Rect d = { SCREEN_W / 2 - 40, 140, 80, 80 }; SDL_RenderCopy(R, g_logo, NULL, &d); }
        ui_text_center(FONT_TITLE, "Cần mở ở chế độ Full RAM", SCREEN_W / 2, 238, COL_TEXT);
        ui_text_center(FONT_SMALL, "SwitchStream không chạy được khi mở từ Album (chế độ applet).", SCREEN_W / 2, 284, COL_TEXT_DIM);
        draw_step(1, 330, "Thoát app này, về màn hình Home");
        draw_step(2, 380, "Giữ nút R rồi mở 1 game bất kỳ");
        draw_step(3, 430, "Giữ R tới khi Homebrew Menu hiện ra");
        draw_step(4, 480, "Chọn SwitchStream");
        ui_button_hint(SCREEN_W / 2 - 60, 530, "+", "Thoát");
#ifdef SS_PREVIEW
        if (preview_frame(R)) return;
#endif
        SDL_RenderPresent(R);
    }
}

// ======================================================================
// main
// ======================================================================
int main(int argc, char *argv[]) {
    (void)argc; (void)argv;
    romfsInit();
    net_init();
    nifmInitialize(NifmServiceType_User);
    appletSetAutoSleepDisabled(true);   // không tự ngủ khi đang mở app (ngủ/thức làm kẹt vòng vẽ -> treo)
    { FILE *f = fopen("sdmc:/switch/SwitchStream/mpv.log", "w"); if (f) fclose(f); }   // log mới mỗi lần mở app
    proxy_log_reset();

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK);
    IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG | IMG_INIT_WEBP);
    TTF_Init();

    SDL_Window *window = SDL_CreateWindow("SwitchStream", 0, 0, SCREEN_W, SCREEN_H, SDL_WINDOW_SHOWN);
    R = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);

    if (ui_init(R, FONT_PATH) != 0) {
        // Không có font: hiện màn hình lỗi đơn giản rồi thoát khi bấm nút
        SDL_SetRenderDrawColor(R, 120, 20, 20, 255);
        SDL_RenderClear(R);
        SDL_RenderPresent(R);
        SDL_Delay(4000);
        goto cleanup_sdl;
    }
    g_logo = ui_load_romfs_texture("romfs:/logo.png");
    g_logo_big = g_logo;

    input_init();

    // Giống Việt Hoá Store: không cho dùng app khi chưa ở chế độ Full RAM
    if (!player_is_app_mode()) {
        applet_mode_screen();
        input_shutdown();
        if (g_logo) SDL_DestroyTexture(g_logo);
        ui_shutdown();
        goto cleanup_sdl;
    }

    img_init();
    jobs_init();
    explore_init();
    explore_layout();

    repo_load(&g_repos);
    store_load(&g_fav, "favorites");
    store_load(&g_hist, "history");
    {
        const RepoEntry *a = repo_get_active(&g_repos);
        snprintf(g_base, sizeof(g_base), "%s", a ? a->base_url : "https://phim.nguonc.com/api");
        net_geo_follow_source(g_base);
    }
    home_reload();
    g_update_state = 1;
    jobs_submit(JOB_UPDATE, TAG_UPDATE, 0, NULL, NULL, 0);

    while (g_running && appletMainLoop()) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) g_running = false;
            input_event(&e);
        }
        input_update();
        Action a;
        while (g_running && (a = input_next()) != ACT_NONE) handle_action(a);

        Job *j;
        while ((j = jobs_poll()) != NULL) { handle_job(j); jobs_free(j); }

        update_scroll();

        ui_begin_frame();
        img_pump(R);
        SDL_SetRenderDrawColor(R, COL_BG.r, COL_BG.g, COL_BG.b, 255);
        SDL_RenderClear(R);

        if (g_screen == SCR_DETAIL) {
            draw_detail();
        } else {
            SDL_RenderSetClipRect(R, &g_main_clip);
            switch (g_screen) {
            case SCR_HOME: draw_home(); break;
            case SCR_GRID: draw_grid(); break;
            case SCR_EXPLORE: draw_explore(); break;
            case SCR_SETTINGS: draw_settings(); break;
            default: break;
            }
            SDL_RenderSetClipRect(R, NULL);
            ui_fill_rect(SIDEBAR_W, 0, SCREEN_W - SIDEBAR_W, CT - 6, COL_BG);
            draw_topbar();
            draw_sidebar();
        }
        draw_hints();
        if (g_repo_open) draw_repo_panel();
        draw_toast();
#ifdef SS_PREVIEW
        if (preview_frame(R)) g_running = false;   // chỉ dùng khi chạy thử trên PC
#endif
        SDL_RenderPresent(R);
    }

    proxy_stop();
    jobs_shutdown();
    img_shutdown();
    input_shutdown();
    if (g_logo) SDL_DestroyTexture(g_logo);
    for (int i = 0; i < HOME_ROWS; i++) free(g_rows[i].page);
    free(g_grid.items);
    free(g_det.d);
    ui_shutdown();
cleanup_sdl:
    appletSetAutoSleepDisabled(false);   // trả lại chế độ tự ngủ cho hệ thống (mọi đường thoát)
    TTF_Quit();
    IMG_Quit();
    SDL_DestroyRenderer(R);
    SDL_DestroyWindow(window);
    SDL_Quit();
    nifmExit();
    net_exit();
    romfsExit();
    return 0;
}
