/*
 * settings_edit_test.c — 設定紀錄存檔（settings_edit.c）的自動測試，由 run_tests.bat 執行
 *
 *   settings_edit_test.exe <工作資料夾> <edit_base.json> <bad_settings.json>
 *
 * 只在工作資料夾內操作測試檔的副本。輸出 PASS／FAIL（ASCII），有失敗時結束碼為 1。
 */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jsonutil.h"
#include "settings.h"
#include "settings_edit.h"

#define PBUF (MAX_PATH * 2)

static int g_fail;
static char g_dir[MAX_PATH], g_base[MAX_PATH], g_bad[MAX_PATH];

#define CHECK(cond, name)                                                        \
    do {                                                                         \
        if (cond) printf("PASS  settings save: %s\n", name);                     \
        else { printf("FAIL  settings save: %s\n", name); g_fail = 1; }         \
    } while (0)

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b) { b[fread(b, 1, (size_t)n, f)] = 0; if (len) *len = (size_t)n; }
    fclose(f);
    return b;
}

static int same_file(const char *a, const char *b)
{
    size_t na, nb;
    char *x = slurp(a, &na), *y = slurp(b, &nb);
    int r = x && y && na == nb && memcmp(x, y, na) == 0;
    free(x);
    free(y);
    return r;
}

static int exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

/* 測試檔的副本：<dir>\<name>.json */
static void fresh(const char *name, const char *src, char *out, size_t outsz)
{
    snprintf(out, outsz, "%s\\%s.json", g_dir, name);
    CopyFileA(src, out, FALSE);
}

static int count_backups(const char *path)
{
    char pat[MAX_PATH + 16];
    snprintf(pat, sizeof pat, "%s.bak-*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n++; while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

/* 模擬設定頁：把檢視資料原樣轉成編輯請求 */
static cJSON *req_from_view(const char *path)
{
    cJSON *v = settings_view_json(path);
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "base", cJSON_GetObjectItem(v, "hash")->valuestring);
    cJSON_AddBoolToObject(req, "confirm", 0);
    cJSON *rows = cJSON_AddArrayToObject(req, "snapshots");
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItem(v, "snapshots")) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddNumberToObject(r, "extra_src", cJSON_GetObjectItem(s, "src")->valueint);
        const char *keys[] = { "applied_at", "label", "note", "bios_version", "date_precision", "event" };
        for (int k = 0; k < 6; k++)
            cJSON_AddStringToObject(r, keys[k], cJSON_GetObjectItem(s, keys[k])->valuestring);
        cJSON_AddItemToObject(r, "values", cJSON_Duplicate(cJSON_GetObjectItem(s, "values"), 1));
        cJSON_AddItemToArray(rows, r);
    }
    cJSON_Delete(v);
    return req;
}

static cJSON *row(cJSON *req, int i) { return cJSON_GetArrayItem(cJSON_GetObjectItem(req, "snapshots"), i); }

static void set_value(cJSON *req, int i, const char *id, const char *text)
{
    cJSON *vals = cJSON_GetObjectItem(row(req, i), "values");
    cJSON_DeleteItemFromObject(vals, id);
    cJSON_AddStringToObject(vals, id, text);
}

static void set_confirm(cJSON *req, int on) { cJSON_ReplaceItemInObject(req, "confirm", cJSON_CreateBool(on)); }

static int msgs_contain(const SetMsgs *m, const char *needle)
{
    for (int i = 0; i < m->nerr; i++) if (strstr(m->err[i], needle)) return 1;
    for (int i = 0; i < m->nwarn; i++) if (strstr(m->warn[i], needle)) return 1;
    return 0;
}

static SaveStatus apply(const char *path, cJSON *req, int dry, SaveResult *res)
{
    SaveStatus s = settings_apply_edit(path, req, dry, res, NULL);
    return s;
}

/* 從存好的檔案取出第 i 筆快照 */
static cJSON *g_loaded;
static const cJSON *loaded_snap(const char *path, int i)
{
    char err[256];
    cJSON_Delete(g_loaded);
    g_loaded = ju_load_file(path, err, sizeof err);
    return cJSON_GetArrayItem(cJSON_GetObjectItem(g_loaded, "snapshots"), i);
}

static const char *str_at(const cJSON *o, const char *a, const char *b)
{
    const cJSON *x = cJSON_GetObjectItem(o, a);
    if (b) x = cJSON_GetObjectItem(x, b);
    return cJSON_IsString(x) ? x->valuestring : NULL;
}

static void test_fields(void)
{
    cJSON *f = settings_fields_json();
    const cJSON *arr = cJSON_GetObjectItem(f, "fields");
    int n = cJSON_GetArraySize(arr), all = n == SF_COUNT;
    for (int k = 0; k < SF_COUNT && all; k++) {
        char id[64];
        snprintf(id, sizeof id, "%s.%s", SET_GROUP_KEY[SET_FIELDS[k].group], SET_FIELDS[k].key);
        int hits = 0;
        const cJSON *e;
        cJSON_ArrayForEach(e, arr) if (strcmp(cJSON_GetObjectItem(e, "id")->valuestring, id) == 0) hits++;
        if (hits != 1) all = 0;
    }
    CHECK(all, "field definitions list every SET_FIELDS entry exactly once");
    cJSON_Delete(f);
}

static void test_view(void)
{
    char p[PBUF];
    fresh("view", g_base, p, sizeof p);
    cJSON *v = settings_view_json(p);
    const cJSON *snaps = cJSON_GetObjectItem(v, "snapshots");
    const cJSON *s2 = cJSON_GetArrayItem(snaps, 1);
    CHECK(strcmp(cJSON_GetObjectItem(v, "status")->valuestring, "ok") == 0 && cJSON_GetArraySize(snaps) == 2,
          "view data loads the test file");
    CHECK(s2 && strstr(cJSON_GetObjectItem(s2, "diff")->valuestring, "freq 3200") &&
          strstr(cJSON_GetObjectItem(s2, "extra_text")->valuestring, "pbo_setup"),
          "view data has the diff to the previous snapshot and the extra text");
    cJSON_Delete(v);
}

static void test_modify_keeps_extra(void)
{
    char p[PBUF], orig[PBUF];
    fresh("modify", g_base, p, sizeof p);
    fresh("modify-orig", g_base, orig, sizeof orig);
    const cJSON *before = loaded_snap(p, 1);
    char *pbo_setup = _strdup(str_at(before, "extra", "pbo_setup")), *memo = _strdup(str_at(before, "extra", "memo"));

    cJSON *req = req_from_view(p);
    SaveResult r;
    set_value(req, 1, "cpu.pbo_limits", "motherboard");
    cJSON_ReplaceItemInObject(row(req, 1), "note", cJSON_CreateString("改成 Motherboard（中文備註）"));
    SaveStatus st = apply(p, req, 0, &r);
    CHECK(st == SE_OK, "valid edit is written");
    const cJSON *after = loaded_snap(p, 1);
    CHECK(str_at(after, "cpu", "pbo_limits") && strcmp(str_at(after, "cpu", "pbo_limits"), "motherboard") == 0 &&
          strcmp(str_at(after, "note", NULL), "改成 Motherboard（中文備註）") == 0,
          "written file has the new value and the new note");
    CHECK(str_at(after, "extra", "pbo_setup") && strcmp(str_at(after, "extra", "pbo_setup"), pbo_setup) == 0 &&
          strcmp(str_at(after, "extra", "memo"), memo) == 0,
          "extra.pbo_setup and extra.memo are unchanged");
    CHECK(str_at(g_loaded, "_note", NULL) && strstr(str_at(g_loaded, "_note", NULL), "_note"), "top-level _note is kept");
    CHECK(r.backup[0] && same_file(r.backup, orig), "backup holds the original file byte for byte");
    char tmp[PBUF + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    CHECK(!exists(tmp), "no temporary file is left behind");

    /* 同一分鐘再存一次：不同名稱的備份，第一個備份不變 */
    char first[sizeof r.backup];
    snprintf(first, sizeof first, "%s", r.backup);
    save_result_free(&r);
    cJSON_Delete(req);
    req = req_from_view(p);
    cJSON_ReplaceItemInObject(row(req, 0), "label", cJSON_CreateString("預設（改名）"));
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && r.backup[0] && strcmp(r.backup, first) != 0 && count_backups(p) == 2,
          "second save makes a second backup with a different name");
    CHECK(same_file(first, orig), "first backup is not overwritten");
    save_result_free(&r);
    cJSON_Delete(req);
    free(pbo_setup);
    free(memo);
}

static void test_backup_name_taken(void)
{
    char p[PBUF], decoy[PBUF + 64];
    fresh("decoy", g_base, p, sizeof p);
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(decoy, sizeof decoy, "%s.bak-%04d%02d%02d-%02d%02d", p, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    FILE *f = fopen(decoy, "wb");
    fputs("DECOY", f);
    fclose(f);
    cJSON *req = req_from_view(p);
    set_value(req, 1, "ram.tcl", "16");
    SaveResult r;
    SaveStatus st = apply(p, req, 0, &r);
    size_t n;
    char *d = slurp(decoy, &n);
    CHECK(st == SE_OK && strcmp(r.backup, decoy) != 0 && d && strcmp(d, "DECOY") == 0,
          "existing backup with the same name is not overwritten");
    free(d);
    save_result_free(&r);
    cJSON_Delete(req);
}

static void expect_invalid(const char *name, const char *id, const char *text, const char *needle)
{
    char p[PBUF], orig[PBUF], label[160];
    fresh(name, g_base, p, sizeof p);
    snprintf(orig, sizeof orig, "%s", g_base);
    cJSON *req = req_from_view(p);
    set_value(req, 1, id, text);
    SaveResult r;
    SaveStatus st = apply(p, req, 0, &r);
    snprintf(label, sizeof label, "%s = \"%s\" is rejected and names the field", id, text);
    CHECK(st == SE_INVALID && msgs_contain(&r.msgs, needle), label);
    snprintf(label, sizeof label, "%s = \"%s\": file unchanged and no backup", id, text);
    CHECK(same_file(p, orig) && count_backups(p) == 0, label);
    save_result_free(&r);
    cJSON_Delete(req);
}

/* 欄位說明寫「0 或 disabled 表示關閉」：和 settings add 一樣接受 disabled，存成 0 */
static void test_boost_disabled(void)
{
    char p[PBUF];
    fresh("boost", g_base, p, sizeof p);
    cJSON *req = req_from_view(p);
    set_value(req, 1, "cpu.boost_override", "Disabled");
    SaveResult r;
    SaveStatus st = apply(p, req, 0, &r);
    const cJSON *bo = cJSON_GetObjectItem(cJSON_GetObjectItem(loaded_snap(p, 1), "cpu"), "boost_override");
    CHECK(st == SE_OK && cJSON_IsNumber(bo) && bo->valueint == 0, "boost_override \"disabled\" is saved as 0");
    save_result_free(&r);
    cJSON_Delete(req);
}

static void test_warnings_need_confirm(void)
{
    char p[PBUF];
    fresh("warn", g_base, p, sizeof p);
    cJSON *req = req_from_view(p);
    set_value(req, 1, "ram.freq", "20000");
    SaveResult r;
    SaveStatus st = apply(p, req, 0, &r);
    CHECK(st == SE_NEED_CONFIRM && r.msgs.nwarn > 0 && same_file(p, g_base) && count_backups(p) == 0,
          "out-of-range value needs confirmation; file unchanged until confirmed");
    save_result_free(&r);
    set_confirm(req, 1);
    st = apply(p, req, 0, &r);
    const cJSON *s = loaded_snap(p, 1);
    const cJSON *fq = cJSON_GetObjectItem(cJSON_GetObjectItem(s, "ram"), "freq");
    CHECK(st == SE_OK && fq && fq->valueint == 20000 && count_backups(p) == 1, "confirmed save writes the value");
    save_result_free(&r);
    cJSON_Delete(req);
}

static void test_conflict(void)
{
    char p[PBUF];
    fresh("conflict", g_base, p, sizeof p);
    cJSON *req = req_from_view(p);
    FILE *f = fopen(p, "ab");   /* 其他程式改了檔案 */
    fputs(" ", f);
    fclose(f);
    char snap[PBUF];
    fresh("conflict-after", p, snap, sizeof snap);
    set_value(req, 1, "ram.tcl", "16");
    SaveResult r;
    SaveStatus st = apply(p, req, 0, &r);
    CHECK(st == SE_CONFLICT && same_file(p, snap) && count_backups(p) == 0, "file changed after loading: save refused");
    save_result_free(&r);
    cJSON_Delete(req);
}

static void test_disk_invalid(void)
{
    char p[PBUF];
    fresh("bad", g_bad, p, sizeof p);
    cJSON *v = settings_view_json(p);
    const cJSON *errs = cJSON_GetObjectItem(v, "errors");
    int named = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, errs) if (strstr(e->valuestring, "tCL")) named = 1;
    CHECK(strcmp(cJSON_GetObjectItem(v, "status")->valuestring, "invalid") == 0 && named,
          "invalid file: view reports the error and the field name");
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "base", cJSON_GetObjectItem(v, "hash")->valuestring);
    cJSON_AddArrayToObject(req, "snapshots");
    SaveResult r;
    SaveStatus st = apply(p, req, 0, &r);
    CHECK(st == SE_DISK_INVALID && same_file(p, g_bad) && count_backups(p) == 0, "invalid file: save refused, file unchanged");
    save_result_free(&r);
    cJSON_Delete(req);
    cJSON_Delete(v);
}

static void test_add_and_delete(void)
{
    char p[PBUF];
    fresh("add", g_base, p, sizeof p);
    cJSON *req = req_from_view(p);
    /* 新增：帶入上一筆（含 extra 來源），只把 boost_override 改成 0 */
    cJSON *nr = cJSON_Duplicate(row(req, 1), 1);
    cJSON_ReplaceItemInObject(nr, "applied_at", cJSON_CreateString("2026-12-01T10:00"));
    cJSON_ReplaceItemInObject(nr, "label", cJSON_CreateString("關掉 Boost Override"));
    cJSON_ReplaceItemInObject(nr, "note", cJSON_CreateString(""));
    cJSON_AddItemToArray(cJSON_GetObjectItem(req, "snapshots"), nr);
    set_value(req, 2, "cpu.boost_override", "0");
    SaveResult r;
    cJSON *preview = NULL;
    SaveStatus st = settings_apply_edit(p, req, 1, &r, &preview);
    const cJSON *pv = cJSON_GetArrayItem(preview, 2);
    CHECK(st == SE_OK && pv && strstr(cJSON_GetObjectItem(pv, "diff")->valuestring, "boost_override 100") &&
          same_file(p, g_base),
          "dry run returns the diff of the new snapshot and writes nothing");
    cJSON_Delete(preview);
    save_result_free(&r);
    st = apply(p, req, 0, &r);
    const cJSON *s3 = loaded_snap(p, 2);
    const cJSON *bo = cJSON_GetObjectItem(cJSON_GetObjectItem(s3, "cpu"), "boost_override");
    const cJSON *fq = cJSON_GetObjectItem(cJSON_GetObjectItem(s3, "ram"), "freq");
    CHECK(st == SE_OK && cJSON_GetArraySize(cJSON_GetObjectItem(g_loaded, "snapshots")) == 3 && bo && bo->valueint == 0 &&
          fq && fq->valueint == 3466 && str_at(s3, "extra", "pbo_setup") && !cJSON_GetObjectItem(s3, "note"),
          "new snapshot: boost_override 0, other fields and extra carried over");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 刪除第一筆 */
    req = req_from_view(p);
    cJSON_DeleteItemFromArray(cJSON_GetObjectItem(req, "snapshots"), 0);
    st = apply(p, req, 0, &r);
    const cJSON *first = loaded_snap(p, 0);
    CHECK(st == SE_OK && cJSON_GetArraySize(cJSON_GetObjectItem(g_loaded, "snapshots")) == 2 &&
          strcmp(str_at(first, "label", NULL), "超頻") == 0 && count_backups(p) == 2,
          "deleting a snapshot removes only that snapshot");
    save_result_free(&r);
    cJSON_Delete(req);
}

/* 每核心 CO 的陣列文字，例如 "[-25,-20,null,-15]"；沒有欄位時為 NULL（呼叫端 free） */
static char *co_of(const char *path, int i)
{
    const cJSON *c = cJSON_GetObjectItem(cJSON_GetObjectItem(loaded_snap(path, i), "cpu"), "co_per_core");
    return c ? cJSON_PrintUnformatted(c) : NULL;
}

static int co_is(const char *path, int i, const char *want)
{
    char *t = co_of(path, i);
    int r = t ? want && strcmp(t, want) == 0 : !want;
    free(t);
    return r;
}

static void test_co_per_core(void)
{
    char p[PBUF], prev[PBUF];
    SaveResult r;
    fresh("co", g_base, p, sizeof p);

    /* 兩欄同時有值：擋下，檔案不變 */
    cJSON *req = req_from_view(p);
    cJSON *nr = cJSON_Duplicate(row(req, 1), 1);
    cJSON_ReplaceItemInObject(nr, "applied_at", cJSON_CreateString("2026-12-01T10:00"));
    cJSON_AddItemToArray(cJSON_GetObjectItem(req, "snapshots"), nr);
    set_value(req, 2, "cpu.co_per_core", "-25, -20,?,-15");
    SaveStatus st = apply(p, req, 0, &r);
    CHECK(st == SE_INVALID && msgs_contain(&r.msgs, "cpu.co_all_core") && msgs_contain(&r.msgs, "cpu.co_per_core") &&
          same_file(p, g_base) && count_backups(p) == 0, "both CO fields: rejected, file unchanged, no backup");
    save_result_free(&r);

    /* 新增（清空全核） */
    set_value(req, 2, "cpu.co_all_core", "");
    cJSON *preview = NULL;
    st = settings_apply_edit(p, req, 1, &r, &preview);
    const cJSON *pv = cJSON_GetArrayItem(preview, 2);
    CHECK(st == SE_OK && pv && strstr(cJSON_GetObjectItem(pv, "diff")->valuestring, "co_all_core -15→co_per_core 最低 -25") &&
          same_file(p, g_base), "per-core dry run shows the all-core to per-core summary and writes nothing");
    cJSON_Delete(preview);
    save_result_free(&r);
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && co_is(p, 2, "[-25,-20,null,-15]") &&
          !cJSON_GetObjectItem(cJSON_GetObjectItem(loaded_snap(p, 2), "cpu"), "co_all_core") &&
          str_at(loaded_snap(p, 2), "extra", "pbo_setup") && same_file(r.backup, g_base),
          "per-core add: array with null written, extra kept, backup made");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 修改：檢視資料再送回，未知核心仍是 null */
    fresh("co-prev", p, prev, sizeof prev);
    req = req_from_view(p);
    const cJSON *vv = cJSON_GetObjectItem(cJSON_GetObjectItem(row(req, 2), "values"), "cpu.co_per_core");
    CHECK(vv && strcmp(vv->valuestring, "-25,-20,?,-15") == 0, "per-core view text uses ? for unknown cores");
    set_value(req, 2, "cpu.co_per_core", "-20,-20,,-15");
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && co_is(p, 2, "[-20,-20,null,-15]") && same_file(r.backup, prev),
          "per-core modify: new array written, backup is the previous file");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 載入後被外部修改 */
    req = req_from_view(p);
    FILE *f = fopen(p, "ab");
    fputs(" ", f);
    fclose(f);
    fresh("co-ext", p, prev, sizeof prev);
    set_value(req, 2, "cpu.co_per_core", "-1,-1");
    int nb = count_backups(p);
    st = apply(p, req, 0, &r);
    CHECK(st == SE_CONFLICT && same_file(p, prev) && count_backups(p) == nb, "per-core edit after an outside change: save refused");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 刪除 */
    req = req_from_view(p);
    cJSON_DeleteItemFromArray(cJSON_GetObjectItem(req, "snapshots"), 2);
    st = apply(p, req, 0, &r);
    loaded_snap(p, 0);
    CHECK(st == SE_OK && cJSON_GetArraySize(cJSON_GetObjectItem(g_loaded, "snapshots")) == 2 && co_is(p, 1, NULL) &&
          count_backups(p) == nb + 1, "per-core delete: only that snapshot removed, backup made");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 64 核不可截斷 */
    char lt[512] = "";
    for (int i = 0; i < CO_CORES_MAX; i++) strcat(lt, i ? ",-30" : "-30");
    req = req_from_view(p);
    set_value(req, 1, "cpu.co_all_core", "");
    set_value(req, 1, "cpu.co_per_core", lt);
    st = apply(p, req, 0, &r);
    const cJSON *c64 = cJSON_GetObjectItem(cJSON_GetObjectItem(loaded_snap(p, 1), "cpu"), "co_per_core");
    CHECK(st == SE_OK && cJSON_GetArraySize(c64) == CO_CORES_MAX && cJSON_GetArrayItem(c64, 63)->valueint == -30,
          "64 cores are saved without truncation");
    save_result_free(&r);
    cJSON_Delete(req);
    req = req_from_view(p);
    vv = cJSON_GetObjectItem(cJSON_GetObjectItem(row(req, 1), "values"), "cpu.co_per_core");
    CHECK(vv && strcmp(vv->valuestring, lt) == 0, "64 cores are shown in full on the page");
    cJSON_Delete(req);
}

static int summary_is(const char *text, int limits, const char *state, const char *want)
{
    long long mild = -10, strong = -25;
    cJSON *o = settings_co_summary(text, limits ? &mild : NULL, limits ? &strong : NULL);
    const char *s = cJSON_GetObjectItem(o, "state")->valuestring, *t = cJSON_GetObjectItem(o, "text")->valuestring;
    int r = strcmp(s, state) == 0 && (want ? strcmp(t, want) == 0 : t[0] != 0);
    if (!r) printf("      got %s: %s\n", s, t);
    cJSON_Delete(o);
    return r;
}

static void test_co_summary(void)
{
    CHECK(summary_is("-25,-20,?,-5", 1, "ok", "4 核，最低 -25，≤ -10 有 2 核，≤ -25 有 1 核，未知 1 核"), "per-core summary counts");
    CHECK(summary_is("-25,-20,?,-5", 0, "ok", "4 核，最低 -25，未知 1 核"), "per-core summary without rule limits");
    CHECK(summary_is("  ", 1, "empty", ""), "per-core summary of an empty field");
    CHECK(summary_is("?,?", 1, "ok", "2 核，未知 2 核"), "per-core summary with no known core");
    CHECK(summary_is("-20,-15,", 1, "error", NULL) && summary_is(",-20", 1, "error", NULL) && summary_is("-20.5,0", 1, "error", NULL) &&
          summary_is("-20-25", 1, "error", NULL) && summary_is("-2025,0", 1, "error", NULL) && summary_is("abc", 1, "error", NULL),
          "per-core summary reports blank ends, decimals, missing commas and text");
}

static void set_key(cJSON *req, int i, const char *key, const char *text)
{
    cJSON_ReplaceItemInObject(row(req, i), key, cJSON_CreateString(text));
}

/* 快照的某個欄位是否等於 want；want 為 NULL 表示不應有這個欄位 */
static int snap_is(const char *path, int i, const char *key, const char *want)
{
    const cJSON *s = loaded_snap(path, i);
    const char *v = str_at(s, key, NULL);
    return want ? v && strcmp(v, want) == 0 : !cJSON_GetObjectItem(s, key);
}

/* 日期精度與事件：勾選「只記到月份」、事件下拉 */
static void test_context(void)
{
    char p[PBUF], prev[PBUF];
    SaveResult r;

    cJSON *f = settings_fields_json();
    const cJSON *e0 = cJSON_GetArrayItem(cJSON_GetObjectItem(f, "events"), 0);
    CHECK(e0 && strcmp(str_at(e0, "value", NULL), "bios_update_reset") == 0 && str_at(e0, "label", NULL)[0],
          "event list comes from the core");
    cJSON_Delete(f);

    fresh("ctx", g_base, p, sizeof p);
    char *setup = _strdup(str_at(loaded_snap(p, 1), "extra", "pbo_setup")), *note = _strdup(str_at(loaded_snap(p, 1), "note", NULL));

    /* 沒有新欄位的檔案：存檔不會自己加上 */
    cJSON *req = req_from_view(p);
    set_key(req, 1, "label", "x");
    SaveStatus st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && snap_is(p, 0, "applied_at", "2026-09-01") && snap_is(p, 0, "date_precision", NULL) && snap_is(p, 0, "event", NULL),
          "saving an existing file does not add date_precision or event");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 日期和勾選不一致、未知事件、沒勾選卻只填月份：擋下 */
    static const char *const BAD[][4] = {
        { "2026-09-18", "month", "", "month with day 18" },
        { "2026-09-01T00:00", "month", "", "month with a time" },
        { "2026-09", "", "", "YYYY-MM without the month box" },
        { "2026-09-01", "year", "", "unknown precision" },
        { "2026-09-01", "", "bios_update", "unknown event" },
    };
    fresh("ctx-prev", p, prev, sizeof prev);
    int nb = count_backups(p);
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        char label[120];
        req = req_from_view(p);
        set_key(req, 0, "applied_at", BAD[i][0]);
        set_key(req, 0, "date_precision", BAD[i][1]);
        set_key(req, 0, "event", BAD[i][2]);
        st = apply(p, req, 0, &r);
        snprintf(label, sizeof label, "%s: rejected, file unchanged, no backup", BAD[i][3]);
        CHECK(st == SE_INVALID && r.msgs.nerr && same_file(p, prev) && count_backups(p) == nb, label);
        save_result_free(&r);
        cJSON_Delete(req);
    }

    /* 修改既有快照：勾選只記到月份＋事件 */
    req = req_from_view(p);
    set_key(req, 0, "applied_at", "2026-09");
    set_key(req, 0, "date_precision", "month");
    set_key(req, 0, "event", "bios_update_reset");
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && snap_is(p, 0, "applied_at", "2026-09-01") && snap_is(p, 0, "date_precision", "month") &&
          snap_is(p, 0, "event", "bios_update_reset") && same_file(r.backup, prev), "month box and event are saved, backup is the previous file");
    CHECK(snap_is(p, 1, "date_precision", NULL) && snap_is(p, 1, "event", NULL) && snap_is(p, 1, "note", note) &&
          strcmp(str_at(loaded_snap(p, 1), "extra", "pbo_setup"), setup) == 0, "other snapshot, note and extra are unchanged");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 檢視資料原樣送回：內容不變 */
    fresh("ctx-prev", p, prev, sizeof prev);
    req = req_from_view(p);
    CHECK(strcmp(cJSON_GetObjectItem(row(req, 0), "applied_at")->valuestring, "2026-09") == 0, "view shows the month without a day");
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && same_file(p, prev), "saving the view back keeps both fields and the whole file");
    save_result_free(&r);

    /* 載入後被外部修改 */
    FILE *fp = fopen(p, "ab");
    fputs(" ", fp);
    fclose(fp);
    fresh("ctx-ext", p, prev, sizeof prev);
    nb = count_backups(p);
    set_key(req, 0, "event", "");
    st = apply(p, req, 0, &r);
    CHECK(st == SE_CONFLICT && same_file(p, prev) && count_backups(p) == nb, "context edit after an outside change: save refused");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 取消勾選、填確切日期、事件改為無 */
    req = req_from_view(p);
    set_key(req, 0, "applied_at", "2026-09-18");
    set_key(req, 0, "date_precision", "");
    set_key(req, 0, "event", "");
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && snap_is(p, 0, "applied_at", "2026-09-18") && snap_is(p, 0, "date_precision", NULL) && snap_is(p, 0, "event", NULL) &&
          count_backups(p) == nb + 1, "unchecking removes both fields, backup made");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 新增 month 快照；同一個月另有快照時要先確認 */
    req = req_from_view(p);
    cJSON *nr = cJSON_Duplicate(row(req, 0), 1);
    cJSON_AddItemToArray(cJSON_GetObjectItem(req, "snapshots"), nr);
    set_key(req, 2, "applied_at", "2026-09");
    set_key(req, 2, "date_precision", "month");
    set_key(req, 2, "event", "bios_update_reset");
    nb = count_backups(p);
    st = apply(p, req, 0, &r);
    CHECK(st == SE_NEED_CONFIRM && msgs_contain(&r.msgs, "2026-09") && count_backups(p) == nb, "another snapshot in the same month needs confirmation");
    save_result_free(&r);
    set_confirm(req, 1);
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && snap_is(p, 0, "date_precision", "month") && snap_is(p, 0, "event", "bios_update_reset") &&
          snap_is(p, 1, "applied_at", "2026-09-18") && count_backups(p) == nb + 1, "added month snapshot is written as the earliest of its month");
    save_result_free(&r);
    cJSON_Delete(req);

    /* 明確的 day 原樣保留 */
    req = req_from_view(p);
    set_key(req, 1, "date_precision", "day");
    set_confirm(req, 1);
    st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && snap_is(p, 1, "date_precision", "day"), "explicit day is kept");
    save_result_free(&r);
    cJSON_Delete(req);
    free(setup);
    free(note);
}

static void test_misc(void)
{
    char p[PBUF];
    snprintf(p, sizeof p, "%s\\new-file.json", g_dir);
    cJSON *req = cJSON_Parse("{\"base\":\"missing\",\"snapshots\":[{\"applied_at\":\"2026-12-15T10:00\","
                             "\"values\":{\"ram.freq\":\"3466\",\"cpu.pbo\":\"on\"}}]}");
    SaveResult r;
    SaveStatus st = apply(p, req, 0, &r);
    CHECK(st == SE_OK && exists(p) && !r.backup[0] && count_backups(p) == 0, "no file yet: created without a backup");
    save_result_free(&r);
    cJSON_Delete(req);

    fresh("inject", g_base, p, sizeof p);
    req = req_from_view(p);
    cJSON_AddItemToObject(row(req, 0), "extra", cJSON_Parse("{\"x\":1}"));
    st = apply(p, req, 0, &r);
    loaded_snap(p, 0);
    CHECK(st == SE_OK && !cJSON_GetObjectItem(loaded_snap(p, 0), "extra"), "extra sent by the page is ignored");
    save_result_free(&r);
    cJSON_ReplaceItemInObject(row(req, 0), "extra_src", cJSON_CreateNumber(99));
    cJSON_ReplaceItemInObject(req, "base", cJSON_CreateString(cJSON_GetObjectItem(settings_view_json(p), "hash")->valuestring));
    st = apply(p, req, 0, &r);
    CHECK(st == SE_BAD_REQUEST, "unknown extra_src is rejected");
    save_result_free(&r);
    cJSON_Delete(req);

    fresh("dup", g_base, p, sizeof p);
    req = req_from_view(p);
    cJSON_ReplaceItemInObject(row(req, 1), "applied_at", cJSON_CreateString("2026-09-01"));
    st = apply(p, req, 0, &r);
    CHECK(st == SE_INVALID && same_file(p, g_base), "two snapshots with the same time are rejected");
    save_result_free(&r);
    cJSON_Delete(req);
}

int main(int argc, char **argv)
{
    if (argc != 4) { fprintf(stderr, "usage: settings_edit_test <workdir> <edit_base.json> <bad.json>\n"); return 2; }
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    GetFullPathNameA(argv[2], MAX_PATH, g_base, NULL);
    GetFullPathNameA(argv[3], MAX_PATH, g_bad, NULL);
    CreateDirectoryA(g_dir, NULL);

    test_fields();
    test_view();
    test_modify_keeps_extra();
    test_backup_name_taken();
    expect_invalid("e-auto", "ram.freq", "auto", "ram.freq");
    expect_invalid("e-text", "ram.tcl", "abc", "ram.tcl");
    expect_invalid("e-enum", "cpu.pbo_limits", "maximum", "cpu.pbo_limits");
    expect_invalid("e-ratio", "cpu.ratio", "47.3", "cpu.ratio");
    expect_invalid("e-bool", "gpu.oc", "maybe", "gpu.oc");
    test_boost_disabled();
    test_warnings_need_confirm();
    test_conflict();
    test_disk_invalid();
    expect_invalid("e-co-tail", "cpu.co_per_core", "-20,-15,", "cpu.co_per_core");
    expect_invalid("e-co-dec", "cpu.co_per_core", "-20,-20.5", "cpu.co_per_core");
    expect_invalid("e-co-low", "cpu.co_per_core", "-20,-51", "cpu.co_per_core");
    test_add_and_delete();
    test_co_per_core();
    test_co_summary();
    test_context();
    test_misc();
    cJSON_Delete(g_loaded);
    return g_fail;
}
