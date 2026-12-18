/*
 * paths.h — 檔案路徑：程式內部一律用 UTF-8，開檔時才轉成寬字元
 *
 * Windows 的 A 版 API 與 fopen 用系統字碼頁，路徑含有字碼頁以外的字元（例如繁體中文系統上的
 * 韓文、emoji）時會找不到檔案。所有檔案存取都要經過這裡，不要直接呼叫 fopen 或 A 版 API。
 */
#ifndef PATHS_H
#define PATHS_H

#include <windows.h>
#include <stdio.h>

#define U8_PATH_MAX (MAX_PATH * 3 + 64)   /* 一個 UTF-16 單位最多 3 個 UTF-8 位元組，另留檔名的餘裕 */

/* ---- UTF-8 路徑的檔案操作 ---- */

wchar_t *u8_to_wide(const char *s);       /* malloc；失敗傳回 NULL */
char    *u8_from_wide(const wchar_t *w);  /* 同上 */
FILE    *u8_fopen(const char *path, const char *mode);
DWORD    u8_attributes(const char *path); /* 不存在時為 INVALID_FILE_ATTRIBUTES */
int      u8_is_file(const char *path);
int      u8_is_dir(const char *path);
int      u8_copy_new(const char *from, const char *to);   /* 目的檔已存在時失敗（GetLastError 有效）。成功傳回 1 */
int      u8_replace(const char *from, const char *to);    /* 取代目的檔。成功傳回 1 */
void     u8_delete(const char *path);
int      u8_full_path(const char *path, char *out, size_t outsz);

typedef struct {
    HANDLE           h;
    WIN32_FIND_DATAW d;
    char             name[MAX_PATH * 3 + 1];
} U8Find;
int  u8_find_first(U8Find *f, const char *spec);   /* 沒有符合的檔案時傳回 0（GetLastError 有效），不用 close */
int  u8_find_next(U8Find *f);
void u8_find_close(U8Find *f);

/* 主程式的寬字元參數轉成 UTF-8（不釋放，活到程式結束）。失敗傳回 NULL。 */
char **u8_args(int argc, wchar_t **argv);

/* ---- 程式與使用者資料的位置 ---- */

int exe_dir_w(wchar_t *out, size_t outsz);
int exe_dir(char *out, size_t outsz);

/* %LOCALAPPDATA%\BlueScreenSavior（不建立）。取不到傳回 0。
 * 環境變數 BSS_TEST_HOME 只供測試：把 LOCALAPPDATA 與「文件」改到該資料夾下。 */
int local_data_dir_w(wchar_t *out, size_t outsz);
int documents_dir_w(wchar_t *out, size_t outsz);

/* 使用者資料（settings.json、crashes.json）的資料夾：程式旁已有本程式的資料檔時為程式旁（傳回 1），
 * 否則為 %LOCALAPPDATA%\BlueScreenSavior（傳回 0）。第一次呼叫時決定，之後不變。 */
int data_dir(char *out, size_t outsz);

/* 寫入 path 之前呼叫：所在資料夾是 BlueScreenSavior 且還不存在時建立它。其他資料夾不建立。 */
void data_dir_prepare(const char *path);

void default_settings_path(char *out, size_t outsz);
void default_crashes_path(char *out, size_t outsz);

#endif
