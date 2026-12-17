#pragma once
#include <stddef.h>
#include "api_nguonc.h"

// TuTienTV (api.tutien.com.vn): API JSON riêng, KHÔNG mã hoá link phát (m3u8 thẳng).
int tutien_handles(const char *base);
int tutien_list(const char *base, const char *path, int page, MovieListPage *out);
int tutien_search(const char *base, const char *keyword, int page, MovieListPage *out);
int tutien_detail(const char *base, const char *slug, MovieDetail *out);
