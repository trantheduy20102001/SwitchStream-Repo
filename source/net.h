#pragma once
#include <stddef.h>

// Buffer động chứa dữ liệu tải về (response body)
typedef struct {
    char  *data;
    size_t size;
} NetBuffer;

// Khởi tạo/đóng mạng + curl toàn cục. Gọi 1 lần lúc app start/exit.
int  net_init(void);
void net_exit(void);

// GET đồng bộ một URL, trả về buffer (phải gọi net_buffer_free sau khi dùng).
// Trả về 0 nếu thành công, khác 0 nếu lỗi.
int net_get(const char *url, NetBuffer *out);

// Tải ảnh (poster/thumbnail) về buffer nhị phân, dùng cho SDL_image (IMG_Load_RW)
int net_get_binary(const char *url, NetBuffer *out);

void net_buffer_free(NetBuffer *buf);

// GET có giới hạn thời gian (giây), ghi mô tả kết quả/lỗi vào errbuf ("HTTP 200", "curl 28 (Timeout...)")
int net_get_timeout(const char *url, NetBuffer *out, long timeout_s, char *errbuf, size_t errn);

// GET có thêm Referer (có thể NULL). UA giống trình duyệt, tự thử UA khác nếu bị 403/503.
int net_get_ex(const char *url, NetBuffer *out, const char *referer, long timeout_s, char *errbuf, size_t errn);

// UA trình duyệt dùng chung (cả proxy video)
extern const char *NET_UA_BROWSER;

// GET (post_fields == NULL) hoặc POST (post_fields != NULL, dạng "a=1&b=2") có giữ cookie
// phiên qua file trên thẻ nhớ (cookiefile dùng chung cho CURLOPT_COOKIEFILE/COOKIEJAR, tự đọc
// & ghi lại cookie mới mỗi lần gọi). Dùng cho nguồn cần đăng nhập (vd Xem20), các nguồn khác
// không cần cookie thì dùng net_get/net_get_ex như cũ. out_eff_url (có thể NULL) nhận URL cuối
// cùng sau khi theo các redirect (để biết đăng nhập có bị bật ngược về trang /login hay không).
int net_request_cookie(const char *url, const char *post_fields, NetBuffer *out,
                        const char *referer, const char *cookiefile, long timeout_s,
                        char *errbuf, size_t errn, char *out_eff_url, size_t eff_url_n);

// Ghi 1 dòng vào sdmc:/switch/SwitchStream/net.log (để dò lỗi mạng)
void net_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Proxy Singapore cho nguồn chặn IP (KKPhim). Người dùng chọn proxy trong Cài đặt;
// chỉ các host phimapi.com / phimimg.com / kkphim* đi qua proxy, nguồn khác đi thẳng.
int  net_geo_list(char (*out)[96], char (*cty)[4], int max);   // danh sách proxy (đã lọc nếu có, không thì tải mới); cty = "SG"/"VN"
int  net_geo_filter(char (*out)[96], char (*cty)[4], int n, int (*cb)(int, int, const char *, int, int));   // thử hết, giữ cái dùng được
void net_geo_save_list(char (*out)[96], char (*cty)[4], int n);
int  net_geo_extra_added(void);                      // 1 (1 lan) neu vua them proxy san co -> nen loc
void net_geo_reset_list(void);                        // xoá danh sách đã lọc -> lần mở sau tải mới
int  net_geo_test(const char *proxy);                 // 1 nếu proxy mở được KKPhim
void net_geo_set(const char *proxy);                  // "" = tắt proxy; lưu file
void net_geo_current(char *out, size_t n);            // proxy đang chọn ("" nếu tắt)
int  net_geo_proxy(const char *url, char *out, size_t n);   // 1 + proxy nếu URL cần đi qua proxy
void net_geo_follow_source(const char *base_url);   // gọi khi đổi nguồn: KKPhim -> mọi yêu cầu đi qua proxy đã chọn
