/*
 * report_text.c — 論壇貼文版：純文字、一律去識別化
 *
 * UTF-8（含 BOM，讓記事本正確辨識）、CRLF 換行、不使用 Tab，每行不超過 TEXT_MAX_WIDTH 個半形字寬，
 * 貼到 PTT 也不會被自動斷行。
 */
#include "report.h"

#include <stdio.h>
#include <string.h>

#define MAX_RECENT_CRASHES 10

/* 中日韓文字與全形標點：可在其前後換行 */
static int is_cjk(unsigned cp)
{
    return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7AF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

/* 不能出現在行首的標點（，。）等）與不能出現在行尾的標點（（「等） */
static int no_line_start(unsigned cp)
{
    static const unsigned set[] = { 0xFF0C, 0x3002, 0x3001, 0xFF1B, 0xFF1A, 0xFF09, 0x300D, 0x300F, 0xFF01,
                                    0xFF1F, 0x3011, 0xFF5E, 0x2026, 0x2014 };
    for (size_t k = 0; k < sizeof set / sizeof set[0]; k++) if (cp == set[k]) return 1;
    return cp == ',' || cp == '.' || cp == ')' || cp == ';' || cp == ':';
}
static int no_line_end(unsigned cp)
{
    return cp == 0xFF08 || cp == 0x300C || cp == 0x300E || cp == 0x3010 || cp == '(';
}

/* 換行時優先在空白、或在中日韓字元旁斷開（不拆開英數字與符號，並避開行首／行尾禁則標點）；
 * 找不到合適的位置就在字元邊界斷開 */
static void emit_para(SBuf *b, const char *ind1, const char *ind2, const char *p, size_t n)
{
    const char *ind = ind1;
    size_t i = 0;
    do {
        int budget = TEXT_MAX_WIDTH - utf8_width(ind, strlen(ind));
        if (budget < 10) budget = 10;
        size_t j = i, last_break = 0;
        int w = 0;
        unsigned prev = 0;
        while (j < n) {
            unsigned cp;
            int len = utf8_decode(p + j, n - j, &cp);
            if (!len) { len = 1; cp = '?'; }
            int cw = cp >= 0x1100 ? 2 : 1;
            /* j 是 prev 與 cp 之間的位置 */
            if (j > i && (prev == ' ' || ((is_cjk(prev) || is_cjk(cp)) && !no_line_start(cp) && !no_line_end(prev))))
                last_break = j;
            if (w + cw > budget) break;
            w += cw;
            j += (size_t)len;
            prev = cp;
        }
        if (j >= n) last_break = 0;
        size_t end = j;
        if (j < n && last_break > i && j - last_break < 24) end = last_break;
        size_t e = end;
        while (e > i && p[e - 1] == ' ') e--;     /* 行尾不留空白 */
        if (e > i) { sb_puts(b, ind); sb_putn(b, p + i, e - i); }
        sb_puts(b, "\r\n");
        i = end;
        while (i < n && p[i] == ' ') i++;
        ind = ind2;
    } while (i < n);
}

/* 輸出一段文字（可含 \n）；每一行各自換行，續行用 ind2 縮排 */
static void put_wrapped(SBuf *b, const char *ind1, const char *ind2, const char *s)
{
    const char *p = s ? s : "";
    for (;;) {
        const char *nl = strchr(p, '\n');
        emit_para(b, ind1, ind2, p, nl ? (size_t)(nl - p) : strlen(p));
        if (!nl || !nl[1]) break;
        p = nl + 1;
    }
}

static void line(SBuf *b, const char *s) { put_wrapped(b, "", "", s); }

static void heading(SBuf *b, const char *title)
{
    sb_puts(b, "\r\n");
    sb_puts(b, title);
    sb_puts(b, "\r\n");
}

static const char *skip_spaces(const char *s)
{
    while (*s == ' ') s++;
    return s;
}

static void compare_text(SBuf *b, const char *title, const char *intro, const RepRanks *with, const RepRanks *without)
{
    heading(b, title);
    line(b, intro);
    for (int k = 0; k < 2; k++) {
        SBuf t;
        sb_init(&t);
        report_ranks_text(k ? without : with, &t);
        put_wrapped(b, k ? "不含：" : "含　：", "      ", t.p);
        sb_free(&t);
    }
}

void report_write_text(SBuf *b, const Report *r)
{
    char buf[512];
    sb_puts(b, "\xEF\xBB\xBF");   /* UTF-8 BOM */
    sb_printf(b, "藍屏診斷報告（%s 產生）\r\n", r->generated);
    snprintf(buf, sizeof buf, "%d 次當機%s%s%s%s", r->ncrash, r->ncrash ? "（" : "", r->ncrash ? r->first : "",
             r->ncrash ? " ～ " : "", r->ncrash ? r->last : "");
    if (r->ncrash) strncat(buf, "）", sizeof buf - strlen(buf) - 1);
    char cnt[160];
    report_source_counts(r, cnt, sizeof cnt);
    if (cnt[0]) {
        strncat(buf, "，", sizeof buf - strlen(buf) - 1);
        strncat(buf, cnt, sizeof buf - strlen(buf) - 1);
    }
    line(b, buf);
    line(b, "已去識別化：已移除標籤、備註、附加欄位與 BIOS 版本。");

    heading(b, "【結論】");
    if (r->diag.ncause) {
        snprintf(buf, sizeof buf, "最可能的原因：%s（信心：%s）", r->diag.cause[0].name, r->diag.cause[0].level);
        line(b, buf);
    } else {
        line(b, "目前的規則無法判斷原因。");
    }
    for (int i = 0; i < r->nnote; i++)
        if (r->notes[i].kind == NOTE_MODE) put_wrapped(b, "！ ", "   ", r->notes[i].text);

    int any = 0;
    for (int i = 0; i < r->nnote; i++) any |= r->notes[i].kind != NOTE_MODE;
    if (any) {
        heading(b, "【提醒】");
        for (int i = 0; i < r->nnote; i++)
            if (r->notes[i].kind == NOTE_DATA) put_wrapped(b, "", "   ", r->notes[i].text);
        for (int i = 0; i < r->nnote; i++) {
            NoteKind k = r->notes[i].kind;
            if (k == NOTE_OBS_END || k == NOTE_GROUP) put_wrapped(b, "", "   ", r->notes[i].text);
            else if (k == NOTE_OBS_LIMIT) put_wrapped(b, "   ", "   ", skip_spaces(r->notes[i].text));
        }
    }

    heading(b, "【可能原因】");
    if (!r->diag.ncause) line(b, "目前的規則沒有足夠的線索。");
    for (int k = 0; k < r->diag.ncause; k++) {
        const RepCause *c = &r->diag.cause[k];
        snprintf(buf, sizeof buf, "%d. %s　信心：%s（%d 分）", k + 1, c->name, c->level, c->score);
        line(b, buf);
        for (int i = 0; i < c->nev; i++)
            put_wrapped(b, c->ev[i].positive ? "   ✓ " : "   ✗ ", "     ", c->ev[i].text);
    }

    if (r->compare == CMP_NONE_LEFT) line(b, CMP_NONE_LEFT_TEXT);
    if (r->compare == CMP_DIFFERENT) compare_text(b, "【" CMP_TITLE "】", CMP_INTRO, &r->rank_with, &r->rank_without);
    if (r->user_compare == CMP_NONE_LEFT) line(b, USER_CMP_NONE_LEFT_TEXT);
    if (r->user_compare == CMP_DIFFERENT)
        compare_text(b, "【" USER_CMP_TITLE "】", USER_CMP_INTRO, &r->rank_with, &r->rank_without_user);

    heading(b, "【建議的下一步】");
    for (int k = 0; k < r->diag.nadvice; k++) {
        snprintf(buf, sizeof buf, "針對「%s」", r->diag.advice[k].cause_name);
        line(b, buf);
        put_wrapped(b, "  ", "    ", r->diag.advice[k].text);
    }
    line(b, "一次只改一項設定，再觀察是否改善。");

    heading(b, "【設定與當機時間軸】");
    for (int i = 0; i < r->ntl; i++) {
        const TlItem *it = &r->tl[i];
        switch (it->kind) {
        case TI_SNAPSHOT:
            snprintf(buf, sizeof buf, "%-16s  ● 設定 #%d%s", it->when, it->snap, it->date_only ? "（只記到日期）" : "");
            line(b, buf);
            break;
        case TI_CRASH:
        case TI_SHUTDOWN:
            snprintf(buf, sizeof buf, "%-16s  %s ", it->when, it->kind == TI_SHUTDOWN ? "⚠" : "✗");
            put_wrapped(b, buf, "                    ", it->text);
            break;
        case TI_CHANGE:
            put_wrapped(b, "    改動：", "          ", it->text);
            break;
        case TI_UNMATCHED:
        case TI_EVENT:
        case TI_PERIOD:
        case TI_GROUP:
            put_wrapped(b, "    ", "      ", it->text);
            break;
        }
    }
    if (!r->have_settings) line(b, "（還沒有設定紀錄，只列出當機）");

    /* 設定數值（不含任何自由文字） */
    if (r->nsnap) {
        heading(b, "【設定數值】");
        for (int i = 0; i < r->nsnap; i++) {
            snprintf(buf, sizeof buf, "#%d %s%s：", r->snaps[i].idx, r->snaps[i].when,
                     r->snaps[i].date_only ? "（只記到日期）" : "");
            line(b, buf);
            if (r->snaps[i].event) { snprintf(buf, sizeof buf, "    事件：%s", r->snaps[i].event); line(b, buf); }
            put_wrapped(b, "    ", "    ", r->snaps[i].values_anon ? r->snaps[i].values_anon : r->snaps[i].values);
        }
    }

    int start = r->ncrashes > MAX_RECENT_CRASHES ? r->ncrashes - MAX_RECENT_CRASHES : 0;
    snprintf(buf, sizeof buf, "【當機摘要%s】", start ? "（最近 10 次）" : "");
    heading(b, buf);
    for (int i = start; i < r->ncrashes; i++) {
        const RepCrash *c = &r->crashes[i];
        snprintf(buf, sizeof buf, "%-16s  0x%02X %s", c->when, c->code, c->name);
        line(b, buf);
        if (c->user)
            put_wrapped(b, "    ", "    ", c->user_memory ? "使用者補登，憑記憶（沒有 dump 內容）" : "使用者補登，看照片（沒有 dump 內容）");
        else if (c->report_only) put_wrapped(b, "    ", "    ", "僅錯誤報告（沒有 dump 內容）");
        else if (c->event_only) put_wrapped(b, "    ", "    ", "僅事件紀錄（沒有 dump 內容）");
        else {
            if (c->fault[0]) { snprintf(buf, sizeof buf, "出錯位置：%s", c->fault); put_wrapped(b, "    ", "    ", buf); }
            if (c->bitflip[0]) { snprintf(buf, sizeof buf, "位元翻轉：%s", c->bitflip); put_wrapped(b, "    ", "    ", buf); }
        }
    }

    sb_puts(b, "\r\n");
    snprintf(buf, sizeof buf, "由 藍屏翻譯機 %s 產生（規則版本 %s）。以上是依當機紀錄推測的可能原因，不是確定結論。",
             r->tool_version, r->rules_version);
    line(b, buf);
}
