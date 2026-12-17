#pragma once
#include <SDL2/SDL.h>

// Trình phát video riêng trong app (libmpv): phát link .m3u8 / .mp4 trực tiếp.
// Không dùng trình duyệt hệ thống nữa (trên firmware mới nó làm treo máy).

typedef enum {
    PV_EXIT = 0,     // người dùng thoát (B / +)
    PV_NEXT,         // sang tập sau (ZR, hoặc tự chuyển khi hết tập)
    PV_PREV,         // về tập trước (ZL)
    PV_SWITCH,       // đổi server cho cùng tập (Y)
    PV_ERROR         // không phát được (xem err)
} PvResult;

typedef struct {
    const char *url;        // link video trực tiếp (.m3u8 / .mp4 ...)
    const char *title;      // tên phim
    const char *subtitle;   // tên tập / server
    const char *referer;    // có thể NULL
    const char *sub_url;    // link phụ đề .vtt/.srt riêng (có thể NULL)
    double start;           // giây bắt đầu (xem tiếp), 0 = từ đầu
    int has_next;           // 1 nếu còn tập sau (để tự chuyển khi hết tập)
    int can_switch;         // 1 nếu có nhiều server (bật nút Y đổi server)
    int audio_track;        // 0 = mặc định (không ép); >=1 = ép mpv chọn track âm thanh thứ N
                             // trong playlist HLS (vd TuTienTV có 2 track audio riêng trong
                             // cùng 1 link -> "server" Vietsub/Thuyết minh chỉ khác số này)
    // kết quả
    double out_pos;         // vị trí đã xem tới (giây)
    double out_dur;         // tổng thời lượng (giây), 0 nếu chưa biết
    char err[200];
} PvSession;

// Chạy trình phát (chặn tới khi thoát). Dùng chung renderer/font của app.
PvResult pv_play(SDL_Renderer *r, PvSession *s);

// 1 nếu link có vẻ là video phát trực tiếp được (m3u8/mp4/mkv/webm...)
int pv_is_direct_link(const char *url);

// Nhiều trang player nhúng truyền thẳng link video qua tham số, vd
// https://player.xxx/?url=https%3A%2F%2F...%2Findex.m3u8 -> lấy ra link đó.
// Trả về 1 nếu tìm thấy link video trực tiếp (ghi vào out).
int pv_link_from_embed(const char *embed, char *out, size_t out_size);

// 1 nếu app đang chạy ở chế độ Application (Full RAM: giữ R khi mở 1 game)
int player_is_app_mode(void);

// Mở trang player nhúng (có Referer phù hợp) rồi tìm link .m3u8 trong đó.
// Trả về 1 nếu tìm thấy; ref_out nhận Referer nên dùng khi phát (origin của trang player).
int pv_resolve_embed(const char *embed, char *out, size_t out_size, char *ref_out, size_t ref_size);

// "https://host/" của 1 link
void pv_origin_of(const char *url, char *out, size_t n);

// Tìm link phụ đề tiếng Việt (.vtt/.srt) trong trang player (vd Vsmov). 1 nếu thấy.
int pv_find_subtitle(const char *page_url, char *out, size_t n);
