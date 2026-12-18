/*
 * settings_edit.h — 設定紀錄的檢視資料與「驗證、備份、寫入」（視窗程式的設定頁使用；核心，不依賴視窗）
 *
 * 頁面與核心之間只交換 JSON：
 *   settings_fields_json()   欄位定義（由 SET_FIELDS 產生，頁面不另寫一份）
 *   settings_view_json()     目前 settings.json 的內容、載入錯誤與警告、和上一筆的差異
 *   settings_apply_edit()    頁面送回的整份快照清單：用和 CLI 相同的規則驗證，通過才備份並寫入
 *
 * 編輯請求（req）的格式：
 *   { "base": "<settings_view_json 給的 hash>", "confirm": false,
 *     "snapshots": [ { "extra_src": 2, "applied_at": "2026-10-15T21:30", "label": "...", "note": "...",
 *                      "date_precision": "month", "event": "bios_update_reset",   （省略或空字串 = 沒有這個欄位）
 *                      "bios_version": "...", "values": { "ram.freq": "3466", "cpu.pbo": "on", ... } } ] }
 *   - snapshots 依頁面顯示順序；驗證訊息中的「第 N 筆快照」就是這個順序。
 *   - values 一律是使用者輸入的文字；空字串或省略表示「不知道」。
 *   - date_precision 為 month 時，applied_at 可以只寫 YYYY-MM，由核心展開成該月 01 日。
 *   - extra 不由頁面送回：extra_src 指向目前檔案中第幾筆快照（1 起算，0 = 沒有），從檔案原樣複製。
 */
#ifndef SETTINGS_EDIT_H
#define SETTINGS_EDIT_H

#include <stddef.h>
#include "cJSON.h"
#include "paths.h"

typedef struct {
    char **err;   int nerr;
    char **warn;  int nwarn;
} SetMsgs;

void setmsgs_free(SetMsgs *m);
/* 可直接給 ju_set_sink 使用；ctx 為 SetMsgs * */
void setmsgs_sink(void *ctx, int is_error, const char *msg);

typedef enum {
    SE_OK = 0,
    SE_INVALID,        /* 格式錯誤：擋下，檔案不變 */
    SE_NEED_CONFIRM,   /* 只有警告：使用者確認（confirm=true）後才寫入 */
    SE_CONFLICT,       /* 檔案在載入後被其他程式改過 */
    SE_DISK_INVALID,   /* 目前的檔案本身無效：禁止存檔，避免覆蓋 */
    SE_IO,             /* 備份或寫入失敗：原檔不變 */
    SE_BAD_REQUEST     /* 請求格式不對（程式錯誤） */
} SaveStatus;

typedef struct {
    SaveStatus status;
    SetMsgs    msgs;
    char       backup[U8_PATH_MAX + 32];   /* 建立的備份檔（原本沒有檔案時為空字串） */
    char       err[300];      /* SE_IO／SE_CONFLICT 等的說明 */
    int        nsnap;         /* 寫入後的快照數 */
} SaveResult;

const char *save_status_name(SaveStatus s);   /* "ok"、"invalid"、"need_confirm"… */

/* 欄位定義：{ groups:[{key,label}], fields:[{id:"ram.freq", group, key, kind, label, range, enum:[...], auto}],
 *             events:[{value,label}] }
 * fields 依顯示順序排列。呼叫端以 cJSON_Delete 釋放。 */
cJSON *settings_fields_json(void);

/* 目前檔案的檢視資料：
 *   { exists, status:"ok"|"missing"|"invalid", hash, now, errors:[...], warnings:[...],
 *     snapshots:[{src, applied_at（month 時為 YYYY-MM）, date_only, date_precision, event, label, note, bios_version, values:{id:text}, extra_text, diff, dirs}] }
 * snapshots 依時間排序；src 是在檔案中的順序（1 起算），也就是編輯請求的 extra_src。 */
cJSON *settings_view_json(const char *path);

/* 套用編輯請求。dry_run 只驗證不寫入（頁面即時檢查用），此時 *preview（可為 NULL）會得到
 * 每一列和時間上前一筆的差異：[{row, prev_row, diff, dirs}]。傳回 res->status。 */
SaveStatus settings_apply_edit(const char *path, const cJSON *req, int dry_run, SaveResult *res, cJSON **preview);
void save_result_free(SaveResult *res);

/* 備份成 <path>.bak-YYYYMMDD-HHMM；同名已存在時改用 -2、-3…，絕不覆蓋。成功傳回 0。 */
int settings_backup(const char *path, char *bak, size_t baksz);

/* 設定頁輸入每核心 CO 時的即時摘要：{ state:"empty"|"ok"|"error", text }。
 * mild、strong 是規則庫的兩段門檻（CRASH_CO_MILD／CRASH_CO_STRONG），NULL 時省略該核數。 */
cJSON *settings_co_summary(const char *text, const long long *mild, const long long *strong);

/* 檔案內容的雜湊（16 位十六進位）；檔案不存在時為 "missing" */
void settings_file_hash(const char *path, char *out, size_t outsz);

#endif
