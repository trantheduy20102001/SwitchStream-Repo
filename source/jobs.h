#pragma once
#include "api_nguonc.h"
#include "update.h"

// Gọi API ở luồng nền để giao diện không bị đứng khi đang tải.
typedef enum {
    JOB_LIST,      // arg = path sau /films/ (vd "danh-sach/phim-bo")
    JOB_SEARCH,    // arg = từ khoá
    JOB_DETAIL,    // arg = slug
    JOB_UPDATE     // kiểm tra bản cập nhật trên GitHub
} JobType;

typedef struct {
    JobType type;
    int     tag;          // main.c dùng để biết kết quả thuộc màn hình/hàng nào
    int     gen;          // "thế hệ" màn hình: kết quả cũ (đã chuyển màn) sẽ bị bỏ
    char    base[256];
    char    arg[256];
    int     page;
    int     rc;           // 0 = thành công
    MovieListPage *list;  // JOB_LIST / JOB_SEARCH
    MovieDetail   *detail;// JOB_DETAIL
    UpdateInfo     update;// JOB_UPDATE
} Job;

void jobs_init(void);
void jobs_shutdown(void);

// Gửi việc. Trả về 0 nếu xếp hàng được.
int  jobs_submit(JobType type, int tag, int gen, const char *base, const char *arg, int page);

// Lấy 1 việc đã xong (NULL nếu chưa có). Gọi jobs_free() sau khi dùng.
Job *jobs_poll(void);
void jobs_free(Job *j);
void jobs_drop_pending(void);   // bỏ các việc chưa chạy (gọi khi đổi nguồn)

// Số việc đang chờ/đang chạy có tag này (để hiện vòng xoay "đang tải")
int  jobs_pending(int tag);
