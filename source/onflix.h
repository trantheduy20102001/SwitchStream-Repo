#pragma once
#include "api_nguonc.h"

// Onflix (onflix.lat): trang Next.js (App Router, render bằng JS) -> KHÔNG đọc được nội dung
// bằng HTML thường. Nhưng:
//  - Danh sách/tìm kiếm: có API JSON mở tại k8s.onflixcdn.com (không mã hoá, không cần đăng nhập).
//  - Chi tiết + link xem: trang "xem phim" nhúng sẵn toàn bộ server/tập kèm link m3u8 (qua proxy
//    ss.onflixstream.site) bên trong HTML dưới dạng JSON đã escape (Next.js RSC flight payload)
//    -> đọc được bằng cách bóc chuỗi, không cần chạy JavaScript (xem onflix.c).
int onflix_handles(const char *base);
int onflix_list(const char *base, const char *path, int page, MovieListPage *out);
int onflix_search(const char *base, const char *keyword, int page, MovieListPage *out);
int onflix_detail(const char *base, const char *slug, MovieDetail *out);
