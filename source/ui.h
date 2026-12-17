#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

// Bảng màu theo giao diện mẫu (nền đen tím, accent tím sáng)
typedef struct { Uint8 r, g, b, a; } RGBA;

#define COL_BG        ((RGBA){ 13,  12,  20, 255})
#define COL_SIDEBAR   ((RGBA){ 17,  16,  26, 255})
#define COL_PANEL     ((RGBA){ 24,  22,  36, 255})
#define COL_PANEL_2   ((RGBA){ 34,  31,  50, 255})
#define COL_PANEL_3   ((RGBA){ 46,  42,  66, 255})
#define COL_ACCENT    ((RGBA){139,  92, 246, 255})  // tím chính
#define COL_ACCENT_2  ((RGBA){109,  40, 217, 255})  // tím đậm
#define COL_ACCENT_L  ((RGBA){167, 139, 250, 255})  // tím nhạt (chữ "Stream")
#define COL_TEXT      ((RGBA){240, 240, 245, 255})
#define COL_TEXT_DIM  ((RGBA){150, 148, 165, 255})
#define COL_TEXT_MUTE ((RGBA){100,  98, 115, 255})
#define COL_BADGE     ((RGBA){250, 204,  21, 255})  // vàng (badge HD)
#define COL_GREEN     ((RGBA){ 34, 197,  94, 255})
#define COL_RED       ((RGBA){239,  68,  68, 255})
#define COL_WHITE     ((RGBA){255, 255, 255, 255})
#define COL_BLACK     ((RGBA){  0,   0,   0, 255})

static inline RGBA rgba_a(RGBA c, Uint8 a) { c.a = a; return c; }

typedef enum { FONT_TINY, FONT_SMALL, FONT_BODY, FONT_TITLE, FONT_HERO, FONT_COUNT } FontId;

int  ui_init(SDL_Renderer *r, const char *font_path);   // 0 = ok
void ui_shutdown(void);
void ui_begin_frame(void);
SDL_Renderer *ui_renderer(void);
Uint32 ui_frame(void);

// Hình khối
void ui_fill_rect(int x, int y, int w, int h, RGBA c);
void ui_rounded_rect(int x, int y, int w, int h, int rad, RGBA c);
void ui_rounded_border(int x, int y, int w, int h, int rad, int thick, RGBA c);
void ui_circle(int cx, int cy, int rad, RGBA c);
void ui_gradient_v(int x, int y, int w, int h, RGBA top, RGBA bottom);
void ui_gradient_h(int x, int y, int w, int h, RGBA left, RGBA right);
// Che 4 góc ảnh bằng màu nền để ảnh trông bo góc (chỉ dùng trên nền màu đặc)
void ui_round_corners(int x, int y, int w, int h, RGBA bg);
void ui_spinner(int cx, int cy, int rad, RGBA c);

// Chữ (UTF-8, có cache texture => vẽ mỗi khung hình vẫn nhẹ)
int  ui_text(FontId f, const char *s, int x, int y, RGBA c);                 // trả về bề rộng
int  ui_text_clip(FontId f, const char *s, int x, int y, int maxw, RGBA c);   // cắt "..." nếu dài
int  ui_text_right(FontId f, const char *s, int right_x, int y, RGBA c);
int  ui_text_center(FontId f, const char *s, int cx, int y, RGBA c);
void ui_text_size(FontId f, const char *s, int *w, int *h);
int  ui_font_h(FontId f);
// Xuống dòng tự động, tối đa max_lines dòng (dòng cuối thêm "..."). Trả về số dòng.
int  ui_text_wrap(FontId f, const char *s, int x, int y, int maxw, int max_lines, int line_h, RGBA c);

// Ảnh
void ui_image_cover(SDL_Texture *t, int x, int y, int w, int h, Uint8 alpha);   // cắt cho vừa khung
void ui_icon(const char *name, int x, int y, int size, RGBA tint);              // romfs:/icons/<name>.png
SDL_Texture *ui_load_romfs_texture(const char *path);

// Gợi ý nút kiểu Switch: vòng tròn chữ cái + nhãn. Trả về x kế tiếp.
int  ui_button_hint(int x, int y, const char *btn, const char *label);
