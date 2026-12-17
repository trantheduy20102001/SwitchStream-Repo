#include "store.h"
#include <jansson.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

static void path_of(const char *kind, char *out, size_t n) {
    snprintf(out, n, "sdmc:/switch/SwitchStream/%s.json", kind);
}

static void get_s(char *dst, size_t n, json_t *o, const char *k) {
    json_t *v = json_object_get(o, k);
    dst[0] = '\0';
    if (v && json_is_string(v)) snprintf(dst, n, "%s", json_string_value(v));
}

static long long get_i(json_t *o, const char *k) {
    json_t *v = json_object_get(o, k);
    return (v && json_is_integer(v)) ? (long long)json_integer_value(v) : 0;
}

void store_load(SavedList *list, const char *kind) {
    memset(list, 0, sizeof(*list));
    char path[128];
    path_of(kind, path, sizeof(path));
    json_error_t jerr;
    json_t *root = json_load_file(path, 0, &jerr);
    if (!root) return;
    if (json_is_array(root)) {
        for (size_t i = 0; i < json_array_size(root) && list->count < MAX_SAVED; i++) {
            json_t *o = json_array_get(root, i);
            SavedItem *s = &list->items[list->count];
            get_s(s->slug, sizeof(s->slug), o, "slug");
            get_s(s->name, sizeof(s->name), o, "name");
            get_s(s->thumb_url, sizeof(s->thumb_url), o, "thumb_url");
            get_s(s->base_url, sizeof(s->base_url), o, "base_url");
            get_s(s->ep_name, sizeof(s->ep_name), o, "ep_name");
            s->ep_server = (int)get_i(o, "ep_server");
            s->ep_index  = (int)get_i(o, "ep_index");
            s->updated   = get_i(o, "updated");
            json_t *jp = json_object_get(o, "pos"), *jd = json_object_get(o, "dur");
            s->pos = jp ? json_number_value(jp) : 0;
            s->dur = jd ? json_number_value(jd) : 0;
            if (s->slug[0]) list->count++;
        }
    }
    json_decref(root);
}

int store_save(const SavedList *list, const char *kind) {
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/SwitchStream", 0777);
    char path[128];
    path_of(kind, path, sizeof(path));
    json_t *root = json_array();
    for (int i = 0; i < list->count; i++) {
        const SavedItem *s = &list->items[i];
        json_t *o = json_object();
        json_object_set_new(o, "slug", json_string(s->slug));
        json_object_set_new(o, "name", json_string(s->name));
        json_object_set_new(o, "thumb_url", json_string(s->thumb_url));
        json_object_set_new(o, "base_url", json_string(s->base_url));
        json_object_set_new(o, "ep_name", json_string(s->ep_name));
        json_object_set_new(o, "ep_server", json_integer(s->ep_server));
        json_object_set_new(o, "ep_index", json_integer(s->ep_index));
        json_object_set_new(o, "updated", json_integer(s->updated));
        json_object_set_new(o, "pos", json_real(s->pos));
        json_object_set_new(o, "dur", json_real(s->dur));
        json_array_append_new(root, o);
    }
    int rc = json_dump_file(root, path, JSON_INDENT(1));
    json_decref(root);
    return rc;
}

int store_find(const SavedList *list, const char *slug) {
    for (int i = 0; i < list->count; i++)
        if (strcmp(list->items[i].slug, slug) == 0) return i;
    return -1;
}

void store_remove(SavedList *list, int index) {
    if (index < 0 || index >= list->count) return;
    memmove(&list->items[index], &list->items[index + 1],
            sizeof(SavedItem) * (list->count - index - 1));
    list->count--;
}

void store_put(SavedList *list, const SavedItem *item) {
    int idx = store_find(list, item->slug);
    if (idx >= 0) store_remove(list, idx);
    if (list->count >= MAX_SAVED) list->count = MAX_SAVED - 1; // bỏ mục cũ nhất
    memmove(&list->items[1], &list->items[0], sizeof(SavedItem) * list->count);
    list->items[0] = *item;
    list->items[0].updated = (long long)time(NULL);
    list->count++;
}

void store_clear(SavedList *list) {
    list->count = 0;
}
