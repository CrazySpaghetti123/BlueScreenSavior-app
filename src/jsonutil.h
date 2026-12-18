/*
 * jsonutil.h — cJSON 的共用小工具：讀檔、數值解析、多語系文字、錯誤回報
 */
#ifndef JSONUTIL_H
#define JSONUTIL_H

#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

/* 讀取並解析 UTF-8 JSON 檔。語法錯誤時 err 會含行號。失敗傳回 NULL。 */
cJSON *ju_load_file(const char *path, char *err, size_t errsz);

/* 內嵌在程式中的資料檔：資料夾寫成 JU_EMBEDDED_DIR 時，以檔名向 find 取得內容（視窗程式的規則）。 */
#define JU_EMBEDDED_DIR "embedded:"
typedef const char *(*JuEmbedded)(const char *name, size_t *len);
void ju_set_embedded(JuEmbedded find);

/* 解析整數：接受 JSON 數字，或字串 "0x50"／"80"。成功傳回 1。 */
int ju_parse_int(const cJSON *item, long long *out);

/* 設定輸出語言（預設 "zh-TW"） */
void ju_set_lang(const char *lang);

/* 從 {"zh-TW": "...", "en": "..."} 取出目前語言的文字，沒有就退回 zh-TW；都沒有傳回 "" */
const char *ju_text(const cJSON *obj);

/* 不分大小寫比對 ASCII 字串 */
int ju_ieq(const char *a, const char *b);

/* 印出載入錯誤到 stderr，並累加 *errors */
void ju_report(int *errors, const char *file, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* 本執行緒的 ju_report 改交給 sink（設定紀錄頁擷取驗證訊息用）；sink 為 NULL 時恢復印到 stderr。
 * is_error：呼叫端有傳 errors（格式錯誤）為 1，只是警告為 0。msg 不含檔名。 */
typedef void (*JuSink)(void *ctx, int is_error, const char *msg);
void ju_set_sink(JuSink sink, void *ctx);

/* 取得路徑中的檔名部分 */
const char *ju_basename(const char *path);

#endif
