#include "report.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *HEAVY = "════════════════════════════════════════════════════════";
#define TL_INDENT "                  "   /* 對齊日期欄（16 字元）之後的內容 */

/* ---------------- 字串緩衝區 ---------------- */

void sb_init(SBuf *b) { memset(b, 0, sizeof *b); }

void sb_free(SBuf *b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

static int sb_reserve(SBuf *b, size_t extra)
{
    if (b->oom) return 0;
    if (b->len + extra + 1 <= b->cap) return 1;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + extra + 1) cap *= 2;
    char *p = realloc(b->p, cap);
    if (!p) { b->oom = 1; return 0; }
    b->p = p;
    b->cap = cap;
    return 1;
}

void sb_putn(SBuf *b, const char *s, size_t n)
{
    if (!sb_reserve(b, n)) return;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

void sb_puts(SBuf *b, const char *s) { sb_putn(b, s, strlen(s)); }

void sb_printf(SBuf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0 || !sb_reserve(b, (size_t)n)) return;
    va_start(ap, fmt);
    vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

char *sb_strdup_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return NULL;
    char *s = malloc((size_t)n + 1);
    if (!s) return NULL;
    va_start(ap, fmt);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return s;
}

/* ---------------- 模型 ---------------- */

void report_init(Report *r) { memset(r, 0, sizeof *r); }

void rep_diagnosis_free(RepDiagnosis *d)
{
    for (int k = 0; k < d->ncause; k++) {
        for (int i = 0; i < d->cause[k].nev; i++) free(d->cause[k].ev[i].text);
        free(d->cause[k].ev);
    }
    free(d->hit);
    for (int i = 0; i < d->nunc; i++) { free(d->unc[i].text); free(d->unc[i].reason); }
    free(d->unc);
    memset(d, 0, sizeof *d);
}

void report_free(Report *r)
{
    rep_diagnosis_free(&r->diag);
    for (int i = 0; i < r->nnote; i++) free(r->notes[i].text);
    free(r->notes);
    for (int i = 0; i < r->ntl; i++) { free(r->tl[i].text); free(r->tl[i].label); free(r->tl[i].detail); }
    free(r->tl);
    free(r->crashes);
    for (int i = 0; i < r->nsnap; i++) {
        RepSnapshot *s = &r->snaps[i];
        free(s->values); free(s->values_anon); free(s->label); free(s->note); free(s->bios); free(s->extra);
    }
    free(r->snaps);
    free(r->users);
    memset(r, 0, sizeof *r);
}

void report_add_note(Report *r, NoteKind k, char *text)
{
    if (!text) return;
    RepNote *tmp = realloc(r->notes, (size_t)(r->nnote + 1) * sizeof *r->notes);
    if (!tmp) { free(text); return; }
    r->notes = tmp;
    r->notes[r->nnote].kind = k;
    r->notes[r->nnote].text = text;
    r->nnote++;
}

TlItem *report_add_tl(Report *r, TlKind k, const char *when, char *text)
{
    TlItem *tmp = realloc(r->tl, (size_t)(r->ntl + 1) * sizeof *r->tl);
    if (!tmp) { free(text); return NULL; }
    r->tl = tmp;
    TlItem *it = &r->tl[r->ntl++];
    memset(it, 0, sizeof *it);
    it->kind = k;
    snprintf(it->when, sizeof it->when, "%s", when ? when : "");
    it->text = text;
    return it;
}

void report_source_counts(const Report *r, char *out, size_t outsz)
{
    char ev[64] = "", rp[64] = "", us[64] = "";
    if (r->nevent_only) snprintf(ev, sizeof ev, "%d 次只有事件紀錄", r->nevent_only);
    if (r->nreport_only) snprintf(rp, sizeof rp, "%d 次僅錯誤報告", r->nreport_only);
    if (r->nuser) snprintf(us, sizeof us, "%d 次使用者補登", r->nuser);
    if (ev[0] || rp[0] || us[0])
        snprintf(out, outsz, "其中 %s%s%s%s%s", ev, ev[0] && rp[0] ? "、" : "", rp, (ev[0] || rp[0]) && us[0] ? "、" : "", us);
    else out[0] = '\0';
}

void report_ranks_text(const RepRanks *k, SBuf *b)
{
    if (!k->n) sb_puts(b, "無法判斷");
    for (int i = 0; i < k->n; i++) sb_printf(b, "%s%d. %s（%s）", i ? "；" : "", i + 1, k->name[i], k->level[i]);
}

/* ---------------- 終端機輸出 ---------------- */

/* 每行加上縮排（與原本的 print_indented 相同：結尾的換行不另外產生空行） */
static void sb_indented(SBuf *b, const char *text, const char *indent)
{
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        sb_puts(b, indent);
        sb_putn(b, p, len);
        sb_puts(b, "\n");
        if (!nl) break;
        p = nl + 1;
    }
}

void report_console_diagnosis(SBuf *b, const RepDiagnosis *d, int verbose)
{
    if (d->ncause == 0) return;
    sb_puts(b, "  可能原因：\n");
    for (int k = 0; k < d->ncause; k++) {
        const RepCause *c = &d->cause[k];
        sb_printf(b, "  %d. %s　信心：%s", k + 1, c->name, c->level);
        if (verbose) sb_printf(b, "（%d 分）", c->score);
        sb_puts(b, "\n");
        for (int i = 0; i < c->nev; i++) {
            const RepEvidence *e = &c->ev[i];
            sb_printf(b, "     %s %s", e->positive ? "✓" : "✗", e->text);
            if (verbose) sb_printf(b, "〔%s，%+d%s〕", e->rule_id, e->score, e->capped ? "（上限）" : "");
            sb_puts(b, "\n");
        }
    }
    for (int k = 0; k < d->nadvice; k++) {
        sb_printf(b, "\n  建議：針對「%s」\n", d->advice[k].cause_name);
        sb_indented(b, d->advice[k].text, "     ");
    }
    if (verbose && d->nunc) {
        sb_puts(b, "  未另加分：\n");
        for (int i = 0; i < d->nunc; i++)
            sb_printf(b, "     ○ %s〔%s，原始 %+d，%s〕\n", d->unc[i].text, d->unc[i].rule_id, d->unc[i].raw,
                      d->unc[i].reason);
    }
    if (verbose) {
        sb_puts(b, "  命中規則：");
        for (int i = 0; i < d->nhit; i++) sb_printf(b, "%s%s", i ? "、" : "", d->hit[i]);
        sb_puts(b, d->nhit ? "\n" : "（無）\n");
    }
}

static void notes_of(SBuf *b, const Report *r, NoteKind k, const char *indent)
{
    for (int i = 0; i < r->nnote; i++)
        if (r->notes[i].kind == k) sb_printf(b, "%s%s\n", indent, r->notes[i].text);
}

/* 觀察終點兩行要依原本的順序（終點、限制）交錯輸出 */
static void obs_notes(SBuf *b, const Report *r, const char *indent)
{
    for (int i = 0; i < r->nnote; i++)
        if (r->notes[i].kind == NOTE_OBS_END || r->notes[i].kind == NOTE_OBS_LIMIT)
            sb_printf(b, "%s%s\n", indent, r->notes[i].text);
}

static void console_compare(SBuf *b, const char *title, const RepRanks *with, const RepRanks *without)
{
    sb_printf(b, "\n  %s\n     含　：", title);
    report_ranks_text(with, b);
    sb_puts(b, "\n     不含：");
    report_ranks_text(without, b);
    sb_puts(b, "\n");
}

void report_console_overall(SBuf *b, const Report *r, int verbose)
{
    sb_printf(b, "\n%s\n", HEAVY);
    sb_printf(b, "整體診斷：%d 次當機（%s ～ %s）", r->ncrash, r->first, r->last);
    char cnt[160];
    report_source_counts(r, cnt, sizeof cnt);
    if (cnt[0]) sb_printf(b, "，%s", cnt);
    sb_printf(b, "\n%s\n", HEAVY);
    if (r->have_settings) {
        obs_notes(b, r, "  ");
        notes_of(b, r, NOTE_GROUP, "  ");
    }
    notes_of(b, r, NOTE_DATA, "  ");
    if (r->diag.ncause) report_console_diagnosis(b, &r->diag, verbose);
    else sb_puts(b, "  可能原因：無法判斷，請參考上面每次當機的原始資訊\n");
    if (r->compare == CMP_NONE_LEFT) sb_puts(b, "\n  " CMP_NONE_LEFT_TEXT "\n");
    if (r->compare == CMP_DIFFERENT) console_compare(b, CMP_TITLE "：" CMP_INTRO, &r->rank_with, &r->rank_without);
    if (r->user_compare == CMP_NONE_LEFT) sb_puts(b, "\n  " USER_CMP_NONE_LEFT_TEXT "\n");
    if (r->user_compare == CMP_DIFFERENT)
        console_compare(b, USER_CMP_TITLE "：" USER_CMP_INTRO, &r->rank_with, &r->rank_without_user);
}

static void tl_item_console(SBuf *b, const TlItem *it, int verbose)
{
    switch (it->kind) {
    case TI_UNMATCHED:
        sb_printf(b, "%s\n", it->text);
        break;
    case TI_SNAPSHOT:
        sb_printf(b, "%-16s  ● #%d %s%s\n", it->when, it->snap,
                  it->label && it->label[0] ? it->label : "（未命名）", it->date_only ? "（只記到日期）" : "");
        break;
    case TI_CHANGE:
        sb_printf(b, TL_INDENT "改動：%s\n", it->text);
        if (verbose && it->detail) sb_printf(b, TL_INDENT "  每核心 CO：%s\n", it->detail);
        break;
    case TI_CRASH:
        sb_printf(b, "%-16s  ✗ %s\n", it->when, it->text);
        break;
    case TI_SHUTDOWN:
        sb_printf(b, "%-16s  ⚠ %s\n", it->when, it->text);
        break;
    case TI_EVENT:
    case TI_PERIOD:
    case TI_GROUP:
        sb_printf(b, TL_INDENT "%s\n", it->text);
        break;
    }
}

void report_console_timeline(SBuf *b, const Report *r, int verbose)
{
    sb_printf(b, "%s\n時間軸：%d 次當機", HEAVY, r->ncrash);
    char cnt[160];
    report_source_counts(r, cnt, sizeof cnt);
    if (cnt[0]) sb_printf(b, "（%s）", cnt);
    sb_printf(b, "\n%s\n", HEAVY);
    for (int i = 0; i < r->ntl; i++) tl_item_console(b, &r->tl[i], verbose);
    if (!r->have_settings) {
        notes_of(b, r, NOTE_DATA, "");
        sb_puts(b, "\n※ 還沒有設定紀錄。改完 BIOS 設定後執行 diagnose.exe settings add 記一筆，時間軸就能看出是哪次改動後開始不穩\n");
        return;
    }
    obs_notes(b, r, "");
    notes_of(b, r, NOTE_DATA, "");
    sb_puts(b, "※ 天數是日曆天數，不是實際開機時數\n");
}

/* ---------------- 字寬與格式檢查 ---------------- */

/* 解碼一個 UTF-8 字元；不合法時傳回 0 */
static int utf8_next(const unsigned char *s, size_t n, unsigned *cp)
{
    if (n == 0) return 0;
    unsigned c = s[0];
    int len;
    if (c < 0x80) { *cp = c; return 1; }
    else if ((c & 0xE0) == 0xC0) { len = 2; c &= 0x1F; }
    else if ((c & 0xF0) == 0xE0) { len = 3; c &= 0x0F; }
    else if ((c & 0xF8) == 0xF0) { len = 4; c &= 0x07; }
    else return 0;
    if ((size_t)len > n) return 0;
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (s[i] & 0x3F);
    }
    static const unsigned minv[5] = { 0, 0, 0x80, 0x800, 0x10000 };
    if (c < minv[len] || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0;
    *cp = c;
    return len;
}

/* 保守估計：U+1100 以上（CJK、全形、各種符號）都算 2 格，寧可算寬不要超出 */
static int cp_width(unsigned cp) { return cp >= 0x1100 ? 2 : 1; }

int utf8_decode(const char *s, size_t n, unsigned *cp)
{
    return utf8_next((const unsigned char *)s, n, cp);
}

int utf8_width(const char *s, size_t n)
{
    int w = 0;
    size_t i = 0;
    while (i < n) {
        unsigned cp;
        int len = utf8_next((const unsigned char *)s + i, n - i, &cp);
        if (!len) { w++; i++; continue; }
        if (cp >= 0x20 || cp == 0) w += cp_width(cp);
        i += (size_t)len;
    }
    return w;
}

static int valid_utf8(const char *s, size_t n, size_t *bad_at)
{
    size_t i = 0;
    while (i < n) {
        unsigned cp;
        int len = utf8_next((const unsigned char *)s + i, n - i, &cp);
        if (!len) { *bad_at = i; return 0; }
        i += (size_t)len;
    }
    return 1;
}

static const char *find_ci(const char *s, size_t n, const char *needle)
{
    size_t m = strlen(needle);
    for (size_t i = 0; i + m <= n; i++) {
        size_t k = 0;
        while (k < m) {
            char a = s[i + k], c = needle[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (a != c) break;
            k++;
        }
        if (k == m) return s + i;
    }
    return NULL;
}

int report_check_html(const char *h, size_t n, char *err, size_t errsz)
{
    size_t bad;
    if (!valid_utf8(h, n, &bad)) { snprintf(err, errsz, "HTML 不是合法的 UTF-8（第 %zu 位元組）", bad); return 1; }
    if (n < 15 || strncmp(h, "<!DOCTYPE html>", 15) != 0) { snprintf(err, errsz, "HTML 沒有以 <!DOCTYPE html> 開頭"); return 1; }
    if (!find_ci(h, n, "<meta charset=\"utf-8\">")) { snprintf(err, errsz, "HTML 缺少 <meta charset=\"utf-8\">"); return 1; }
    static const char *const banned[] = { "<script", "src=", "href=\"http", "href='http", "url(", "@import" };
    for (size_t i = 0; i < sizeof banned / sizeof *banned; i++)
        if (find_ci(h, n, banned[i])) { snprintf(err, errsz, "HTML 含有不允許的內容：%s", banned[i]); return 1; }

    /* 標籤成對：只檢查有開有關的元素（void 元素略過） */
    static const char *const voids[] = { "meta", "br", "hr", "img", "link", "col", "wbr" };
    char stack[64][16];
    int depth = 0;
    for (size_t i = 0; i < n; i++) {
        if (h[i] != '<') continue;
        if (i + 1 < n && h[i + 1] == '!') continue;   /* DOCTYPE、註解 */
        int closing = i + 1 < n && h[i + 1] == '/';
        size_t j = i + 1 + (size_t)closing, k = 0;
        char name[16];
        while (j < n && k < sizeof name - 1 && ((h[j] >= 'a' && h[j] <= 'z') || (h[j] >= '0' && h[j] <= '9')))
            name[k++] = h[j++];
        name[k] = '\0';
        if (k == 0) { snprintf(err, errsz, "HTML 有未跳脫的 <（第 %zu 位元組）", i); return 1; }
        const char *gt = memchr(h + j, '>', n - j);
        if (!gt) { snprintf(err, errsz, "HTML 標籤沒有結束：%s", name); return 1; }
        int is_void = gt > h && gt[-1] == '/';
        for (size_t v = 0; v < sizeof voids / sizeof *voids; v++)
            if (strcmp(name, voids[v]) == 0) is_void = 1;
        if (closing) {
            if (depth == 0 || strcmp(stack[depth - 1], name) != 0) {
                snprintf(err, errsz, "HTML 標籤不成對：%s", depth ? stack[depth - 1] : name);
                return 1;
            }
            depth--;
        } else if (!is_void) {
            if (depth == 64) { snprintf(err, errsz, "HTML 巢狀太深"); return 1; }
            snprintf(stack[depth++], sizeof stack[0], "%s", name);
        }
        i = (size_t)(gt - h);
    }
    if (depth) { snprintf(err, errsz, "HTML 標籤不成對：%s", stack[depth - 1]); return 1; }
    return 0;
}

int report_check_text(const char *t, size_t n, char *err, size_t errsz)
{
    size_t bad;
    if (!valid_utf8(t, n, &bad)) { snprintf(err, errsz, "貼文版不是合法的 UTF-8（第 %zu 位元組）", bad); return 1; }
    if (n < 3 || memcmp(t, "\xEF\xBB\xBF", 3) != 0) { snprintf(err, errsz, "貼文版缺少 UTF-8 BOM"); return 1; }
    size_t start = 3;
    int line = 1;
    for (size_t i = 3; i <= n; i++) {
        if (i < n && t[i] == '\t') { snprintf(err, errsz, "貼文版第 %d 行含有 Tab", line); return 1; }
        if (i < n && t[i] == '\r' && (i + 1 >= n || t[i + 1] != '\n')) {
            snprintf(err, errsz, "貼文版第 %d 行有單獨的 CR", line);
            return 1;
        }
        if (i == n || t[i] == '\n') {
            if (i < n && (i == 0 || t[i - 1] != '\r')) { snprintf(err, errsz, "貼文版第 %d 行不是 CRLF 換行", line); return 1; }
            size_t end = i < n ? i - 1 : i;
            int w = utf8_width(t + start, end > start ? end - start : 0);
            if (w > TEXT_MAX_WIDTH) { snprintf(err, errsz, "貼文版第 %d 行寬度 %d，超過 %d", line, w, TEXT_MAX_WIDTH); return 1; }
            start = i + 1;
            line++;
        }
    }
    return 0;
}
