#pragma once
#include <stddef.h>

// Proxy HTTP nhỏ chạy trong app tại 127.0.0.1.
// Lý do: ffmpeg của devkitPro (switch-ffmpeg) không bật giao thức "https",
// nên mpv không mở được link https. mpv mở link http://127.0.0.1:<port>/u/<link>,
// proxy tải link thật bằng libcurl (có https) rồi trả về cho mpv.
// Với playlist .m3u8, proxy viết lại mọi link bên trong (đoạn video, khoá, playlist con)
// thành link qua proxy, kể cả link tương đối.

// Khởi động proxy (4 luồng). referer có thể NULL. Trả về 0 nếu thành công.
int  proxy_start(const char *user_agent, const char *referer);
void proxy_stop(void);    // gọi khi thoát app

// Huỷ ngay mọi lượt tải đang chạy (khi thoát trình phát) nhưng proxy vẫn chạy tiếp
void proxy_abort(void);

// Xoá file log của proxy (sdmc:/switch/SwitchStream/proxy.log), gọi mỗi lần bắt đầu phát
void proxy_log_reset(void);

// Đổi 1 link http/https thành link qua proxy (http://127.0.0.1:<port>/u/<link đã mã hoá>)
void proxy_url(const char *target, char *out, size_t out_size);
