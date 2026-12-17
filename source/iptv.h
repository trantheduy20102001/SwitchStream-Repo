#pragma once
#include <stddef.h>
#include "api_nguonc.h"

// Nguồn IPTV / Xtream (danh sách kênh .m3u). base_url dạng "iptv:<link m3u>".
int  iptv_handles(const char *base);
int  iptv_list(const char *base, const char *path, int page, MovieListPage *out);
int  iptv_search(const char *base, const char *keyword, int page, MovieListPage *out);
int  iptv_detail(const char *base, const char *slug, MovieDetail *out);
void iptv_reload(void);                                     // tải lại danh sách lần sau
int  iptv_referer_for(const char *url, char *out, size_t n);  // Referer riêng của kênh (#EXTVLCOPT)
int  iptv_is_playlist(const char *text);                    // 1 nếu nội dung là danh sách kênh m3u
