/*
 * crashes_test.c — 補登藍屏（crashes.c）的自動測試，由 run_tests.bat 執行
 *
 *   crashes_test.exe <工作資料夾>
 *
 * 只在工作資料夾內寫檔。輸出 PASS／FAIL（ASCII），有失敗時結束碼為 1。
 */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crashes.h"
#include "jsonutil.h"
#include "settings.h"

static int g_fail;
static char g_dir[MAX_PATH];
static uint64_t g_now;

#define CHECK(cond, name)                                                    \
    do {                                                                     \
        if (cond) printf("PASS  user crashes: %s\n", name);                  \
        else { printf("FAIL  user crashes: %s\n", name); g_fail = 1; }       \
    } while (0)

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}

static int backups(const char *path)
{
    char spec[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    int n = 0;
    snprintf(spec, sizeof spec, "%s.bak-*", path);
    HANDLE h = FindFirstFileA(spec, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do n++; while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

static void hash_of(const char *path, char out[32]) { settings_file_hash(path, out, 32); }

static cJSON *req_add(const char *path, const char *code, const char *when, const char *source, int confirm)
{
    char h[32];
    hash_of(path, h);
    cJSON *r = cJSON_CreateObject(), *c = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "base", h);
    cJSON_AddStringToObject(r, "action", "add");
    cJSON_AddBoolToObject(r, "confirm", confirm);
    cJSON_AddStringToObject(c, "code", code);
    cJSON_AddStringToObject(c, "time", when);
    cJSON_AddStringToObject(c, "source", source);
    cJSON_AddStringToObject(c, "reported_module", "  example.sys ");
    cJSON_AddItemToObject(r, "crash", c);
    return r;
}

static SaveStatus run(const char *path, cJSON *req, SaveResult *r)
{
    SaveStatus s = crashes_apply_edit(path, req, g_now, r);
    cJSON_Delete(req);
    return s;
}

/* 內容有格式錯誤，而且訊息包含 want1、want2 */
static void bad(const char *name, const char *entries, const char *want1, const char *want2)
{
    char text[1024];
    snprintf(text, sizeof text, "{\"version\":1,\"crashes\":[%s]}", entries);
    cJSON *d = cJSON_Parse(text);
    SetMsgs m = { 0 };
    UserCrashes u;
    int errs = 0, hit = 0;
    ju_set_sink(setmsgs_sink, &m);
    int rc = crashes_from_json(d, "x", g_now, &u, &errs);
    ju_set_sink(NULL, NULL);
    for (int i = 0; i < m.nerr; i++) hit |= strstr(m.err[i], want1) && strstr(m.err[i], want2);
    CHECK(d && rc && hit && u.n == 0, name);
    crashes_free(&u);
    setmsgs_free(&m);
    cJSON_Delete(d);
}

static void test_codes(void)
{
    uint32_t c = 0;
    CHECK(stopcode_parse("whea uncorrectable error", &c) && c == 0x124, "name with spaces, lower case");
    CHECK(stopcode_parse(" Whea_Uncorrectable  Error ", &c) && c == 0x124, "name with mixed separators");
    CHECK(stopcode_parse("0x124", &c) && c == 0x124, "hex with prefix");
    CHECK(stopcode_parse("0X0000001a", &c) && c == 0x1a, "hex with leading zeros");
    CHECK(stopcode_parse("124", &c) && c == 0x124, "hex without prefix");
    CHECK(!stopcode_parse("WHEA_UNCORECTABLE_EROR", &c), "misspelled name is rejected, not corrected");
    CHECK(!stopcode_parse("", &c) && !stopcode_parse("0x", &c) && !stopcode_parse("0", &c), "empty and zero codes are rejected");
    CHECK(!stopcode_parse("0x1234567890", &c), "code longer than 32 bits is rejected");
    int ok = 1, dup = 0;
    for (int i = 0; i < STOP_CODE_COUNT; i++) {
        ok &= stopcode_parse(STOP_CODES[i].name, &c) && c == STOP_CODES[i].code;
        for (int k = 0; k < i; k++) dup |= STOP_CODES[k].code == STOP_CODES[i].code;
    }
    CHECK(ok && !dup && STOP_CODE_COUNT > 300, "every listed name maps back to its own code");
}

static void test_format(void)
{
    const char *ok = "{\"time\":\"2026-10-05\",\"code\":\"0x124\",\"source\":\"photo\"},";
    char two[600];
#define SECOND(x) (snprintf(two, sizeof two, "%s%s", ok, x), two)
    bad("code without 0x names entry 2", SECOND("{\"time\":\"2026-10-05\",\"code\":\"ABC\",\"source\":\"photo\"}"), " 2 ", "code");
    bad("numeric code", SECOND("{\"time\":\"2026-10-05\",\"code\":292,\"source\":\"photo\"}"), " 2 ", "code");
    bad("bad date", SECOND("{\"time\":\"2026-02-31\",\"code\":\"0x1A\",\"source\":\"photo\"}"), " 2 ", "time");
    bad("month only", SECOND("{\"time\":\"2026-02\",\"code\":\"0x1A\",\"source\":\"photo\"}"), " 2 ", "time");
    bad("future time", SECOND("{\"time\":\"2026-12-02\",\"code\":\"0x1A\",\"source\":\"photo\"}"), " 2 ", "time");
    bad("unknown source", SECOND("{\"time\":\"2026-10-05\",\"code\":\"0x1A\",\"source\":\"guess\"}"), " 2 ", "source");
    bad("missing source", SECOND("{\"time\":\"2026-10-05\",\"code\":\"0x1A\"}"), " 2 ", "source");
    bad("missing time", SECOND("{\"code\":\"0x1A\",\"source\":\"photo\"}"), " 2 ", "time");
    bad("missing code", SECOND("{\"time\":\"2026-10-05\",\"source\":\"photo\"}"), " 2 ", "code");
    bad("unknown field", SECOND("{\"time\":\"2026-10-05\",\"code\":\"0x1A\",\"source\":\"photo\",\"photo\":\"a.jpg\"}"), " 2 ", "photo");
    bad("module is not text", SECOND("{\"time\":\"2026-10-05\",\"code\":\"0x1A\",\"source\":\"photo\",\"reported_module\":1}"), " 2 ", "reported_module");
    bad("entry is not an object", SECOND("5"), " 2 ", "");
}

static void test_save(void)
{
    char p[MAX_PATH + 32], h0[32], h1[32];
    SaveResult r;
    snprintf(p, sizeof p, "%s\\c.json", g_dir);

    CHECK(run(p, req_add(p, "0x124", "2026-10-05 21:30", "memory", 0), &r) == SE_NEED_CONFIRM, "no confirmation: refused");
    CHECK(GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES, "no confirmation: file is not created");
    save_result_free(&r);

    CHECK(run(p, req_add(p, "whea uncorrectable error", "2026-10-05 21:30", "memory", 1), &r) == SE_OK && r.nsnap == 1 && !r.backup[0],
          "first entry creates the file without a backup");
    save_result_free(&r);
    UserCrashes u;
    int errs = 0;
    CHECK(crashes_load(p, g_now, &u, &errs) == CRASHES_OK && u.n == 1 && u.c[0].code == 0x124 && u.c[0].memory && !u.c[0].date_only &&
          !strcmp(u.c[0].module, "example.sys"), "saved entry reads back (name stored as 0x124)");
    crashes_free(&u);

    hash_of(p, h0);
    run(p, req_add(p, "0x50", "2026-10-06", "photo", 0), &r);
    hash_of(p, h1);
    CHECK(r.status == SE_NEED_CONFIRM && !strcmp(h0, h1) && backups(p) == 0, "no confirmation: existing file unchanged, no backup");
    save_result_free(&r);

    run(p, req_add(p, "WHEA_UNCORECTABLE_EROR", "2026-10-06", "photo", 1), &r);
    hash_of(p, h1);
    CHECK(r.status == SE_INVALID && r.msgs.nerr == 1 && !strcmp(h0, h1), "misspelled name is not saved");
    save_result_free(&r);
    run(p, req_add(p, "0x50", "2026-12-25", "photo", 1), &r);
    CHECK(r.status == SE_INVALID, "future time is not saved");
    save_result_free(&r);

    cJSON *stale = req_add(p, "0x50", "2026-10-06", "photo", 1);
    put(p, "{ \"version\": 1, \"crashes\": [] }\n");
    hash_of(p, h0);
    run(p, stale, &r);
    hash_of(p, h1);
    CHECK(r.status == SE_CONFLICT && !strcmp(h0, h1) && backups(p) == 0, "file changed elsewhere: refused and untouched");
    save_result_free(&r);

    CHECK(run(p, req_add(p, "0x50", "2026-10-06", "photo", 1), &r) == SE_OK && r.backup[0] && backups(p) == 1, "second write makes a backup");
    hash_of(r.backup, h1);
    CHECK(!strcmp(h0, h1), "backup equals the previous file");
    save_result_free(&r);
    CHECK(run(p, req_add(p, "0x1A", "2026-10-07", "photo", 1), &r) == SE_OK && backups(p) == 2, "same-minute backup does not overwrite");
    save_result_free(&r);

    hash_of(p, h0);
    cJSON *q = cJSON_CreateObject();
    cJSON_AddStringToObject(q, "base", h0);
    cJSON_AddStringToObject(q, "action", "remove");
    cJSON_AddNumberToObject(q, "index", 1);
    cJSON *q2 = cJSON_Duplicate(q, 1), *q3 = cJSON_Duplicate(q, 1);
    cJSON_AddTrueToObject(q2, "confirm");
    cJSON_AddTrueToObject(q3, "confirm");
    cJSON_ReplaceItemInObject(q3, "index", cJSON_CreateNumber(9));
    run(p, q, &r);
    hash_of(p, h1);
    CHECK(r.status == SE_NEED_CONFIRM && !strcmp(h0, h1), "delete without confirmation: unchanged");
    save_result_free(&r);
    CHECK(run(p, q3, &r) == SE_BAD_REQUEST, "delete of a missing entry is refused");
    save_result_free(&r);
    CHECK(run(p, q2, &r) == SE_OK && r.nsnap == 1, "confirmed delete removes one entry");
    save_result_free(&r);
    CHECK(crashes_load(p, g_now, &u, &errs) == CRASHES_OK && u.n == 1 && u.c[0].code == 0x1a, "the right entry was removed");
    crashes_free(&u);

    put(p, "{ broken");
    hash_of(p, h0);
    run(p, req_add(p, "0x50", "2026-10-06", "photo", 1), &r);
    hash_of(p, h1);
    CHECK(r.status == SE_DISK_INVALID && !strcmp(h0, h1), "invalid file on disk is never overwritten");
    save_result_free(&r);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 1;
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    CreateDirectoryA(g_dir, NULL);
    settings_parse_time("2026-12-01T12:00", &g_now, NULL);
    test_codes();
    test_format();
    test_save();
    return g_fail;
}
