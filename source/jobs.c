#include "jobs.h"
#include "version.h"
#include <switch.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define JOB_SLOTS 16
// Trang chủ gửi 5 job (mỗi hàng phim 1 job) CÙNG LÚC khi vào app / đổi nguồn. Trước đây
// chỉ có 2 luồng worker nên phải xếp hàng xử lý 2-một; nếu nguồn đang chậm/lỗi (vd HHTQ bị
// timeout 522 nhiều trang) thì tổng thời gian chờ có thể lên tới ~1 phút, cảm giác như app
// "treo"/quay mãi. Tăng lên 5 (bằng HOME_ROWS) để các hàng tải song song, lỗi 1 hàng không
// kéo dài thời gian chờ của hàng khác.
#define JOB_WORKERS 5

enum { J_FREE = 0, J_PENDING, J_RUNNING, J_DONE };

typedef struct {
    int state;
    unsigned seq;
    Job job;
} Slot;

static Slot   g_slots[JOB_SLOTS];
static Mutex  g_mtx;
static Thread g_thr[JOB_WORKERS];
static volatile int g_running;
static unsigned g_seq;

static void run(Job *j) {
    switch (j->type) {
    case JOB_LIST:
        j->list = calloc(1, sizeof(MovieListPage));
        j->rc = j->list ? api_get_list(j->base, j->arg, j->page, j->list) : -9;
        break;
    case JOB_SEARCH:
        j->list = calloc(1, sizeof(MovieListPage));
        j->rc = j->list ? api_search(j->base, j->arg, j->page, j->list) : -9;
        break;
    case JOB_DETAIL:
        j->detail = calloc(1, sizeof(MovieDetail));
        j->rc = j->detail ? api_get_detail(j->base, j->arg, j->detail) : -9;
        break;
    case JOB_UPDATE:
        j->rc = update_check(UPDATE_REPO, APP_VERSION, &j->update);
        break;
    }
}

static void worker(void *arg) {
    (void)arg;
    while (g_running) {
        int pick = -1;
        mutexLock(&g_mtx);
        for (int i = 0; i < JOB_SLOTS; i++)
            if (g_slots[i].state == J_PENDING && (pick < 0 || g_slots[i].seq < g_slots[pick].seq)) pick = i;
        if (pick >= 0) g_slots[pick].state = J_RUNNING;
        mutexUnlock(&g_mtx);

        if (pick < 0) { svcSleepThread(10000000ULL); continue; }

        run(&g_slots[pick].job);   // chỉ luồng này đụng vào slot khi J_RUNNING

        mutexLock(&g_mtx);
        g_slots[pick].state = J_DONE;
        mutexUnlock(&g_mtx);
    }
}

void jobs_init(void) {
    mutexInit(&g_mtx);
    memset(g_slots, 0, sizeof(g_slots));
    g_running = 1;
    for (int i = 0; i < JOB_WORKERS; i++)
        if (R_SUCCEEDED(threadCreate(&g_thr[i], worker, NULL, NULL, 0x40000, 0x2C, -2)))
            threadStart(&g_thr[i]);
}

void jobs_shutdown(void) {
    g_running = 0;
    for (int i = 0; i < JOB_WORKERS; i++) {
        threadWaitForExit(&g_thr[i]);
        threadClose(&g_thr[i]);
    }
    for (int i = 0; i < JOB_SLOTS; i++) {
        free(g_slots[i].job.list);
        free(g_slots[i].job.detail);
    }
}

int jobs_submit(JobType type, int tag, int gen, const char *base, const char *arg, int page) {
    int rc = -1;
    mutexLock(&g_mtx);
    for (int i = 0; i < JOB_SLOTS; i++) {
        if (g_slots[i].state != J_FREE) continue;
        Slot *s = &g_slots[i];
        memset(&s->job, 0, sizeof(s->job));
        s->job.type = type; s->job.tag = tag; s->job.gen = gen; s->job.page = page;
        snprintf(s->job.base, sizeof(s->job.base), "%s", base ? base : "");
        snprintf(s->job.arg, sizeof(s->job.arg), "%s", arg ? arg : "");
        s->seq = ++g_seq;
        s->state = J_PENDING;
        rc = 0;
        break;
    }
    mutexUnlock(&g_mtx);
    return rc;
}

Job *jobs_poll(void) {
    Job *ret = NULL;
    mutexLock(&g_mtx);
    for (int i = 0; i < JOB_SLOTS; i++)
        if (g_slots[i].state == J_DONE) { ret = &g_slots[i].job; break; }
    mutexUnlock(&g_mtx);
    return ret;
}

void jobs_free(Job *j) {
    mutexLock(&g_mtx);
    for (int i = 0; i < JOB_SLOTS; i++) {
        if (&g_slots[i].job == j) {
            free(j->list);   j->list = NULL;
            free(j->detail); j->detail = NULL;
            g_slots[i].state = J_FREE;
        }
    }
    mutexUnlock(&g_mtx);
}

int jobs_pending(int tag) {
    int n = 0;
    mutexLock(&g_mtx);
    for (int i = 0; i < JOB_SLOTS; i++)
        if ((g_slots[i].state == J_PENDING || g_slots[i].state == J_RUNNING) && g_slots[i].job.tag == tag) n++;
    mutexUnlock(&g_mtx);
    return n;
}

// Bỏ các việc CHƯA CHẠY (còn J_PENDING) khi đổi nguồn/vào màn khác, để việc của nguồn mới
// không phải xếp hàng sau việc của nguồn cũ. Việc đang J_RUNNING thì để nguyên (không thể huỷ
// giữa chừng một luồng worker đang chạy) - khi xong, nơi gọi tự bỏ qua vì tag/gen không khớp
// nữa (xem home_reload()/g_home_gen).
void jobs_drop_pending(void) {
    mutexLock(&g_mtx);
    for (int i = 0; i < JOB_SLOTS; i++) {
        if (g_slots[i].state == J_PENDING) {
            free(g_slots[i].job.list);   g_slots[i].job.list = NULL;
            free(g_slots[i].job.detail); g_slots[i].job.detail = NULL;
            g_slots[i].state = J_FREE;
        }
    }
    mutexUnlock(&g_mtx);
}
