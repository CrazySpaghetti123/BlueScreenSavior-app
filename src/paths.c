/*
 * paths.c — 見 paths.h
 */
#include "paths.h"

#include <shlobj.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define APP_DIR L"BlueScreenSavior"

/* ---------------- UTF-8 檔案操作 ---------------- */

wchar_t *u8_to_wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

char *u8_from_wide(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? malloc((size_t)n) : NULL;
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

FILE *u8_fopen(const char *path, const char *mode)
{
    wchar_t *w = u8_to_wide(path), m[8];
    size_t i = 0;
    for (; mode[i] && i < 7; i++) m[i] = (wchar_t)mode[i];
    m[i] = 0;
    FILE *f = w ? _wfopen(w, m) : NULL;
    free(w);
    return f;
}

DWORD u8_attributes(const char *path)
{
    wchar_t *w = u8_to_wide(path);
    DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    return a;
}

int u8_is_file(const char *path)
{
    DWORD a = u8_attributes(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

int u8_is_dir(const char *path)
{
    DWORD a = u8_attributes(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static int two_paths(const char *from, const char *to, int copy)
{
    wchar_t *a = u8_to_wide(from), *b = u8_to_wide(to);
    BOOL ok = FALSE;
    DWORD e = ERROR_NOT_ENOUGH_MEMORY;
    if (a && b) {
        ok = copy ? CopyFileW(a, b, TRUE) : MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        e = GetLastError();
    }
    free(a);
    free(b);
    SetLastError(e);
    return ok != 0;
}

int u8_copy_new(const char *from, const char *to) { return two_paths(from, to, 1); }
int u8_replace(const char *from, const char *to) { return two_paths(from, to, 0); }

void u8_delete(const char *path)
{
    wchar_t *w = u8_to_wide(path);
    if (w) DeleteFileW(w);
    free(w);
}

int u8_full_path(const char *path, char *out, size_t outsz)
{
    wchar_t *w = u8_to_wide(path), full[MAX_PATH];
    DWORD n = w ? GetFullPathNameW(w, MAX_PATH, full, NULL) : 0;
    free(w);
    if (n == 0 || n >= MAX_PATH) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, full, -1, out, (int)outsz, NULL, NULL) > 0;
}

static void find_name(U8Find *f)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, f->d.cFileName, -1, f->name, sizeof f->name, NULL, NULL)) f->name[0] = '\0';
}

int u8_find_first(U8Find *f, const char *spec)
{
    wchar_t *w = u8_to_wide(spec);
    f->h = w ? FindFirstFileW(w, &f->d) : INVALID_HANDLE_VALUE;
    DWORD e = GetLastError();
    free(w);
    SetLastError(e);
    if (f->h == INVALID_HANDLE_VALUE) return 0;
    find_name(f);
    return 1;
}

int u8_find_next(U8Find *f)
{
    if (!FindNextFileW(f->h, &f->d)) return 0;
    find_name(f);
    return 1;
}

void u8_find_close(U8Find *f) { FindClose(f->h); }

char **u8_args(int argc, wchar_t **argv)
{
    char **a = calloc((size_t)argc + 1, sizeof *a);
    for (int i = 0; a && i < argc; i++)
        if (!(a[i] = u8_from_wide(argv[i]))) return NULL;
    return a;
}

/* ---------------- 位置 ---------------- */

int exe_dir_w(wchar_t *out, size_t outsz)
{
    wchar_t exe[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return 0;
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) *slash = L'\0';
    swprintf(out, outsz, L"%ls", exe);
    return 1;
}

static int narrow(const wchar_t *w, char *out, size_t outsz)
{
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)outsz, NULL, NULL) > 0;
}

int exe_dir(char *out, size_t outsz)
{
    wchar_t w[MAX_PATH];
    return exe_dir_w(w, MAX_PATH) && narrow(w, out, outsz);
}

static int shell_dir(int csidl, const wchar_t *test_name, wchar_t *out)
{
    wchar_t home[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"BSS_TEST_HOME", home, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return swprintf(out, MAX_PATH, L"%ls\\%ls", home, test_name) > 0;
    return SHGetFolderPathW(NULL, csidl, NULL, 0, out) == S_OK;
}

int local_data_dir_w(wchar_t *out, size_t outsz)
{
    wchar_t base[MAX_PATH];
    return shell_dir(CSIDL_LOCAL_APPDATA, L"LocalAppData", base) && swprintf(out, outsz, L"%ls\\" APP_DIR, base) > 0;
}

int documents_dir_w(wchar_t *out, size_t outsz)
{
    wchar_t base[MAX_PATH];
    return shell_dir(CSIDL_PERSONAL, L"Documents", base) && swprintf(out, outsz, L"%ls", base) > 0;
}

/* 檔案是不是本程式的資料：內容含有 key。settings.json 是常見檔名，別的程式也可能放在同一個資料夾。
 * 只找關鍵字、不要求格式正確：本程式的檔案寫壞時仍要用它並顯示錯誤，不能悄悄改用別處。
 * 開不了或沒有內容（例如當機時沒寫完）也當成本程式的檔案，理由相同。 */
static int is_own_file(const wchar_t *path, const char *key)
{
    DWORD a = GetFileAttributesW(path);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 1;
    size_t cap = 4u << 20;
    char *buf = malloc(cap + 1);
    size_t n = buf ? fread(buf, 1, cap, f) : 0, o = 0;
    fclose(f);
    if (!buf) return 1;
    int blank = 1;
    for (size_t i = 0; i < n; i++) {   /* 去掉 0：用記事本另存成 UTF-16 時也認得出來 */
        if (!buf[i]) continue;
        buf[o++] = buf[i];
        if (!strchr(" \t\r\n", buf[i])) blank = 0;
    }
    buf[o] = '\0';
    int own = blank || strstr(buf, key) != NULL;
    free(buf);
    return own;
}

int data_dir(char *out, size_t outsz)
{
    static char dir[U8_PATH_MAX];
    static int portable = -1;
    if (portable < 0) {
        wchar_t w[MAX_PATH], p[MAX_PATH + 32];
        int beside = 0;
        dir[0] = '\0';
        if (exe_dir_w(w, MAX_PATH)) {
            swprintf(p, MAX_PATH + 32, L"%ls\\settings.json", w);
            beside = is_own_file(p, "\"snapshots\"");
            swprintf(p, MAX_PATH + 32, L"%ls\\crashes.json", w);
            beside = beside || is_own_file(p, "\"crashes\"");
        }
        if (!beside && !local_data_dir_w(w, MAX_PATH)) beside = exe_dir_w(w, MAX_PATH);   /* 取不到 AppData：退回程式旁 */
        if (!narrow(w, dir, sizeof dir)) snprintf(dir, sizeof dir, ".");
        portable = beside != 0;
    }
    snprintf(out, outsz, "%s", dir);
    return portable;
}

void data_dir_prepare(const char *path)
{
    wchar_t *w = u8_to_wide(path);
    if (!w) return;
    wchar_t *cut = NULL;
    for (wchar_t *p = w; *p; p++) {
        if (*p == L'/') *p = L'\\';
        if (*p == L'\\') cut = p;
    }
    if (cut) {
        *cut = L'\0';
        wchar_t *name = wcsrchr(w, L'\\');
        if (name && !_wcsicmp(name + 1, APP_DIR) && GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES)
            SHCreateDirectoryExW(NULL, w, NULL);
    }
    free(w);
}

void default_settings_path(char *out, size_t outsz)
{
    char dir[U8_PATH_MAX];
    data_dir(dir, sizeof dir);
    snprintf(out, outsz, "%s\\settings.json", dir);
}

void default_crashes_path(char *out, size_t outsz)
{
    char dir[U8_PATH_MAX];
    data_dir(dir, sizeof dir);
    snprintf(out, outsz, "%s\\crashes.json", dir);
}
