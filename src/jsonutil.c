#include "jsonutil.h"
#include "paths.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *g_lang = "zh-TW";

static JuEmbedded g_embedded;

void ju_set_embedded(JuEmbedded find) { g_embedded = find; }

cJSON *ju_load_file(const char *path, char *err, size_t errsz)
{
    char *buf;
    size_t got;
    if (strncmp(path, JU_EMBEDDED_DIR, strlen(JU_EMBEDDED_DIR)) == 0) {
        const char *p = g_embedded ? g_embedded(ju_basename(path), &got) : NULL;
        if (!p) { snprintf(err, errsz, "找不到內嵌的資料"); return NULL; }
        buf = malloc(got + 1);
        if (!buf) { snprintf(err, errsz, "記憶體不足"); return NULL; }
        memcpy(buf, p, got);
    } else {
        FILE *f = u8_fopen(path, "rb");
        if (!f) { snprintf(err, errsz, "找不到檔案"); return NULL; }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz < 0) { fclose(f); snprintf(err, errsz, "無法讀取"); return NULL; }
        buf = malloc((size_t)sz + 1);
        if (!buf) { fclose(f); snprintf(err, errsz, "記憶體不足"); return NULL; }
        got = fread(buf, 1, (size_t)sz, f);
        fclose(f);
    }
    buf[got] = '\0';

    const char *text = buf;
    if (got >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB &&
        (unsigned char)buf[2] == 0xBF)
        text += 3;  /* 略過 UTF-8 BOM（記事本存檔時可能會加） */

    const char *end = NULL;
    cJSON *root = cJSON_ParseWithOpts(text, &end, 1);
    if (!root) {
        int line = 1;
        const char *stop = end ? end : text;
        for (const char *p = text; p < stop && *p; p++)
            if (*p == '\n') line++;
        snprintf(err, errsz, "JSON 語法錯誤，大約在第 %d 行（常見原因：少了逗號、多了逗號或引號沒關）", line);
    }
    free(buf);
    return root;
}

int ju_parse_int(const cJSON *item, long long *out)
{
    if (cJSON_IsNumber(item)) {
        *out = (long long)item->valuedouble;
        return 1;
    }
    if (cJSON_IsString(item) && item->valuestring[0]) {
        char *endp;
        unsigned long long v = strtoull(item->valuestring, &endp, 0);
        if (*endp != '\0') return 0;
        *out = (long long)v;
        return 1;
    }
    return 0;
}

void ju_set_lang(const char *lang) { g_lang = lang; }

const char *ju_text(const cJSON *obj)
{
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(obj, g_lang);
    if (!cJSON_IsString(t)) t = cJSON_GetObjectItemCaseSensitive(obj, "zh-TW");
    return cJSON_IsString(t) ? t->valuestring : "";
}

int ju_ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static _Thread_local JuSink g_sink;
static _Thread_local void *g_sink_ctx;

void ju_set_sink(JuSink sink, void *ctx)
{
    g_sink = sink;
    g_sink_ctx = ctx;
}

void ju_report(int *errors, const char *file, const char *fmt, ...)
{
    va_list ap;
    if (g_sink) {
        char msg[1024];
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        g_sink(g_sink_ctx, errors != NULL, msg);
        if (errors) (*errors)++;
        return;
    }
    fprintf(stderr, "⚠ %s：", file);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    if (errors) (*errors)++;
}

const char *ju_basename(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}
