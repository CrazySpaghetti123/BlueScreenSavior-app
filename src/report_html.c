/*
 * report_html.c — 自包含 HTML 報告：單一檔案、內嵌 CSS、沒有 JavaScript、不引用任何外部資源
 */
#include "report.h"

#include <stdio.h>
#include <string.h>

/* HTML 跳脫：所有來自資料的字串都要經過這裡 */
static void esc_n(SBuf *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
        case '&':  sb_puts(b, "&amp;"); break;
        case '<':  sb_puts(b, "&lt;"); break;
        case '>':  sb_puts(b, "&gt;"); break;
        case '"':  sb_puts(b, "&quot;"); break;
        case '\'': sb_puts(b, "&#39;"); break;
        default:   sb_putn(b, s + i, 1); break;
        }
    }
}

static void esc(SBuf *b, const char *s)
{
    if (s) esc_n(b, s, strlen(s));
}

/* 跳脫並把換行轉成 <br>（結尾的換行不產生 <br>） */
static void esc_lines(SBuf *b, const char *s)
{
    if (!s) return;
    const char *p = s;
    while (*p) {
        const char *nl = strchr(p, '\n');
        esc_n(b, p, nl ? (size_t)(nl - p) : strlen(p));
        if (!nl || !nl[1]) break;
        sb_puts(b, "<br>");
        p = nl + 1;
    }
}

static const char *skip_spaces(const char *s)
{
    while (*s == ' ') s++;
    return s;
}

static const char *CSS =
    "body{font-family:\"Microsoft JhengHei\",\"PingFang TC\",\"Noto Sans TC\",sans-serif;max-width:960px;"
    "margin:2em auto;padding:0 1em;color:#1f2328;line-height:1.6;background:#fff}"
    "h1{font-size:1.6em;margin-bottom:.2em}h2{font-size:1.25em;border-bottom:2px solid #d0d7de;"
    "padding-bottom:.2em;margin-top:1.8em}h3{font-size:1.05em;margin:.8em 0 .3em}"
    ".meta{color:#59636e;margin-top:0}"
    ".lead{font-size:1.3em;background:#f6f8fa;border-left:6px solid #0969da;padding:.6em 1em}"
    ".anon{background:#ddf4ff;border:1px solid #54aeff;padding:.4em .8em}"
    ".warn{background:#fff8c5;border:1px solid #d4a72c;padding:.6em 1em;margin:.6em 0}"
    "ul.notes{padding-left:1.2em}ul.notes li{margin:.25em 0}"
    ".lv{font-weight:normal;color:#59636e;font-size:.9em}"
    "ul.ev{list-style:none;padding-left:.5em}ul.ev li{margin:.2em 0}"
    ".pos{color:#1a7f37}.neg{color:#cf222e}"
    "table{border-collapse:collapse;width:100%;font-size:.92em}"
    "th,td{border:1px solid #d0d7de;padding:.3em .5em;text-align:left;vertical-align:top}"
    "th{background:#f6f8fa}"
    "table.tl td{border:none;border-bottom:1px solid #eaeef2}"
    "table.tl td.when{white-space:nowrap;color:#59636e;width:9.5em}"
    ".nw{white-space:nowrap}"
    "table.tl td.icon{width:1.5em;text-align:center}"
    "tr.snap td{background:#f6f8fa;font-weight:bold}"
    "tr.crash td.icon{color:#cf222e}tr.ev td{color:#9a6700}tr.shut td{color:#59636e}"
    "tr.sub td{color:#59636e;font-size:.95em}"
    ".src-ev{color:#9a6700}"
    "dl{display:grid;grid-template-columns:max-content 1fr;gap:.2em 1em}dt{font-weight:bold}dd{margin:0}"
    ".disclaimer{color:#59636e;font-size:.9em}"
    "@media print{body{margin:0;max-width:none}h2{break-after:avoid}tr{break-inside:avoid}"
    ".lead,.warn,.anon{border-width:1px}}";

/* 藍屏重建預覽。列印時改成白底黑字（瀏覽器預設不印背景色，白字會看不見） */
static const char *CSS_BSOD =
    ".jump{margin:.4em 0}"
    ".rebuilt{margin:.5em 0;border:1px solid #d0d7de}.rebuilt summary{cursor:pointer;padding:.4em .8em;background:#f6f8fa}"
    ".bsod{background:#0000aa;color:#fff;padding:1em 1.2em;font-family:Consolas,\"Courier New\",\"Microsoft JhengHei\",monospace}"
    ".bsod p{margin:0 0 1em;padding-bottom:.5em;border-bottom:1px solid #fff;font-weight:bold}"
    ".bsod pre{margin:0;font-family:inherit;line-height:1.5;overflow-x:auto}"
    ".rebuilt dl{margin:.6em .8em;font-size:.92em}"
    "@media print{.bsod{background:#fff;color:#000;border:2px solid #000}.bsod p{border-color:#000}}";

#define MAX_REBUILT 10   /* 只重建最近幾次，和貼文版的當機摘要相同 */

/* 依當機紀錄重建的藍屏畫面。只借用藍底白字與「*** STOP:」的排列，不抄 Windows 的說明文字；
 * 沒有紀錄的欄位寫明原因，不填 0、不猜測。標示放在藍色區域內，單獨擷取時仍看得到。 */
static void rebuilt_html(SBuf *b, const Report *r, int anonymize)
{
    if (!r->ncrashes) return;
    int start = r->ncrashes > MAX_REBUILT ? r->ncrashes - MAX_REBUILT : 0;
    sb_puts(b, "<h2 id=\"rebuilt\">藍屏重建預覽</h2>\n"
               "<p>把當機紀錄排成藍底白字，方便和你看到或拍下的畫面逐欄核對。真實的 Windows 10／11 畫面外觀不同，可能是黑底，"
               "通常只有停止代碼名稱，不顯示參數。請核對內容，不是核對外觀。</p>\n"
               "<p>預覽和上面的診斷用的是同一份紀錄，兩者一致不代表診斷一定正確。");
    if (start) sb_printf(b, "只列出最近 %d 次。", MAX_REBUILT);
    sb_puts(b, "</p>\n");
    for (int i = start; i < r->ncrashes; i++) {
        const RepCrash *c = &r->crashes[i];
        const char *name = c->name && c->name[0] ? c->name : "（名稱不明）";
        /* 最近一次預設展開，讓人一眼看出這一區是什麼；其餘收合 */
        sb_printf(b, "<details class=\"rebuilt\"%s><summary>", i == r->ncrashes - 1 ? " open" : "");
        esc(b, c->when);
        sb_printf(b, "　0x%02X　", c->code);
        esc(b, name);
        if (c->user) sb_puts(b, "（使用者補登）");
        sb_printf(b, "</summary>\n<div class=\"bsod\"><p>%s，不是原始藍屏截圖</p><pre>",
                  c->user ? "依使用者補登的內容排出的示意畫面" : "依當機紀錄重建的示意畫面");
        esc(b, name);
        sb_printf(b, "\n\n*** STOP: 0x%08X ", c->code);
        if (c->has_params)
            sb_printf(b, "(0x%016llX, 0x%016llX,\n                      0x%016llX, 0x%016llX)",
                      (unsigned long long)c->params[0], (unsigned long long)c->params[1],
                      (unsigned long long)c->params[2], (unsigned long long)c->params[3]);
        else sb_puts(b, "（沒有參數紀錄）");
        sb_puts(b, "\n\n*** 出錯模組：");
        if (c->event_only) sb_puts(b, "（沒有 dump，無法判斷出錯模組）");
        else if (!c->known_code) sb_puts(b, "（說明表沒有這個代碼，無法判斷出錯模組）");
        else if (!c->has_fault) sb_puts(b, "（這個代碼沒有提供出錯位址）");
        else if (!c->fault_module[0]) sb_printf(b, "不在已載入的模組內\n    出錯位址 0x%016llX", (unsigned long long)c->fault_addr);
        else {
            esc(b, c->fault_module);
            sb_printf(b, "\n    出錯位址 0x%016llX\n    模組起點 0x%016llX",
                      (unsigned long long)c->fault_addr, (unsigned long long)c->fault_base);
        }
        sb_puts(b, "</pre></div>\n<dl>\n<dt>當機時間</dt><dd>");
        esc(b, c->when);
        if (c->date_only) sb_puts(b, "（只知道日期）");
        else if (c->user) sb_puts(b, "（約略：使用者填寫）");
        else if (c->report_only) sb_puts(b, "（約略：重開機後建立錯誤報告的時間）");
        else if (c->event_only) sb_puts(b, "（約略：重開機後寫入事件紀錄的時間）");
        sb_puts(b, "</dd>\n<dt>資料來源</dt><dd>");
        if (c->user) {
            sb_printf(b, "使用者補登（%s），沒有原始紀錄", c->user_memory ? "憑記憶" : "看照片");
            if (c->user_module[0] && !anonymize) {
                sb_puts(b, "</dd>\n<dt>畫面上失敗的項目</dt><dd>");
                esc(b, c->user_module);
                sb_puts(b, "（使用者填寫，只顯示、不計分）");
            }
            sb_puts(b, "</dd>\n");
        } else {
            sb_puts(b, c->report_only ? "僅錯誤報告（dump 檔名 " : c->kp41 ? "僅 Windows 事件紀錄（" : c->event_only ? "僅 Windows 事件紀錄（dump 檔名 " : "dump（");
            esc(b, c->file[0] ? c->file : "不明");
            sb_puts(b, "）</dd>\n");
        }
        if (!c->known_code) sb_puts(b, "<dt>參數</dt><dd>說明表沒有這個代碼，無法說明參數的意義</dd>\n");
        for (int k = 0; c->has_params && c->known_code && k < 4; k++) {
            sb_printf(b, "<dt>參數 %d</dt><dd>", k + 1);
            esc(b, c->param_label[k] ? c->param_label[k] : "說明表沒有特別說明");
            sb_puts(b, "</dd>\n");
        }
        sb_puts(b, "</dl>\n</details>\n");
    }
}

static void notes_li(SBuf *b, const Report *r, NoteKind k)
{
    for (int i = 0; i < r->nnote; i++) {
        if (r->notes[i].kind != k) continue;
        if (k == NOTE_OBS_LIMIT) continue;
        sb_puts(b, "<li>");
        esc(b, skip_spaces(r->notes[i].text));
        /* 觀察終點的限制接在同一項 */
        if (k == NOTE_OBS_END && i + 1 < r->nnote && r->notes[i + 1].kind == NOTE_OBS_LIMIT) {
            sb_puts(b, "<br>");
            esc(b, skip_spaces(r->notes[i + 1].text));
        }
        sb_puts(b, "</li>\n");
    }
}

static void timeline_html(SBuf *b, const Report *r, int anonymize)
{
    sb_puts(b, "<h2>設定與當機時間軸</h2>\n");
    if (r->ntl == 0) { sb_puts(b, "<p>沒有可列出的項目。</p>\n"); return; }
    sb_puts(b, "<table class=\"tl\">\n");
    for (int i = 0; i < r->ntl; i++) {
        const TlItem *it = &r->tl[i];
        switch (it->kind) {
        case TI_SNAPSHOT:
            sb_printf(b, "<tr class=\"snap\"><td class=\"when\">");
            esc(b, it->when);
            sb_printf(b, "</td><td class=\"icon\">●</td><td>設定 #%d", it->snap);
            if (!anonymize && it->label) { sb_puts(b, " "); esc(b, it->label); }
            if (it->date_only) sb_puts(b, "（只記到日期）");
            sb_puts(b, "</td></tr>\n");
            break;
        case TI_CRASH:
        case TI_SHUTDOWN:
            sb_printf(b, "<tr class=\"%s\"><td class=\"when\">",
                      it->kind == TI_SHUTDOWN ? "shut" : it->event_only ? "crash ev" : "crash");
            esc(b, it->when);
            sb_printf(b, "</td><td class=\"icon\">%s</td><td>", it->kind == TI_SHUTDOWN ? "⚠" : "✗");
            esc(b, it->text);
            sb_puts(b, "</td></tr>\n");
            break;
        case TI_CHANGE:
            sb_puts(b, "<tr class=\"sub\"><td></td><td></td><td>改動：");
            esc(b, it->text);
            sb_puts(b, "</td></tr>\n");
            break;
        case TI_UNMATCHED:
        case TI_EVENT:
        case TI_PERIOD:
        case TI_GROUP:
            sb_puts(b, "<tr class=\"sub\"><td></td><td></td><td>");
            esc(b, it->text);
            sb_puts(b, "</td></tr>\n");
            break;
        }
    }
    sb_puts(b, "</table>\n");
    if (r->have_settings) sb_puts(b, "<p class=\"disclaimer\">天數是日曆天數，不是實際開機時數。標示「時間約略」的項目取自 Windows 事件紀錄，是重開機後的紀錄時間。</p>\n");
    else sb_puts(b, "<p class=\"disclaimer\">還沒有設定紀錄。改完 BIOS 設定後執行 <code>diagnose.exe settings add</code> 記一筆，時間軸就能看出是哪次改動後開始不穩。</p>\n");
}

static void compare_html(SBuf *b, const char *title, const char *intro, const RepRanks *with, const RepRanks *without)
{
    sb_printf(b, "<h3>%s</h3>\n<p>%s</p>\n<table>\n", title, intro);
    for (int k = 0; k < 2; k++) {
        SBuf t;
        sb_init(&t);
        report_ranks_text(k ? without : with, &t);
        sb_printf(b, "<tr><th class=\"nw\">%s</th><td>", k ? "不含" : "含");
        esc(b, t.p);
        sb_puts(b, "</td></tr>\n");
        sb_free(&t);
    }
    sb_puts(b, "</table>\n");
}

void report_write_html(SBuf *b, const Report *r, int anonymize)
{
    sb_puts(b, "<!DOCTYPE html>\n<html lang=\"zh-Hant\">\n<head>\n<meta charset=\"utf-8\">\n");
    sb_puts(b, "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>藍屏診斷報告 ");
    esc(b, r->generated);
    sb_printf(b, "</title>\n<style>%s%s</style>\n</head>\n<body>\n", CSS, CSS_BSOD);

    sb_puts(b, "<h1>藍屏診斷報告</h1>\n<p class=\"meta\">");
    esc(b, r->generated);
    sb_printf(b, " 產生 · %d 次當機", r->ncrash);
    if (r->ncrash) { sb_puts(b, "（"); esc(b, r->first); sb_puts(b, " ～ "); esc(b, r->last); sb_puts(b, "）"); }
    char cnt[160];
    report_source_counts(r, cnt, sizeof cnt);
    if (cnt[0]) sb_printf(b, "，%s", cnt);
    sb_puts(b, "</p>\n");
    if (anonymize) sb_puts(b, "<p class=\"anon\">已去識別化：已移除標籤、備註、附加欄位與 BIOS 版本。</p>\n");
    if (r->ncrashes) sb_puts(b, "<p class=\"jump\"><a href=\"#rebuilt\">查看藍屏重建預覽</a></p>\n");   /* 和 rebuilt_html 的條件相同 */

    /* 結論與醒目提醒 */
    sb_puts(b, "<p class=\"lead\">");
    if (r->diag.ncause) {
        sb_puts(b, "最可能的原因：<strong>");
        esc(b, r->diag.cause[0].name);
        sb_puts(b, "</strong>（信心：");
        esc(b, r->diag.cause[0].level);
        sb_puts(b, "）");
    } else {
        sb_puts(b, "目前的規則無法判斷原因，請參考下方的當機摘要。");
    }
    sb_puts(b, "</p>\n");
    for (int i = 0; i < r->nnote; i++)
        if (r->notes[i].kind == NOTE_MODE) { sb_puts(b, "<p class=\"warn\">"); esc(b, r->notes[i].text); sb_puts(b, "</p>\n"); }

    int any_note = 0;
    for (int i = 0; i < r->nnote; i++) any_note |= r->notes[i].kind != NOTE_MODE;
    if (any_note) {
        sb_puts(b, "<h2>重要提醒</h2>\n<ul class=\"notes\">\n");
        notes_li(b, r, NOTE_DATA);
        notes_li(b, r, NOTE_OBS_END);
        notes_li(b, r, NOTE_GROUP);
        sb_puts(b, "</ul>\n");
    }

    /* 原因排名與證據 */
    sb_puts(b, "<h2>可能原因</h2>\n");
    if (!r->diag.ncause) {
        sb_puts(b, "<p>目前的規則沒有足夠的線索。</p>\n");
    } else {
        sb_puts(b, "<ol>\n");
        for (int k = 0; k < r->diag.ncause; k++) {
            const RepCause *c = &r->diag.cause[k];
            sb_puts(b, "<li><h3>");
            esc(b, c->name);
            sb_puts(b, " <span class=\"lv\">信心：");
            esc(b, c->level);
            sb_printf(b, "（%d 分）</span></h3>\n<ul class=\"ev\">\n", c->score);
            for (int i = 0; i < c->nev; i++) {
                const RepEvidence *e = &c->ev[i];
                sb_printf(b, "<li class=\"%s\">%s ", e->positive ? "pos" : "neg", e->positive ? "✓" : "✗");
                esc(b, e->text);
                sb_puts(b, "</li>\n");
            }
            sb_puts(b, "</ul></li>\n");
        }
        sb_puts(b, "</ol>\n");
    }
    if (r->compare == CMP_NONE_LEFT) sb_puts(b, "<p>" CMP_NONE_LEFT_TEXT "</p>\n");
    if (r->compare == CMP_DIFFERENT) compare_html(b, CMP_TITLE, CMP_INTRO, &r->rank_with, &r->rank_without);
    if (r->user_compare == CMP_NONE_LEFT) sb_puts(b, "<p>" USER_CMP_NONE_LEFT_TEXT "</p>\n");
    if (r->user_compare == CMP_DIFFERENT)
        compare_html(b, USER_CMP_TITLE, USER_CMP_INTRO, &r->rank_with, &r->rank_without_user);

    /* 建議 */
    sb_puts(b, "<h2>建議的下一步</h2>\n");
    for (int k = 0; k < r->diag.nadvice; k++) {
        sb_puts(b, "<h3>針對「");
        esc(b, r->diag.advice[k].cause_name);
        sb_puts(b, "」</h3>\n<p>");
        esc_lines(b, r->diag.advice[k].text);
        sb_puts(b, "</p>\n");
    }
    sb_puts(b, "<p><strong>一次只改一項設定，再觀察是否改善。</strong></p>\n");

    timeline_html(b, r, anonymize);

    /* 當機摘要 */
    sb_puts(b, "<h2>每次當機摘要</h2>\n<table>\n<tr><th class=\"nw\">時間</th><th class=\"nw\">代碼</th><th>名稱</th><th>出錯位置</th>"
               "<th>位元翻轉</th><th>來源</th></tr>\n");
    for (int i = 0; i < r->ncrashes; i++) {
        const RepCrash *c = &r->crashes[i];
        sb_puts(b, "<tr><td class=\"nw\">");
        esc(b, c->when);
        sb_printf(b, "</td><td class=\"nw\">0x%02X</td><td>", c->code);
        esc(b, c->name);
        sb_puts(b, "</td><td>");
        esc(b, c->event_only ? "（沒有 dump 內容）" : c->fault[0] ? c->fault : "—");
        if (c->user_module[0] && !anonymize) {
            sb_puts(b, "<br>畫面上失敗的項目：");
            esc(b, c->user_module);
            sb_puts(b, "（不計分）");
        }
        sb_puts(b, "</td><td>");
        esc(b, c->bitflip[0] ? c->bitflip : "—");
        sb_puts(b, "</td><td>");
        if (c->user) sb_printf(b, "<span class=\"src-ev\">使用者補登</span>（%s）", c->user_memory ? "憑記憶" : "看照片");
        else if (c->event_only) { sb_printf(b, "<span class=\"src-ev\">%s</span>（", c->report_only ? "僅錯誤報告" : "僅事件紀錄"); esc(b, c->file); sb_puts(b, "）"); }
        else esc(b, c->file);
        sb_puts(b, "</td></tr>\n");
    }
    sb_puts(b, "</table>\n");

    rebuilt_html(b, r, anonymize);

    /* 設定紀錄明細 */
    if (r->nsnap) {
        sb_puts(b, "<h2>設定紀錄明細</h2>\n<table>\n<tr><th>#</th><th>套用時間</th>");
        if (!anonymize) sb_puts(b, "<th>標籤</th>");
        sb_puts(b, "<th>設定數值</th>");
        if (!anonymize) sb_puts(b, "<th>BIOS</th><th>備註</th><th>附加欄位</th>");
        sb_puts(b, "</tr>\n");
        for (int i = 0; i < r->nsnap; i++) {
            const RepSnapshot *s = &r->snaps[i];
            sb_printf(b, "<tr><td>%d</td><td>", s->idx);
            esc(b, s->when);
            if (s->date_only) sb_puts(b, "（只記到日期）");
            if (s->event) { sb_puts(b, "<br>事件："); esc(b, s->event); }
            sb_puts(b, "</td>");
            if (!anonymize) { sb_puts(b, "<td>"); esc(b, s->label); sb_puts(b, "</td>"); }
            sb_puts(b, "<td>");
            esc(b, anonymize && s->values_anon ? s->values_anon : s->values);
            sb_puts(b, "</td>");
            if (!anonymize) {
                sb_puts(b, "<td>"); esc(b, s->bios); sb_puts(b, "</td><td>");
                esc_lines(b, s->note); sb_puts(b, "</td><td>");
                esc(b, s->extra); sb_puts(b, "</td>");
            }
            sb_puts(b, "</tr>\n");
        }
        sb_puts(b, "</table>\n");
    }

    /* 附錄 */
    sb_puts(b, "<h2>附錄</h2>\n<dl>\n<dt>產生時間</dt><dd>");
    esc(b, r->generated);
    sb_puts(b, "</dd>\n<dt>工具版本</dt><dd>藍屏翻譯機 ");
    esc(b, r->tool_version);
    sb_puts(b, "</dd>\n<dt>規則版本</dt><dd>");
    esc(b, r->rules_version);
    sb_puts(b, "</dd>\n<dt>分析來源</dt><dd>");
    esc(b, r->source);
    sb_puts(b, "</dd>\n<dt>權限與資料</dt><dd>");
    esc(b, r->access);
    sb_puts(b, "</dd>\n</dl>\n");
    sb_puts(b, "<p class=\"disclaimer\">以上是依當機紀錄推測的「可能原因」，不是確定結論。請一次只改一項設定，再觀察是否改善。"
               "報告不含電腦名稱、使用者名稱或完整路徑。</p>\n</body>\n</html>\n");
}
