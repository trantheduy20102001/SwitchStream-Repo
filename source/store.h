#pragma once
#include <stddef.h>

#define MAX_SAVED 100

// 1 phim được lưu (Yêu thích hoặc Lịch sử xem)
typedef struct {
    char slug[256];
    char name[256];
    char thumb_url[512];
    char base_url[256];    // nguồn đã mở phim này
    char ep_name[64];      // tập xem gần nhất (chỉ dùng cho lịch sử)
    int  ep_server;
    int  ep_index;
    double pos;            // giây đã xem tới trong tập (để xem tiếp đúng chỗ)
    double dur;            // thời lượng tập (giây)
    long long updated;     // thời điểm (unix time) để sắp xếp mới nhất lên đầu
} SavedItem;

typedef struct {
    SavedItem items[MAX_SAVED];
    int count;
} SavedList;

// kind: "favorites" hoặc "history" -> sdmc:/switch/SwitchStream/<kind>.json
void store_load(SavedList *list, const char *kind);
int  store_save(const SavedList *list, const char *kind);

int  store_find(const SavedList *list, const char *slug);
// Thêm hoặc cập nhật (đưa lên đầu danh sách)
void store_put(SavedList *list, const SavedItem *item);
void store_remove(SavedList *list, int index);
void store_clear(SavedList *list);
