#pragma once
#include <stddef.h>
#include "api_nguonc.h"

// Nguồn không có API JSON, đọc thẳng trang web:
//   HHTQ (hhhtq.team), YanHH3D (yanhh3d.net),
//   PhimBom (phimbomchill.com), AnimeHay (animehay.tv / animehayNN.site),
//   SieuTamPhim (sieutamphim.cloud, gồm cả mục Yumei-Anime)
// slug của phim = link đầy đủ trang phim; embed của tập = link cần đọc lúc phát
// (trang xem tập, hoặc với PhimBom là thẳng link ajax trả về m3u8).

int scrape_handles(const char *url);                                  // 1 nếu link/base thuộc nguồn đọc trang
int scrape_list(const char *base, const char *path, int page, MovieListPage *out);
int scrape_search(const char *base, const char *keyword, int page, MovieListPage *out);
int scrape_detail(const char *base, const char *slug, MovieDetail *out);
// Lấy link video (.m3u8) từ trang xem tập. 1 nếu thành công; ref_out = Referer nên dùng.
int scrape_resolve(const char *page, char *out, size_t n, char *ref_out, size_t ref_size);
