/*
 * dump.h — 事實層：從 64 位元核心模式 triage minidump 擷取結構化事實
 */
#ifndef DUMP_H
#define DUMP_H

#include <stddef.h>
#include <stdint.h>

#define DUMP_NAME_MAX 260
#define DUMP_PATH_MAX 1024   /* UTF-8 */

typedef struct {
    char     name[DUMP_NAME_MAX];   /* 讀取失敗時為空字串 */
    uint64_t base;
    uint32_t size;
} DumpDriver;

typedef struct {
    char        path[DUMP_PATH_MAX];
    uint32_t    major, build;       /* build = Windows build number */
    uint32_t    machine;            /* 0x8664 = AMD64 */
    uint32_t    num_processors;
    uint32_t    dump_type;          /* 4 = triage（小型記憶體傾印） */
    uint32_t    code;               /* bug check code */
    uint64_t    params[4];
    uint64_t    system_time;        /* FILETIME，0 = 無 */
    DumpDriver *drivers;
    int         driver_count;
    int         bad_names;          /* 名稱讀取失敗的筆數 */
} DumpFacts;

/* 成功傳回 0；失敗傳回非 0，並把白話錯誤訊息寫入 err。成功時須呼叫 dump_free。 */
int dump_parse(const char *path, DumpFacts *out, char *err, size_t errsz);

/* 傳回包含 addr 的驅動程式（base <= addr < base + size），找不到傳回 NULL */
const DumpDriver *dump_find_module(const DumpFacts *f, uint64_t addr);

void dump_free(DumpFacts *f);

/* FILETIME 轉成本地時間字串 "YYYY-MM-DD HH:MM:SS"；0 時輸出 "(無)" */
void dump_format_time(uint64_t filetime, char *out, size_t outsz);

#endif
