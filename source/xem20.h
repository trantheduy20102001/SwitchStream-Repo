#pragma once
#include "api_nguonc.h"   // MovieListPage, MovieDetail, MovieSummary...
#include <stddef.h>

// Xem20 (xem20.net, còn ghi "Xem14" trên trang): web kiểu Laravel, BẮT BUỘC đăng nhập
// tài khoản mới xem được phim (không phải Hydrax/Abyss -> khác RoPhim/Danet, xem được thật).
// Sau khi đăng nhập, trang xem phim nhúng thẳng link mp4 qua Fshare dạng
// <video src="https://dl*.downfshare.top/.../play"> (link mở, không mã hoá).

int xem20_handles(const char *base);

// Đăng nhập, lưu cookie phiên vào thẻ nhớ nếu thành công. 0 = OK, khác 0 = lỗi (out_err có lý do).
int xem20_login(const char *username, const char *password, char *out_err, size_t out_err_n);

// Đã có cookie phiên lưu sẵn chưa (không có nghĩa là còn hạn, chỉ là có file cookie).
int xem20_logged_in(void);

// Dang xuat: xoa phien dang nhap + tai khoan da luu.
void xem20_logout(void);

// Co tai khoan da luu (de tu dang nhap lai) chua.
int xem20_has_account(void);

// Dang nhap bang tai khoan da luu. 1 = OK, 0 = chua luu tai khoan hoac that bai.
int xem20_auto_login(void);

int xem20_list(const char *base, const char *path, int page, MovieListPage *out);
int xem20_search(const char *base, const char *keyword, int page, MovieListPage *out);
int xem20_detail(const char *base, const char *slug, MovieDetail *out);

// embed = "https://xem20.net/xem-phim/{slug}?file={id}" (trang xem ứng với 1 bản đã chọn).
int xem20_resolve(const char *page, char *out, size_t n, char *ref, size_t rn);
