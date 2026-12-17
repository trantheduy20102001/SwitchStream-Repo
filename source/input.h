#pragma once
#include <SDL2/SDL.h>
#include <stdbool.h>

// Hành động đã chuẩn hoá từ D-pad, cần analog trái/phải và các nút.
typedef enum {
    ACT_NONE = 0,
    ACT_UP, ACT_DOWN, ACT_LEFT, ACT_RIGHT,
    ACT_A, ACT_B, ACT_X, ACT_Y,
    ACT_L, ACT_R, ACT_ZL, ACT_ZR,
    ACT_PLUS, ACT_MINUS
} Action;

void input_init(void);
void input_shutdown(void);

// Đưa từng SDL_Event vào (gọi trong vòng SDL_PollEvent)
void input_event(const SDL_Event *e);

// Gọi 1 lần mỗi khung hình sau khi xử lý hết event: sinh hành động lặp lại
// khi GIỮ D-pad hoặc GẠT cần analog (gạt mạnh -> cuộn nhanh hơn).
void input_update(void);

// Lấy hành động tiếp theo trong hàng đợi (ACT_NONE nếu hết)
Action input_next(void);

// true nếu vừa có thao tác trong ms mili-giây gần đây (dùng để dừng banner tự chạy)
bool input_recent(Uint32 ms);
