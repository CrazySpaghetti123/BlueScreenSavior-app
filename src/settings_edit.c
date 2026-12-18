#include "settings_edit.h"
#include "paths.h"

#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "jsonutil.h"
#include "settings.h"

/* 設定頁的欄位顯示順序（和 settings add 的提問順序相同）。新增欄位時加在所屬組別內。 */
static const SetField FIELD_ORDER[] = {
    SF_RAM_PROFILE, SF_FREQ, SF_FCLK, SF_TCL, SF_TRCD, SF_TRP, SF_TRAS, SF_TRFC, SF_VDIMM,
    SF_RATIO, SF_VCORE, SF_PBO, SF_PBO_LIMITS, SF_PPT, SF_TDC, SF_EDC, SF_BOOST, SF_CO, SF_CO_CORES, SF_VSOC,
    SF_GPU_OC, SF_GPU_CORE, SF_GPU_MEM, SF_GPU_PL, SF_GPU_UV,
};
_Static_assert(sizeof FIELD_ORDER / sizeof FIELD_ORDER[0] == SF_COUNT, "FIELD_ORDER 必須列出所有欄位");

/* ---------------- 訊息擷取 ---------------- */

static void push_msg(char ***arr, int *n, const char *s)
{
    char **p = realloc(*arr, (size_t)(*n + 1) * sizeof **arr);
    if (!p) return;
    *arr = p;
    size_t len = strlen(s) + 1;
    p[*n] = malloc(len);
    if (p[*n]) { memcpy(p[*n], s, len); (*n)++; }
}

void setmsgs_sink(void *ctx, int is_error, const char *msg)
{
    SetMsgs *m = ctx;
    static const char WARN_PREFIX[] = "（警告）";
    if (!is_error && strncmp(msg, WARN_PREFIX, sizeof WARN_PREFIX - 1) == 0) msg += sizeof WARN_PREFIX - 1;
    if (is_error) push_msg(&m->err, &m->nerr, msg);
    else push_msg(&m->warn, &m->nwarn, msg);
}

void setmsgs_free(SetMsgs *m)
{
    for (int i = 0; i < m->nerr; i++) free(m->err[i]);
    for (int i = 0; i < m->nwarn; i++) free(m->warn[i]);
    free(m->err);
    free(m->warn);
    memset(m, 0, sizeof *m);
}

void save_result_free(SaveResult *res) { setmsgs_free(&res->msgs); }

const char *save_status_name(SaveStatus s)
{
    switch (s) {
    case SE_OK:           return "ok";
    case SE_INVALID:      return "invalid";
    case SE_NEED_CONFIRM: return "need_confirm";
    case SE_CONFLICT:     return "conflict";
    case SE_DISK_INVALID: return "disk_invalid";
    case SE_IO:           return "io";
    default:              return "bad_request";
    }
}

static void add_msgs(cJSON *o, const SetMsgs *m)
{
    cJSON *e = cJSON_AddArrayToObject(o, "errors"), *w = cJSON_AddArrayToObject(o, "warnings");
    for (int i = 0; i < m->nerr; i++) cJSON_AddItemToArray(e, cJSON_CreateString(m->err[i]));
    for (int i = 0; i < m->nwarn; i++) cJSON_AddItemToArray(w, cJSON_CreateString(m->warn[i]));
}

/* ---------------- 檔案 ---------------- */

static char *read_all(const char *path, size_t *len)
{
    FILE *f = u8_fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *buf = malloc(cap);
    while (buf) {
        size_t got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (n < cap) break;
        char *p = realloc(buf, cap * 2);
        if (!p) { free(buf); buf = NULL; break; }
        buf = p;
        cap *= 2;
    }
    fclose(f);
    if (len) *len = n;
    return buf;
}

void settings_file_hash(const char *path, char *out, size_t outsz)
{
    size_t n;
    char *buf = read_all(path, &n);
    if (!buf) { snprintf(out, outsz, "missing"); return; }
    uint64_t h = 1469598103934665603ULL;   /* FNV-1a 64 */
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)buf[i]; h *= 1099511628211ULL; }
    free(buf);
    snprintf(out, outsz, "%016llx", (unsigned long long)h);
}

int settings_backup(const char *path, char *bak, size_t baksz)
{
    time_t t = time(NULL);
    struct tm *lt = localtime(&t);
    char stamp[32];
    if (!lt || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M", lt)) return 1;
    for (int k = 1; k < 100; k++) {
        if (k == 1) snprintf(bak, baksz, "%s.bak-%s", path, stamp);
        else snprintf(bak, baksz, "%s.bak-%s-%d", path, stamp, k);
        if (u8_copy_new(path, bak)) return 0;   /* 目的檔已存在時失敗，不覆蓋 */
        if (GetLastError() != ERROR_FILE_EXISTS) return 1;
    }
    return 1;
}

/* ---------------- 欄位定義 ---------------- */

static const char *kind_name(SetKind k)
{
    switch (k) {
    case SK_BOOL:      return "bool";
    case SK_VOLT:      return "volt";
    case SK_ENUM:      return "enum";
    case SK_RATIO:     return "ratio";
    case SK_VOLT_AUTO: return "volt_auto";
    case SK_INT_LIST:  return "int_list";
    default:           return "int";
    }
}

static void field_id(SetField f, char *out, size_t outsz)
{
    snprintf(out, outsz, "%s.%s", SET_GROUP_KEY[SET_FIELDS[f].group], SET_FIELDS[f].key);
}

cJSON *settings_fields_json(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *groups = cJSON_AddArrayToObject(o, "groups");
    for (int g = 0; g < G_COUNT; g++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "key", SET_GROUP_KEY[g]);
        cJSON_AddStringToObject(e, "label", SET_GROUP_LABEL[g]);
        cJSON_AddItemToArray(groups, e);
    }
    cJSON *fields = cJSON_AddArrayToObject(o, "fields");
    for (size_t i = 0; i < sizeof FIELD_ORDER / sizeof FIELD_ORDER[0]; i++) {
        SetField f = FIELD_ORDER[i];
        const SetFieldDef *d = &SET_FIELDS[f];
        char id[64], lo[32], hi[32], range[128];
        field_id(f, id, sizeof id);
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "id", id);
        cJSON_AddStringToObject(e, "group", SET_GROUP_KEY[d->group]);
        cJSON_AddStringToObject(e, "key", d->key);
        cJSON_AddStringToObject(e, "kind", kind_name(d->kind));
        cJSON_AddStringToObject(e, "label", d->prompt);
        if (d->kind == SK_ENUM) {
            cJSON *en = cJSON_AddArrayToObject(e, "enum");
            for (int k = 0; d->enum_names[k]; k++) cJSON_AddItemToArray(en, cJSON_CreateString(d->enum_names[k]));
        } else if (d->kind != SK_BOOL) {
            settings_format_value(f, d->lo, lo, sizeof lo);
            settings_format_value(f, d->hi, hi, sizeof hi);
            if (d->kind == SK_INT_LIST) snprintf(range, sizeof range, "%s～%s（超出 %d～%d 無法存檔）", lo, hi, CO_HARD_MIN, CO_HARD_MAX);
            else snprintf(range, sizeof range, "%s～%s", lo, hi);
            cJSON_AddStringToObject(e, "range", range);
        }
        cJSON_AddBoolToObject(e, "auto", d->kind == SK_RATIO || d->kind == SK_VOLT_AUTO);
        cJSON_AddItemToArray(fields, e);
    }
    cJSON *evs = cJSON_AddArrayToObject(o, "events");
    for (int i = 0; i < SET_EVENT_COUNT; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "value", SET_EVENTS[i].value);
        cJSON_AddStringToObject(e, "label", SET_EVENTS[i].label);
        cJSON_AddItemToArray(evs, e);
    }
    return o;
}

/* ---------------- 檢視資料 ---------------- */

static void add_diff(cJSON *o, const Snapshot *prev, const Snapshot *cur)
{
    if (!prev) {
        cJSON_AddStringToObject(o, "diff", "");
        cJSON_AddBoolToObject(o, "first", 1);
        return;
    }
    SnapDiff df;
    settings_diff(prev, cur, &df);
    cJSON_AddStringToObject(o, "diff", df.text);
    cJSON_AddBoolToObject(o, "first", 0);
    cJSON *dirs = cJSON_AddObjectToObject(o, "dirs");
    for (int g = 0; g < G_COUNT; g++)
        if (df.changed[g]) cJSON_AddStringToObject(dirs, SET_GROUP_LABEL[g], direction_label(df.dir[g]));
    cJSON_AddNumberToObject(o, "nchanged", df.nchanged);
}

static void add_str_or_empty(cJSON *o, const char *k, const char *v) { cJSON_AddStringToObject(o, k, v ? v : ""); }

cJSON *settings_view_json(const char *path)
{
    cJSON *o = cJSON_CreateObject();
    SetMsgs m = { 0 };
    Settings st;
    int errs = 0;
    char hash[32], now[32];

    settings_file_hash(path, hash, sizeof hash);
    settings_format_time(settings_now(1), 0, 'T', now, sizeof now);
    ju_set_sink(setmsgs_sink, &m);
    SettingsStatus ss = settings_load(path, &st, &errs);
    ju_set_sink(NULL, NULL);

    cJSON_AddBoolToObject(o, "exists", u8_is_file(path));
    cJSON_AddStringToObject(o, "status", ss == SETTINGS_OK ? "ok" : ss == SETTINGS_MISSING ? "missing" : "invalid");
    cJSON_AddStringToObject(o, "hash", hash);
    cJSON_AddStringToObject(o, "now", now);
    add_msgs(o, &m);
    cJSON *arr = cJSON_AddArrayToObject(o, "snapshots");
    for (int i = 0; ss == SETTINGS_OK && i < st.n; i++) {
        const Snapshot *s = &st.s[i];
        cJSON *e = cJSON_CreateObject();
        char t[32];
        if (s->month) settings_format_month(s->time, t, sizeof t);   /* 頁面以 YYYY-MM 顯示與輸入 */
        else settings_format_time(s->time, s->date_only, 'T', t, sizeof t);
        cJSON_AddNumberToObject(e, "src", s->src_index);
        cJSON_AddStringToObject(e, "applied_at", t);
        cJSON_AddBoolToObject(e, "date_only", s->date_only);
        cJSON_AddStringToObject(e, "date_precision", !s->precision_set ? "" : s->month ? "month" : "day");
        cJSON_AddStringToObject(e, "event", s->event ? SET_EVENTS[s->event - 1].value : "");
        add_str_or_empty(e, "label", s->label);
        add_str_or_empty(e, "note", s->note);
        add_str_or_empty(e, "bios_version", s->bios_version);
        cJSON *vals = cJSON_AddObjectToObject(e, "values");
        for (int f = 0; f < SF_COUNT; f++) {
            if (!s->has[f]) continue;
            char id[64], v[CO_TEXT_MAX];
            field_id((SetField)f, id, sizeof id);
            settings_format_field(s, (SetField)f, v, sizeof v);
            cJSON_AddStringToObject(vals, id, v);
        }
        char *ex = s->extra ? cJSON_Print(s->extra) : NULL;
        add_str_or_empty(e, "extra_text", ex);
        free(ex);
        add_diff(e, i ? &st.s[i - 1] : NULL, s);
        cJSON_AddItemToArray(arr, e);
    }
    if (ss != SETTINGS_INVALID) settings_free(&st);
    setmsgs_free(&m);
    return o;
}

/* ---------------- 套用編輯 ---------------- */

static void trim_view(const char *s, const char **b, size_t *n)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) len--;
    *b = s;
    *n = len;
}

/* 使用者輸入的文字轉成 settings.json 的值：只做字面轉換（數字、true/false、"auto"），
 * 值是否正確一律交給 settings_from_json，和 CLI 讀檔時的規則與訊息完全相同。 */
static cJSON *text_to_item(SetField f, const char *text)
{
    SetKind k = SET_FIELDS[f].kind;
    if (k == SK_INT_LIST) return settings_co_text_to_json(text);
    if (k == SK_BOOL) {
        if (ju_ieq(text, "on") || ju_ieq(text, "true") || ju_ieq(text, "yes") || strcmp(text, "1") == 0) return cJSON_CreateTrue();
        if (ju_ieq(text, "off") || ju_ieq(text, "false") || ju_ieq(text, "no") || strcmp(text, "0") == 0) return cJSON_CreateFalse();
        return cJSON_CreateString(text);
    }
    if (k == SK_ENUM || ju_ieq(text, "auto")) return cJSON_CreateString(text);
    if (f == SF_BOOST && ju_ieq(text, "disabled")) return cJSON_CreateNumber(0);   /* 同 settings add：disabled 表示關閉 */
    char *end;
    double d = strtod(text, &end);
    if (end != text && *end == '\0' && isfinite(d)) return cJSON_CreateNumber(d);
    return cJSON_CreateString(text);
}

/* 字串欄位：空白（去頭尾空白後為空）時省略，否則原樣保留 */
static int add_text_field(cJSON *dst, const cJSON *row, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(row, key);
    if (!v || cJSON_IsNull(v)) return 0;
    if (!cJSON_IsString(v)) return 1;
    const char *b;
    size_t n;
    trim_view(v->valuestring, &b, &n);
    if (n) cJSON_AddStringToObject(dst, key, v->valuestring);
    return 0;
}

/* 一列編輯資料轉成快照物件；請求格式不對時傳回 NULL */
static cJSON *row_to_snapshot(const cJSON *row, const Settings *old)
{
    if (!cJSON_IsObject(row)) return NULL;
    cJSON *o = cJSON_CreateObject();
    const cJSON *at = cJSON_GetObjectItemCaseSensitive(row, "applied_at");
    if (at && !cJSON_IsString(at)) goto bad;
    if (at) {
        const char *b;
        size_t n;
        trim_view(at->valuestring, &b, &n);
        if (n) {
            char buf[64], full[16];
            snprintf(buf, sizeof buf, "%.*s", (int)(n < 63 ? n : 63), b);
            const cJSON *dp = cJSON_GetObjectItemCaseSensitive(row, "date_precision");
            int month = cJSON_IsString(dp) && strcmp(dp->valuestring, "month") == 0;
            cJSON_AddStringToObject(o, "applied_at", month && settings_expand_month(buf, full, sizeof full) ? full : buf);
        }
    }
    if (add_text_field(o, row, "date_precision") || add_text_field(o, row, "event")) goto bad;
    if (add_text_field(o, row, "label")) goto bad;

    const cJSON *vals = cJSON_GetObjectItemCaseSensitive(row, "values");
    if (vals && !cJSON_IsObject(vals)) goto bad;
    for (int g = 0; g < G_COUNT; g++) {
        cJSON *grp = NULL;
        for (size_t i = 0; i < sizeof FIELD_ORDER / sizeof FIELD_ORDER[0]; i++) {
            SetField f = FIELD_ORDER[i];
            if (SET_FIELDS[f].group != (SetGroup)g) continue;
            char id[64];
            field_id(f, id, sizeof id);
            const cJSON *v = cJSON_GetObjectItemCaseSensitive(vals, id);
            if (!v || cJSON_IsNull(v)) continue;
            if (!cJSON_IsString(v)) goto bad;
            const char *b;
            size_t n;
            trim_view(v->valuestring, &b, &n);
            if (!n) continue;
            char *text = malloc(n + 1);   /* 每核心 CO 可能很長：不可截斷 */
            if (!text) goto bad;
            memcpy(text, b, n);
            text[n] = '\0';
            if (!grp) grp = cJSON_AddObjectToObject(o, SET_GROUP_KEY[g]);
            cJSON_AddItemToObject(grp, SET_FIELDS[f].key, text_to_item(f, text));
            free(text);
        }
    }
    if (add_text_field(o, row, "bios_version")) goto bad;

    /* extra：一律從目前檔案原樣複製，不接受頁面送來的內容 */
    const cJSON *xs = cJSON_GetObjectItemCaseSensitive(row, "extra_src");
    if (xs && !cJSON_IsNumber(xs)) goto bad;
    int src = xs ? xs->valueint : 0;
    if (src > 0) {
        int found = 0;
        for (int i = 0; i < old->n; i++) {
            if (old->s[i].src_index != src) continue;
            found = 1;
            if (old->s[i].extra) cJSON_AddItemToObject(o, "extra", cJSON_Duplicate(old->s[i].extra, 1));
        }
        if (!found) goto bad;
    }
    if (add_text_field(o, row, "note")) goto bad;
    return o;
bad:
    cJSON_Delete(o);
    return NULL;
}

cJSON *settings_co_summary(const char *text, const long long *mild, const long long *strong)
{
    cJSON *o = cJSON_CreateObject();
    const char *b;
    size_t n;
    trim_view(text, &b, &n);
    char msg[512] = "", err[256], warn[256];
    const char *state = "empty";
    if (n) {
        Snapshot s;
        CoStats st;
        memset(&s, 0, sizeof s);
        cJSON *arr = settings_co_text_to_json(b);
        if (!settings_co_from_json(arr, &s, err, sizeof err, warn, sizeof warn)) {
            state = "error";
            snprintf(msg, sizeof msg, "%s", strncmp(err, "的", strlen("的")) == 0 ? err + strlen("的") : err);
        } else {
            state = "ok";
            settings_co_stats(&s, &st);
            size_t k = (size_t)snprintf(msg, sizeof msg, "%d 核", st.n);
            if (st.known) k += (size_t)snprintf(msg + k, sizeof msg - k, "，最低 %d", st.min);
            const long long *lim[2] = { mild, strong };
            for (int j = 0; j < 2 && st.known; j++) {
                if (!lim[j]) continue;
                int c = 0;
                for (int i = 0; i < s.nco; i++) c += s.co[i] != CO_UNKNOWN && s.co[i] <= *lim[j];
                k += (size_t)snprintf(msg + k, sizeof msg - k, "，≤ %lld 有 %d 核", *lim[j], c);
            }
            if (st.known < st.n) snprintf(msg + k, sizeof msg - k, "，未知 %d 核", st.n - st.known);
        }
        cJSON_Delete(arr);
    }
    cJSON_AddStringToObject(o, "state", state);
    cJSON_AddStringToObject(o, "text", msg);
    return o;
}

static void build_preview(const Settings *st, cJSON **preview)
{
    if (!preview) return;
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < st->n; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddNumberToObject(e, "row", st->s[i].src_index);
        cJSON_AddNumberToObject(e, "prev_row", i ? st->s[i - 1].src_index : 0);
        add_diff(e, i ? &st->s[i - 1] : NULL, &st->s[i]);
        cJSON_AddItemToArray(arr, e);
    }
    *preview = arr;
}

SaveStatus settings_apply_edit(const char *path, const cJSON *req, int dry_run, SaveResult *res, cJSON **preview)
{
    memset(res, 0, sizeof *res);
    if (preview) *preview = NULL;
    const char *file = ju_basename(path);
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(req, "snapshots");
    const cJSON *base = cJSON_GetObjectItemCaseSensitive(req, "base");
    if (!cJSON_IsArray(rows) || !cJSON_IsString(base)) {
        snprintf(res->err, sizeof res->err, "編輯請求格式不對");
        return res->status = SE_BAD_REQUEST;
    }
    int confirm = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(req, "confirm"));

    /* 目前的檔案：必須有效（無效時禁止存檔，避免覆蓋使用者還沒修好的檔案），而且和載入時相同 */
    Settings old;
    memset(&old, 0, sizeof old);
    cJSON *disk = NULL;
    int exists = u8_is_file(path);
    if (exists) {
        char err[256];
        int errs = 0;
        disk = ju_load_file(path, err, sizeof err);
        if (!disk) {
            push_msg(&res->msgs.err, &res->msgs.nerr, err);
            return res->status = SE_DISK_INVALID;
        }
        ju_set_sink(setmsgs_sink, &res->msgs);
        int bad = settings_from_json(disk, file, &old, &errs);
        ju_set_sink(NULL, NULL);
        if (bad) {
            cJSON_Delete(disk);
            return res->status = SE_DISK_INVALID;
        }
        setmsgs_free(&res->msgs);   /* 目前檔案的警告不屬於這次編輯 */
    }
    char hash[32];
    settings_file_hash(path, hash, sizeof hash);
    if (strcmp(hash, base->valuestring) != 0) {
        snprintf(res->err, sizeof res->err, "%s 在載入後被其他程式改過。為了不蓋掉那些修改，這次沒有存檔；請重新載入後再編輯。", file);
        settings_free(&old);
        cJSON_Delete(disk);
        return res->status = SE_CONFLICT;
    }

    /* 組出新的文件：頂層沿用目前檔案（_note 等原樣保留），只換掉 snapshots */
    cJSON *doc = disk ? disk : cJSON_CreateObject();
    disk = NULL;
    if (!cJSON_HasObjectItem(doc, "version")) cJSON_AddNumberToObject(doc, "version", SETTINGS_VERSION);
    cJSON_DeleteItemFromObjectCaseSensitive(doc, "snapshots");
    cJSON *arr = cJSON_AddArrayToObject(doc, "snapshots");
    const cJSON *row;
    cJSON_ArrayForEach(row, rows) {
        cJSON *s = row_to_snapshot(row, &old);
        if (!s) {
            snprintf(res->err, sizeof res->err, "編輯請求格式不對");
            settings_free(&old);
            cJSON_Delete(doc);
            return res->status = SE_BAD_REQUEST;
        }
        cJSON_AddItemToArray(arr, s);
    }

    /* 驗證：和 CLI 讀檔相同的 settings_from_json */
    Settings nst;
    int errs = 0;
    ju_set_sink(setmsgs_sink, &res->msgs);
    int bad = settings_from_json(doc, file, &nst, &errs);
    ju_set_sink(NULL, NULL);
    cJSON_Delete(doc);
    settings_free(&old);
    if (bad || res->msgs.nerr) {
        if (!bad) settings_free(&nst);
        return res->status = SE_INVALID;
    }
    res->nsnap = nst.n;
    if (dry_run) {
        build_preview(&nst, preview);
        settings_free(&nst);
        return res->status = res->msgs.nwarn ? SE_NEED_CONFIRM : SE_OK;
    }
    if (res->msgs.nwarn && !confirm) {
        settings_free(&nst);
        return res->status = SE_NEED_CONFIRM;
    }

    /* 備份（不覆蓋舊備份），再先寫暫存檔後取代 */
    if (exists && settings_backup(path, res->backup, sizeof res->backup)) {
        res->backup[0] = '\0';
        snprintf(res->err, sizeof res->err, "無法建立備份檔，這次沒有寫入任何東西");
        settings_free(&nst);
        return res->status = SE_IO;
    }
    char err[256];
    if (settings_save(&nst, path, err, sizeof err)) {
        snprintf(res->err, sizeof res->err, "寫入失敗：%s（原檔沒有被改動）", err);
        settings_free(&nst);
        return res->status = SE_IO;
    }
    settings_free(&nst);
    return res->status = SE_OK;
}
