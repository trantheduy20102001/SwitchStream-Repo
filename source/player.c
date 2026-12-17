// Trình phát video riêng của SwitchStream, dùng libmpv (gói switch-libmpv).
// - Giải mã: phần cứng Tegra (hwdec nvtegra-copy), tự lùi về phần mềm nếu không được.
// - Hình: mpv vẽ khung hình (render API "sw") vào texture SDL 1280x720,
//   app vẽ giao diện điều khiển (OSD) chồng lên bằng chính bộ vẽ của app.
// - Âm thanh: mpv tự xuất (ao_hos của bản mpv cho Switch).

#include "player.h"
#include "ui.h"
#include "input.h"
#include "proxy.h"
#include "net.h"
#include "scrape.h"
#include "xem20.h"
#include <sys/stat.h>
#include <switch.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <math.h>

#define VW 1280
#define VH 720
#define OSD_SHOW_MS 3500
#define LOG_PATH "sdmc:/switch/SwitchStream/mpv.log"

int player_is_app_mode(void) {
    AppletType t = appletGetAppletType();
    return t == AppletType_Application || t == AppletType_SystemApplication;
}

int pv_is_direct_link(const char *url) {
    if (!url || !url[0]) return 0;
    if (strncmp(url, "http", 4) != 0) return 0;
    // bỏ phần ?query khi xét đuôi file
    char path[600];
    snprintf(path, sizeof(path), "%s", url);
    char *q = strchr(path, '?');
    if (q) *q = '\0';
    const char *exts[] = { ".m3u8", ".mp4", ".mkv", ".webm", ".m4v", ".mov", ".ts", ".flv" };
    size_t n = strlen(path);
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        size_t el = strlen(exts[i]);
        if (n >= el && strcasecmp(path + n - el, exts[i]) == 0) return 1;
    }
    return strstr(url, ".m3u8") != NULL;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int pv_link_from_embed(const char *embed, char *out, size_t out_size) {
    if (!embed || !embed[0]) return 0;

    // Player Vsmov: https://<host>.streamvsmov.com/video/<mã>
    // -> trang player tự phát https://<host>.streamvsmov.com/stream/<mã>/master.m3u8
    const char *vs = strstr(embed, "streamvsmov.");
    const char *vid = vs ? strstr(vs, "/video/") : NULL;
    if (vid) {
        char id[128];
        size_t i = 0;
        const char *p = vid + 7;
        while (*p && *p != '/' && *p != '?' && *p != '#' && i + 1 < sizeof(id)) id[i++] = *p++;
        id[i] = '\0';
        if (i > 0) {
            snprintf(out, out_size, "%.*s/stream/%s/master.m3u8", (int)(vid - embed), embed, id);
            return 1;
        }
    }

    const char *keys[] = { "url=", "link=", "src=", "file=", "source=", "m3u8=" };
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
        const char *p = embed;
        while ((p = strstr(p, keys[k])) != NULL) {
            if (p != embed && p[-1] != '?' && p[-1] != '&') { p++; continue; }
            p += strlen(keys[k]);
            // giải mã %XX và '+' cho tới '&' kế tiếp
            size_t j = 0;
            while (*p && *p != '&' && j + 1 < out_size) {
                if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
                    out[j++] = (char)(hexval(p[1]) * 16 + hexval(p[2]));
                    p += 3;
                } else {
                    out[j++] = *p++;
                }
            }
            out[j] = '\0';
            if (pv_is_direct_link(out)) return 1;
        }
    }
    out[0] = '\0';
    return 0;
}

// Origin "https://host/" của 1 link
void pv_origin_of(const char *url, char *out, size_t n) {
    out[0] = '\0';
    const char *p = strstr(url, "://");
    if (!p) return;
    const char *sl = strchr(p + 3, '/');
    size_t len = sl ? (size_t)(sl - url) : strlen(url);
    if (len + 2 > n) return;
    memcpy(out, url, len);
    out[len] = '/';
    out[len + 1] = '\0';
}

// Tìm link .m3u8 trong HTML/JS của trang player (kể cả dạng "https:\/\/..." trong JSON)
static int find_m3u8_in_text(const char *html, const char *page_url, char *out, size_t n) {
    const char *p = html;
    while ((p = strstr(p, ".m3u8")) != NULL) {
        const char *st = p;
        while (st > html && st[-1] != '"' && st[-1] != '\'' && st[-1] != ' ' && st[-1] != '(' &&
               st[-1] != '=' && st[-1] != '\n' && st[-1] != '>' && st[-1] != ',' && p - st < 1500) st--;
        const char *en = p + 5;
        while (*en && *en != '"' && *en != '\'' && *en != ' ' && *en != ')' && *en != '<' &&
               *en != '\n' && *en != ',' && *en != '\\' && en - p < 600) en++;
        char raw[1200];
        size_t l = (size_t)(en - st);
        if (l >= sizeof(raw)) { p += 5; continue; }
        memcpy(raw, st, l); raw[l] = '\0';
        // bỏ "\/" -> "/"
        char clean[1200]; size_t j = 0;
        for (size_t i = 0; raw[i] && j + 1 < sizeof(clean); i++) {
            if (raw[i] == '\\' && raw[i + 1] == '/') continue;
            clean[j++] = raw[i];
        }
        clean[j] = '\0';
        if (strncmp(clean, "http", 4) == 0) { snprintf(out, n, "%s", clean); return 1; }
        if (clean[0] == '/' && clean[1] == '/') { snprintf(out, n, "https:%s", clean); return 1; }
        if (clean[0] == '/') {
            char org[300];
            pv_origin_of(page_url, org, sizeof(org));
            if (org[0]) { size_t ol = strlen(org); org[ol - 1] = '\0'; snprintf(out, n, "%s%s", org, clean); return 1; }
        }
        p += 5;
    }
    return 0;
}

int pv_find_subtitle(const char *page_url, char *out, size_t n) {
    out[0] = '\0';
    if (!page_url || strncmp(page_url, "http", 4) != 0) return 0;
    char ref[300];
    pv_origin_of(page_url, ref, sizeof(ref));
    NetBuffer b;
    char err[96];
    // Chờ tối đa 6s thôi: phụ đề là phụ, không để nó bắt người xem đợi lâu rồi mới phát
    if (net_get_ex(page_url, &b, ref, 6L, err, sizeof(err)) != 0) { net_buffer_free(&b); return 0; }
    // Ưu tiên phụ đề tiếng Việt ("vie" / "vi_" / "Viet"), không có thì lấy file phụ đề đầu tiên
    const char *best = NULL, *first = NULL;
    const char *exts[] = { ".vtt", ".srt" };
    for (int e = 0; e < 2; e++) {
        const char *p = b.data;
        while ((p = strstr(p, exts[e])) != NULL) {
            const char *st = p;
            while (st > b.data && st[-1] != '"' && st[-1] != '\'' && p - st < 600) st--;
            if (!first) first = st;
            size_t l = (size_t)(p - st);
            char tmp[700];
            if (l < sizeof(tmp)) {
                memcpy(tmp, st, l); tmp[l] = '\0';
                if (strstr(tmp, "vie") || strstr(tmp, "/vi_") || strstr(tmp, "Viet") || strstr(tmp, "viet")) { best = st; break; }
            }
            p += 4;
        }
        if (best) break;
    }
    const char *pick = best ? best : first;
    int ok = 0;
    if (pick) {
        const char *en = strstr(pick, ".vtt");
        const char *en2 = strstr(pick, ".srt");
        if (!en || (en2 && en2 < en)) en = en2;
        size_t l = (size_t)(en + 4 - pick);
        char raw[800], clean[800];
        if (l < sizeof(raw)) {
            memcpy(raw, pick, l); raw[l] = '\0';
            size_t j = 0;
            for (size_t i = 0; raw[i] && j + 1 < sizeof(clean); i++) { if (raw[i] == '\\' && raw[i + 1] == '/') continue; clean[j++] = raw[i]; }
            clean[j] = '\0';
            if (strncmp(clean, "http", 4) == 0) { snprintf(out, n, "%s", clean); ok = 1; }
            else if (clean[0] == '/') { size_t ol = strlen(ref); if (ol) ref[ol - 1] = '\0'; snprintf(out, n, "%s%s", ref, clean); ok = 1; }
        }
    }
    net_buffer_free(&b);
    return ok;
}

int pv_resolve_embed(const char *embed, char *out, size_t out_size, char *ref_out, size_t ref_size) {
    out[0] = '\0';
    if (ref_out && ref_size) ref_out[0] = '\0';
    if (!embed || strncmp(embed, "http", 4) != 0) return 0;
    // Nguồn đọc trang (HHTQ, YanHH3D): embed là trang xem tập
    if (scrape_handles(embed)) return scrape_resolve(embed, out, out_size, ref_out, ref_size);
    // Xem20: cần đăng nhập (cookie phiên) nên có hàm resolve riêng
    if (xem20_handles(embed)) return xem20_resolve(embed, out, out_size, ref_out, ref_size);

    // Trang player kiểm tra Referer: NguonC (streamc.xyz) chỉ cho mở từ phim.nguonc.com
    char page_ref[300];
    if (strstr(embed, "streamc.")) snprintf(page_ref, sizeof(page_ref), "https://phim.nguonc.com/");
    else pv_origin_of(embed, page_ref, sizeof(page_ref));

    NetBuffer b;
    char err[96] = "";
    if (net_get_ex(embed, &b, page_ref, 15L, err, sizeof(err)) != 0) {
        net_buffer_free(&b);
        net_log("[embed] khong tai duoc trang player %s (%s)", embed, err);
        return 0;
    }
    int ok = find_m3u8_in_text(b.data, embed, out, out_size);
    if (!ok) {
        // Ghi đầu trang player ra log để dò cấu trúc lần sau
        FILE *f = fopen("sdmc:/switch/SwitchStream/embed.log", "w");
        if (f) { fprintf(f, "URL: %s\nReferer: %s\n\n%.6000s\n", embed, page_ref, b.data); fclose(f); }
        net_log("[embed] khong thay link m3u8 trong %s (da ghi embed.log)", embed);
    }
    net_buffer_free(&b);
    if (ok && ref_out) pv_origin_of(embed, ref_out, ref_size);
    return ok;
}

// Tắt mpv ở luồng riêng, chờ tối đa vài giây: nếu mpv kẹt (đang chờ mạng) thì bỏ qua
// để app không bị đơ. (Một ít bộ nhớ bị giữ lại trong trường hợp hiếm này.)
typedef struct { mpv_handle *mpv; volatile int done; } DestroyJob;
static void destroy_thread(void *arg) {
    DestroyJob *j = (DestroyJob *)arg;
    mpv_terminate_destroy(j->mpv);
    j->done = 1;
}
static void destroy_mpv_with_timeout(mpv_handle *mpv, Uint32 timeout_ms) {
    DestroyJob *job = calloc(1, sizeof(DestroyJob));
    Thread *t = calloc(1, sizeof(Thread));
    if (!job || !t) { free(job); free(t); mpv_terminate_destroy(mpv); return; }
    job->mpv = mpv;
    if (R_FAILED(threadCreate(t, destroy_thread, job, NULL, 0x10000, 0x2C, -2))) {
        free(job); free(t); mpv_terminate_destroy(mpv); return;
    }
    threadStart(t);
    Uint32 until = SDL_GetTicks() + timeout_ms;
    while (!job->done && SDL_GetTicks() < until) svcSleepThread(20000000ULL);
    if (job->done) { threadWaitForExit(t); threadClose(t); free(t); free(job); }
    // không xong: để luồng tự chạy nốt, không giải phóng job/t
}

static void fmt_time(double t, char *out, size_t n) {
    if (!(t >= 0) || isinf(t)) t = 0;
    int s = (int)t;
    if (s >= 3600) snprintf(out, n, "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

typedef struct {
    double pos, dur, volume;
    int paused, buffering, eof, idle;
    int buffer_pct;
    int got_frame;
} PvState;

static void handle_prop(PvState *st, mpv_event_property *p) {
    if (!p->data) return;
    if (strcmp(p->name, "time-pos") == 0 && p->format == MPV_FORMAT_DOUBLE) st->pos = *(double *)p->data;
    else if (strcmp(p->name, "duration") == 0 && p->format == MPV_FORMAT_DOUBLE) st->dur = *(double *)p->data;
    else if (strcmp(p->name, "volume") == 0 && p->format == MPV_FORMAT_DOUBLE) st->volume = *(double *)p->data;
    else if (strcmp(p->name, "pause") == 0 && p->format == MPV_FORMAT_FLAG) st->paused = *(int *)p->data;
    else if (strcmp(p->name, "paused-for-cache") == 0 && p->format == MPV_FORMAT_FLAG) st->buffering = *(int *)p->data;
    else if (strcmp(p->name, "eof-reached") == 0 && p->format == MPV_FORMAT_FLAG) st->eof = *(int *)p->data;
    else if (strcmp(p->name, "core-idle") == 0 && p->format == MPV_FORMAT_FLAG) st->idle = *(int *)p->data;
    else if (strcmp(p->name, "cache-buffering-state") == 0 && p->format == MPV_FORMAT_INT64) st->buffer_pct = (int)*(int64_t *)p->data;
}

static void cmd(mpv_handle *m, const char *a, const char *b, const char *c) {
    const char *args[4] = { a, b, c, NULL };
    mpv_command_async(m, 0, args);
}

// Chép font app ra thẻ nhớ 1 lần (libass quét romfs:/ hay treo). Trả về thư mục font nên dùng.
static const char *ensure_sub_fontdir(void) {
    static char dir[] = "sdmc:/switch/SwitchStream/fonts";
    static const char *dst = "sdmc:/switch/SwitchStream/fonts/sub.ttf";
    struct stat stbuf;
    if (stat(dst, &stbuf) == 0 && stbuf.st_size > 0) return dir;   // đã có
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/SwitchStream", 0777);
    mkdir(dir, 0777);
    FILE *in = fopen("romfs:/fonts/app.ttf", "rb");
    if (!in) return NULL;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return NULL; }
    char buf[8192];
    size_t rd;
    while ((rd = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, rd, out);
    fclose(in);
    fclose(out);
    return dir;
}

static void draw_osd(const PvSession *s, const PvState *st, bool show, const char *flash) {
    // Vòng xoay khi đang tải / đệm
    if (!st->got_frame || st->buffering) {
        ui_circle(VW / 2, VH / 2, 46, rgba_a(COL_BLACK, 150));
        ui_spinner(VW / 2, VH / 2, 30, COL_ACCENT_L);
        if (!st->got_frame) ui_text_center(FONT_SMALL, "Đang tải video...", VW / 2, VH / 2 + 60, COL_TEXT);
        else if (st->buffer_pct > 0) {
            char b[32];
            snprintf(b, sizeof(b), "Đang đệm %d%%", st->buffer_pct);
            ui_text_center(FONT_SMALL, b, VW / 2, VH / 2 + 60, COL_TEXT);
        }
    }
    if (flash && flash[0]) {
        int w, h;
        ui_text_size(FONT_TITLE, flash, &w, &h);
        ui_rounded_rect(VW / 2 - w / 2 - 24, 120, w + 48, h + 20, (h + 20) / 2, rgba_a(COL_BLACK, 170));
        ui_text_center(FONT_TITLE, flash, VW / 2, 130, COL_WHITE);
    }
    if (!show) return;

    // Trên: tên phim + tập
    ui_gradient_v(0, 0, VW, 130, rgba_a(COL_BLACK, 210), rgba_a(COL_BLACK, 0));
    ui_text_clip(FONT_TITLE, s->title ? s->title : "", 40, 28, VW - 80, COL_WHITE);
    if (s->subtitle) ui_text_clip(FONT_SMALL, s->subtitle, 42, 72, VW - 80, COL_TEXT_DIM);

    // Biểu tượng tạm dừng
    if (st->paused && st->got_frame && !st->buffering) {
        ui_circle(VW / 2, VH / 2, 48, rgba_a(COL_BLACK, 150));
        ui_rounded_rect(VW / 2 - 16, VH / 2 - 22, 11, 44, 4, COL_WHITE);
        ui_rounded_rect(VW / 2 + 5, VH / 2 - 22, 11, 44, 4, COL_WHITE);
    }

    // Dưới: thanh tiến trình + thời gian + nút
    ui_gradient_v(0, VH - 170, VW, 170, rgba_a(COL_BLACK, 0), rgba_a(COL_BLACK, 230));
    int bx = 40, bw = VW - 80, by = VH - 104;
    ui_rounded_rect(bx, by, bw, 8, 4, rgba_a(COL_WHITE, 70));
    if (st->dur > 0) {
        double f = st->pos / st->dur;
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        int fw = (int)(bw * f);
        if (fw > 0) ui_rounded_rect(bx, by, fw, 8, 4, COL_ACCENT);
        ui_circle(bx + fw, by + 4, 10, COL_WHITE);
    }
    char a[24], b[24], t[64];
    fmt_time(st->pos, a, sizeof(a));
    fmt_time(st->dur, b, sizeof(b));
    snprintf(t, sizeof(t), "%s / %s", a, st->dur > 0 ? b : "--:--");
    ui_text(FONT_BODY, t, bx, by + 20, COL_WHITE);
    char vol[32];
    snprintf(vol, sizeof(vol), "Âm lượng %d%%", (int)(st->volume + 0.5));
    ui_text_right(FONT_SMALL, vol, bx + bw, by + 24, COL_TEXT_DIM);

    int hx = 40, hy = VH - 44;
    hx = ui_button_hint(hx, hy, "A", st->paused ? "Phát" : "Tạm dừng");
    hx = ui_button_hint(hx, hy, "<>", "Tua 10s");
    hx = ui_button_hint(hx, hy, "L/R", "Tua 1 phút");
    hx = ui_button_hint(hx, hy, "^v", "Âm lượng");
    hx = ui_button_hint(hx, hy, "ZL/ZR", "Tập trước/sau");
    hx = ui_button_hint(hx, hy, "X", "Phụ đề");
    if (s->can_switch) hx = ui_button_hint(hx, hy, "Y", "Đổi server");
    ui_button_hint(hx, hy, "B", "Thoát");
}

PvResult pv_play(SDL_Renderer *R, PvSession *s) {
    s->out_pos = s->start;
    s->out_dur = 0;
    s->err[0] = '\0';

    // ffmpeg (https) dùng dịch vụ SSL của hệ thống nhưng không tự bật nó
    bool ssl_on = R_SUCCEEDED(sslInitialize(0x3));

    mpv_handle *mpv = mpv_create();
    if (!mpv) {
        if (ssl_on) sslExit();
        snprintf(s->err, sizeof(s->err), "Không khởi tạo được trình phát (mpv)");
        return PV_ERROR;
    }

    mpv_set_option_string(mpv, "config", "no");
    mpv_set_option_string(mpv, "terminal", "no");
    mpv_set_option_string(mpv, "msg-level", "all=warn");
    mpv_set_option_string(mpv, "vo", "libmpv");
    mpv_set_option_string(mpv, "hwdec", "nvtegra-copy");    // giải mã phần cứng Tegra
    mpv_set_option_string(mpv, "vd-lavc-threads", "4");
    mpv_set_option_string(mpv, "sws-scaler", "fast-bilinear");
    mpv_set_option_string(mpv, "input-default-bindings", "no");
    mpv_set_option_string(mpv, "input-vo-keyboard", "no");
    mpv_set_option_string(mpv, "osd-level", "0");
    mpv_set_option_string(mpv, "sub-auto", "no");
    // Switch không có font hệ thống. Chép font app ra thẻ nhớ rồi trỏ libass vào đó.
    // (Trỏ thẳng vào romfs:/ khi bật phụ đề có thể treo -> phim VN có sub không phát được.)
    const char *fdir = ensure_sub_fontdir();
    if (fdir) {
        mpv_set_option_string(mpv, "sub-font-provider", "none");
        mpv_set_option_string(mpv, "sub-fonts-dir", fdir);
        mpv_set_option_string(mpv, "sub-font", "sub");
    }
    mpv_set_option_string(mpv, "sub-font-size", "46");
    mpv_set_option_string(mpv, "sub-border-size", "3");
    mpv_set_option_string(mpv, "sub-visibility", "yes");
    mpv_set_option_string(mpv, "slang", "vie,vi,vn");
    mpv_set_option_string(mpv, "ytdl", "no");
    mpv_set_option_string(mpv, "keep-open", "yes");          // hết video thì dừng ở khung cuối, không tự đóng
    mpv_set_option_string(mpv, "cache", "yes");
    mpv_set_option_string(mpv, "demuxer-max-bytes", "64MiB");
    mpv_set_option_string(mpv, "demuxer-max-back-bytes", "16MiB");
    mpv_set_option_string(mpv, "demuxer-readahead-secs", "20");
    mpv_set_option_string(mpv, "network-timeout", "25");
    mpv_set_option_string(mpv, "tls-verify", "no");
    mpv_set_option_string(mpv, "audio-channels", "stereo");
    mpv_set_option_string(mpv, "volume-max", "130");
    mpv_set_option_string(mpv, "user-agent",
        "Mozilla/5.0 (Nintendo Switch; WifiWebAuthApplet) AppleWebKit/606.4 (KHTML, like Gecko) NF/6.0.1.15.4 NintendoBrowser/5.1.0.20393");
    // Referer: mặc định là gốc (scheme://host/) của chính link video
    char ref[256] = "";
    if (s->referer && s->referer[0]) snprintf(ref, sizeof(ref), "%s", s->referer);
    else {
        const char *p = strstr(s->url, "://");
        const char *slash = p ? strchr(p + 3, '/') : NULL;
        size_t len = slash ? (size_t)(slash - s->url) + 1 : 0;
        if (len > 0 && len < sizeof(ref)) { memcpy(ref, s->url, len); ref[len] = '\0'; }
    }
    if (ref[0]) mpv_set_option_string(mpv, "referrer", ref);
    // ffmpeg 7.1 kiểm tra đuôi file các đoạn HLS rất khắt khe; nhiều máy chủ phim
    // đặt đuôi .jpg/.png/... cho đoạn video -> tắt kiểm tra để không bị "loading failed"
    // TuTienTV dùng playlist HLS có track âm thanh RIÊNG (audio_0/audio_1 qua #EXT-X-MEDIA),
    // không mux chung với video như các nguồn khác. "http_persistent=0" (không giữ kết nối
    // lâu dài) làm ffmpeg đọc vài đoạn âm thanh đầu để dò rồi MẤT LUÔN track audio sau đó
    // (video vẫn chạy, "audio=eof" ngay từ đầu) -> phim không có tiếng. Các nguồn khác đều
    // mux video+audio chung 1 track nên không bị ảnh hưởng -> chỉ bỏ http_persistent=0 riêng
    // cho TuTienTV, không đổi chung để khỏi ảnh hưởng các nguồn đang chạy ổn định.
    if (strstr(s->url, "tutien.com.vn"))
        mpv_set_option_string(mpv, "demuxer-lavf-o",
            "extension_picky=0,allowed_segment_extensions=ALL,allowed_extensions=ALL");
    else
        mpv_set_option_string(mpv, "demuxer-lavf-o",
            "extension_picky=0,allowed_segment_extensions=ALL,allowed_extensions=ALL,http_persistent=0");
    if (s->start > 5) {
        char st[32];
        snprintf(st, sizeof(st), "%.0f", s->start);
        mpv_set_option_string(mpv, "start", st);
    }
    // Ép chọn 1 trong các track âm thanh nhúng sẵn trong playlist HLS (xem audio_track
    // trong player.h) — dùng cho nguồn có nhiều track audio chung 1 link (vd TuTienTV).
    if (s->audio_track > 0) {
        char aid[8];
        snprintf(aid, sizeof(aid), "%d", s->audio_track);
        mpv_set_option_string(mpv, "aid", aid);
    }

    if (mpv_initialize(mpv) < 0) {
        mpv_terminate_destroy(mpv);
        if (ssl_on) sslExit();
        snprintf(s->err, sizeof(s->err), "Không khởi động được trình phát (mpv)");
        return PV_ERROR;
    }

    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_SW },
        { MPV_RENDER_PARAM_INVALID, NULL },
    };
    mpv_render_context *rctx = NULL;
    if (mpv_render_context_create(&rctx, mpv, params) < 0) {
        mpv_terminate_destroy(mpv);
        if (ssl_on) sslExit();
        snprintf(s->err, sizeof(s->err), "Không tạo được bộ vẽ video");
        return PV_ERROR;
    }

    // "rgb0" = byte R,G,B,X trong bộ nhớ = SDL_PIXELFORMAT_XBGR8888 (máy little-endian)
    SDL_Texture *tex = SDL_CreateTexture(R, SDL_PIXELFORMAT_XBGR8888, SDL_TEXTUREACCESS_STREAMING, VW, VH);

    mpv_observe_property(mpv, 0, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, 0, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, 0, "volume", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, 0, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, 0, "paused-for-cache", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, 0, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, 0, "core-idle", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, 0, "cache-buffering-state", MPV_FORMAT_INT64);

    // Ghi log của mpv ra thẻ nhớ (ghi đè mỗi lần phát) để dò lỗi
    FILE *logf = fopen(LOG_PATH, "a");   // ghi nối tiếp: 1 lần mở app giữ hết các lần phát
    if (logf) fprintf(logf, "\n\n========== %s · %s ==========\nURL: %s\nReferer: %s\n\n",
                      s->title ? s->title : "?", s->subtitle ? s->subtitle : "?", s->url, ref);
    mpv_request_log_messages(mpv, "v");
    char last_err[160] = "";
    char end_reason[64] = "";

    // ffmpeg của devkitPro không có giao thức https -> mpv đi qua proxy http nội bộ
    // (proxy dùng libcurl để tải https). Link http thường cũng đi qua cho thống nhất.
    static char play_url[4200];
    if (proxy_start(NET_UA_BROWSER, ref) == 0) {
        proxy_url(s->url, play_url, sizeof(play_url));
        if (logf) fprintf(logf, "Proxy: %s\n\n", play_url);
    } else {
        snprintf(play_url, sizeof(play_url), "%s", s->url);
        if (logf) fprintf(logf, "Proxy: KHONG khoi dong duoc, mo truc tiep\n\n");
    }

    const char *load[] = { "loadfile", play_url, NULL };
    mpv_command_async(mpv, 0, load);

    PvState st;
    memset(&st, 0, sizeof(st));
    st.volume = 100;
    PvResult result = PV_EXIT;
    bool running = true;
    Uint32 osd_until = SDL_GetTicks() + OSD_SHOW_MS;
    Uint32 start_ticks = SDL_GetTicks();
    Uint32 eof_since = 0;
    char flash[64] = "";
    Uint32 flash_until = 0;
    bool sub_on = true;

    while (running && appletMainLoop()) {
        // --- nút ---
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) { running = false; result = PV_EXIT; }
            input_event(&e);
        }
        input_update();
        Action a;
        while ((a = input_next()) != ACT_NONE) {
            osd_until = SDL_GetTicks() + OSD_SHOW_MS;
            switch (a) {
            case ACT_A: cmd(mpv, "cycle", "pause", NULL); break;
            case ACT_LEFT:  cmd(mpv, "seek", "-10", "relative"); snprintf(flash, sizeof(flash), "-10 giây"); flash_until = SDL_GetTicks() + 700; break;
            case ACT_RIGHT: cmd(mpv, "seek", "10", "relative");  snprintf(flash, sizeof(flash), "+10 giây"); flash_until = SDL_GetTicks() + 700; break;
            case ACT_L: cmd(mpv, "seek", "-60", "relative"); snprintf(flash, sizeof(flash), "-1 phút"); flash_until = SDL_GetTicks() + 700; break;
            case ACT_R: cmd(mpv, "seek", "60", "relative");  snprintf(flash, sizeof(flash), "+1 phút"); flash_until = SDL_GetTicks() + 700; break;
            case ACT_UP:   cmd(mpv, "add", "volume", "10");  break;
            case ACT_DOWN: cmd(mpv, "add", "volume", "-10"); break;
            case ACT_ZR: result = PV_NEXT; running = false; break;
            case ACT_ZL: result = PV_PREV; running = false; break;
            case ACT_X:
                sub_on = !sub_on;
                mpv_set_option_string(mpv, "sub-visibility", sub_on ? "yes" : "no");
                snprintf(flash, sizeof(flash), sub_on ? "Phụ đề: Bật" : "Phụ đề: Tắt");
                flash_until = SDL_GetTicks() + 900;
                break;
            case ACT_Y: if (s->can_switch) { result = PV_SWITCH; running = false; } break;
            case ACT_B: case ACT_PLUS: result = PV_EXIT; running = false; break;
            default: break;
            }
        }

        // --- sự kiện mpv ---
        for (;;) {
            mpv_event *ev = mpv_wait_event(mpv, 0);
            if (ev->event_id == MPV_EVENT_NONE) break;
            if (ev->event_id == MPV_EVENT_PROPERTY_CHANGE) handle_prop(&st, (mpv_event_property *)ev->data);
            else if (ev->event_id == MPV_EVENT_FILE_LOADED && s->sub_url && s->sub_url[0]) {
                // Phụ đề riêng (vd Vsmov để file .vtt tiếng Việt ngoài video) -> nạp qua proxy
                static char sub_px[4200];
                proxy_url(s->sub_url, sub_px, sizeof(sub_px));
                const char *cmd[] = { "sub-add", sub_px, "select", "Tieng Viet", "vie", NULL };
                mpv_command_async(mpv, 0, cmd);
                if (logf) fprintf(logf, "Phu de: %s\n", s->sub_url);
            }
            else if (ev->event_id == MPV_EVENT_LOG_MESSAGE) {
                mpv_event_log_message *lm = (mpv_event_log_message *)ev->data;
                if (logf) { fprintf(logf, "[%s] %s: %s", lm->prefix, lm->level, lm->text); fflush(logf); }
                if (lm->log_level <= MPV_LOG_LEVEL_WARN && strncmp(lm->prefix, "cplayer", 7) != 0) {
                    snprintf(last_err, sizeof(last_err), "%s", lm->text);
                    size_t l = strlen(last_err);
                    while (l && (last_err[l - 1] == '\n' || last_err[l - 1] == '\r')) last_err[--l] = '\0';
                }
            }
            else if (ev->event_id == MPV_EVENT_END_FILE) {
                mpv_event_end_file *ef = (mpv_event_end_file *)ev->data;
                if (ef && ef->reason == MPV_END_FILE_REASON_ERROR) {
                    snprintf(end_reason, sizeof(end_reason), "%s", mpv_error_string(ef->error));
                    result = PV_ERROR;
                    running = false;
                }
            } else if (ev->event_id == MPV_EVENT_SHUTDOWN) {
                running = false;
            }
        }

        // Hết tập: chờ 2 giây rồi sang tập sau (nếu có)
        // Quá 25 giây chưa hiện được khung hình nào -> báo lỗi thay vì quay mãi
        if (!st.got_frame && result != PV_ERROR && SDL_GetTicks() - start_ticks > 25000) {
            snprintf(s->err, sizeof(s->err),
                     "Tải video quá lâu. Nguồn có thể chặn máy chủ hoặc mạng yếu. Xem Cài đặt > Log trình phát.");
            result = PV_ERROR;
            running = false;
        }

        if (st.eof && st.got_frame) {
            if (!eof_since) eof_since = SDL_GetTicks();
            if (SDL_GetTicks() - eof_since > 2000) { result = s->has_next ? PV_NEXT : PV_EXIT; running = false; }
        } else {
            eof_since = 0;
        }

        // --- vẽ ---
        if (tex && (mpv_render_context_update(rctx) & MPV_RENDER_UPDATE_FRAME)) {
            void *pixels;
            int pitch;
            if (SDL_LockTexture(tex, NULL, &pixels, &pitch) == 0) {
                int size[2] = { VW, VH };
                size_t stride = (size_t)pitch;
                mpv_render_param rp[] = {
                    { MPV_RENDER_PARAM_SW_SIZE, size },
                    { MPV_RENDER_PARAM_SW_FORMAT, (void *)"rgb0" },
                    { MPV_RENDER_PARAM_SW_STRIDE, &stride },
                    { MPV_RENDER_PARAM_SW_POINTER, pixels },
                    { MPV_RENDER_PARAM_INVALID, NULL },
                };
                if (mpv_render_context_render(rctx, rp) >= 0 && st.pos > 0) st.got_frame = 1;
                SDL_UnlockTexture(tex);
            }
        }

        ui_begin_frame();
        SDL_SetRenderDrawColor(R, 0, 0, 0, 255);
        SDL_RenderClear(R);
        if (tex && st.got_frame) SDL_RenderCopy(R, tex, NULL, NULL);
        bool show = st.paused || !st.got_frame || SDL_GetTicks() < osd_until;
        draw_osd(s, &st, show, SDL_GetTicks() < flash_until ? flash : NULL);
#ifdef SS_PREVIEW
        { extern int preview_frame(SDL_Renderer *); if (preview_frame(R)) { running = false; } }
#endif
        SDL_RenderPresent(R);
    }

    // mpv gửi dòng log lỗi TRỄ hơn sự kiện hết file -> gom thêm ~0.5 giây rồi mới báo
    if (result == PV_ERROR) {
        Uint32 until = SDL_GetTicks() + 500;
        while (SDL_GetTicks() < until) {
            mpv_event *ev = mpv_wait_event(mpv, 0.05);
            if (ev->event_id != MPV_EVENT_LOG_MESSAGE) continue;
            mpv_event_log_message *lm = (mpv_event_log_message *)ev->data;
            if (logf) fprintf(logf, "[%s] %s: %s", lm->prefix, lm->level, lm->text);
            if (lm->log_level <= MPV_LOG_LEVEL_WARN && strncmp(lm->prefix, "cplayer", 7) != 0) {
                snprintf(last_err, sizeof(last_err), "%s", lm->text);
                size_t l = strlen(last_err);
                while (l && (last_err[l - 1] == '\n' || last_err[l - 1] == '\r')) last_err[--l] = '\0';
            }
        }
        snprintf(s->err, sizeof(s->err), "Không phát được video: %s%s%s",
                 end_reason[0] ? end_reason : "lỗi", last_err[0] ? " - " : "", last_err);
        if (logf) fprintf(logf, "\n=> %s\n", s->err);
    }

    s->out_pos = st.pos;
    s->out_dur = st.dur;

    // Thoát: báo "Đang thoát", dừng phát, cắt mọi lượt tải của proxy để mpv không còn chờ mạng
    ui_begin_frame();
    SDL_SetRenderDrawColor(R, 0, 0, 0, 255);
    SDL_RenderClear(R);
    ui_spinner(VW / 2, VH / 2, 24, COL_ACCENT_L);
    ui_text_center(FONT_SMALL, "Đang thoát...", VW / 2, VH / 2 + 44, COL_TEXT_DIM);
    SDL_RenderPresent(R);
    const char *stop_cmd[] = { "stop", NULL };
    mpv_command_async(mpv, 0, stop_cmd);
    proxy_abort();
    mpv_render_context_free(rctx);
    destroy_mpv_with_timeout(mpv, 1200);
    if (ssl_on) sslExit();
    if (logf) fclose(logf);
    if (tex) SDL_DestroyTexture(tex);
    while (input_next() != ACT_NONE) {}
    return result;
}
