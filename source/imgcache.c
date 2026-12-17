#include "imgcache.h"
#include "net.h"
#include <switch.h>
#include <SDL2/SDL_image.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define IMG_SLOTS    160
#define IMG_WORKERS  4

enum { S_EMPTY = 0, S_QUEUED, S_LOADING, S_DECODED, S_READY, S_FAILED };

typedef struct {
    char url[512];
    int  max_dim;
    int  state;
    SDL_Surface *surf;     // kết quả giải mã ở luồng nền
    SDL_Texture *tex;      // tạo ở luồng chính
    Uint32 last_used;      // frame gần nhất được yêu cầu
} ImgSlot;

static ImgSlot g_slots[IMG_SLOTS];
static Mutex   g_mtx;
static Thread  g_threads[IMG_WORKERS];
static volatile int g_running;
static Uint32  g_frame;

static int find_slot(const char *url) {
    for (int i = 0; i < IMG_SLOTS; i++)
        if (g_slots[i].state != S_EMPTY && strcmp(g_slots[i].url, url) == 0) return i;
    return -1;
}

// Giải mã ảnh trong bộ nhớ + thu nhỏ (SDL_SoftStretchLinear cho mượt)
static SDL_Surface *decode_scaled(const char *data, size_t size, int max_dim) {
    SDL_RWops *rw = SDL_RWFromConstMem(data, (int)size);
    if (!rw) return NULL;
    SDL_Surface *raw = IMG_Load_RW(rw, 1);
    if (!raw) return NULL;
    SDL_Surface *s = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_RGBA32, 0);
    SDL_FreeSurface(raw);
    if (!s) return NULL;

    int w = s->w, h = s->h;
    int longest = w > h ? w : h;
    if (max_dim > 0 && longest > max_dim) {
        float k = (float)max_dim / longest;
        int nw = (int)(w * k), nh = (int)(h * k);
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        SDL_Surface *d = SDL_CreateRGBSurfaceWithFormat(0, nw, nh, 32, SDL_PIXELFORMAT_RGBA32);
        if (d) {
            if (SDL_SoftStretchLinear(s, NULL, d, NULL) == 0) { SDL_FreeSurface(s); s = d; }
            else SDL_FreeSurface(d);
        }
    }
    return s;
}

static void worker(void *arg) {
    (void)arg;
    while (g_running) {
        // Lấy yêu cầu mới nhất (ưu tiên ảnh đang hiện trên màn hình)
        int pick = -1;
        char url[512];
        int max_dim = 0;
        mutexLock(&g_mtx);
        for (int i = 0; i < IMG_SLOTS; i++) {
            if (g_slots[i].state == S_QUEUED &&
                (pick < 0 || g_slots[i].last_used > g_slots[pick].last_used)) pick = i;
        }
        if (pick >= 0) {
            g_slots[pick].state = S_LOADING;
            memcpy(url, g_slots[pick].url, sizeof(url));
            max_dim = g_slots[pick].max_dim;
        }
        mutexUnlock(&g_mtx);

        if (pick < 0) { svcSleepThread(15000000ULL); continue; }   // 15ms

        NetBuffer buf;
        SDL_Surface *s = NULL;
        if (net_get_binary(url, &buf) == 0 && buf.size > 0) s = decode_scaled(buf.data, buf.size, max_dim);
        net_buffer_free(&buf);

        mutexLock(&g_mtx);
        ImgSlot *sl = &g_slots[pick];
        if (sl->state == S_LOADING && strcmp(sl->url, url) == 0) {
            sl->surf = s;
            sl->state = s ? S_DECODED : S_FAILED;
        } else if (s) {
            SDL_FreeSurface(s);   // slot đã bị tái sử dụng
        }
        mutexUnlock(&g_mtx);
    }
}

void img_init(void) {
    mutexInit(&g_mtx);
    memset(g_slots, 0, sizeof(g_slots));
    g_running = 1;
    for (int i = 0; i < IMG_WORKERS; i++) {
        if (R_SUCCEEDED(threadCreate(&g_threads[i], worker, NULL, NULL, 0x40000, 0x2C, -2)))
            threadStart(&g_threads[i]);
    }
}

void img_shutdown(void) {
    g_running = 0;
    for (int i = 0; i < IMG_WORKERS; i++) {
        threadWaitForExit(&g_threads[i]);
        threadClose(&g_threads[i]);
    }
    for (int i = 0; i < IMG_SLOTS; i++) {
        if (g_slots[i].tex) SDL_DestroyTexture(g_slots[i].tex);
        if (g_slots[i].surf) SDL_FreeSurface(g_slots[i].surf);
    }
    memset(g_slots, 0, sizeof(g_slots));
}

void img_pump(SDL_Renderer *r) {
    g_frame++;
    int made = 0;
    mutexLock(&g_mtx);
    for (int i = 0; i < IMG_SLOTS; i++) {
        ImgSlot *s = &g_slots[i];
        if (s->state == S_DECODED && made < 4) {
            s->tex = SDL_CreateTextureFromSurface(r, s->surf);
            SDL_FreeSurface(s->surf);
            s->surf = NULL;
            s->state = s->tex ? S_READY : S_FAILED;
            made++;
        } else if (s->state == S_QUEUED && g_frame - s->last_used > 30) {
            s->state = S_EMPTY;          // đã cuộn qua, bỏ để ưu tiên ảnh khác
        }
    }
    mutexUnlock(&g_mtx);
}

SDL_Texture *img_get(const char *url, int max_dim) {
    if (!url || !url[0]) return NULL;
    SDL_Texture *ret = NULL;
    mutexLock(&g_mtx);
    int i = find_slot(url);
    if (i >= 0) {
        g_slots[i].last_used = g_frame;
        if (g_slots[i].state == S_READY) ret = g_slots[i].tex;
    } else {
        // tìm slot trống, hoặc slot READY/FAILED lâu không dùng nhất
        int victim = -1;
        for (int k = 0; k < IMG_SLOTS; k++) {
            int st = g_slots[k].state;
            if (st == S_EMPTY) { victim = k; break; }
            if ((st == S_READY || st == S_FAILED) && g_frame - g_slots[k].last_used > 2 &&
                (victim < 0 || g_slots[k].last_used < g_slots[victim].last_used)) victim = k;
        }
        if (victim >= 0) {
            ImgSlot *s = &g_slots[victim];
            if (s->tex) { SDL_DestroyTexture(s->tex); s->tex = NULL; }
            snprintf(s->url, sizeof(s->url), "%s", url);
            s->max_dim = max_dim;
            s->state = S_QUEUED;
            s->last_used = g_frame;
        }
    }
    mutexUnlock(&g_mtx);
    return ret;
}

int img_failed(const char *url) {
    if (!url || !url[0]) return 1;
    int f = 0;
    mutexLock(&g_mtx);
    int i = find_slot(url);
    if (i >= 0 && g_slots[i].state == S_FAILED) f = 1;
    mutexUnlock(&g_mtx);
    return f;
}
