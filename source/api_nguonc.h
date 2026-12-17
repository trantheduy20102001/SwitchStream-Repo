#pragma once

#define MAX_ITEMS_PER_PAGE   40
#define MAX_EPISODE_SERVERS  8
#define MAX_EPISODES         300

// Một phim trong danh sách (trang chủ / danh mục / tìm kiếm)
typedef struct {
    char name[256];
    char original_name[256];
    char slug[256];
    char thumb_url[512];
    char poster_url[512];
    char current_episode[64];
    char quality[32];
    char language[64];
    char description[512];
} MovieSummary;

// Một tập phim (1 link xem, có thể là m3u8 hoặc embed)
typedef struct {
    char name[64];   // ví dụ "Tập 1", "Full"
    char slug[64];
    char embed[512];
    char m3u8[512];
    int  audio_track; // 0 = không ép track âm thanh; >=1 = ép mpv chọn track audio thứ N
                       // (dùng khi 1 link m3u8 có sẵn nhiều track audio, vd TuTienTV)
} EpisodeItem;

// Một server chứa nhiều tập (vd "Vietsub #1")
typedef struct {
    char server_name[64];
    EpisodeItem items[MAX_EPISODES];
    int  item_count;
} EpisodeServer;

// Chi tiết phim đầy đủ
typedef struct {
    char name[256];
    char original_name[256];
    char slug[256];
    char description[4096];
    char thumb_url[512];
    char poster_url[512];
    char total_episodes[32];
    char current_episode[64];
    char quality[32];
    char language[64];
    char time[64];        // thời lượng
    char director[256];
    char casts[512];
    char year[16];        // lấy từ category nhóm "Năm"
    char genres[256];     // nhóm "Thể loại", nối bằng ", "
    char country[128];    // nhóm "Quốc gia"
    EpisodeServer servers[MAX_EPISODE_SERVERS];
    int  server_count;
} MovieDetail;

// Kết quả 1 trang danh sách phim
typedef struct {
    MovieSummary items[MAX_ITEMS_PER_PAGE];
    int item_count;
    int current_page;
    int total_page;
    int total_items;
} MovieListPage;

// base_url ví dụ: "https://phim.nguonc.com/api" (không có dấu / cuối)
// Tất cả hàm trả về 0 nếu thành công, khác 0 nếu lỗi (mạng hỏng, JSON hỏng...).

// path là phần sau "/films/", ví dụ:
//   "phim-moi-cap-nhat", "danh-sach/phim-bo", "the-loai/hanh-dong",
//   "quoc-gia/han-quoc", "nam-phat-hanh/2025"
int api_get_list(const char *base_url, const char *path, int page, MovieListPage *out);

int api_get_latest(const char *base_url, int page, MovieListPage *out);
int api_get_by_category(const char *base_url, const char *category_slug, int page, MovieListPage *out);
int api_search(const char *base_url, const char *keyword, int page, MovieListPage *out);
int api_get_detail(const char *base_url, const char *slug, MovieDetail *out);
