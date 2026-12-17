#pragma once
#include <SDL2/SDL.h>

// Tải ảnh poster/banner ở luồng nền (2 luồng), giải mã + thu nhỏ ở luồng
// nền, chỉ tạo texture ở luồng chính (SDL renderer không an toàn đa luồng).
void img_init(void);
void img_shutdown(void);

// Gọi mỗi khung hình: đổi ảnh đã giải mã xong thành texture, huỷ các yêu
// cầu đã cuộn khỏi màn hình lâu, dọn bớt texture cũ.
void img_pump(SDL_Renderer *r);

// Lấy texture của URL. Nếu chưa có thì xếp hàng tải và trả NULL (vẽ
// placeholder). max_dim: cạnh dài tối đa sau khi thu nhỏ (poster ~360, banner ~960).
SDL_Texture *img_get(const char *url, int max_dim);

// 1 nếu ảnh đã tải hỏng (để không vẽ spinner mãi)
int img_failed(const char *url);
