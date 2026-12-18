/*
 * diagnose.c — 藍屏翻譯機命令列原型
 *
 * 用法：
 *   diagnose.exe [選項] <dmp 檔或資料夾>     診斷
 *   diagnose.exe --test <案例資料夾>          執行回歸測試（自動使用嚴格模式）
 *   diagnose.exe --check                       只檢查規則檔
 *   diagnose.exe settings add [--at <時間>]    一問一答新增一筆設定紀錄
 *   diagnose.exe settings list                 列出設定紀錄
 *   diagnose.exe settings migrate [--dry-run]  把 extra 中可精確解析的資訊搬到新欄位
 *
 * 選項：
 *   --verbose          顯示分數與所有命中的規則
 *   --strict           規則檔或設定紀錄有任何錯誤就中止（結束碼 2）
 *   --lang <zh-TW|en>  輸出語言（預設 zh-TW）
 *   --rules <資料夾>   規則資料夾（預設為程式所在位置的 rules\）
 *   --rules-file <檔>  另外指定 rules.json（測試用）
 *   --settings <檔>    設定紀錄（預設位置見 paths.h 的 data_dir；不存在時不使用）
 *   --timeline         輸入資料夾時，依時間列出設定與當機（省略逐一的單次診斷）
 *   --no-events        不讀取 Windows 事件紀錄（預設會讀，用來找回 dump 已被清理的當機）
 */
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dump.h"
#include "eventlog.h"
#include "features.h"
#include "jsonutil.h"
#include "paths.h"
#include "report.h"
#include "rules.h"
#include "settings.h"
#include "settings_cli.h"
#include "timeline.h"
#include "version.h"
#include "analysis.h"



static AnalysisCtx g_ctx = { .settings_status = SETTINGS_MISSING };
static int         g_verbose;

static const char *RULE_LINE = "────────────────────────────────────────────────────────";


/* 印出多行文字，每行加上縮排 */
static void print_indented(const char *text, const char *indent)
{
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        int len = nl ? (int)(nl - p) : (int)strlen(p);
        printf("%s%.*s\n", indent, len, p);
        if (!nl) break;
        p = nl + 1;
    }
}


/* ---------------- 輸出 ---------------- */

static void print_fault(const Entry *e)
{
    const FeatureSet *fs = &e->fs;
    if (!fs->has_fault_ip) return;
    if (fs->v[F_FAULT_MODULE].set)
        printf("  出錯位置：%s + 0x%llx%s\n", fs->v[F_FAULT_MODULE].s,
               (unsigned long long)fs->fault_off,
               fs->v[F_FAULT_MODULE_IS_OS].i ? "（Windows 內建）" : "（第三方）");
    else
        printf("  出錯位置：0x%016llx（不在任何已載入的模組內）\n",
               (unsigned long long)fs->fault_ip);
}

static void print_raw(const Entry *e)
{
    const BugcheckInfo *bi = features_bugcheck(&g_ctx.tab, e->facts.code);
    printf("  原始資訊：Bug Check 0x%02X\n", e->facts.code);
    for (int i = 0; i < 4; i++)
        printf("    參數 %d：0x%016llx  %s\n", i + 1, (unsigned long long)e->facts.params[i],
               bi ? bi->label[i] : "");
}


static void flush_sbuf(SBuf *b)
{
    if (b->len) fwrite(b->p, 1, b->len, stdout);
    sb_free(b);
}

/* 印出診斷結果；with_advice 時一併印出建議。傳回列出的原因數。 */
static int print_diagnosis(const Diagnosis *d, int with_advice)
{
    RepDiagnosis rd;
    collect_diagnosis(&g_ctx, d, with_advice, &rd);
    SBuf b;
    sb_init(&b);
    report_console_diagnosis(&b, &rd, g_verbose);
    flush_sbuf(&b);
    int n = rd.ncause;
    rep_diagnosis_free(&rd);
    return n;
}

static const char *snap_label(const Snapshot *s)
{
    return s->label && s->label[0] ? s->label : "（未命名）";
}

/* 單次診斷：這次當機對應的設定 */
static void print_settings_line(const Analysis *a, uint64_t t)
{
    if (!a->have_settings) return;
    int k = settings_period_of(a->st, t), w = settings_window_of(a->st, t);
    if (w >= 0) {   /* 落在只記到月份的快照當月：列出可能的快照，不指定其中一筆 */
        char m[16];
        settings_format_month(a->st->s[w].time, m, sizeof m);
        printf("  當時設定：無法確定（可能是 ");
        if (w > 0) printf("#%d", w);
        for (int i = w; i <= k; i++) printf("%s#%d", i > 0 ? " 或 " : "", i + 1);
        printf("%s；#%d 的日期只記到 %s）\n", w == 0 ? " 或更早的設定" : "", w + 1, m);
        return;
    }
    if (k < 0) { printf("  當時設定：未記錄（早於第一筆設定紀錄）\n"); return; }
    const Snapshot *s = &a->st->s[k];
    char d[SNAP_DATE_MAX];
    settings_format_date(s, 1, 'T', d, sizeof d);
    printf("  當時設定：#%d %s（%s 起）\n", k + 1, snap_label(s), d);
}

static void print_single(const Analysis *a, const Entry *e, int idx, int total, int final)
{
    char when[64];
    dump_format_time(e->facts.system_time, when, sizeof when);
    const BugcheckInfo *bi = features_bugcheck(&g_ctx.tab, e->facts.code);

    printf("%s\n", RULE_LINE);
    if (total > 1) printf("[%d/%d] ", idx + 1, total);
    if (e->report) {
        char t[32];
        settings_format_time(e->facts.system_time, e->fs.date_only, ' ', t, sizeof t);
        printf("%s%s%s　Bug Check 0x%02X %s（僅錯誤報告：%s 不在分析資料中，只能依錯誤代碼判斷%s）\n", e->fs.date_only ? "" : "約 ", t,
               e->fs.date_only ? "（只知道日期）" : "", e->facts.code, bi ? bi->name : "", e->facts.path, e->no_params ? "；來源缺參數" : "");
        return;
    }
    if (e->user) {
        char t[32];
        const char *nm = bi ? bi->name : stopcode_name(e->facts.code);
        settings_format_time(e->facts.system_time, e->fs.date_only, ' ', t, sizeof t);
        printf("%s%s%s　Bug Check 0x%02X %s（使用者補登，%s：沒有原始紀錄，只能依錯誤代碼判斷）\n", e->fs.date_only ? "" : "約 ", t,
               e->fs.date_only ? "（只知道日期）" : "", e->facts.code, nm ? nm : "", e->user_memory ? "憑記憶" : "看照片");
        if (e->user_module[0]) printf("  畫面上失敗的項目：%s（使用者填寫，不計分）\n", e->user_module);
        return;
    }
    if (e->kp41) {
        printf("約 %s　Bug Check 0x%02X %s（僅事件紀錄：Kernel-Power 41，沒有 dump，只能依錯誤代碼判斷）\n", when,
               e->facts.code, bi ? bi->name : "");
        return;
    }
    if (e->src == SRC_EVENT) {   /* 只有事件紀錄：沒有 dump 內容，只列一行 */
        printf("約 %s　Bug Check 0x%02X %s（僅事件紀錄：%s 不在分析資料中，只能依錯誤代碼判斷）\n", when,
               e->facts.code, bi ? bi->name : "", e->facts.path);
        return;
    }
    printf("%s　%s\n", when, ju_basename(e->facts.path));
    printf("  Bug Check 0x%02X　%s\n", e->facts.code, bi ? bi->name : "（尚未收錄此錯誤代碼）");
    if (bi) print_indented(ju_text(bi->desc), "  ");
    print_fault(e);
    print_settings_line(a, e->facts.system_time);

    Diagnosis d;
    diag_init(&d);
    diag_apply(&d, &g_ctx.rs, &e->fs, SCOPE_SINGLE);
    diag_score(&d, &g_ctx.rs);
    if (!print_diagnosis(&d, final)) {
        printf("  可能原因：無法判斷（目前的規則沒有足夠的線索）\n");
        print_raw(e);
    }
}


static int run_diagnose(const char *target, int timeline)
{
    if (timeline && !is_dir(target)) {
        fprintf(stderr, "--timeline 需要輸入資料夾（例如 diagnose.exe --timeline samples）\n");
        return 1;
    }
    Analysis a;
    int rc = load_analysis(&g_ctx, &a, target, 0);
    int n = a.n;

    Report rep;
    FeatureSet hist, sfs;
    Diagnosis d;
    int have_rep = 0;
    if (a.folder && n > 0) {
        analyze_overall(&g_ctx, &a, &hist, &sfs, &d);
        build_report(&g_ctx, &rep, &a, &d);
        have_rep = 1;
    }
    SBuf b;
    sb_init(&b);
    if (timeline) {
        if (have_rep) report_console_timeline(&b, &rep, g_verbose);
        flush_sbuf(&b);
    } else {
        for (int i = 0; i < n; i++) print_single(&a, a.es[i], i, n, !a.folder);
    }
    if (have_rep) {
        sb_init(&b);
        report_console_overall(&b, &rep, g_verbose);
        flush_sbuf(&b);
        report_free(&rep);
    }

    if (n > 0) {
        printf("\n※ 以上是依當機紀錄推測的「可能原因」，不是確定結論。請一次只改一項設定，再觀察是否改善。\n");
        if (a.folder && !timeline && g_ctx.settings_status == SETTINGS_MISSING)
            printf("※ 記錄超頻設定可以讓診斷更準確：改完 BIOS 後執行 diagnose.exe settings add\n");
    }
    free_analysis(&a);
    eventlog_free(&g_ctx.events);
    return rc == 0 && n > 0 ? 0 : 1;
}

/* ---------------- 匯出報告 ---------------- */

typedef struct {
    const char *out;      /* --out：資料夾，或 .html／.txt 檔名；NULL = 預設位置 */
    int         anonymize;
    int         no_open;
} ReportOpts;


static int run_report(const char *target, const ReportOpts *opt)
{
    char sys[U8_PATH_MAX];
    if (!target) {
        if (!system_minidump_dir(sys, sizeof sys)) { fprintf(stderr, "找不到系統的 Minidump 資料夾\n"); return 1; }
        target = sys;
    }
    printf("正在分析：%s\n", target);
    Analysis a;
    if (load_analysis(&g_ctx, &a, target, 1)) {
        if (is_dir(target) && is_system_minidump_dir(target))
            printf("\n沒有可分析的資料：系統 Minidump 資料夾的 dump 讀不到（或沒有 dump），Windows 事件紀錄也沒有藍屏紀錄。\n"
                   "可以這樣做：\n"
                   "  1. 在 diagnose.exe 上按右鍵 →「以系統管理員身分執行」\n"
                   "  2. 把 C:\\Windows\\Minidump 的 .dmp 複製到其他資料夾，再執行 diagnose.exe report <資料夾>\n");
        else
            printf("\n沒有可分析的 dump，不產生報告。\n");
        free_analysis(&a);
        eventlog_free(&g_ctx.events);
        return 1;
    }

    FeatureSet hist, sfs;
    Diagnosis d;
    analyze_overall(&g_ctx, &a, &hist, &sfs, &d);
    Report rep;
    build_report(&g_ctx, &rep, &a, &d);

    SBuf hb, tb;
    sb_init(&hb);
    sb_init(&tb);
    report_write_html(&hb, &rep, opt->anonymize);
    report_write_text(&tb, &rep);
    char err[256];
    int rc = 0;
    if (hb.oom || tb.oom) { fprintf(stderr, "記憶體不足，無法產生報告\n"); rc = 1; }
    else if (report_check_html(hb.p, hb.len, err, sizeof err) || report_check_text(tb.p, tb.len, err, sizeof err)) {
        fprintf(stderr, "報告格式檢查失敗（%s），不寫出檔案\n", err);   /* 程式錯誤：寧可不寫，也不要給壞掉的報告 */
        rc = 1;
    }

    WCHAR html[MAX_PATH + 16], txt[MAX_PATH + 16];
    if (!rc) {
        int ok = 0;
        if (opt->out) {
            WCHAR *w = u8_to_wide(opt->out);
            if (w) {
                size_t len = wcslen(w);
                int is_file = len > 5 && (_wcsicmp(w + len - 5, L".html") == 0 || _wcsicmp(w + len - 4, L".txt") == 0);
                if (is_file) {
                    *(wcsrchr(w, L'.')) = L'\0';
                    ok = write_reports_to(NULL, &hb, &tb, html, txt, MAX_PATH + 16, w) == 0;
                } else {
                    ok = write_reports_to(w, &hb, &tb, html, txt, MAX_PATH + 16, NULL) == 0;
                }
                free(w);
            }
        } else {
            ok = save_reports_default(&hb, &tb, html, txt, MAX_PATH + 16) == 0;
        }
        if (!ok) { fprintf(stderr, "無法寫入報告檔案\n"); rc = 1; }
    }

    if (!rc) {
        printf("\n");
        if (rep.diag.ncause)
            printf("結論：最可能的原因是「%s」（信心：%s）\n", rep.diag.cause[0].name, rep.diag.cause[0].level);
        else
            printf("結論：目前的規則無法判斷\n");
        for (int i = 0; i < rep.nnote; i++)
            if (rep.notes[i].kind == NOTE_MODE) printf("！ %s\n", rep.notes[i].text);
        for (int i = 0; i < rep.nnote; i++)
            if (rep.notes[i].kind == NOTE_DATA) printf("%s\n", rep.notes[i].text);
        char *h8 = u8_from_wide(html), *t8 = u8_from_wide(txt);
        printf("\n完整報告：%s\n", h8 ? h8 : "?");
        printf("論壇貼文版（已去識別化）：%s\n", t8 ? t8 : "?");
        if (opt->anonymize) printf("（完整報告也已去識別化）\n");
        free(h8);
        free(t8);
        if (!opt->no_open) ShellExecuteW(NULL, L"open", html, NULL, NULL, SW_SHOWNORMAL);
    }

    sb_free(&hb);
    sb_free(&tb);
    report_free(&rep);
    free_analysis(&a);
    eventlog_free(&g_ctx.events);
    return rc;
}

/* ---------------- 回歸測試 ---------------- */

typedef struct {
    int  failed;
    char name[128];
} TestCtx;

static void tfail(TestCtx *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void tfail(TestCtx *t, const char *fmt, ...)
{
    if (!t->failed) printf("FAIL  %s\n", t->name);
    t->failed = 1;
    va_list ap;
    va_start(ap, fmt);
    printf("      - ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

/* 比對 expect.features：值為 null 代表預期「沒有值」。依特徵範圍選擇比對對象
 * （by_scope[FS_*]）；該範圍沒有計算時，退回 fallback。 */
static void check_features(TestCtx *t, const cJSON *expect, const FeatureSet *const by_scope[3],
                           const FeatureSet *fallback)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, expect) {
        int id = feature_lookup(e->string);
        if (id < 0) { tfail(t, "expect.features 使用未知特徵 %s", e->string); continue; }
        const FeatureSet *fs = by_scope[FEATURES[id].scope] ? by_scope[FEATURES[id].scope] : fallback;
        const FeatVal *v = &fs->v[id];
        char actual[FEAT_STR_MAX + 8];
        feature_to_string(fs, id, actual, sizeof actual);
        if (cJSON_IsNull(e)) {
            if (v->set) tfail(t, "特徵 %s 預期沒有值，實際為 %s", e->string, actual);
            continue;
        }
        int ok = 0;
        long long iv;
        switch (FEATURES[id].type) {
        case FT_INT:  ok = v->set && ju_parse_int(e, &iv) && v->i == iv; break;
        case FT_BOOL: ok = v->set && cJSON_IsBool(e) && v->i == cJSON_IsTrue(e); break;
        case FT_STR:  ok = v->set && cJSON_IsString(e) && ju_ieq(v->s, e->valuestring); break;
        }
        if (!ok) {
            char *want = cJSON_PrintUnformatted(e);
            tfail(t, "特徵 %s 預期 %s，實際為 %s", e->string, want ? want : "?", actual);
            free(want);
        }
    }
}

/* 可選的 4 個參數陣列；沒有時全為 0。格式錯誤傳回 1。 */
static int params_from_json(const cJSON *arr, uint64_t out[4])
{
    memset(out, 0, 4 * sizeof *out);
    if (!arr) return 0;
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) != 4) return 1;
    for (int i = 0; i < 4; i++) {
        long long v;
        if (!ju_parse_int(cJSON_GetArrayItem(arr, i), &v)) return 1;
        out[i] = (uint64_t)v;
    }
    return 0;
}

/* 模擬的錯誤報告（kind = wer_bluescreen）：time 是寫入時間，只檢查格式、不採用。
 * 欄位可直接給，或用 xml 給整份事件內容（經過和實際執行相同的解析）。folder_time 是報告資料夾的建立時間，
 * 省略代表查不到；store 不是本機的 WER 資料夾時，folder_time 不採用（和實際執行相同）。成功傳回 0。 */
static int report_from_json(const cJSON *ev, EventLog *el)
{
    const cJSON *tm = cJSON_GetObjectItemCaseSensitive(ev, "time"), *cd = cJSON_GetObjectItemCaseSensitive(ev, "code");
    const cJSON *dn = cJSON_GetObjectItemCaseSensitive(ev, "dump"), *ft = cJSON_GetObjectItemCaseSensitive(ev, "folder_time");
    const cJSON *sp = cJSON_GetObjectItemCaseSensitive(ev, "store"), *xm = cJSON_GetObjectItemCaseSensitive(ev, "xml");
    const cJSON *pr = cJSON_GetObjectItemCaseSensitive(ev, "params"), *rp = cJSON_GetObjectItemCaseSensitive(ev, "repeat");
    uint64_t written, folder = 0, p[4];
    long long code, repeat = 1;
    EvRawReport raw;
    memset(&raw, 0, sizeof raw);
    if (!cJSON_IsString(tm) || !settings_parse_time(tm->valuestring, &written, NULL)) return 1;
    if (ft && (!cJSON_IsString(ft) || !settings_parse_time(ft->valuestring, &folder, NULL))) return 1;
    if (rp && !ju_parse_int(rp, &repeat)) return 1;
    if (xm) {
        if (!cJSON_IsString(xm)) return 1;
        if (!eventlog_parse_report(xm->valuestring, &raw)) return 0;   /* 不是藍屏報告：和實際執行一樣略過 */
    } else {
        if (!ju_parse_int(cd, &code) || !cJSON_IsString(dn) || params_from_json(pr, p)) return 1;
        snprintf(raw.code, sizeof raw.code, "%llx", code);
        snprintf(raw.dump, sizeof raw.dump, "%s", dn->valuestring);
        for (int i = 0; pr && i < 4; i++) snprintf(raw.params[i], sizeof raw.params[i], "%llx", (unsigned long long)p[i]);
    }
    if (cJSON_IsString(sp)) snprintf(raw.store, sizeof raw.store, "%s", sp->valuestring);
    if (raw.store[0] && !eventlog_report_path_ok(raw.store, "C:\\ProgramData")) folder = 0;
    for (long long i = 0; i < repeat; i++) eventlog_add_report(el, &raw, folder);
    return 0;
}

/* 讀取 obj 的 drivers 陣列（可省略），每筆為 name、base、size。成功傳回 0。 */
static int drivers_from_json(const cJSON *obj, DumpFacts *f)
{
    const cJSON *drv = cJSON_GetObjectItemCaseSensitive(obj, "drivers");
    int n = cJSON_GetArraySize(drv);
    f->drivers = calloc((size_t)(n ? n : 1), sizeof *f->drivers);
    if (!f->drivers) return 1;
    const cJSON *d;
    cJSON_ArrayForEach(d, drv) {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(d, "name");
        long long base, size;
        if (!cJSON_IsString(name) || !ju_parse_int(cJSON_GetObjectItemCaseSensitive(d, "base"), &base) ||
            !ju_parse_int(cJSON_GetObjectItemCaseSensitive(d, "size"), &size))
            return 1;
        DumpDriver *dd = &f->drivers[f->driver_count++];
        snprintf(dd->name, sizeof dd->name, "%s", name->valuestring);
        dd->base = (uint64_t)base;
        dd->size = (uint32_t)size;
    }
    return 0;
}

/* 從 facts 物件建立假的 DumpFacts（code、params、drivers） */
static int facts_from_json(const cJSON *obj, DumpFacts *f, char *err, size_t errsz)
{
    memset(f, 0, sizeof *f);
    long long v;
    if (!ju_parse_int(cJSON_GetObjectItemCaseSensitive(obj, "code"), &v)) {
        snprintf(err, errsz, "facts 缺少 code");
        return 1;
    }
    f->code = (uint32_t)v;
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(obj, "params");
    if (!cJSON_IsArray(params) || cJSON_GetArraySize(params) != 4) {
        snprintf(err, errsz, "facts.params 必須剛好 4 個（64 位元值請寫成 \"0x...\" 字串）");
        return 1;
    }
    for (int i = 0; i < 4; i++) {
        if (!ju_parse_int(cJSON_GetArrayItem(params, i), &v)) {
            snprintf(err, errsz, "facts.params[%d] 格式錯誤", i);
            return 1;
        }
        f->params[i] = (uint64_t)v;
    }
    if (drivers_from_json(obj, f)) {
        snprintf(err, errsz, "facts.drivers 每筆需要 name、base、size");
        return 1;
    }
    return 0;
}

/* expect.report 的 contains／not_contains 清單 */
static void check_strings(TestCtx *t, const cJSON *er, const char *key, const char *doc, int want, const char *what)
{
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(er, key);
    if (!list) return;
    if (!cJSON_IsArray(list)) { tfail(t, "expect.report.%s 必須是字串清單", key); return; }
    const cJSON *s;
    cJSON_ArrayForEach(s, list) {
        if (!cJSON_IsString(s)) { tfail(t, "expect.report.%s 必須是字串清單", key); continue; }
        int has = doc && strstr(doc, s->valuestring) != NULL;
        if (has != want) tfail(t, "%s%s包含 %s", what, want ? "應" : "不應", s->valuestring);
    }
}

/* 在記憶體中產生 HTML 與貼文版，執行結構／格式檢查與內容比對（不寫檔） */
static void check_report(TestCtx *t, const cJSON *er, const Analysis *a, const Diagnosis *d)
{
    if (!cJSON_IsObject(er)) { tfail(t, "expect.report 必須是物件"); return; }
    const cJSON *an = cJSON_GetObjectItemCaseSensitive(er, "anonymize");
    if (an && !cJSON_IsBool(an)) { tfail(t, "expect.report.anonymize 必須是 true/false"); return; }

    Report r;
    SBuf hb, tb;
    char err[256];
    build_report(&g_ctx, &r, a, d);
    sb_init(&hb);
    sb_init(&tb);
    report_write_html(&hb, &r, an && cJSON_IsTrue(an));
    report_write_text(&tb, &r);
    if (hb.oom || tb.oom || !hb.p || !tb.p) tfail(t, "報告產生失敗（記憶體不足）");
    else {
        if (report_check_html(hb.p, hb.len, err, sizeof err)) tfail(t, "%s", err);
        if (report_check_text(tb.p, tb.len, err, sizeof err)) tfail(t, "%s", err);
    }
    check_strings(t, er, "html_contains", hb.p, 1, "HTML ");
    check_strings(t, er, "html_not_contains", hb.p, 0, "HTML ");
    check_strings(t, er, "text_contains", tb.p, 1, "貼文版");
    check_strings(t, er, "text_not_contains", tb.p, 0, "貼文版");
    sb_free(&hb);
    sb_free(&tb);
    report_free(&r);
}

/* user_crashes：完整的 crashes.json 內容，或只給 crashes 陣列。
 * 有格式錯誤時，錯誤文字必須包含 expect.user_crash_errors 的每一項。成功傳回 0。 */
static int user_crashes_from_json(TestCtx *t, const cJSON *doc, uint64_t now, UserCrashes *u, CrashesStatus *status)
{
    const cJSON *uj = cJSON_GetObjectItemCaseSensitive(doc, "user_crashes"), *s;
    const cJSON *want = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(doc, "expect"), "user_crash_errors");
    if (!uj) return 0;
    cJSON *wrap = cJSON_IsArray(uj) ? cJSON_CreateObject() : cJSON_Duplicate(uj, 1);
    if (cJSON_IsArray(uj)) {
        cJSON_AddNumberToObject(wrap, "version", CRASHES_VERSION);
        cJSON_AddItemToObject(wrap, "crashes", cJSON_Duplicate(uj, 1));
    }
    SetMsgs m = { 0 };
    int errs = 0;
    ju_set_sink(setmsgs_sink, &m);
    *status = crashes_from_json(wrap, "user_crashes", now ? now : UINT64_MAX, u, &errs) ? CRASHES_INVALID : CRASHES_OK;
    ju_set_sink(NULL, NULL);
    cJSON_Delete(wrap);
    if (!want)
        for (int i = 0; i < m.nerr; i++) tfail(t, "user_crashes：%s", m.err[i]);
    else if (*status != CRASHES_INVALID) tfail(t, "user_crashes 預期有格式錯誤，實際沒有");
    cJSON_ArrayForEach(s, want) {
        int hit = 0;
        for (int i = 0; i < m.nerr; i++) hit |= cJSON_IsString(s) && strstr(m.err[i], s->valuestring) != NULL;
        if (!hit) tfail(t, "user_crashes 的錯誤訊息應包含 %s", cJSON_IsString(s) ? s->valuestring : "?");
    }
    setmsgs_free(&m);
    return t->failed;
}

/* 執行一個測試案例。傳回 0 通過、1 失敗、2 略過。covered 記錄實際命中的規則。 */
static int run_case(const char *path, int *covered)
{
    TestCtx t = { 0 };
    snprintf(t.name, sizeof t.name, "%s", ju_basename(path));

    char err[256];
    cJSON *doc = ju_load_file(path, err, sizeof err);
    if (!doc) { tfail(&t, "%s", err); return 1; }
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(doc, "name");
    if (cJSON_IsString(name)) snprintf(t.name, sizeof t.name, "%s", name->valuestring);

    const cJSON *dumps    = cJSON_GetObjectItemCaseSensitive(doc, "dumps");
    const cJSON *crashes  = cJSON_GetObjectItemCaseSensitive(doc, "crashes");
    const cJSON *facts    = cJSON_GetObjectItemCaseSensitive(doc, "facts");
    const cJSON *features = cJSON_GetObjectItemCaseSensitive(doc, "features");
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(doc, "settings");
    const cJSON *nowj     = cJSON_GetObjectItemCaseSensitive(doc, "now");
    const cJSON *expect   = cJSON_GetObjectItemCaseSensitive(doc, "expect");
    const cJSON *events   = cJSON_GetObjectItemCaseSensitive(doc, "events");
    const cJSON *sysev    = cJSON_GetObjectItemCaseSensitive(doc, "system_events");
    const cJSON *evlog    = cJSON_GetObjectItemCaseSensitive(doc, "event_log");
    const cJSON *covj     = cJSON_GetObjectItemCaseSensitive(doc, "coverage_from");
    const cJSON *livej    = cJSON_GetObjectItemCaseSensitive(doc, "live");

    Entry **es = NULL;
    const FeatureSet **fsv = NULL;
    int n = 0, rc = 0, have_st = 0;
    Settings st = { 0 };
    uint64_t now = 0;
    FeatureSet hist, direct, sfs;
    const FeatureSet *subject = NULL;   /* expect.features 比對的對象 */
    const FeatureSet *by_scope[3] = { NULL, NULL, NULL };
    EventLog el = { 0 };
    int ev_ok = 0;
    uint64_t cov_from = 0;
    Diagnosis d;
    diag_init(&d);
    UserCrashes uc = { 0 };
    UserMatch *um = NULL;
    CrashesStatus uc_status = CRASHES_MISSING;
    UserState user_state = US_NONE;
    EvState ev_state = EV_DISABLED;

    /* 模擬的事件紀錄（測試執行器從不讀本機事件紀錄，結果不因電腦而不同） */
    int ev_avail = events != NULL || sysev != NULL;
    if (evlog) {
        if (!cJSON_IsString(evlog) || (strcmp(evlog->valuestring, "available") && strcmp(evlog->valuestring, "unavailable"))) {
            tfail(&t, "event_log 必須是 \"available\" 或 \"unavailable\"");
            goto done;
        }
        ev_avail = strcmp(evlog->valuestring, "available") == 0;
    }
    if (events && !cJSON_IsArray(events)) { tfail(&t, "events 必須是陣列"); goto done; }
    if (sysev && !cJSON_IsArray(sysev)) { tfail(&t, "system_events 必須是陣列"); goto done; }
    if (livej && !cJSON_IsBool(livej)) { tfail(&t, "live 必須是 true/false"); goto done; }
    if (covj && (!cJSON_IsString(covj) || !settings_parse_time(covj->valuestring, &cov_from, NULL))) {
        tfail(&t, "coverage_from 格式錯誤（例如 \"2026-07-14\"）");
        goto done;
    }
    if (ev_avail) {
        el.available = 1;
        el.oldest = cov_from;
        const cJSON *ev;
        cJSON_ArrayForEach(ev, events) {
            EvBugcheck b = { 0 };
            long long code;
            const cJSON *tm = cJSON_GetObjectItemCaseSensitive(ev, "time");
            const cJSON *dn = cJSON_GetObjectItemCaseSensitive(ev, "dump");
            if (!cJSON_IsString(tm) || !settings_parse_time(tm->valuestring, &b.time, NULL) ||
                !ju_parse_int(cJSON_GetObjectItemCaseSensitive(ev, "code"), &code)) {
                tfail(&t, "events 每筆需要 time 與 code");
                goto done;
            }
            b.code = (uint32_t)code;
            if (cJSON_IsString(dn)) snprintf(b.dump, sizeof b.dump, "%s", dn->valuestring);
            if (params_from_json(cJSON_GetObjectItemCaseSensitive(ev, "params"), b.params)) {
                tfail(&t, "events[].params 必須剛好 4 個");
                goto done;
            }
            eventlog_add_bugcheck(&el, &b);
        }
        cJSON_ArrayForEach(ev, sysev) {
            const cJSON *tm = cJSON_GetObjectItemCaseSensitive(ev, "time");
            const cJSON *kd = cJSON_GetObjectItemCaseSensitive(ev, "kind");
            const cJSON *cd = cJSON_GetObjectItemCaseSensitive(ev, "code");
            const char *kind = cJSON_IsString(kd) ? kd->valuestring : "";
            if (!strcmp(kind, "wer_bluescreen")) {
                if (!report_from_json(ev, &el)) continue;
                tfail(&t, "wer_bluescreen 需要 time、code、dump（或 xml）；params、folder_time、store、repeat 可省略");
                goto done;
            }
            uint64_t when, p[4];
            long long code = 0;
            if (!cJSON_IsString(tm) || !settings_parse_time(tm->valuestring, &when, NULL) || (cd && !ju_parse_int(cd, &code)) ||
                params_from_json(cJSON_GetObjectItemCaseSensitive(ev, "params"), p)) {
                tfail(&t, "system_events 的 time、code 或 params 格式錯誤");
                goto done;
            }
            if (!strcmp(kind, "whea18")) eventlog_add_shutdown(&el, when, EV_WHEA18, 0, NULL);
            else if (!strcmp(kind, "kp41")) eventlog_add_shutdown(&el, when, EV_KP41, (uint32_t)code, p);
            else if (!strcmp(kind, "e6008")) eventlog_add_shutdown(&el, when, EV_6008, 0, NULL);
            else if (!strcmp(kind, "gpu")) eventlog_add_gpu(&el, when);
            else { tfail(&t, "system_events 的 kind 不支援：%s（可用 whea18、kp41、e6008、gpu、wer_bluescreen）", kind); goto done; }
        }
        const cJSON *wf = cJSON_GetObjectItemCaseSensitive(doc, "reports_unreadable");
        el.wer_failed = wf && cJSON_IsTrue(wf);   /* 模擬讀不到 Application 紀錄 */
        eventlog_finish(&el);
    }

    /* 設定紀錄：內嵌物件或檔案路徑；必須搭配 now */
    if (settings) {
        int errs = 0;
        if (!cJSON_IsString(nowj) || !settings_parse_time(nowj->valuestring, &now, NULL)) {
            tfail(&t, "有 settings 時必須提供 now（例如 \"2026-10-22\" 或 \"2026-10-22T12:00\"）");
            goto done;
        }
        if (cJSON_IsObject(settings)) {
            if (settings_from_json(settings, t.name, &st, &errs)) { tfail(&t, "settings 有 %d 個錯誤", errs); goto done; }
        } else if (cJSON_IsString(settings)) {
            SettingsStatus ss = settings_load(settings->valuestring, &st, &errs);
            if (ss == SETTINGS_MISSING) { tfail(&t, "找不到設定檔 %s", settings->valuestring); goto done; }
            if (ss != SETTINGS_OK) { tfail(&t, "設定檔 %s 有錯誤", settings->valuestring); goto done; }
        } else {
            tfail(&t, "settings 必須是物件或設定檔路徑");
            goto done;
        }
        if (st.n == 0) { tfail(&t, "settings 沒有任何快照"); goto done; }
        have_st = 1;
    }

    /* 純事件紀錄案例：只有 events（live: true），沒有 dumps/crashes，模擬讀不到任何 dump */
    int events_only = !dumps && !crashes && ev_avail && livej && cJSON_IsTrue(livej);
    if (!settings && cJSON_IsString(nowj) && !settings_parse_time(nowj->valuestring, &now, NULL)) {
        tfail(&t, "now 格式錯誤");
        goto done;
    }

    if (cJSON_IsArray(dumps) || cJSON_IsArray(crashes) || events_only) {
        int is_crash = cJSON_IsArray(crashes) || events_only;
        const cJSON *list = events_only ? NULL : cJSON_IsArray(crashes) ? crashes : dumps;
        int total = list ? cJSON_GetArraySize(list) : 0;
        es = calloc((size_t)(total ? total : 1), sizeof *es);
        fsv = calloc((size_t)(total ? total : 1), sizeof *fsv);
        const cJSON *p;
        cJSON_ArrayForEach(p, list) {
            Entry *e = calloc(1, sizeof *e);
            if (!e) goto done;
            if (is_crash) {
                /* 模擬有 dump 的當機：照常經過特徵計算（驅動程式清單可省略） */
                const cJSON *tm = cJSON_GetObjectItemCaseSensitive(p, "time");
                long long code;
                if (!cJSON_IsString(tm) || !settings_parse_time(tm->valuestring, &e->facts.system_time, NULL) ||
                    !ju_parse_int(cJSON_GetObjectItemCaseSensitive(p, "code"), &code)) {
                    tfail(&t, "crashes 每筆需要 time（例如 \"2026-10-19T10:00\"）與 code");
                    free(e);
                    goto done;
                }
                e->facts.code = (uint32_t)code;
                const cJSON *dn = cJSON_GetObjectItemCaseSensitive(p, "dump");
                if (cJSON_IsString(dn)) snprintf(e->facts.path, sizeof e->facts.path, "%s", dn->valuestring);
                else snprintf(e->facts.path, sizeof e->facts.path, "crash-%d", n + 1);
                if (params_from_json(cJSON_GetObjectItemCaseSensitive(p, "params"), e->facts.params)) {
                    tfail(&t, "crashes[].params 必須剛好 4 個");
                    free(e);
                    goto done;
                }
                if (drivers_from_json(p, &e->facts)) {
                    tfail(&t, "crashes[].drivers 每筆需要 name、base、size");
                    dump_free(&e->facts);
                    free(e);
                    goto done;
                }
            } else {
                if (!cJSON_IsString(p)) { tfail(&t, "dumps 內必須是路徑字串"); free(e); goto done; }
                if (!file_exists(p->valuestring)) {
                    printf("SKIP  %s（找不到 %s）\n", t.name, p->valuestring);
                    free(e);
                    rc = 2;
                    goto done;
                }
                if (dump_parse(p->valuestring, &e->facts, err, sizeof err)) {
                    tfail(&t, "%s：%s", p->valuestring, err);
                    free(e);
                    goto done;
                }
            }
            features_compute(&g_ctx.tab, &e->facts, &e->fs);
            es[n++] = e;
        }
        if (n == 0 && !events_only) { tfail(&t, "%s 是空的", is_crash ? "crashes" : "dumps"); goto done; }
        if (n > 1) qsort(es, (size_t)n, sizeof *es, cmp_entry_time);
        if (ev_avail) {
            ev_ok = merge_events(&g_ctx, &el, &es, &n, livej && cJSON_IsTrue(livej));
        }
        ev_state = ev_ok ? EV_OK : ev_avail ? EV_MISMATCH : evlog ? EV_UNAVAILABLE : EV_DISABLED;
        const cJSON *nu = cJSON_GetObjectItemCaseSensitive(doc, "no_user_crashes"), *us;
        const cJSON *want = cJSON_GetObjectItemCaseSensitive(expect, "user_crash_status");
        if (user_crashes_from_json(&t, doc, now, &uc, &uc_status)) goto done;
        user_state = decide_user_state(uc_status, uc.n, nu && cJSON_IsTrue(nu), 1, ev_state);
        if (user_state == US_USED) {
            um = calloc((size_t)uc.n, sizeof *um);
            if (!um) goto done;
            attach_user_crashes(&g_ctx, &uc, ev_ok ? &el : NULL, &es, &n, um);
        }
        if (want && (!um || cJSON_GetArraySize(want) != uc.n)) tfail(&t, "expect.user_crash_status 的筆數不符，或補登沒有被使用");
        int ui = 0;
        if (um && !t.failed) cJSON_ArrayForEach(us, want) {
            const char *got = crashes_status_name(um[ui++].status);
            if (!cJSON_IsString(us) || strcmp(us->valuestring, got)) tfail(&t, "第 %d 筆補登的狀態預期 %s，實際為 %s", ui, cJSON_IsString(us) ? us->valuestring : "?", got);
        }
        if (n > total) {
            const FeatureSet **tmp = realloc(fsv, (size_t)n * sizeof *fsv);
            if (!tmp) goto done;
            fsv = tmp;
        }
        if (n == 0) { tfail(&t, "events 是空的"); goto done; }
        for (int i = 0; i < n; i++) {
            fsv[i] = &es[i]->fs;
            diag_apply(&d, &g_ctx.rs, fsv[i], SCOPE_SINGLE);
        }
        subject = &es[0]->fs;
        if (n > 1 || is_crash) {
            features_history(fsv, n, &hist);
            if (ev_ok) apply_hardware_features(&g_ctx, &el, first_known_crash(es, n), 0, &hist);
            diag_apply(&d, &g_ctx.rs, &hist, SCOPE_HISTORY);
            subject = &hist;
        }
        if (have_st) {
            /* end_known 預設 true（now 為確定的觀察終點）；false 模擬分析複製出來的資料夾 */
            const cJSON *ek = cJSON_GetObjectItemCaseSensitive(doc, "end_known");
            if (ek && !cJSON_IsBool(ek)) { tfail(&t, "end_known 必須是 true/false"); goto done; }
            Observation obs = { now, ek ? cJSON_IsTrue(ek) : 1, ev_ok, ev_ok ? cov_from : 0, ev_ok ? last_hw_reset(&el, 0) : 0 };
            features_settings(&st, fsv, n, &obs, &sfs);
            diag_apply(&d, &g_ctx.rs, &sfs, SCOPE_SETTINGS);
            subject = &sfs;
            by_scope[FS_SETTINGS] = &sfs;
        }
        by_scope[FS_SINGLE] = &es[0]->fs;
        if (subject == &hist || (subject == &sfs && (n > 1 || is_crash))) by_scope[FS_HISTORY] = &hist;
    } else if (have_st) {
        tfail(&t, "settings 必須搭配 dumps 或 crashes");
        goto done;
    } else if (cJSON_IsObject(facts)) {
        es = calloc(1, sizeof *es);
        es[0] = calloc(1, sizeof **es);
        n = 1;
        if (facts_from_json(facts, &es[0]->facts, err, sizeof err)) { tfail(&t, "%s", err); goto done; }
        features_compute(&g_ctx.tab, &es[0]->facts, &es[0]->fs);
        diag_apply(&d, &g_ctx.rs, &es[0]->fs, SCOPE_SINGLE);
        subject = &es[0]->fs;
    } else if (cJSON_IsObject(features)) {
        if (features_from_json(&direct, features, err, sizeof err)) { tfail(&t, "%s", err); goto done; }
        diag_apply(&d, &g_ctx.rs, &direct, SCOPE_SINGLE);
        diag_apply(&d, &g_ctx.rs, &direct, SCOPE_HISTORY);
        diag_apply(&d, &g_ctx.rs, &direct, SCOPE_SETTINGS);
        subject = &direct;
    } else {
        tfail(&t, "案例需要 dumps、crashes、facts 或 features 其中之一");
        goto done;
    }
    diag_score(&d, &g_ctx.rs);

    /* ---- 檢查期望值 ---- */
    int top[1];
    int ntop = diag_top(&d, &g_ctx.rs, top, 1);
    const char *actual_top = ntop ? g_ctx.rs.causes[top[0]].id : "none";

    const cJSON *tc = cJSON_GetObjectItemCaseSensitive(expect, "top_cause");
    if (cJSON_IsString(tc) && strcmp(tc->valuestring, actual_top) != 0)
        tfail(&t, "第一名原因預期 %s，實際為 %s", tc->valuestring, actual_top);

    const cJSON *sc;
    cJSON_ArrayForEach(sc, cJSON_GetObjectItemCaseSensitive(expect, "scores")) {
        int ci = rules_find_cause(&g_ctx.rs, sc->string);
        long long want;
        if (ci < 0) tfail(&t, "expect.scores 引用不存在的原因 %s", sc->string);
        else if (!ju_parse_int(sc, &want)) tfail(&t, "expect.scores.%s 應為整數", sc->string);
        else if (d.score[ci] != want)
            tfail(&t, "原因 %s 分數預期 %lld，實際為 %d", sc->string, want, d.score[ci]);
    }

    const cJSON *ml = cJSON_GetObjectItemCaseSensitive(expect, "min_level");
    if (cJSON_IsString(ml)) {
        Level want = level_parse(ml->valuestring);
        Level got = ntop ? diag_level(&g_ctx.rs, d.score[top[0]]) : LEVEL_NONE;
        if (want == LEVEL_NONE) tfail(&t, "min_level 必須是 low、medium 或 high");
        else if (got < want)
            tfail(&t, "信心等級預期至少「%s」，實際為「%s」", level_label(want), level_label(got));
    }

    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(expect, "rules_hit")) {
        int ri = cJSON_IsString(r) ? rules_find_rule(&g_ctx.rs, r->valuestring) : -1;
        if (ri < 0) tfail(&t, "rules_hit 引用不存在的規則 %s", cJSON_IsString(r) ? r->valuestring : "?");
        else if (!d.hit[ri]) tfail(&t, "規則 %s 預期命中，實際沒有命中", r->valuestring);
        else covered[ri] = 1;
    }
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(expect, "rules_not_hit")) {
        int ri = cJSON_IsString(r) ? rules_find_rule(&g_ctx.rs, r->valuestring) : -1;
        if (ri < 0) tfail(&t, "rules_not_hit 引用不存在的規則 %s", cJSON_IsString(r) ? r->valuestring : "?");
        else if (d.hit[ri]) tfail(&t, "規則 %s 預期不命中，實際命中了", r->valuestring);
    }

    /* expect.effective：上限群組套用上限與補差額之後的實際貢獻；沒有命中視為 0 */
    const cJSON *ev = cJSON_GetObjectItemCaseSensitive(expect, "effective");
    if (ev && !cJSON_IsObject(ev)) tfail(&t, "expect.effective 必須是物件");
    cJSON_ArrayForEach(r, ev) {
        int ri = rules_find_rule(&g_ctx.rs, r->string);
        long long want;
        if (ri < 0) tfail(&t, "expect.effective 引用不存在的規則 %s", r->string);
        else if (!ju_parse_int(r, &want)) tfail(&t, "expect.effective.%s 應為整數", r->string);
        else if (diag_rule_contrib(&d, &g_ctx.rs, ri) != want)
            tfail(&t, "規則 %s 實際貢獻預期 %lld，實際為 %d", r->string, want, diag_rule_contrib(&d, &g_ctx.rs, ri));
    }

    const cJSON *ef = cJSON_GetObjectItemCaseSensitive(expect, "features");
    if (ef && subject) check_features(&t, ef, by_scope, subject);

    const cJSON *er = cJSON_GetObjectItemCaseSensitive(expect, "report");
    if (er) {
        if (n == 0) {
            tfail(&t, "expect.report 需要 dumps、crashes 或 events（live）");
        } else {
            /* 依案例資料組出和實際執行相同的分析狀態；權限固定為一般權限，結果不因電腦而不同 */
            const cJSON *ek = cJSON_GetObjectItemCaseSensitive(doc, "end_known");
            const cJSON *du = cJSON_GetObjectItemCaseSensitive(doc, "dumps_unreadable");
            long long unread = 0;
            if (du && !ju_parse_int(du, &unread)) { tfail(&t, "dumps_unreadable 應為整數"); goto done; }
            Analysis a;
            memset(&a, 0, sizeof a);
            a.es = es;
            a.n = n;
            a.folder = 1;
            a.st = &st;
            a.have_settings = have_st;
            a.st_status = have_st ? SETTINGS_OK : SETTINGS_MISSING;
            a.now = now ? now : es[n - 1]->facts.system_time;
            a.ev = &el;
            a.cov_from = cov_from;
            a.dumps_unreadable = (int)unread;
            a.ev_state = ev_state;
            a.uc = &uc;
            a.um = um;
            a.user_state = user_state;
            if (a.ev_state == EV_UNAVAILABLE && !el.err[0]) snprintf(el.err, sizeof el.err, "測試案例模擬讀不到");
            a.end_known = have_st && (ek ? cJSON_IsTrue(ek) : 1);
            a.end_basis = ev_ok ? END_EVENTLOG : a.end_known ? END_LIVE : END_SYS_UNAVAILABLE;
            a.event_only_mode = count_event_only(es, n) == n;
            snprintf(a.source, sizeof a.source, "測試案例 %s", ju_basename(path));
            check_report(&t, er, &a, &d);
        }
    }

    if (!t.failed) printf("PASS  %s\n", t.name);
    rc = t.failed ? 1 : 0;

done:
    if (t.failed) rc = 1;
    for (int i = 0; i < n; i++) { dump_free(&es[i]->facts); free(es[i]); }
    free(es);
    free(fsv);
    settings_free(&st);
    crashes_free(&uc);
    free(um);
    eventlog_free(&el);
    cJSON_Delete(doc);
    return rc;
}

static int run_tests(const char *dir)
{
    int nfiles;
    char **files = list_files(dir, "*.json", &nfiles);
    if (nfiles == 0) { fprintf(stderr, "%s 裡沒有測試案例\n", dir); return 1; }

    int covered[MAX_RULES] = { 0 };
    int pass = 0, fail = 0, skip = 0;
    for (int i = 0; i < nfiles; i++) {
        int rc = run_case(files[i], covered);
        if (rc == 0) pass++;
        else if (rc == 1) fail++;
        else skip++;
    }
    free_list(files, nfiles);

    for (int r = 0; r < g_ctx.rs.nrule; r++) {
        if (covered[r]) continue;
        printf("FAIL  覆蓋率：規則 %s 沒有任何通過的測試案例驗證它會命中\n", g_ctx.rs.rules[r].id);
        fail++;
    }

    printf("\n%d/%d 通過", pass, pass + fail);
    if (skip) printf("（%d 個案例因缺少樣本 dump 而略過）", skip);
    printf("\n");
    return fail ? 1 : 0;
}

/* ---------------- main ---------------- */


static void usage(FILE *out, const char *prog)
{
    fprintf(out,
            "用法：\n"
            "  %s                             一鍵產生報告（等同 %s report）\n"
            "  %s report [資料夾] [--out <資料夾或檔名>] [--anonymize] [--no-open]\n"
            "                                 產生診斷報告（完整 HTML＋去識別化的論壇貼文版），預設分析系統 Minidump 資料夾\n"
            "  %s [選項] <dmp 檔或資料夾>   診斷\n"
            "  %s --test <案例資料夾>        執行回歸測試\n"
            "  %s --check                     只檢查規則檔\n"
            "  %s settings add [--at <時間>] 一問一答新增一筆設定紀錄\n"
            "  %s settings list               列出設定紀錄\n"
            "  %s settings migrate [--dry-run] 把 extra 中的 PBO Limits 等搬到新欄位（先預覽、寫入前備份）\n"
            "  %s crashes add                 補登一次藍屏（dump、事件紀錄和錯誤報告都沒有的當機）\n"
            "  %s crashes list                列出補登的藍屏\n"
            "  %s crashes remove <編號>       刪除一筆補登（寫入前備份）\n"
            "  %s --help                      顯示這份說明\n"
            "選項：--verbose  --strict  --lang <zh-TW|en>  --rules <資料夾>  --rules-file <檔案>\n"
            "      --settings <檔案>  --timeline  --no-events\n"
            "      --crashes <檔案>  --no-user-crashes\n"
            "設定紀錄與補登的位置：程式旁已有 settings.json 或 crashes.json 時用程式旁的，否則用 %%LOCALAPPDATA%%\\BlueScreenSavior\\\n",
            prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog);
}

/* 從檔案總管雙擊啟動時（主控台只屬於本程式），結束前等使用者按 Enter，避免視窗一閃就關 */
static void pause_if_double_clicked(void)
{
    DWORD ids[2];
    if (GetConsoleProcessList(ids, 2) == 1) {
        printf("\n按 Enter 關閉…");
        fflush(stdout);
        getchar();
    }
}

static int real_main(int argc, char **argv)
{
    char settings_path[U8_PATH_MAX + 16];
    default_settings_path(settings_path, sizeof settings_path);
    if (argc >= 2 && strcmp(argv[1], "settings") == 0)
        return settings_cli_main(argc - 1, argv + 1, settings_path);
    char crashes_path[U8_PATH_MAX + 16];
    default_crashes_path(crashes_path, sizeof crashes_path);
    if (argc >= 2 && strcmp(argv[1], "crashes") == 0)
        return crashes_cli_main(argc - 1, argv + 1, crashes_path);

    int strict = 0, check = 0, timeline = 0, report = argc == 1, help = 0;
    ReportOpts ropt = { 0 };
    int first = 1;
    if (argc >= 2 && strcmp(argv[1], "report") == 0) { report = 1; first = 2; }
    const char *test_dir = NULL, *target = NULL, *rules_dir_arg = NULL, *rules_file_arg = NULL;
    for (int i = first; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--verbose") == 0) g_verbose = 1;
        else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0 || strcmp(a, "/?") == 0) help = 1;
        else if (strcmp(a, "--strict") == 0) strict = 1;
        else if (!report && strcmp(a, "--check") == 0) check = 1;
        else if (!report && strcmp(a, "--timeline") == 0) timeline = 1;
        else if (strcmp(a, "--no-events") == 0) g_ctx.no_events = 1;
        else if (strcmp(a, "--no-user-crashes") == 0) g_ctx.no_user_crashes = 1;
        else if (strcmp(a, "--crashes") == 0 && i + 1 < argc)
            snprintf(crashes_path, sizeof crashes_path, "%s", argv[++i]);
        else if (!report && strcmp(a, "--test") == 0 && i + 1 < argc) test_dir = argv[++i];
        else if (report && strcmp(a, "--out") == 0 && i + 1 < argc) ropt.out = argv[++i];
        else if (report && strcmp(a, "--anonymize") == 0) ropt.anonymize = 1;
        else if (report && strcmp(a, "--no-open") == 0) ropt.no_open = 1;
        else if (strcmp(a, "--lang") == 0 && i + 1 < argc) ju_set_lang(argv[++i]);
        else if (strcmp(a, "--rules") == 0 && i + 1 < argc) rules_dir_arg = argv[++i];
        else if (strcmp(a, "--rules-file") == 0 && i + 1 < argc) rules_file_arg = argv[++i];
        else if (strcmp(a, "--settings") == 0 && i + 1 < argc)
            snprintf(settings_path, sizeof settings_path, "%s", argv[++i]);
        else if (a[0] == '-' && a[1] == '-') { usage(stderr, argv[0]); return 1; }
        else target = a;
    }
    if (help) { usage(stdout, argv[0]); return 0; }
    if (!report && !target && !test_dir && !check) { usage(stderr, argv[0]); return 1; }
    if (test_dir) strict = 1;

    char rules_dir[U8_PATH_MAX], causes_path[U8_PATH_MAX + 16], rules_path[U8_PATH_MAX + 16];
    if (rules_dir_arg) snprintf(rules_dir, sizeof rules_dir, "%s", rules_dir_arg);
    else default_rules_dir(rules_dir, sizeof rules_dir);
    snprintf(causes_path, sizeof causes_path, "%s\\causes.json", rules_dir);
    if (rules_file_arg) snprintf(rules_path, sizeof rules_path, "%s", rules_file_arg);
    else snprintf(rules_path, sizeof rules_path, "%s\\rules.json", rules_dir);

    int errors = 0;
    if (features_load_tables(&g_ctx.tab, rules_dir, &errors) ||
        rules_load(&g_ctx.rs, causes_path, rules_path, &errors)) {
        fprintf(stderr, "無法載入規則資料（%s），停止\n", rules_dir);
        return 2;
    }
    if (strict && errors) {
        fprintf(stderr, "嚴格模式：規則資料有 %d 個錯誤，停止\n", errors);
        return 2;
    }

    int rc;
    if (check) {
        printf("規則檢查%s：%d 條規則、%d 個原因、%d 個 bug check、%d 個內建模組\n",
               errors ? "有警告" : "通過", g_ctx.rs.nrule, g_ctx.rs.ncause, g_ctx.tab.nbc, g_ctx.tab.nos);
        rc = errors ? 2 : 0;
    } else if (test_dir) {
        rc = run_tests(test_dir);
    } else {
        int serr = 0;
        g_ctx.now = settings_now(0);
        g_ctx.settings_status = settings_load(settings_path, &g_ctx.settings, &serr);
        if (g_ctx.settings_status == SETTINGS_INVALID) {
            if (strict) {
                fprintf(stderr, "嚴格模式：設定紀錄有錯誤，停止\n");
                rules_free(&g_ctx.rs);
                features_free_tables(&g_ctx.tab);
                return 2;
            }
            fprintf(stderr, "設定紀錄有錯誤，這次診斷不使用設定紀錄（請修正 %s）\n\n", settings_path);
        }
        g_ctx.have_settings = g_ctx.settings_status == SETTINGS_OK && g_ctx.settings.n > 0;
        g_ctx.crashes_status = crashes_load(crashes_path, g_ctx.now, &g_ctx.crashes, &serr);
        if (g_ctx.crashes_status == CRASHES_INVALID) {
            if (strict) {
                fprintf(stderr, "嚴格模式：補登藍屏的紀錄有錯誤，停止\n");
                settings_free(&g_ctx.settings);
                rules_free(&g_ctx.rs);
                features_free_tables(&g_ctx.tab);
                return 2;
            }
            fprintf(stderr, "補登藍屏的紀錄有錯誤，這次診斷不使用任何補登（請修正 %s）\n\n", crashes_path);
        }
        rc = report ? run_report(target, &ropt) : run_diagnose(target, timeline);
        settings_free(&g_ctx.settings);
        crashes_free(&g_ctx.crashes);
    }

    rules_free(&g_ctx.rs);
    features_free_tables(&g_ctx.tab);
    return rc;
}

int wmain(int argc, wchar_t **wargv)
{
    SetConsoleOutputCP(CP_UTF8);
    char **argv = u8_args(argc, wargv);   /* 參數一律轉成 UTF-8，路徑才不受系統字碼頁限制 */
    if (!argv) return 1;
    int rc = real_main(argc, argv);
    pause_if_double_clicked();
    return rc;
}
