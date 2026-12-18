/*
 * crashes.h — 使用者補登的藍屏（crashes.json）：讀取、驗證、去重、確認後寫入
 *
 * 只補 dump、事件紀錄與錯誤報告都沒有的當機。和那些紀錄重複或衝突的補登不計入。
 * 程式不讀取、不儲存任何照片；source 只記「看照片」或「憑記憶」。
 *
 *   { "version": 1, "crashes": [
 *     { "time": "2026-10-05T21:30", "code": "0x124", "source": "photo", "reported_module": "example.sys" } ] }
 *
 * 編輯請求（視窗頁面與命令列共用）：
 *   { "base": "<crashes_view_json 的 hash>", "confirm": true, "action": "add",
 *     "crash": { "time": "...", "code": "名稱或十六進位", "source": "photo|memory", "reported_module": "..." } }
 *   { "base": "...", "confirm": true, "action": "remove", "index": 2 }
 * 沒有 confirm 時一律不寫入任何檔案。
 */
#ifndef CRASHES_H
#define CRASHES_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "settings_edit.h"   /* SaveResult、SetMsgs、備份與雜湊 */

#define CRASHES_VERSION 1
#define UC_MODULE_MAX   128
#define UC_SLACK        (30ULL * 600000000ULL)   /* 寫到分鐘的時間視為前後 30 分鐘 */

typedef struct { uint32_t code; const char *name; } StopCode;
extern const StopCode STOP_CODES[];
extern const int STOP_CODE_COUNT;

/* 代碼的名稱；清單沒有時傳回 NULL */
const char *stopcode_name(uint32_t code);
/* 名稱（空白、底線、連字號視為相同，不分大小寫）或十六進位（可省略 0x）→ 代碼。找不到傳回 0，不猜相近的名稱。 */
int stopcode_parse(const char *text, uint32_t *code);

typedef struct {
    uint64_t time;                 /* UTC FILETIME；date_only 時為當天 00:00（本地） */
    int      date_only;
    uint32_t code;
    int      memory;               /* 1 = 憑記憶，0 = 看照片 */
    char     module[UC_MODULE_MAX];/* 畫面上「失敗的項目」：只顯示、不計分；可為空字串 */
} UserCrash;

typedef struct { UserCrash *c; int n; } UserCrashes;   /* 依檔案中的順序 */

typedef enum { CRASHES_OK, CRASHES_MISSING, CRASHES_INVALID } CrashesStatus;

/* now：晚於它的時間視為格式錯誤。錯誤以 ju_report 回報（指出第幾筆與哪個欄位）；有任何錯誤時 out 為空。 */
CrashesStatus crashes_load(const char *path, uint64_t now, UserCrashes *out, int *errors);
int  crashes_from_json(const cJSON *root, const char *file, uint64_t now, UserCrashes *out, int *errors);
void crashes_free(UserCrashes *u);

const char *crashes_source_label(const UserCrash *c);            /* "看照片"、"憑記憶" */
void crashes_format_time(const UserCrash *c, char *out, size_t outsz);

/* ---- 去重 ---- */

typedef enum {
    KN_DUMP,       /* 當機時間 */
    KN_EVENT,      /* 重開機後才寫入的時間（事件紀錄、錯誤報告） */
    KN_DAY,        /* 只知道日期（錯誤報告） */
} KnownKind;

typedef struct { uint64_t time; uint32_t code; KnownKind kind; } KnownCrash;

typedef enum { UC_COUNTED, UC_DUPLICATE, UC_CONFLICT, UC_DUP_USER } UserStatus;

typedef struct {
    UserStatus status;
    KnownCrash hit;                /* UC_DUPLICATE、UC_CONFLICT：對到的紀錄 */
    int        other;              /* UC_DUP_USER：先計入的那一筆（索引） */
} UserMatch;

/* 逐筆判斷補登要不要計入；out 至少 u->n 個 */
void crashes_match(const UserCrashes *u, const KnownCrash *known, int nknown, UserMatch *out);
const char *crashes_status_name(UserStatus s);                   /* "counted"、"duplicate"… */
/* 不計入的原因（白話）；UC_COUNTED 時為「計入」 */
void crashes_match_text(const UserCrashes *u, int i, const UserMatch *m, char *out, size_t outsz);

/* ---- 檢視與編輯 ---- */

/* { exists, status:"ok"|"missing"|"invalid", hash, now, errors, warnings,
 *   crashes:[{index（1 起）, time, date_only, code, name, source, source_label, reported_module}] } */
cJSON *crashes_view_json(const char *path, uint64_t now);

/* 檢查一筆草稿。合法時傳回 0 並填入 *c；否則把原因放進 m。 */
int crashes_draft(const cJSON *draft, uint64_t now, UserCrash *c, SetMsgs *m);

/* 一筆補登的欄位（和 crashes_view_json 的元素相同，沒有 index） */
cJSON *crashes_item_json(const UserCrash *c);

/* 執行編輯請求。沒有 confirm 時傳回 SE_NEED_CONFIRM，檔案不變。res->nsnap 為寫入後的筆數。 */
SaveStatus crashes_apply_edit(const char *path, const cJSON *req, uint64_t now, SaveResult *res);

#endif
