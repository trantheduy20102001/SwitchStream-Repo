#include "ui.h"
#include <SDL2/SDL_image.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static SDL_Renderer *R;
static TTF_Font *g_fonts[FONT_COUNT];
static const int g_font_sizes[FONT_COUNT] = { 14, 17, 21, 28, 46 };
static Uint32 g_frame;

// ---------------------------------------------------------------------
// Cache texture chữ: TTF render rất chậm, nên mỗi chuỗi chỉ render 1 lần
// ---------------------------------------------------------------------
#define TEXT_CACHE_SIZE 512
typedef struct {
    Uint32 hash;
    FontId font;
    Uint32 color;
    int maxw;              // 0 = không cắt
    char *str;
    SDL_Texture *tex;
    int w, h;
    Uint32 last;
} TextEntry;
static TextEntry g_tc[TEXT_CACHE_SIZE];

// Cache icon
#define ICON_CACHE 48
typedef struct { char name[32]; SDL_Texture *tex; } IconEntry;
static IconEntry g_icons[ICON_CACHE];
static int g_icon_count;

#define AA_CACHE 96
#define AA_SS 4
typedef struct { int r, t; SDL_Texture *tex; } AATex;   // t = 0: hình tròn đặc, t > 0: vòng viền dày t
static AATex g_aa[AA_CACHE];
static int g_aa_count;

// Mặt nạ góc bo tròn (vẽ màu nền ngoài cung tròn)
#define CORNER_R 12
static SDL_Texture *g_corner;

static Uint32 hash_str(const char *s, FontId f, Uint32 c, int maxw) {
    Uint32 h = 2166136261u;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
    h ^= (Uint32)f * 31u + c * 7u + (Uint32)maxw * 13u;
    return h;
}

static Uint32 pack(RGBA c) { return ((Uint32)c.r << 24) | ((Uint32)c.g << 16) | ((Uint32)c.b << 8) | c.a; }

static void build_corner(void) {
    // Texture trắng; vẽ bằng color mod = màu nền. Pixel ngoài cung tròn: đục, trong: trong suốt.
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, CORNER_R, CORNER_R, 32, SDL_PIXELFORMAT_RGBA32);
    if (!s) return;
    Uint32 *px = (Uint32 *)s->pixels;
    for (int y = 0; y < CORNER_R; y++) {
        for (int x = 0; x < CORNER_R; x++) {
            float dx = CORNER_R - x - 0.5f, dy = CORNER_R - y - 0.5f;
            float d = sqrtf(dx * dx + dy * dy);
            float a = d - (CORNER_R - 0.5f);           // >0 là ngoài cung
            if (a < 0) a = 0;
            if (a > 1) a = 1;
            Uint8 alpha = (Uint8)(a * 255);
            px[y * (s->pitch / 4) + x] = SDL_MapRGBA(s->format, 255, 255, 255, alpha);
        }
    }
    g_corner = SDL_CreateTextureFromSurface(R, s);
    SDL_FreeSurface(s);
    if (g_corner) SDL_SetTextureBlendMode(g_corner, SDL_BLENDMODE_BLEND);
}

int ui_init(SDL_Renderer *r, const char *font_path) {
    R = r;
    for (int i = 0; i < FONT_COUNT; i++) {
        g_fonts[i] = TTF_OpenFont(font_path, g_font_sizes[i]);
        if (!g_fonts[i]) return -1;
    }
    // Tiêu đề in đậm cho giống ảnh mẫu
    TTF_SetFontStyle(g_fonts[FONT_TITLE], TTF_STYLE_BOLD);
    TTF_SetFontStyle(g_fonts[FONT_HERO], TTF_STYLE_BOLD);
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    build_corner();
    return 0;
}

void ui_shutdown(void) {
    for (int i = 0; i < TEXT_CACHE_SIZE; i++) {
        if (g_tc[i].tex) SDL_DestroyTexture(g_tc[i].tex);
        free(g_tc[i].str);
    }
    memset(g_tc, 0, sizeof(g_tc));
    for (int i = 0; i < g_icon_count; i++) if (g_icons[i].tex) SDL_DestroyTexture(g_icons[i].tex);
    g_icon_count = 0;
    if (g_corner) SDL_DestroyTexture(g_corner);
    for (int i = 0; i < g_aa_count; i++) if (g_aa[i].tex) SDL_DestroyTexture(g_aa[i].tex);
    g_aa_count = 0;
    for (int i = 0; i < FONT_COUNT; i++) if (g_fonts[i]) TTF_CloseFont(g_fonts[i]);
}

void ui_begin_frame(void) { g_frame++; }
SDL_Renderer *ui_renderer(void) { return R; }
Uint32 ui_frame(void) { return g_frame; }

// ---------------------------------------------------------------------
// Hình khối
// ---------------------------------------------------------------------
void ui_fill_rect(int x, int y, int w, int h, RGBA c) {
    if (w <= 0 || h <= 0) return;
    SDL_SetRenderDrawColor(R, c.r, c.g, c.b, c.a);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderFillRect(R, &rc);
}

// ---------------------------------------------------------------------
// Khử răng cưa: góc bo/viền/hình tròn được vẽ từ texture tính sẵn, mỗi
// điểm ảnh lấy mẫu 4x4 để mép mịn (SDL_gfx không khử răng cưa).
// ---------------------------------------------------------------------

static SDL_Texture *aa_tex(int r, int t) {
    for (int i = 0; i < g_aa_count; i++)
        if (g_aa[i].r == r && g_aa[i].t == t) return g_aa[i].tex;
    int d = r * 2;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, d, d, 32, SDL_PIXELFORMAT_RGBA32);
    if (!s) return NULL;
    Uint32 *px = (Uint32 *)s->pixels;
    float ro = (float)r, ri = (float)(r - t);
    for (int y = 0; y < d; y++) {
        for (int x = 0; x < d; x++) {
            int in = 0;
            for (int sy = 0; sy < AA_SS; sy++) {
                for (int sx = 0; sx < AA_SS; sx++) {
                    float fx = x + (sx + 0.5f) / AA_SS - r;
                    float fy = y + (sy + 0.5f) / AA_SS - r;
                    float dd = fx * fx + fy * fy;
                    if (dd <= ro * ro && (t <= 0 || dd >= ri * ri)) in++;
                }
            }
            Uint8 a = (Uint8)(in * 255 / (AA_SS * AA_SS));
            px[y * (s->pitch / 4) + x] = SDL_MapRGBA(s->format, 255, 255, 255, a);
        }
    }
    SDL_Texture *tex = SDL_CreateTextureFromSurface(R, s);
    SDL_FreeSurface(s);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    if (g_aa_count < AA_CACHE) { g_aa[g_aa_count].r = r; g_aa[g_aa_count].t = t; g_aa[g_aa_count].tex = tex; g_aa_count++; }
    return tex;
}

static void aa_corners(SDL_Texture *t, int x, int y, int w, int h, int r, RGBA c) {
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
    SDL_Rect s, d;
    s = (SDL_Rect){ 0, 0, r, r };  d = (SDL_Rect){ x, y, r, r };                 SDL_RenderCopy(R, t, &s, &d);
    s = (SDL_Rect){ r, 0, r, r };  d = (SDL_Rect){ x + w - r, y, r, r };         SDL_RenderCopy(R, t, &s, &d);
    s = (SDL_Rect){ 0, r, r, r };  d = (SDL_Rect){ x, y + h - r, r, r };         SDL_RenderCopy(R, t, &s, &d);
    s = (SDL_Rect){ r, r, r, r };  d = (SDL_Rect){ x + w - r, y + h - r, r, r }; SDL_RenderCopy(R, t, &s, &d);
}

void ui_rounded_rect(int x, int y, int w, int h, int rad, RGBA c) {
    if (w <= 0 || h <= 0) return;
    if (rad * 2 > h) rad = h / 2;
    if (rad * 2 > w) rad = w / 2;
    if (rad <= 0) { ui_fill_rect(x, y, w, h, c); return; }
    SDL_Texture *t = aa_tex(rad, 0);
    if (!t) { ui_fill_rect(x, y, w, h, c); return; }
    aa_corners(t, x, y, w, h, rad, c);
    // các phần thẳng không chồng lên nhau (để màu bán trong suốt không bị đậm chỗ chồng)
    ui_fill_rect(x + rad, y, w - 2 * rad, rad, c);
    ui_fill_rect(x, y + rad, w, h - 2 * rad, c);
    ui_fill_rect(x + rad, y + h - rad, w - 2 * rad, rad, c);
}

void ui_rounded_border(int x, int y, int w, int h, int rad, int thick, RGBA c) {
    if (w <= 0 || h <= 0 || thick <= 0) return;
    if (rad * 2 > h) rad = h / 2;
    if (rad * 2 > w) rad = w / 2;
    if (rad < thick) rad = thick;
    SDL_Texture *t = aa_tex(rad, thick);
    if (!t) return;
    aa_corners(t, x, y, w, h, rad, c);
    ui_fill_rect(x + rad, y, w - 2 * rad, thick, c);
    ui_fill_rect(x + rad, y + h - thick, w - 2 * rad, thick, c);
    ui_fill_rect(x, y + rad, thick, h - 2 * rad, c);
    ui_fill_rect(x + w - thick, y + rad, thick, h - 2 * rad, c);
}

void ui_circle(int cx, int cy, int rad, RGBA c) {
    if (rad <= 0) return;
    SDL_Texture *t = aa_tex(rad, 0);
    if (!t) return;
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
    SDL_Rect d = { cx - rad, cy - rad, rad * 2, rad * 2 };
    SDL_RenderCopy(R, t, NULL, &d);
}

void ui_gradient_v(int x, int y, int w, int h, RGBA a, RGBA b) {
    SDL_Vertex v[4] = {
        { { (float)x,       (float)y },       { a.r, a.g, a.b, a.a }, { 0, 0 } },
        { { (float)(x + w), (float)y },       { a.r, a.g, a.b, a.a }, { 0, 0 } },
        { { (float)(x + w), (float)(y + h) }, { b.r, b.g, b.b, b.a }, { 0, 0 } },
        { { (float)x,       (float)(y + h) }, { b.r, b.g, b.b, b.a }, { 0, 0 } },
    };
    int idx[6] = { 0, 1, 2, 0, 2, 3 };
    SDL_RenderGeometry(R, NULL, v, 4, idx, 6);
}

void ui_gradient_h(int x, int y, int w, int h, RGBA a, RGBA b) {
    SDL_Vertex v[4] = {
        { { (float)x,       (float)y },       { a.r, a.g, a.b, a.a }, { 0, 0 } },
        { { (float)(x + w), (float)y },       { b.r, b.g, b.b, b.a }, { 0, 0 } },
        { { (float)(x + w), (float)(y + h) }, { b.r, b.g, b.b, b.a }, { 0, 0 } },
        { { (float)x,       (float)(y + h) }, { a.r, a.g, a.b, a.a }, { 0, 0 } },
    };
    int idx[6] = { 0, 1, 2, 0, 2, 3 };
    SDL_RenderGeometry(R, NULL, v, 4, idx, 6);
}

void ui_round_corners(int x, int y, int w, int h, RGBA bg) {
    if (!g_corner) return;
    SDL_SetTextureColorMod(g_corner, bg.r, bg.g, bg.b);
    SDL_Rect d;
    d = (SDL_Rect){ x, y, CORNER_R, CORNER_R };
    SDL_RenderCopyEx(R, g_corner, NULL, &d, 0, NULL, SDL_FLIP_NONE);
    d = (SDL_Rect){ x + w - CORNER_R, y, CORNER_R, CORNER_R };
    SDL_RenderCopyEx(R, g_corner, NULL, &d, 0, NULL, SDL_FLIP_HORIZONTAL);
    d = (SDL_Rect){ x, y + h - CORNER_R, CORNER_R, CORNER_R };
    SDL_RenderCopyEx(R, g_corner, NULL, &d, 0, NULL, SDL_FLIP_VERTICAL);
    d = (SDL_Rect){ x + w - CORNER_R, y + h - CORNER_R, CORNER_R, CORNER_R };
    SDL_RenderCopyEx(R, g_corner, NULL, &d, 0, NULL, (SDL_RendererFlip)(SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL));
}

void ui_spinner(int cx, int cy, int rad, RGBA c) {
    // 10 chấm tròn mịn, chấm "đầu" đậm nhất, quay theo thời gian
    int n = 10;
    int head = (int)(SDL_GetTicks() / 80) % n;
    int dot = rad / 4 > 2 ? rad / 4 : 2;
    for (int i = 0; i < n; i++) {
        float ang = (float)i / n * 6.2831853f;
        int x = cx + (int)(cosf(ang) * (rad - dot));
        int y = cy + (int)(sinf(ang) * (rad - dot));
        int age = (head - i + n) % n;
        Uint8 a = (Uint8)(c.a * (1.0f - age / (float)n));
        ui_circle(x, y, dot, rgba_a(c, a));
    }
}

// ---------------------------------------------------------------------
// Chữ
// ---------------------------------------------------------------------
int ui_font_h(FontId f) { return g_fonts[f] ? TTF_FontHeight(g_fonts[f]) : 20; }

void ui_text_size(FontId f, const char *s, int *w, int *h) {
    if (!s || !s[0] || !g_fonts[f]) { *w = 0; *h = ui_font_h(f); return; }
    TTF_SizeUTF8(g_fonts[f], s, w, h);
}

// Tìm điểm cắt (theo ranh giới ký tự UTF-8) để chuỗi + "..." vừa maxw
static char *make_clipped(FontId f, const char *s, int maxw) {
    int w, h;
    ui_text_size(f, s, &w, &h);
    size_t len = strlen(s);
    char *out = malloc(len + 4);
    if (!out) return NULL;
    if (w <= maxw) { memcpy(out, s, len + 1); return out; }

    int dots_w;
    ui_text_size(f, "...", &dots_w, &h);
    size_t lo = 0, hi = len, best = 0;
    char *tmp = malloc(len + 1);
    while (lo <= hi && tmp) {
        size_t mid = (lo + hi) / 2;
        size_t cut = mid;
        while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;   // lùi về đầu ký tự UTF-8
        memcpy(tmp, s, cut); tmp[cut] = '\0';
        ui_text_size(f, tmp, &w, &h);
        if (w + dots_w <= maxw) { best = cut; lo = mid + 1; }
        else { if (mid == 0) break; hi = mid - 1; }
    }
    free(tmp);
    while (best > 0 && s[best - 1] == ' ') best--;
    memcpy(out, s, best);
    memcpy(out + best, "...", 4);
    return out;
}

// Giải mã 1 ký tự UTF-8, trả về số byte đã đọc
static int utf8_next(const unsigned char *s, Uint32 *cp) {
    if (s[0] < 0x80) { *cp = s[0]; return 1; }
    if ((s[0] & 0xE0) == 0xC0 && s[1]) { *cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F); return 2; }
    if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) { *cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); return 3; }
    if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        *cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F); return 4;
    }
    *cp = 0xFFFD; return 1;
}

// Bản sao chuỗi đã bỏ các ký tự font không vẽ được (emoji, ký hiệu lạ) -> không còn ô vuông
static char *strip_missing_glyphs(FontId f, const char *s) {
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (!out) return NULL;
    size_t j = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        Uint32 cp;
        int len = utf8_next(p, &cp);
        int keep = cp < 0x80 || cp == 0x20 || TTF_GlyphIsProvided32(g_fonts[f], cp);
        if (cp == 0xFE0F || cp == 0x200D) keep = 0;              // ký tự ghép emoji
        if (keep) { memcpy(out + j, p, len); j += len; }
        p += len;
    }
    out[j] = '\0';
    // gộp khoảng trắng thừa ở cuối do bỏ ký tự
    while (j > 0 && out[j - 1] == ' ') out[--j] = '\0';
    return out;
}

static TextEntry *text_get(FontId f, const char *s, RGBA c, int maxw) {
    if (!s || !s[0] || !g_fonts[f]) return NULL;
    Uint32 pc = pack(c);
    Uint32 h = hash_str(s, f, pc, maxw);
    int lru = 0;
    for (int i = 0; i < TEXT_CACHE_SIZE; i++) {
        TextEntry *e = &g_tc[i];
        if (e->tex && e->hash == h && e->font == f && e->color == pc && e->maxw == maxw && strcmp(e->str, s) == 0) {
            e->last = g_frame;
            return e;
        }
        if (!g_tc[i].tex) { lru = i; break; }
        if (g_tc[i].last < g_tc[lru].last) lru = i;
    }
    TextEntry *e = &g_tc[lru];
    if (e->tex) { SDL_DestroyTexture(e->tex); e->tex = NULL; }
    free(e->str); e->str = NULL;

    char *clean = strip_missing_glyphs(f, s);
    const char *src = clean ? clean : s;
    char *render = maxw > 0 ? make_clipped(f, src, maxw) : NULL;
    SDL_Color col = { c.r, c.g, c.b, c.a };
    SDL_Surface *surf = (render ? render : src)[0] ? TTF_RenderUTF8_Blended(g_fonts[f], render ? render : src, col) : NULL;
    free(render);
    free(clean);
    if (!surf) return NULL;
    e->tex = SDL_CreateTextureFromSurface(R, surf);
    e->w = surf->w; e->h = surf->h;
    SDL_FreeSurface(surf);
    if (!e->tex) return NULL;
    e->str = strdup(s);
    e->hash = h; e->font = f; e->color = pc; e->maxw = maxw; e->last = g_frame;
    return e;
}

static int draw_entry(TextEntry *e, int x, int y) {
    if (!e) return 0;
    SDL_Rect d = { x, y, e->w, e->h };
    SDL_RenderCopy(R, e->tex, NULL, &d);
    return e->w;
}

int ui_text(FontId f, const char *s, int x, int y, RGBA c) { return draw_entry(text_get(f, s, c, 0), x, y); }
int ui_text_clip(FontId f, const char *s, int x, int y, int maxw, RGBA c) { return draw_entry(text_get(f, s, c, maxw), x, y); }

int ui_text_right(FontId f, const char *s, int rx, int y, RGBA c) {
    TextEntry *e = text_get(f, s, c, 0);
    return e ? draw_entry(e, rx - e->w, y) : 0;
}

int ui_text_center(FontId f, const char *s, int cx, int y, RGBA c) {
    TextEntry *e = text_get(f, s, c, 0);
    return e ? draw_entry(e, cx - e->w / 2, y) : 0;
}

// Cache kết quả xuống dòng (đo chữ rất tốn, mô tả phim lại dài)
#define WRAP_CACHE 6
#define WRAP_MAX_LINES 24
typedef struct {
    Uint32 hash; FontId f; int maxw; int max_lines;
    int nlines;
    char *lines[WRAP_MAX_LINES];
    Uint32 last;
} WrapEntry;
static WrapEntry g_wc[WRAP_CACHE];

static void wrap_free(WrapEntry *w) {
    for (int i = 0; i < w->nlines; i++) free(w->lines[i]);
    w->nlines = 0;
}

static void wrap_build(WrapEntry *we, FontId f, const char *s, int maxw, int max_lines) {
    char line[1024] = "";
    char word[512];
    const char *p = s;
    while (*p && we->nlines < max_lines) {
        // lấy 1 từ
        int wl = 0;
        while (*p == ' ') p++;
        if (*p == '\n' || *p == '\r') {
            if (line[0]) { we->lines[we->nlines++] = strdup(line); line[0] = '\0'; }
            p++;
            continue;
        }
        while (*p && *p != ' ' && *p != '\n' && *p != '\r' && wl < (int)sizeof(word) - 1) word[wl++] = *p++;
        word[wl] = '\0';
        if (!wl) continue;

        char trial[1600];
        snprintf(trial, sizeof(trial), "%s%s%s", line, line[0] ? " " : "", word);
        trial[sizeof(line) - 1] = '\0';      // giữ vừa bộ đệm 1 dòng
        int tw, th;
        ui_text_size(f, trial, &tw, &th);
        if (tw > maxw && line[0]) {
            we->lines[we->nlines++] = strdup(line);
            snprintf(line, sizeof(line), "%s", word);
        } else {
            memcpy(line, trial, sizeof(line));
            line[sizeof(line) - 1] = '\0';
        }
    }
    int truncated = (*p != '\0');
    if (line[0] && we->nlines < max_lines) we->lines[we->nlines++] = strdup(line);
    else if (line[0]) truncated = 1;

    if (truncated && we->nlines > 0) {
        // dòng cuối thêm "..."
        char *last = we->lines[we->nlines - 1];
        char buf[1100];
        snprintf(buf, sizeof(buf), "%s ...", last);
        char *clip = make_clipped(f, buf, maxw);
        free(last);
        we->lines[we->nlines - 1] = clip ? clip : strdup("...");
    }
}

int ui_text_wrap(FontId f, const char *s, int x, int y, int maxw, int max_lines, int line_h, RGBA c) {
    if (!s || !s[0]) return 0;
    if (max_lines > WRAP_MAX_LINES) max_lines = WRAP_MAX_LINES;
    Uint32 h = hash_str(s, f, 0, maxw * 100 + max_lines);
    WrapEntry *we = NULL;
    int lru = 0;
    for (int i = 0; i < WRAP_CACHE; i++) {
        if (g_wc[i].hash == h && g_wc[i].f == f && g_wc[i].maxw == maxw && g_wc[i].max_lines == max_lines && g_wc[i].nlines) {
            we = &g_wc[i]; break;
        }
        if (g_wc[i].last < g_wc[lru].last) lru = i;
    }
    if (!we) {
        we = &g_wc[lru];
        wrap_free(we);
        we->hash = h; we->f = f; we->maxw = maxw; we->max_lines = max_lines;
        wrap_build(we, f, s, maxw, max_lines);
    }
    we->last = g_frame;
    for (int i = 0; i < we->nlines; i++) ui_text(f, we->lines[i], x, y + i * line_h, c);
    return we->nlines;
}

// ---------------------------------------------------------------------
// Ảnh & icon
// ---------------------------------------------------------------------
void ui_image_cover(SDL_Texture *t, int x, int y, int w, int h, Uint8 alpha) {
    if (!t || w <= 0 || h <= 0) return;
    int tw, th;
    SDL_QueryTexture(t, NULL, NULL, &tw, &th);
    if (tw <= 0 || th <= 0) return;
    SDL_Rect src;
    float ta = (float)tw / th, da = (float)w / h;
    if (ta > da) {      // ảnh rộng hơn khung -> cắt 2 bên
        src.h = th; src.w = (int)(th * da); src.x = (tw - src.w) / 2; src.y = 0;
    } else {            // ảnh cao hơn khung -> cắt trên/dưới (giữ phần trên nhiều hơn, mặt nhân vật)
        src.w = tw; src.h = (int)(tw / da); src.x = 0; src.y = (th - src.h) / 4;
    }
    SDL_Rect dst = { x, y, w, h };
    SDL_SetTextureAlphaMod(t, alpha);
    SDL_RenderCopy(R, t, &src, &dst);
    SDL_SetTextureAlphaMod(t, 255);
}

SDL_Texture *ui_load_romfs_texture(const char *path) {
    SDL_Texture *t = IMG_LoadTexture(R, path);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

void ui_icon(const char *name, int x, int y, int size, RGBA tint) {
    SDL_Texture *t = NULL;
    for (int i = 0; i < g_icon_count; i++)
        if (strcmp(g_icons[i].name, name) == 0) { t = g_icons[i].tex; break; }
    if (!t && g_icon_count < ICON_CACHE) {
        char path[96];
        snprintf(path, sizeof(path), "romfs:/icons/%s.png", name);
        t = ui_load_romfs_texture(path);
        snprintf(g_icons[g_icon_count].name, sizeof(g_icons[g_icon_count].name), "%s", name);
        g_icons[g_icon_count].tex = t;   // lưu cả NULL để không thử tải lại mỗi frame
        g_icon_count++;
    }
    if (!t) return;
    SDL_SetTextureColorMod(t, tint.r, tint.g, tint.b);
    SDL_SetTextureAlphaMod(t, tint.a);
    SDL_Rect d = { x, y, size, size };
    SDL_RenderCopy(R, t, NULL, &d);
}

int ui_button_hint(int x, int y, const char *btn, const char *label) {
    int bw, bh;
    ui_text_size(FONT_TINY, btn, &bw, &bh);
    int d = 26;
    int cw = bw + 12 > d ? bw + 12 : d;          // nút "+"/"-"/"L/R" có thể rộng hơn
    ui_rounded_rect(x, y, cw, d, d / 2, COL_TEXT);
    ui_text_center(FONT_TINY, btn, x + cw / 2, y + (d - bh) / 2, COL_BG);
    int lw = ui_text(FONT_SMALL, label, x + cw + 8, y + (d - ui_font_h(FONT_SMALL)) / 2, COL_TEXT_DIM);
    return x + cw + 8 + lw + 22;
}
