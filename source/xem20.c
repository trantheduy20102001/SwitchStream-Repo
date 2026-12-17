// Xem20 (xem20.net): trang web kiểu Laravel, BẮT BUỘC đăng nhập tài khoản mới xem được
// phim (khác các nguồn khác trong app). Không phải Hydrax/Abyss -> sau khi đăng nhập,
// trang xem phim nhúng thẳng link mp4 qua Fshare dạng
//   <video ... src="https://dl*.downfshare.top/x/<token>/play">
// (link mở, libcurl/mpv phát bình thường, không mã hoá) nên đáng để làm đăng nhập trong app
// thay vì chỉ mở bằng trình duyệt hệ thống (trình duyệt Switch rất yếu, khó dùng trang này).
//
// Luồng:
//  1) GET /login lấy cookie phiên (CSRF) + token "_token" (input ẩn, Laravel chuẩn).
//  2) POST /login (login=..., password=..., _token=...), giữ cookie qua file trên thẻ nhớ.
//     Đăng nhập đúng -> chuyển hướng về trang chủ; sai -> quay lại /login (dò qua URL cuối
//     cùng sau khi theo redirect, vì mã HTTP trả về vẫn là 200 cho cả 2 trường hợp).
//  3) Mọi lần gọi list/detail/resolve sau đó đều gửi kèm cookie đã lưu.
#include "xem20.h"
#include "net.h"
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#define XEM20_COOKIE_FILE "sdmc:/switch/SwitchStream/xem20_cookie.txt"
#define XEM20_ACCT_FILE   "sdmc:/switch/SwitchStream/xem20_acct.txt"   // tai khoan da luu (dong 1 = user, dong 2 = mat khau)
#define XEM20_HOST "https://xem20.net"

int xem20_handles(const char *base) { return base && strstr(base, "xem20.net") != NULL; }

// ---------------------------------------------------------------- tiện ích HTML (tự có,
// không dùng chung với scrape.c vì các hàm đó là "static" riêng của file kia)
static void clean_text(const char *src, size_t len, char *out, size_t n) {
    size_t j = 0;
    int in_tag = 0, sp = 0;
    for (size_t i = 0; i < len && src[i] && j + 1 < n; i++) {
        char c = src[i];
        if (c == '<') { in_tag = 1; continue; }
        if (c == '>') { in_tag = 0; continue; }
        if (in_tag) continue;
        if (c == '&') {
            const char *e = src + i;
            const char *rep = NULL; size_t skip = 0;
            if (!strncmp(e, "&amp;", 5)) { rep = "&"; skip = 5; }
            else if (!strncmp(e, "&quot;", 6)) { rep = "\""; skip = 6; }
            else if (!strncmp(e, "&#039;", 6) || !strncmp(e, "&#39;", 5)) { rep = "'"; skip = e[3] == '0' ? 6 : 5; }
            else if (!strncmp(e, "&lt;", 4)) { rep = "<"; skip = 4; }
            else if (!strncmp(e, "&gt;", 4)) { rep = ">"; skip = 4; }
            else if (!strncmp(e, "&nbsp;", 6)) { rep = " "; skip = 6; }
            if (rep) { size_t rl = strlen(rep); if (j + rl < n) { memcpy(out + j, rep, rl); j += rl; } i += skip - 1; sp = 0; continue; }
        }
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (c == ' ') { if (sp || j == 0) continue; sp = 1; } else sp = 0;
        out[j++] = c;
    }
    while (j && out[j - 1] == ' ') j--;
    out[j] = '\0';
}

static int attr_in(const char *s, const char *e, const char *attr, char *out, size_t n) {
    out[0] = '\0';
    size_t al = strlen(attr);
    for (const char *p = s; p < e; p++) {
        if (strncasecmp(p, attr, al) == 0) {
            const char *q = p + al;
            while (q < e && (*q == ' ' || *q == '\t')) q++;
            if (q < e && *q == '=') {
                q++;
                while (q < e && (*q == ' ' || *q == '\t')) q++;
                if (q < e && (*q == '"' || *q == '\'')) {
                    char quote = *q++;
                    const char *vs = q;
                    while (q < e && *q != quote) q++;
                    size_t l = (size_t)(q - vs);
                    if (l >= n) l = n - 1;
                    memcpy(out, vs, l); out[l] = '\0';
                    return 1;
                }
            }
        }
    }
    return 0;
}

static void url_enc(const char *s, char *out, size_t n) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (; *s && j + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[j++] = (char)c;
        else { out[j++] = '%'; out[j++] = hex[(c >> 4) & 0xF]; out[j++] = hex[c & 0xF]; }
    }
    out[j] = '\0';
}

static int find_token(const char *html, char *out, size_t n) {
    const char *p = strstr(html, "name=\"_token\"");
    if (!p) p = strstr(html, "name='_token'");
    if (!p) return 0;
    const char *v = strstr(p, "value=\"");
    char quote = '"';
    if (!v) { v = strstr(p, "value='"); quote = '\''; }
    if (!v) return 0;
    v += 7;
    const char *e = strchr(v, quote);
    if (!e) return 0;
    size_t l = (size_t)(e - v);
    if (l >= n) l = n - 1;
    memcpy(out, v, l); out[l] = '\0';
    return 1;
}

// Ghi vao net.log ten/loai cac <input> cua trang dang nhap (de biet co truong an thieu khong)
static void log_form_inputs(const char *html) {
    char line[400]; size_t ln = 0; line[0] = '\0';
    const char *p = html;
    int cnt = 0;
    while (cnt < 12 && (p = strstr(p, "<input")) != NULL) {
        const char *e = strchr(p, '>');
        if (!e) break;
        char nm[64] = "", ty[24] = "";
        size_t l = (size_t)(e - p);
        char tmp[400]; if (l >= sizeof(tmp)) l = sizeof(tmp) - 1;
        memcpy(tmp, p, l); tmp[l] = '\0';
        const char *a = strstr(tmp, "name=\"");
        if (a) { a += 6; const char *q = strchr(a, '"'); if (q) { size_t k = (size_t)(q - a); if (k >= sizeof(nm)) k = sizeof(nm) - 1; memcpy(nm, a, k); nm[k] = '\0'; } }
        a = strstr(tmp, "type=\"");
        if (a) { a += 6; const char *q = strchr(a, '"'); if (q) { size_t k = (size_t)(q - a); if (k >= sizeof(ty)) k = sizeof(ty) - 1; memcpy(ty, a, k); ty[k] = '\0'; } }
        ln += (size_t)snprintf(line + ln, sizeof(line) - ln, "%s:%s ", nm, ty);
        if (ln >= sizeof(line) - 40) break;
        cnt++; p = e;
    }
    net_log("[xem20] form dang nhap co %d input: %s", cnt, line);
}

// ---------------------------------------------------------------- đăng nhập / phiên
int xem20_logged_in(void) {
    FILE *f = fopen(XEM20_COOKIE_FILE, "r");
    if (!f) return 0;
    char line[512]; int ok = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "xem20.net") && (strstr(line, "session") || strstr(line, "remember_"))) { ok = 1; break; }
    }
    fclose(f);
    return ok;
}

static void acct_save(const char *u, const char *p) {
    FILE *f = fopen(XEM20_ACCT_FILE, "w");
    if (!f) return;
    fprintf(f, "%s\n%s\n", u, p);
    fclose(f);
}

static int acct_load(char *u, size_t un, char *p, size_t pn) {
    FILE *f = fopen(XEM20_ACCT_FILE, "r");
    if (!f) return 0;
    u[0] = p[0] = '\0';
    int ok = fgets(u, (int)un, f) != NULL && fgets(p, (int)pn, f) != NULL;
    fclose(f);
    u[strcspn(u, "\r\n")] = '\0';
    p[strcspn(p, "\r\n")] = '\0';
    return ok && u[0] && p[0];
}

int xem20_has_account(void) {
    char u[128], p[128];
    return acct_load(u, sizeof(u), p, sizeof(p));
}

// Dang xuat: xoa phien dang nhap va tai khoan da luu.
void xem20_logout(void) {
    remove(XEM20_COOKIE_FILE);
    remove(XEM20_ACCT_FILE);
    net_log("[xem20] da dang xuat (xoa cookie + tai khoan da luu)");
}

int xem20_login(const char *username, const char *password, char *out_err, size_t out_err_n) {
    if (out_err && out_err_n) out_err[0] = '\0';
    remove(XEM20_COOKIE_FILE);   // đăng nhập lại từ đầu, bỏ phiên cũ (nếu có)

    NetBuffer b; char err[96] = "";
    if (net_request_cookie(XEM20_HOST "/login", NULL, &b, NULL, XEM20_COOKIE_FILE, 20L, err, sizeof(err), NULL, 0) != 0) {
        net_buffer_free(&b);
        if (out_err) snprintf(out_err, out_err_n, "Không mở được trang đăng nhập (%s)", err);
        return -1;
    }
    char token[160] = "";
    find_token(b.data, token, sizeof(token));
    log_form_inputs(b.data);
    net_buffer_free(&b);
    if (!token[0]) {
        net_log("[xem20] dang nhap: khong thay _token");
        if (out_err) snprintf(out_err, out_err_n, "Không đọc được mã bảo mật trang đăng nhập");
        return -1;
    }

    char u_enc[256], p_enc[256], t_enc[256], body[900];
    url_enc(username, u_enc, sizeof(u_enc));
    url_enc(password, p_enc, sizeof(p_enc));
    url_enc(token, t_enc, sizeof(t_enc));
    snprintf(body, sizeof(body), "_token=%s&login=%s&password=%s", t_enc, u_enc, p_enc);

    NetBuffer r; char eff[512] = "";
    int rc = net_request_cookie(XEM20_HOST "/login", body, &r, XEM20_HOST "/login",
                                 XEM20_COOKIE_FILE, 20L, err, sizeof(err), eff, sizeof(eff));
    if (rc != 0) {
        net_buffer_free(&r);
        if (out_err) snprintf(out_err, out_err_n, "Lỗi mạng khi đăng nhập (%s)", err);
        return -1;
    }
    net_log("[xem20] POST dang nhap: %d byte | con_form=%d | co_the_phim=%d | token_len=%d | user_len=%d", (int)r.size,
            strstr(r.data, "name=\"password\"") != NULL, strstr(r.data, "cd-card") != NULL, (int)strlen(token), (int)strlen(username));
    net_buffer_free(&r);
    // Mã HTTP cuối cùng vẫn là 200 dù đăng nhập đúng hay sai (Laravel chuyển hướng rồi theo
    // redirect luôn) -> phân biệt bằng việc có bị bật ngược lại /login hay không.
    int ok = eff[0] && !strstr(eff, "/login");
    net_log("[xem20] dang nhap: url_cuoi=%s ok=%d cookie_file=%d", eff, ok, xem20_logged_in());
    if (!ok) {
        remove(XEM20_COOKIE_FILE);
        if (out_err) snprintf(out_err, out_err_n, "Sai tài khoản hoặc mật khẩu");
        return -1;
    }
    // Xac minh that: tai 1 trang danh sach bang cookie vua luu. Neu van bi day ve /login thi
    // phien chua duoc cong nhan (khong phai cookie hong) -> bao loi ro thay vi "dang nhap OK" gia.
    {
        NetBuffer v; char verr[96] = "", veff[512] = "";
        int vr = net_request_cookie(XEM20_HOST "/danh-sach/phim-le?page=1", NULL, &v, NULL, XEM20_COOKIE_FILE, 20L,
                                    verr, sizeof(verr), veff, sizeof(veff));
        int cards = (vr == 0 && v.data) ? (strstr(v.data, "cd-card") != NULL) : 0;
        net_log("[xem20] xac minh sau dang nhap: rc=%d url=%s co_the_phim=%d", vr, veff, cards);
        net_buffer_free(&v);
        if (vr == 0 && !cards && strstr(veff, "/login")) {
            if (out_err) snprintf(out_err, out_err_n, "Site không công nhận phiên đăng nhập (xem net.log)");
            return -1;
        }
    }
    acct_save(username, password);
    net_log("[xem20] da luu tai khoan de tu dang nhap lai");
    return 0;
}

// Dang nhap lai bang tai khoan da luu (khi chua co phien hoac phien het han).
int xem20_auto_login(void) {
    char u[128], p[128], err[160] = "";
    if (!acct_load(u, sizeof(u), p, sizeof(p))) return 0;
    int rc = xem20_login(u, p, err, sizeof(err));
    net_log("[xem20] tu dang nhap lai: %s %s", rc == 0 ? "OK" : "THAT BAI", rc == 0 ? "" : err);
    return rc == 0;
}

// Yeu cau co cookie; neu bi day ve /login (phien het han) thi tu dang nhap lai bang tai khoan
// da luu roi thu lai 1 lan. Nhieu luong tai trang song song -> chi 1 luong dang nhap lai.
static Mutex g_relogin_mtx;
static volatile unsigned g_login_gen;

static int req_authed(const char *url, NetBuffer *b, char *err, size_t errn, char *eff, size_t effn) {
    unsigned gen = g_login_gen;
    int rc = net_request_cookie(url, NULL, b, NULL, XEM20_COOKIE_FILE, 20L, err, errn, eff, effn);
    if (rc == 0 && eff && strstr(eff, "/login") && xem20_has_account()) {
        net_buffer_free(b);
        mutexLock(&g_relogin_mtx);
        if (gen == g_login_gen) {            // chua ai dang nhap lai tu luc minh bat dau
            if (xem20_auto_login()) g_login_gen++;
        }
        mutexUnlock(&g_relogin_mtx);
        rc = net_request_cookie(url, NULL, b, NULL, XEM20_COOKIE_FILE, 20L, err, errn, eff, effn);
    }
    return rc;
}

// ---------------------------------------------------------------- danh sách / tìm kiếm
// Mỗi phim trong lưới là 1 thẻ <a class="cd-card ..." href="...">, bên trong có <img>
// (poster), <h3 class="cd-card__title">tên</h3>, <div class="cd-card__meta">tên gốc · năm</div>.
// Ghi nguyen trang HTML ra the SD de doi chieu khi parser khong doc duoc (xem xem20_debug_*.html)
static void dump_html(const char *name, const char *html) {
    char path[160];
    snprintf(path, sizeof(path), "sdmc:/switch/SwitchStream/%s", name);
    FILE *f = fopen(path, "w");
    if (f) { fwrite(html, 1, strlen(html), f); fclose(f); }
}

// class="a b cd-card c" co chua dung token tok khong (khong tinh cd-card__title...)
static int has_class_token(const char *cls, const char *tok) {
    size_t tl = strlen(tok);
    for (const char *p = cls; (p = strstr(p, tok)) != NULL; p += tl) {
        int l_ok = (p == cls) || p[-1] == ' ';
        int r_ok = p[tl] == '\0' || p[tl] == ' ';
        if (l_ok && r_ok) return 1;
    }
    return 0;
}

static void collect_cards(const char *html, MovieListPage *out) {
    const char *end_all = html + strlen(html);
    // 1) gom vi tri cac the <a ... class="... cd-card ..."> (khong phu thuoc thu tu class)
    enum { MAXA = MAX_ITEMS_PER_PAGE + 2 };
    const char *starts[MAXA]; int na = 0;
    const char *p = html;
    while (na < MAXA && (p = strstr(p, "<a")) != NULL) {
        if (p[2] != ' ' && p[2] != '\n' && p[2] != '\t') { p += 2; continue; }
        const char *gt = strchr(p, '>');
        if (!gt) break;
        char cls[200] = "";
        attr_in(p, gt, "class", cls, sizeof(cls));
        if (has_class_token(cls, "cd-card")) starts[na++] = p;
        p = gt + 1;
    }
    for (int k = 0; k < na && out->item_count < MAX_ITEMS_PER_PAGE; k++) {
        const char *astart = starts[k];
        const char *gt = strchr(astart, '>');
        if (!gt) break;
        char href[512] = "";
        attr_in(astart, gt, "href", href, sizeof(href));
        const char *bound = (k + 1 < na) ? starts[k + 1] : (gt + 4000 < end_all ? gt + 4000 : end_all);
        if (!href[0]) continue;

        char poster[512] = "";
        const char *imgp = strstr(gt, "<img");
        const char *ie = NULL;
        if (imgp && imgp < bound) {
            ie = strchr(imgp, '>');
            if (ie) {
                attr_in(imgp, ie, "src", poster, sizeof(poster));
                if (!poster[0] || strncmp(poster, "data:", 5) == 0) attr_in(imgp, ie, "data-src", poster, sizeof(poster));
            }
        }
        char title[256] = "";
        const char *h3 = strstr(gt, "cd-card__title");
        if (h3 && h3 < bound) {
            const char *ts = strchr(h3, '>');
            const char *te = ts ? strstr(ts, "</") : NULL;
            if (ts && te) clean_text(ts + 1, (size_t)(te - ts - 1), title, sizeof(title));
        }
        if (!title[0] && imgp && ie && imgp < bound) attr_in(imgp, ie, "alt", title, sizeof(title));
        if (!title[0]) attr_in(astart, gt, "title", title, sizeof(title));
        char meta[160] = "";
        const char *mt = strstr(gt, "cd-card__meta");
        if (mt && mt < bound) {
            const char *ts = strchr(mt, '>');
            const char *te = ts ? strstr(ts, "</") : NULL;
            if (ts && te) clean_text(ts + 1, (size_t)(te - ts - 1), meta, sizeof(meta));
        }
        if (!title[0]) continue;

        MovieSummary *m = &out->items[out->item_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->name, sizeof(m->name), "%s", title);
        snprintf(m->original_name, sizeof(m->original_name), "%s", meta);
        snprintf(m->slug, sizeof(m->slug), "%s", href);   // dùng cả URL làm "slug" (gửi lại y nguyên ở detail)
        snprintf(m->thumb_url, sizeof(m->thumb_url), "%s", poster);
        snprintf(m->poster_url, sizeof(m->poster_url), "%s", poster);
    }
}

int xem20_list(const char *base, const char *path, int page, MovieListPage *out) {
    memset(out, 0, sizeof(*out));
    int pg = page > 0 ? page : 1;
    // Xem20 khong co muc "tv-shows" (404) -> bo qua, khong goi mang
    if (path && strcmp(path, "tv-shows") == 0) return -1;
    char url[512];
    // "phim-moi-cap-nhat" là tên đường dẫn chung cho hàng "Phim hot hôm nay" ở Trang chủ
    // (dùng cho mọi nguồn) nhưng Xem20 không có trang này riêng -> dùng trang chủ thay thế.
    if (!path || !path[0] || strcmp(path, "phim-moi-cap-nhat") == 0)
        snprintf(url, sizeof(url), "%s/?page=%d", base, pg);
    else
        snprintf(url, sizeof(url), "%s/%s?page=%d", base, path, pg);

    NetBuffer b; char err[96] = ""; char eff[512] = "";
    if (req_authed(url, &b, err, sizeof(err), eff, sizeof(eff)) != 0) {
        net_buffer_free(&b);
        return -1;
    }
    collect_cards(b.data, out);
    if (out->item_count == 0) {
        net_log("[xem20] danh sach rong: %s -> %s | %d byte | form_dang_nhap=%d | co_the_phim=%d", url, eff, (int)b.size,
                strstr(b.data, "name=\"password\"") != NULL, strstr(b.data, "cd-card") != NULL);
        if (strstr(b.data, "cd-card")) dump_html("xem20_debug_list.html", b.data);
    }
    net_buffer_free(&b);
    out->current_page = pg;
    out->total_page = out->item_count > 0 ? pg + 1 : (pg > 1 ? pg - 1 : pg);
    out->total_items = out->item_count;
    return out->item_count > 0 ? 0 : -1;
}

int xem20_search(const char *base, const char *keyword, int page, MovieListPage *out) {
    memset(out, 0, sizeof(*out));
    int pg = page > 0 ? page : 1;
    char enc[300]; url_enc(keyword, enc, sizeof(enc));
    char url[600];
    snprintf(url, sizeof(url), "%s/tim-kiem?keyword=%s&page=%d", base, enc, pg);

    NetBuffer b; char err[96] = ""; char eff[512] = "";
    if (req_authed(url, &b, err, sizeof(err), eff, sizeof(eff)) != 0) {
        net_buffer_free(&b);
        return -1;
    }
    collect_cards(b.data, out);
    if (out->item_count == 0)
        net_log("[xem20] danh sach rong: %s -> %s | %d byte | form_dang_nhap=%d | co_the_phim=%d", url, eff, (int)b.size,
                strstr(b.data, "name=\"password\"") != NULL, strstr(b.data, "cd-card") != NULL);
    net_buffer_free(&b);
    out->current_page = pg;
    out->total_page = pg;
    out->total_items = out->item_count;
    return out->item_count > 0 ? 0 : -1;
}

// ---------------------------------------------------------------- chi tiết phim
// Khu vực "Chọn file phù hợp": mỗi bản là 1 <article class="cd-release"> gồm
//   <p class="cd-release__name">tên file</p>
//   <div class="cd-release__meta">chất lượng · ngôn ngữ · codec · dung lượng</div>
//   <a class="... watch-row ..." href="xem-phim/{slug}?file={id}">Xem ngay</a>
// Mỗi bản ở đây được coi là 1 "server" riêng (app chọn bằng nút Y - Đổi server), vì
// Xem20 chủ yếu là phim lẻ (1 bản = 1 "tập" duy nhất bên trong).
int xem20_detail(const char *base, const char *slug, MovieDetail *out) {
    memset(out, 0, sizeof(*out));
    char url[512];
    if (strncmp(slug, "http", 4) == 0) snprintf(url, sizeof(url), "%s", slug);
    else snprintf(url, sizeof(url), "%s/%s", base, slug);

    NetBuffer b; char err[96] = ""; char eff[512] = "";
    if (req_authed(url, &b, err, sizeof(err), eff, sizeof(eff)) != 0) {
        net_buffer_free(&b);
        return -1;
    }
    if (strstr(eff, "/login")) { net_buffer_free(&b); net_log("[xem20] phien dang nhap het han (detail)"); return -1; }

    const char *h1 = strstr(b.data, "cd-detail-hero__title-text");
    if (h1) {
        const char *s = strchr(h1, '>'); const char *e = s ? strstr(s, "</span>") : NULL;
        if (s && e) clean_text(s + 1, (size_t)(e - s - 1), out->name, sizeof(out->name));
    }
    const char *org = strstr(b.data, "data-detail-origin");
    if (org) {
        const char *s = strchr(org, '>'); const char *e = s ? strstr(s, "</p>") : NULL;
        if (s && e) clean_text(s + 1, (size_t)(e - s - 1), out->original_name, sizeof(out->original_name));
    }
    const char *og = strstr(b.data, "property=\"og:image\"");
    if (og) {
        const char *ts = og; while (ts > b.data && *ts != '<') ts--;
        const char *te = strchr(og, '>');
        if (te) attr_in(ts, te, "content", out->poster_url, sizeof(out->poster_url));
    }
    snprintf(out->thumb_url, sizeof(out->thumb_url), "%s", out->poster_url);
    snprintf(out->slug, sizeof(out->slug), "%s", url);
    snprintf(out->language, sizeof(out->language), "Vietsub / Thuyết minh");

    const char *p = b.data;
    int idx = 0;
    while ((p = strstr(p, "cd-release\"")) != NULL && out->server_count < MAX_EPISODE_SERVERS) {
        const char *next = strstr(p + 11, "cd-release\"");
        const char *bound = next ? next : p + 3000;

        char name[256] = "";
        const char *np = strstr(p, "cd-release__name");
        if (np && np < bound) {
            const char *s = strchr(np, '>'); const char *e = s ? strstr(s, "</p>") : NULL;
            if (s && e && e < bound) clean_text(s + 1, (size_t)(e - s - 1), name, sizeof(name));
        }
        char meta[160] = "";
        const char *mp = strstr(p, "cd-release__meta");
        if (mp && mp < bound) {
            const char *s = strchr(mp, '>'); const char *e = s ? strstr(s, "</div>") : NULL;
            if (s && e && e < bound) clean_text(s + 1, (size_t)(e - s - 1), meta, sizeof(meta));
        }
        char href[512] = "";
        const char *wr = strstr(p, "watch-row");
        if (wr && wr < bound) {
            const char *ts = wr; while (ts > p && *ts != '<') ts--;
            const char *te = strchr(wr, '>');
            if (te) attr_in(ts, te, "href", href, sizeof(href));
        }
        p = next ? next : p + 11;
        if (!href[0]) continue;

        // pv_resolve_embed() chỉ nhận embed là URL TUYỆT ĐỐI (bắt đầu "http"); href lấy từ
        // trang có thể là đường dẫn tương đối (vd "/xem-phim/...") -> ghép thêm host nếu cần.
        char abs_href[512];
        if (strncmp(href, "http", 4) == 0) snprintf(abs_href, sizeof(abs_href), "%s", href);
        else if (href[0] == '/') snprintf(abs_href, sizeof(abs_href), "%s%s", XEM20_HOST, href);
        else snprintf(abs_href, sizeof(abs_href), "%s/%s", XEM20_HOST, href);

        EpisodeServer *sv = &out->servers[out->server_count++];
        memset(sv, 0, sizeof(*sv));
        snprintf(sv->server_name, sizeof(sv->server_name), "%s", meta[0] ? meta : (name[0] ? name : "Bản"));
        EpisodeItem *it = &sv->items[0];
        memset(it, 0, sizeof(*it));
        snprintf(it->name, sizeof(it->name), "Xem phim");
        snprintf(it->slug, sizeof(it->slug), "file-%d", idx++);
        snprintf(it->embed, sizeof(it->embed), "%s", abs_href);
        sv->item_count = 1;
    }
    net_buffer_free(&b);
    if (out->server_count == 0) { net_log("[xem20] khong thay ban nao de xem trong %s", url); return -1; }
    snprintf(out->current_episode, sizeof(out->current_episode), "%d bản", out->server_count);
    return 0;
}

// ---------------------------------------------------------------- lấy link phát
int xem20_resolve(const char *page, char *out, size_t n, char *ref, size_t rn) {
    NetBuffer b; char err[96] = ""; char eff[512] = "";
    if (req_authed(page, &b, err, sizeof(err), eff, sizeof(eff)) != 0) {
        net_buffer_free(&b);
        net_log("[xem20] khong mo duoc trang xem %s (%s)", page, err);
        return 0;
    }
    if (strstr(eff, "/login")) {
        net_buffer_free(&b);
        net_log("[xem20] phien dang nhap het han khi mo trang xem %s", page);
        return 0;
    }
    char src[800] = "";
    // Trang xem nhung link phat trong JSON <script id="cd-watch-payload">: "initial_ticket":{"play_url":"https://dl.../play"...}
    // (the <video id="cinemaVideo"> khong co src, JS moi gan vao) -> uu tien lay play_url, link ticket co han ~15 phut.
    {
        const char *pu = strstr(b.data, "\"play_url\"");
        if (pu) {
            pu = strchr(pu + 10, '"');
            if (pu) {
                pu++;
                size_t o = 0;
                for (; *pu && *pu != '"' && o + 1 < sizeof(src); pu++) {
                    if (*pu == '\\' && pu[1] == '/') continue;   // bo escape \/
                    src[o++] = *pu;
                }
                src[o] = '\0';
                if (strncmp(src, "http", 4) != 0) src[0] = '\0';
                else net_log("[xem20] tim thay play_url: %.120s", src);
            }
        }
    }
    const char *v = src[0] ? NULL : strstr(b.data, "<video");
    if (v) {
        const char *e = strchr(v, '>');
        if (e) attr_in(v, e, "src", src, sizeof(src));
    }
    if (!src[0]) {   // <source src="..."> trong <video>
        const char *so = strstr(b.data, "<source");
        if (so) { const char *e = strchr(so, '>'); if (e) attr_in(so, e, "src", src, sizeof(src)); }
    }
    if (!src[0]) {   // tim URL .m3u8 / .mp4 bat ky (co the nam trong JSON da escape \/)
        static const char *exts[] = { ".m3u8", ".mp4" };
        for (int xi = 0; xi < 2 && !src[0]; xi++) {
            const char *q = strstr(b.data, exts[xi]);
            while (q && !src[0]) {
                const char *st = q;
                while (st > b.data && st[-1] != '"' && st[-1] != '\'' && st[-1] != ' ' && st[-1] != '>' && q - st < 700) st--;
                size_t l = (size_t)(q - st) + strlen(exts[xi]);
                // lay them phan query (?...) neu co
                const char *en = st + l;
                while (*en && *en != '"' && *en != '\'' && *en != ' ' && *en != '<' && *en != '\\' && (size_t)(en - st) < sizeof(src) - 2) en++;
                char tmp[800]; size_t tl = (size_t)(en - st); if (tl >= sizeof(tmp)) tl = sizeof(tmp) - 1;
                memcpy(tmp, st, tl); tmp[tl] = '\0';
                // bo escape \/ -> /
                size_t o = 0;
                for (size_t i2 = 0; tmp[i2] && o + 1 < sizeof(src); i2++) {
                    if (tmp[i2] == '\\' && tmp[i2 + 1] == '/') continue;
                    src[o++] = tmp[i2];
                }
                src[o] = '\0';
                if (strncmp(src, "http", 4) != 0) { src[0] = '\0'; q = strstr(q + 1, exts[xi]); }
            }
        }
        if (src[0]) net_log("[xem20] tim thay link phat (khong co the video): %.120s", src);
    }
    if (!src[0]) {
        const char *ifr = strstr(b.data, "<iframe");
        if (ifr) { char isrc[300] = ""; const char *e = strchr(ifr, '>'); if (e) attr_in(ifr, e, "src", isrc, sizeof(isrc)); net_log("[xem20] trang xem co iframe: %.200s", isrc); }
        dump_html("xem20_debug_watch.html", b.data);
    }
    net_buffer_free(&b);
    if (!src[0]) { net_log("[xem20] khong thay the <video> trong %s", page); return 0; }
    snprintf(out, n, "%s", src);
    if (ref) snprintf(ref, rn, "%s", XEM20_HOST "/");
    return 1;
}
