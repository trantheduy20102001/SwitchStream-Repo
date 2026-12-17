#pragma once
#include <stddef.h>

#define MAX_REPOS 32

// Một "nguồn" (extension) phim tương thích API kiểu nguonc.com.
// Giống CloudStream: 1 Repository (1 link cài đặt) có thể chứa nhiều nguồn.
typedef struct {
    char name[64];          // tên nguồn, vd "NguonC"
    char base_url[256];     // vd https://phim.nguonc.com/api  (không có / cuối)
    char repo_name[64];     // tên repository chứa nguồn này
    char install_url[256];  // link cài đặt (rỗng nếu là nguồn mặc định)
    char added[16];         // ngày thêm/cập nhật "dd/mm/yyyy"
    int  enabled;           // 1 = nguồn đang dùng (chỉ 1 nguồn active)
} RepoEntry;

typedef struct {
    RepoEntry items[MAX_REPOS];
    int count;
} RepoList;

// Đọc/ghi sdmc:/switch/SwitchStream/repos.json (tạo NguonC mặc định nếu chưa có)
void repo_load(RepoList *list);
int  repo_save(const RepoList *list);

int  repo_add(RepoList *list, const char *name, const char *base_url);
void repo_remove(RepoList *list, int index);
void repo_set_active(RepoList *list, int index);
const RepoEntry *repo_get_active(const RepoList *list);

// Cài Repository từ 1 link (giống "Add repository" của CloudStream).
// Link trỏ tới file JSON, chấp nhận:
//   { "name": "NguonC", "base_url": "https://phim.nguonc.com/api" }
//   { "name": "Repo của tôi", "sources": [ {"name":..., "base_url":...}, ... ] }
//   repo.json của CloudStream { "name", "pluginLists": [...] } -> plugin nào
//   app nhận ra (NguonC, KKPhim, OPhim, Vsmov hoặc có "base_url") sẽ được thêm.
// Link rút gọn không có "https://" (vd bom.so/adaden) sẽ được tự thêm; nếu
// link rút gọn trả về trang HTML trung gian, app tự tìm link đích trong trang.
// Trả về số nguồn mới thêm (>=0), hoặc <0 nếu lỗi; out_msg luôn có thông báo.
int repo_install_from_url(RepoList *list, const char *install_url, char *out_msg, size_t out_msg_size);

// "Làm mới": tải lại manifest của mọi repository đã cài, cập nhật nguồn
// đã có và thêm nguồn mới. Trả về số repository làm mới thành công.
int repo_refresh_all(RepoList *list, char *out_msg, size_t out_msg_size);
