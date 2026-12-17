#pragma once

typedef struct {
    int  available;            // 1 nếu có bản mới hơn CURRENT_VERSION
    char latest_version[32];   // vd "1.1.0" (đã bỏ chữ 'v' nếu có)
    char download_url[512];    // link trực tiếp tới file .nro trong Release
    char error[128];           // rỗng nếu không lỗi
} UpdateInfo;

// Gọi GitHub API: GET https://api.github.com/repos/{owner_repo}/releases/latest
// Tìm asset đầu tiên có tên kết thúc bằng ".nro", so sánh version (semver
// kiểu x.y.z, bỏ qua tiền tố 'v') với current_version.
// Trả về 0 nếu gọi API thành công (dù có bản mới hay không — xem out->available).
// Trả về khác 0 nếu lỗi mạng/parse (xem out->error).
int update_check(const char *owner_repo, const char *current_version, UpdateInfo *out);

// Tải file .nro ở download_url và ghi đè lên install_path (vd
// "sdmc:/switch/SwitchStream/SwitchStream.nro"). Ghi ra file tạm trước
// rồi rename để tránh hỏng file nếu mất điện/tắt máy giữa chừng.
// Trả về 0 nếu thành công.
int update_download_and_install(const char *download_url, const char *install_path);
