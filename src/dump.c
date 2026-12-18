/*
 * dump.c — 解析 64 位元核心模式 triage minidump（C:\Windows\Minidump\*.dmp）
 *
 * 檔案結構：
 *   0x0000  DUMP_HEADER64   簽章 "PAGE" + "DU64"、bug check code 與 4 個參數、
 *                           CONTEXT、EXCEPTION_RECORD64、DumpType、SystemTime…（共 0x2000 bytes）
 *   0x2000  TRIAGE_DUMP64   各區塊的檔案內偏移量（驅動程式清單、字串池…）
 *   …       驅動程式清單    DUMP_DRIVER_ENTRY64 陣列（含 DllBase / SizeOfImage）
 *   …       字串池          DUMP_STRING { ULONG Length; WCHAR Buffer[]; }
 *
 * 偏移量已用 Windows build 26100 的真實 dump 驗證。
 */
#include "dump.h"
#include "paths.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- DUMP_HEADER64 ---- */
#define HDR_SIGNATURE        0x000  /* "PAGE" */
#define HDR_VALIDDUMP        0x004  /* "DU64"（32 位元版本為 "DUMP"） */
#define HDR_MAJOR            0x008
#define HDR_MINOR            0x00C  /* = Windows build number */
#define HDR_MACHINE          0x030
#define HDR_NUMPROC          0x034
#define HDR_BUGCHECK         0x038
#define HDR_PARAM1           0x040  /* 4 個 ULONG64 連續排列 */
#define HDR_DUMPTYPE         0xF98
#define HDR_SYSTEMTIME       0xFA8
#define HDR_SIZE             0x2000

#define DUMP_TYPE_TRIAGE     4

/* ---- TRIAGE_DUMP64（位於檔案 0x2000）---- */
#define TRI_SIZEOFDUMP       0x04
#define TRI_DRIVERLIST       0x30
#define TRI_DRIVERCOUNT      0x34
#define TRI_STRINGPOOL       0x38
#define TRI_STRINGPOOLSIZE   0x3C

/* ---- DUMP_DRIVER_ENTRY64：ULONG DriverNameOffset + KLDR_DATA_TABLE_ENTRY64 ---- */
#define DRV_NAMEOFFSET       0x00
#define DRV_DLLBASE          0x38
#define DRV_SIZEOFIMAGE      0x48
#define DRV_ENTRY_SIZE       0x90
#define DRV_MAX_COUNT        4096

typedef struct {
    const uint8_t *buf;
    size_t         len;
} Blob;

static int in_range(const Blob *b, uint64_t off, uint64_t n)
{
    return off <= b->len && n <= b->len - off;
}

static uint32_t rd32(const Blob *b, uint64_t off)
{
    uint32_t v = 0;
    if (in_range(b, off, 4)) memcpy(&v, b->buf + off, 4);
    return v;
}

static uint64_t rd64(const Blob *b, uint64_t off)
{
    uint64_t v = 0;
    if (in_range(b, off, 8)) memcpy(&v, b->buf + off, 8);
    return v;
}

/* 讀 DUMP_STRING（UTF-16LE）轉成 ASCII；驅動程式檔名一律是 ASCII */
static int read_dump_string(const Blob *b, uint64_t off, char *out, size_t outsz)
{
    uint32_t len = rd32(b, off);
    if (len == 0 || len >= outsz || !in_range(b, off + 4, (uint64_t)len * 2)) return 0;
    for (uint32_t i = 0; i < len; i++) {
        uint16_t ch;
        memcpy(&ch, b->buf + off + 4 + (size_t)i * 2, 2);
        out[i] = (ch >= 0x20 && ch < 0x80) ? (char)ch : '?';
    }
    out[len] = '\0';
    return 1;
}

static int load_file(const char *path, uint8_t **buf, size_t *len, char *err, size_t errsz)
{
    FILE *f = u8_fopen(path, "rb");
    if (!f) { snprintf(err, errsz, "無法開啟檔案（權限不足或檔案不存在）"); return 1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); snprintf(err, errsz, "無法讀取檔案大小"); return 1; }
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); snprintf(err, errsz, "檔案是空的"); return 1; }
    *buf = malloc((size_t)sz);
    if (!*buf) { fclose(f); snprintf(err, errsz, "記憶體不足"); return 1; }
    if (fread(*buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(*buf); *buf = NULL;
        snprintf(err, errsz, "讀取檔案失敗");
        return 1;
    }
    fclose(f);
    *len = (size_t)sz;
    return 0;
}

int dump_parse(const char *path, DumpFacts *out, char *err, size_t errsz)
{
    memset(out, 0, sizeof *out);
    snprintf(out->path, sizeof out->path, "%s", path);

    uint8_t *raw = NULL;
    size_t   len = 0;
    if (load_file(path, &raw, &len, err, errsz)) return 1;
    Blob b = { raw, len };
    int rc = 1;

    /* 1. 格式檢查 */
    if (len >= 4 && memcmp(raw, "MDMP", 4) == 0) {
        snprintf(err, errsz, "這是使用者模式 minidump（MDMP），不支援");
        goto done;
    }
    if (len < 8 || memcmp(raw + HDR_SIGNATURE, "PAGE", 4) != 0) {
        snprintf(err, errsz, "不是 Windows 當機傾印檔");
        goto done;
    }
    if (memcmp(raw + HDR_VALIDDUMP, "DUMP", 4) == 0) {
        snprintf(err, errsz, "這是 32 位元系統的傾印檔（PAGEDUMP），目前只支援 64 位元");
        goto done;
    }
    if (memcmp(raw + HDR_VALIDDUMP, "DU64", 4) != 0) {
        snprintf(err, errsz, "傾印檔簽章不符");
        goto done;
    }
    if (len < HDR_SIZE + 0x100) {
        snprintf(err, errsz, "檔案損毀（比檔頭還小）");
        goto done;
    }
    out->dump_type = rd32(&b, HDR_DUMPTYPE);
    if (out->dump_type != DUMP_TYPE_TRIAGE) {
        snprintf(err, errsz, "目前只支援小型記憶體傾印（DumpType 4），這個檔案是 DumpType %u",
                 out->dump_type);
        goto done;
    }

    /* 2. 檔頭事實 */
    out->major          = rd32(&b, HDR_MAJOR);
    out->build          = rd32(&b, HDR_MINOR);
    out->machine        = rd32(&b, HDR_MACHINE);
    out->num_processors = rd32(&b, HDR_NUMPROC);
    out->code           = rd32(&b, HDR_BUGCHECK);
    for (int i = 0; i < 4; i++) out->params[i] = rd64(&b, HDR_PARAM1 + (uint64_t)i * 8);
    out->system_time    = rd64(&b, HDR_SYSTEMTIME);

    /* 3. Triage 區塊：驅動程式清單 */
    uint64_t tri = HDR_SIZE;
    uint32_t sizeofdump = rd32(&b, tri + TRI_SIZEOFDUMP);
    uint32_t dl_off  = rd32(&b, tri + TRI_DRIVERLIST);
    uint32_t dl_cnt  = rd32(&b, tri + TRI_DRIVERCOUNT);
    uint32_t sp_off  = rd32(&b, tri + TRI_STRINGPOOL);
    uint32_t sp_size = rd32(&b, tri + TRI_STRINGPOOLSIZE);

    /* Win10 之後，triage 區塊後面還會附加其他資料，所以 SizeOfDump 只會 <= 檔案大小 */
    if (sizeofdump <= HDR_SIZE || sizeofdump > len) {
        snprintf(err, errsz, "檔案損毀（triage 區塊大小異常）");
        goto done;
    }
    if (dl_cnt == 0 || dl_cnt > DRV_MAX_COUNT ||
        !in_range(&b, dl_off, (uint64_t)dl_cnt * DRV_ENTRY_SIZE) ||
        !in_range(&b, sp_off, sp_size)) {
        snprintf(err, errsz, "檔案損毀（驅動程式清單範圍異常）");
        goto done;
    }

    out->drivers = calloc(dl_cnt, sizeof *out->drivers);
    if (!out->drivers) { snprintf(err, errsz, "記憶體不足"); goto done; }
    for (uint32_t i = 0; i < dl_cnt; i++) {
        uint64_t e = dl_off + (uint64_t)i * DRV_ENTRY_SIZE;
        DumpDriver *d = &out->drivers[i];
        uint32_t name_off = rd32(&b, e + DRV_NAMEOFFSET);
        if (name_off < sp_off || (uint64_t)name_off >= (uint64_t)sp_off + sp_size ||
            !read_dump_string(&b, name_off, d->name, sizeof d->name)) {
            d->name[0] = '\0';
            out->bad_names++;
        }
        d->base = rd64(&b, e + DRV_DLLBASE);
        d->size = rd32(&b, e + DRV_SIZEOFIMAGE);
    }
    out->driver_count = (int)dl_cnt;
    rc = 0;

done:
    free(raw);
    if (rc) { free(out->drivers); out->drivers = NULL; out->driver_count = 0; }
    return rc;
}

const DumpDriver *dump_find_module(const DumpFacts *f, uint64_t addr)
{
    for (int i = 0; i < f->driver_count; i++) {
        const DumpDriver *d = &f->drivers[i];
        if (d->size && addr >= d->base && addr - d->base < d->size) return d;
    }
    return NULL;
}

void dump_free(DumpFacts *f)
{
    free(f->drivers);
    f->drivers = NULL;
    f->driver_count = 0;
}

void dump_format_time(uint64_t ft, char *out, size_t outsz)
{
    const uint64_t EPOCH_DIFF = 116444736000000000ULL;  /* 1601 → 1970，單位 100ns */
    if (ft <= EPOCH_DIFF) { snprintf(out, outsz, "(無)"); return; }
    time_t t = (time_t)((ft - EPOCH_DIFF) / 10000000ULL);
    struct tm *lt = localtime(&t);
    if (!lt || !strftime(out, outsz, "%Y-%m-%d %H:%M:%S", lt))
        snprintf(out, outsz, "0x%llx", (unsigned long long)ft);
}
