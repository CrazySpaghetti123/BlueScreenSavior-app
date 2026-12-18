/*
 * dist_test.c — 單一 exe 與資料位置的測試
 *
 * 用法：dist_test.exe <暫存資料夾（不存在）> <專案資料夾>
 * 把 exe 複製到暫存資料夾中、名稱含韓文與 emoji 的資料夾，再從別的工作目錄執行。
 * 以 BSS_TEST_HOME 把 %LOCALAPPDATA% 與「文件」改到暫存資料夾，不碰真正的使用者資料。
 */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "resources.h"
#include "version.h"

#define P (MAX_PATH * 2)

static int g_failed;
static wchar_t g_tmp[P], g_proj[P], g_home[P], g_cwd[P], g_out[P];

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_failed = 1;
}

static wchar_t *join(wchar_t *out, const wchar_t *a, const wchar_t *b)
{
    swprintf(out, P, L"%ls\\%ls", a, b);
    return out;
}

static char *read_file(const wchar_t *path, size_t *len)
{
    FILE *f = _wfopen(path, L"rb");
    *len = 0;
    if (!f) return NULL;
    size_t cap = 4u << 20;
    char *b = malloc(cap + 1);
    if (b) { *len = fread(b, 1, cap, f); b[*len] = '\0'; }
    fclose(f);
    return b;
}

static void write_text(const wchar_t *path, const char *s, size_t n)
{
    FILE *f = _wfopen(path, L"wb");
    if (f) { fwrite(s, 1, n, f); fclose(f); }
}

static int same_file(const wchar_t *a, const wchar_t *b)
{
    size_t na, nb;
    char *x = read_file(a, &na), *y = read_file(b, &nb);
    int ok = x && y && na == nb && !memcmp(x, y, na);
    free(x);
    free(y);
    return ok;
}

static int exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static int count_files(const wchar_t *dir)
{
    wchar_t spec[P];
    WIN32_FIND_DATAW d;
    int n = 0;
    HANDLE h = FindFirstFileW(join(spec, dir, L"*"), &d);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do n += wcscmp(d.cFileName, L".") && wcscmp(d.cFileName, L".."); while (FindNextFileW(h, &d));
    FindClose(h);
    return n;
}

/* 在 g_cwd 執行 dir\exe，輸出寫到 g_out；stdin 取自 in（可為 NULL）。傳回結束碼，逾時或無法執行為 -1 */
static int run(const wchar_t *dir, const wchar_t *exe, const wchar_t *args, const wchar_t *in)
{
    wchar_t cmd[P * 3], path[P];
    join(path, dir, exe);
    swprintf(cmd, P * 3, L"\"%ls\" %ls", path, args);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE o = CreateFileW(g_out, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
    HANDLE i = CreateFileW(in ? in : L"NUL", GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = i, .hStdOutput = o, .hStdError = o };
    PROCESS_INFORMATION pi;
    DWORD rc = (DWORD)-1;
    if (CreateProcessW(path, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, g_cwd, &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &rc);
        else TerminateProcess(pi.hProcess, 99);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(o);
    CloseHandle(i);
    return (int)rc;
}

static int out_has(const wchar_t *w)
{
    char u[P * 3];
    size_t n;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, NULL, NULL);
    char *s = read_file(g_out, &n);
    int ok = s && strstr(s, u);
    free(s);
    return ok;
}

/* ---- 內嵌內容與版本資訊 ---- */

static void test_embedded(void)
{
    static const struct { int id; const wchar_t *file; } R[] = {
        { RES_LOADER, L"third_party\\webview2\\x64\\WebView2Loader.dll" },
        { RES_RULES_CAUSES, L"rules\\causes.json" },
        { RES_RULES_RULES, L"rules\\rules.json" },
        { RES_RULES_BUGCHECKS, L"rules\\bugchecks.json" },
        { RES_RULES_OS_MODULES, L"rules\\os_modules.json" },
        { RES_LICENSE_WEBVIEW2, L"third_party\\webview2\\LICENSE.txt" },
        { RES_NOTICE_WEBVIEW2, L"third_party\\webview2\\NOTICE.txt" },
        { RES_LICENSE_CJSON, L"third_party\\cjson\\LICENSE" } };
    wchar_t p[P];
    HMODULE m = LoadLibraryExW(join(p, g_proj, L"BlueScreenSavior.exe"), NULL, LOAD_LIBRARY_AS_DATAFILE);
    for (size_t i = 0; i < sizeof R / sizeof R[0]; i++) {
        HRSRC r = m ? FindResourceW(m, MAKEINTRESOURCEW(R[i].id), MAKEINTRESOURCEW(10)) : NULL;
        const void *d = r ? LockResource(LoadResource(m, r)) : NULL;
        size_t n;
        char *f = read_file(join(p, g_proj, R[i].file), &n), what[200];
        snprintf(what, sizeof what, "embedded copy equals %ls", R[i].file);
        check(d && f && SizeofResource(m, r) == n && !memcmp(d, f, n), what);
        free(f);
    }
    if (m) FreeLibrary(m);

    static const wchar_t *EXE[] = { L"BlueScreenSavior.exe", L"diagnose.exe" };
    const int want[4] = { TOOL_VER_NUM };
    wchar_t ver[32];
    swprintf(ver, 32, L"%hs", TOOL_VERSION);
    for (int i = 0; i < 2; i++) {
        static char buf[8192];
        VS_FIXEDFILEINFO *fi = NULL;
        wchar_t *s = NULL;
        UINT n;
        char what[100];
        int ok = GetFileVersionInfoW(join(p, g_proj, EXE[i]), 0, sizeof buf, buf) && VerQueryValueW(buf, L"\\", (void **)&fi, &n) &&
                 fi->dwFileVersionMS == (DWORD)MAKELONG(want[1], want[0]) && fi->dwFileVersionLS == (DWORD)MAKELONG(want[3], want[2]) &&
                 VerQueryValueW(buf, L"\\StringFileInfo\\040404B0\\ProductVersion", (void **)&s, &n) && !wcscmp(s, ver);
        snprintf(what, sizeof what, "%ls version information matches version.h", EXE[i]);
        check(ok, what);
    }
}

/* ---- 單一 exe ---- */

static void test_single(void)
{
    wchar_t one[P], src[P], dst[P], args[P * 2], a[P], b[P], samples[P];
    join(one, g_tmp, L"하나 \xD83D\xDE00 one");
    CreateDirectoryW(one, NULL);
    CopyFileW(join(src, g_proj, L"BlueScreenSavior.exe"), join(dst, one, L"BlueScreenSavior.exe"), TRUE);

    join(a, g_tmp, L"gui.html");
    swprintf(args, P * 2, L"--render-to \"%ls\" \"%ls\" --no-events", a, g_cwd);
    check(run(one, L"BlueScreenSavior.exe", args, NULL) == 1, "single exe in a folder with Korean and emoji: rules load (no dumps: exit 1)");

    join(samples, g_proj, L"samples");
    if (exists(join(src, samples, L"sample.dmp"))) {
        /* dump 資料夾的名稱也含韓文與 emoji */
        wchar_t dumps[P], spec[P];
        WIN32_FIND_DATAW d;
        CreateDirectoryW(join(dumps, g_tmp, L"덤프 \xD83D\xDCA5"), NULL);
        HANDLE h = FindFirstFileW(join(spec, samples, L"*.dmp"), &d);
        if (h != INVALID_HANDLE_VALUE) {
            do CopyFileW(join(src, samples, d.cFileName), join(dst, dumps, d.cFileName), TRUE); while (FindNextFileW(h, &d));
            FindClose(h);
        }
        int same = 0, rc1 = -1, rc2 = -1;
        for (int k = 0; k < 2 && !same; k++) {   /* 輸出含目前的分鐘：跨分鐘時重試一次 */
            join(b, g_tmp, L"cli.html");
            swprintf(args, P * 2, L"--render-to \"%ls\" \"%ls\" --no-events", a, dumps);
            rc1 = run(one, L"BlueScreenSavior.exe", args, NULL);
            swprintf(args, P * 2, L"report \"%ls\" --no-events --no-open --settings \"%ls\\none.json\" --crashes \"%ls\\none.json\" --out \"%ls\"",
                     dumps, g_tmp, g_tmp, b);
            rc2 = run(g_proj, L"diagnose.exe", args, NULL);
            same = rc1 == 0 && rc2 == 0 && same_file(a, b);
        }
        if (!same) printf("      exit codes %d, %d\n", rc1, rc2);
        check(same, "single exe report equals the diagnose.exe report (dump folder with Korean and emoji)");
    } else {
        printf("SKIP  single exe report comparison [no sample dumps]\n");
    }

    /* loader：寫出、被改過、被截短、無法寫入 */
    wchar_t ld[P], orig[P];
    size_t n;
    join(orig, g_proj, L"third_party\\webview2\\x64\\WebView2Loader.dll");
    join(ld, g_home, L"LocalAppData\\BlueScreenSavior\\loader\\1.0.4370.26\\WebView2Loader.dll");
    check(run(one, L"BlueScreenSavior.exe", L"--check-loader", NULL) == 0 && same_file(ld, orig), "loader is written to LOCALAPPDATA and loads");
    char *c = read_file(orig, &n);
    if (c) {
        c[n / 2] ^= 0x55;
        write_text(ld, c, n);
        check(!same_file(ld, orig) && run(one, L"BlueScreenSavior.exe", L"--check-loader", NULL) == 0 && same_file(ld, orig),
              "changed loader is replaced before loading");
        write_text(ld, c, n / 3);
        check(run(one, L"BlueScreenSavior.exe", L"--check-loader", NULL) == 0 && same_file(ld, orig), "truncated loader is replaced before loading");
        free(c);
    }
    wchar_t blocked[P], oldtmp[P], alt[P];
    write_text(join(blocked, g_tmp, L"blocked"), "x", 1);   /* 是檔案，所以底下不能建立資料夾 */
    GetEnvironmentVariableW(L"TMP", oldtmp, P);
    CreateDirectoryW(join(alt, g_tmp, L"alt"), NULL);
    SetEnvironmentVariableW(L"BSS_TEST_HOME", blocked);
    SetEnvironmentVariableW(L"TMP", alt);
    join(a, alt, L"BlueScreenSavior\\loader\\1.0.4370.26\\WebView2Loader.dll");
    check(run(one, L"BlueScreenSavior.exe", L"--check-loader", NULL) == 0 && same_file(a, orig), "loader falls back to the temp folder");
    SetEnvironmentVariableW(L"TMP", blocked);
    check(run(one, L"BlueScreenSavior.exe", L"--check-loader", NULL) == 1, "loader cannot be written anywhere: reported as a failure");
    SetEnvironmentVariableW(L"TMP", oldtmp);
    SetEnvironmentVariableW(L"BSS_TEST_HOME", g_home);

    check(count_files(one) == 1, "nothing is written next to the single exe");
}

/* ---- 使用者資料的位置（兩支程式共用 paths.c） ---- */

#define OWN_SETTINGS "{\"version\": 1, \"snapshots\": []}\n"
#define OWN_CRASHES  "{\"version\": 1, \"crashes\": []}\n"
#define FOREIGN      "{\"editor.fontSize\": 14} // not ours\n"

static void test_data_dir(void)
{
    wchar_t dir[P], src[P], dst[P], set[P], cra[P], home_set[P], home_cra[P], in[P], doc[P], rep[P], args[P];
    size_t n;
    join(dir, g_tmp, L"데이터 \xD83D\xDCC1");
    CreateDirectoryW(dir, NULL);
    CopyFileW(join(src, g_proj, L"diagnose.exe"), join(dst, dir, L"diagnose.exe"), TRUE);
    CreateDirectoryW(join(dst, dir, L"rules"), NULL);
    static const wchar_t *RULES[] = { L"rules\\causes.json", L"rules\\rules.json", L"rules\\bugchecks.json", L"rules\\os_modules.json" };
    for (int i = 0; i < 4; i++) CopyFileW(join(src, g_proj, RULES[i]), join(dst, dir, RULES[i]), TRUE);
    join(set, dir, L"settings.json");
    join(cra, dir, L"crashes.json");
    join(home_set, g_home, L"LocalAppData\\BlueScreenSavior\\settings.json");
    join(home_cra, g_home, L"LocalAppData\\BlueScreenSavior\\crashes.json");
    join(in, g_proj, L"tests\\settings_files\\crashes_add_yes.txt");
    join(doc, g_home, L"Documents\\BSOD-Reports");
    join(rep, dir, L"reports");

    check(run(dir, L"diagnose.exe", L"crashes list", NULL) == 0 && out_has(home_cra), "no data next to the exe: LOCALAPPDATA is used");
    check(!exists(home_cra), "reading does not create a file");

    write_text(set, FOREIGN, strlen(FOREIGN));
    check(run(dir, L"diagnose.exe", L"crashes list", NULL) == 0 && out_has(home_cra), "settings.json of another program is ignored");
    check(run(dir, L"diagnose.exe", L"crashes add", in) == 0 && exists(home_cra) && !exists(cra), "new entries are saved in LOCALAPPDATA");
    char *s = read_file(set, &n);
    check(s && !strcmp(s, FOREIGN), "settings.json of another program is not changed");
    free(s);

    write_text(set, OWN_SETTINGS, strlen(OWN_SETTINGS));
    check(run(dir, L"diagnose.exe", L"crashes list", NULL) == 0 && out_has(cra) && !out_has(home_cra), "own settings.json next to the exe: both files are used there");
    const char bad[] = "{\"snapshots\": [ oops";
    write_text(set, bad, sizeof bad - 1);
    check(run(dir, L"diagnose.exe", L"crashes list", NULL) == 0 && out_has(cra), "own but broken settings.json still selects the program folder");
    check(run(dir, L"diagnose.exe", L"settings list", NULL) == 1, "own but broken settings.json is reported");
    write_text(set, "", 0);
    check(run(dir, L"diagnose.exe", L"crashes list", NULL) == 0 && out_has(cra), "empty settings.json is not silently skipped");
    static char u16[200];
    size_t m = 0;
    for (const char *q = OWN_SETTINGS; *q; q++) { u16[m++] = *q; u16[m++] = 0; }
    write_text(set, u16, m);
    check(run(dir, L"diagnose.exe", L"crashes list", NULL) == 0 && out_has(cra), "own settings.json saved as UTF-16 is recognized");
    DeleteFileW(set);
    write_text(cra, OWN_CRASHES, strlen(OWN_CRASHES));
    check(run(dir, L"diagnose.exe", L"crashes list", NULL) == 0 && out_has(cra), "own crashes.json alone selects the program folder");

    /* 報告的預設位置 */
    wchar_t dump[P];
    if (!exists(join(dump, g_proj, L"samples\\sample.dmp"))) {
        printf("SKIP  default report folder [no sample dumps]\n");
        return;
    }
    swprintf(args, P, L"report \"%ls\\samples\" --no-events --no-open", g_proj);
    check(run(dir, L"diagnose.exe", args, NULL) == 0 && count_files(rep) == 2 && !exists(doc), "data next to the exe: reports go to reports\\");
    DeleteFileW(cra);
    check(run(dir, L"diagnose.exe", args, NULL) == 0 && count_files(rep) == 2 && count_files(doc) == 2, "otherwise reports go to Documents\\BSOD-Reports");
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 3 || exists(argv[1])) { fprintf(stderr, "usage: dist_test.exe <new temp folder> <project folder>\n"); return 2; }
    CreateDirectoryW(argv[1], NULL);
    GetFullPathNameW(argv[1], P, g_tmp, NULL);
    GetFullPathNameW(argv[2], P, g_proj, NULL);
    join(g_home, g_tmp, L"홈 \xD83C\xDFE0");
    join(g_cwd, g_tmp, L"cwd");
    join(g_out, g_tmp, L"out.txt");
    CreateDirectoryW(g_home, NULL);
    CreateDirectoryW(g_cwd, NULL);
    SetEnvironmentVariableW(L"BSS_TEST_HOME", g_home);
    test_embedded();
    test_single();
    test_data_dir();
    return g_failed;
}
