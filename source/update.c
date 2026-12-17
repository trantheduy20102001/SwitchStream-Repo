#include "update.h"
#include "net.h"
#include <jansson.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

// Parse "1.2.3" hoặc "v1.2.3" thành 3 số nguyên để so sánh.
static void parse_semver(const char *s, int out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (!s) return;
    if (*s == 'v' || *s == 'V') s++;
    sscanf(s, "%d.%d.%d", &out[0], &out[1], &out[2]);
}

// Trả về >0 nếu a > b, <0 nếu a < b, 0 nếu bằng nhau.
static int compare_semver(const char *a, const char *b) {
    int va[3], vb[3];
    parse_semver(a, va);
    parse_semver(b, vb);
    for (int i = 0; i < 3; i++) {
        if (va[i] != vb[i]) return va[i] - vb[i];
    }
    return 0;
}

int update_check(const char *owner_repo, const char *current_version, UpdateInfo *out) {
    memset(out, 0, sizeof(*out));

    char url[256];
    snprintf(url, sizeof(url), "https://api.github.com/repos/%s/releases/latest", owner_repo);

    NetBuffer buf;
    if (net_get(url, &buf) != 0) {
        net_buffer_free(&buf);
        snprintf(out->error, sizeof(out->error), "Không gọi được GitHub API (kiểm tra WiFi)");
        return -1;
    }

    json_error_t jerr;
    json_t *root = json_loads(buf.data, 0, &jerr);
    net_buffer_free(&buf);
    if (!root) {
        snprintf(out->error, sizeof(out->error), "Phản hồi GitHub không hợp lệ");
        return -2;
    }

    json_t *tag = json_object_get(root, "tag_name");
    if (!tag || !json_is_string(tag)) {
        // Có thể repo chưa có Release nào, hoặc bị rate-limit (sẽ có field "message")
        json_t *msg = json_object_get(root, "message");
        if (msg && json_is_string(msg)) {
            snprintf(out->error, sizeof(out->error), "GitHub: %s", json_string_value(msg));
        } else {
            snprintf(out->error, sizeof(out->error), "Repo chưa có Release nào");
        }
        json_decref(root);
        return -3;
    }

    const char *tag_str = json_string_value(tag);
    const char *v = (*tag_str == 'v' || *tag_str == 'V') ? tag_str + 1 : tag_str;
    snprintf(out->latest_version, sizeof(out->latest_version), "%s", v);

    json_t *assets = json_object_get(root, "assets");
    if (json_is_array(assets)) {
        size_t n = json_array_size(assets);
        for (size_t i = 0; i < n; i++) {
            json_t *asset = json_array_get(assets, i);
            json_t *name = json_object_get(asset, "name");
            json_t *dlurl = json_object_get(asset, "browser_download_url");
            if (name && json_is_string(name) && dlurl && json_is_string(dlurl)) {
                const char *name_str = json_string_value(name);
                size_t len = strlen(name_str);
                if (len > 4 && strcmp(name_str + len - 4, ".nro") == 0) {
                    snprintf(out->download_url, sizeof(out->download_url), "%s", json_string_value(dlurl));
                    break;
                }
            }
        }
    }

    json_decref(root);

    if (out->download_url[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "Release mới nhất không có file .nro đính kèm");
        return -4;
    }

    out->available = (compare_semver(out->latest_version, current_version) > 0) ? 1 : 0;
    return 0;
}

int update_download_and_install(const char *download_url, const char *install_path) {
    NetBuffer buf;
    if (net_get_binary(download_url, &buf) != 0 || buf.size == 0) {
        net_buffer_free(&buf);
        return -1;
    }

    char tmp_path[320];
    snprintf(tmp_path, sizeof(tmp_path), "%s.download", install_path);

    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        net_buffer_free(&buf);
        return -2;
    }
    size_t written = fwrite(buf.data, 1, buf.size, f);
    fclose(f);
    net_buffer_free(&buf);

    if (written == 0) {
        remove(tmp_path);
        return -3;
    }

    // Ghi đè file cũ bằng file mới đã tải xong hoàn chỉnh (an toàn hơn ghi
    // trực tiếp đè lên file đang chạy).
    remove(install_path);
    if (rename(tmp_path, install_path) != 0) {
        return -4;
    }
    return 0;
}
