#include "settings.h"
#include "paths.h"

#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "jsonutil.h"

#define EPOCH_DIFF 116444736000000000ULL  /* 1601 → 1970，單位 100ns */

/* 列舉欄位的值與激進等級 */
static const char *const PROFILE_NAMES[]    = { "jedec", "xmp", "expo", "manual", NULL };
static const int         PROFILE_RANK[]     = { 0, 1, 1, ENUM_NO_RANK };   /* manual 只和 jedec 比得出方向 */
static const char *const PBO_LIMITS_NAMES[] = { "disabled", "auto", "manual", "motherboard", NULL };
static const int         PBO_LIMITS_RANK[]  = { 0, 0, ENUM_NO_RANK, 2 };  /* manual 只和 disabled／auto 比得出方向 */

/* 欄位表：新增欄位只要改這裡（以及 SetField 列舉）。合理範圍以內部單位表示（電壓為毫伏）。
 * tier：判定改動方向時只看「有改動的最高層」。例如拉頻率同時放寬時序、加電壓是典型的超頻，
 * 頻率（第 2 層）有改動時就不看時序與電壓，整體算「激進」而不是「混合」。 */
const SetFieldDef SET_FIELDS[SF_COUNT] = {
    [SF_FREQ]     = { "freq",        G_RAM, SK_INT,  2, +1, 1600, 10000, "RAM 頻率 freq（MT/s）", NULL, NULL },
    [SF_FCLK]     = { "fclk",        G_RAM, SK_INT,  2, +1,  800,  3000, "FCLK（MHz）", NULL, NULL },
    [SF_TCL]      = { "tcl",         G_RAM, SK_INT,  1, -1,    1,  2000, "tCL", NULL, NULL },
    [SF_TRCD]     = { "trcd",        G_RAM, SK_INT,  1, -1,    1,  2000, "tRCD", NULL, NULL },
    [SF_TRP]      = { "trp",         G_RAM, SK_INT,  1, -1,    1,  2000, "tRP", NULL, NULL },
    [SF_TRAS]     = { "tras",        G_RAM, SK_INT,  1, -1,    1,  2000, "tRAS", NULL, NULL },
    [SF_TRFC]     = { "trfc",        G_RAM, SK_INT,  1, -1,    1,  2000, "tRFC", NULL, NULL },
    [SF_VDIMM]    = { "vdimm",       G_RAM, SK_VOLT, 0, -1,  900,  2000, "VDIMM（V，例如 1.40）", NULL, NULL },
    [SF_PBO]      = { "pbo",         G_CPU, SK_BOOL, 1, +1,    0,     1, "PBO（on/off）", NULL, NULL },
    [SF_CO]       = { "co_all_core", G_CPU, SK_INT,  1, -1,  -60,    30, "Curve Optimizer 全核（例如 -20）", NULL, NULL },
    [SF_VSOC]     = { "vsoc",        G_CPU, SK_VOLT, 0, -1,  700,  1500, "VSOC（V，例如 1.10）", NULL, NULL },
    [SF_GPU_CORE] = { "core_offset", G_GPU, SK_INT,  1, +1, -1000, 3000, "GPU 核心 offset（MHz）", NULL, NULL },
    [SF_GPU_MEM]  = { "mem_offset",  G_GPU, SK_INT,  1, +1, -3000, 6000, "GPU 記憶體 offset（MHz）", NULL, NULL },
    [SF_GPU_PL]   = { "power_limit", G_GPU, SK_INT,  1, +1,    0,   200, "GPU 功耗上限（%）", NULL, NULL },

    /* 後來新增的欄位（見 add-settings-fields）。列舉的激進等級：數字越大越激進，ENUM_NO_RANK 無法比較 */
    [SF_RAM_PROFILE] = { "profile",     G_RAM, SK_ENUM,      2, +1,    0,     3, "設定來源 profile",
                         PROFILE_NAMES, PROFILE_RANK },
    [SF_RATIO]       = { "ratio",       G_CPU, SK_RATIO,     2, +1,  800,  7000, "手動全核倍頻 ratio（auto 或例如 47.5）", NULL, NULL },
    [SF_VCORE]       = { "vcore",       G_CPU, SK_VOLT_AUTO, 0, -1,  800,  1550, "核心電壓 vcore（auto 或伏特，例如 1.30）", NULL, NULL },
    [SF_PBO_LIMITS]  = { "pbo_limits",  G_CPU, SK_ENUM,      1, +1,    0,     3, "PBO Limits",
                         PBO_LIMITS_NAMES, PBO_LIMITS_RANK },
    [SF_PPT]         = { "ppt",         G_CPU, SK_INT,       1, +1,   30,   400, "PPT（W）", NULL, NULL },
    [SF_TDC]         = { "tdc",         G_CPU, SK_INT,       1, +1,   20,   300, "TDC（A）", NULL, NULL },
    [SF_EDC]         = { "edc",         G_CPU, SK_INT,       1, +1,   30,   400, "EDC（A）", NULL, NULL },
    [SF_BOOST]       = { "boost_override", G_CPU, SK_INT,    1, +1,    0,   200, "Boost Override（MHz，0 或 disabled 表示關閉，例如 +100）", NULL, NULL },
    [SF_GPU_OC]      = { "oc",          G_GPU, SK_BOOL,      2, +1,    0,     1, "GPU 有沒有超頻 oc（on/off，含曲線、offset、功耗）", NULL, NULL },
    [SF_GPU_UV]      = { "undervolt",   G_GPU, SK_BOOL,      1, +1,    0,     1, "GPU 曲線降壓 undervolt（on/off）", NULL, NULL },
    /* 差異與方向由 co_diff 處理（和 co_all_core 視為同一項設定），不走 change_vote */
    [SF_CO_CORES]    = { "co_per_core", G_CPU, SK_INT_LIST,  1, -1,  -30,    30, "Curve Optimizer 每核心（例如 -25,-20,?）", NULL, NULL },
};

const char *const SET_GROUP_KEY[G_COUNT]   = { "ram", "cpu", "gpu" };
const char *const SET_GROUP_LABEL[G_COUNT] = { "RAM", "CPU", "GPU" };

const SetEventDef SET_EVENTS[] = {
    { "bios_update_reset", "BIOS 更新重置" },
};
const int SET_EVENT_COUNT = (int)(sizeof SET_EVENTS / sizeof SET_EVENTS[0]);

static char *dup_str(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* ---------------- 時間 ---------------- */

int settings_parse_time(const char *s, uint64_t *ft, int *date_only)
{
    int Y, M, D, h = 0, m = 0, n = 0;
    if (!s || sscanf(s, "%4d-%2d-%2d%n", &Y, &M, &D, &n) != 3) return 0;
    const char *p = s + n;
    int donly;
    if (*p == '\0') {
        donly = 1;
    } else if (*p == 'T' || *p == ' ') {
        int n2 = 0;
        if (sscanf(p + 1, "%2d:%2d%n", &h, &m, &n2) != 2 || p[1 + n2] != '\0') return 0;
        donly = 0;
    } else {
        return 0;
    }
    if (Y < 1980 || Y > 2999 || M < 1 || M > 12 || D < 1 || D > 31 || h < 0 || h > 23 || m < 0 || m > 59)
        return 0;

    struct tm tm = { 0 };
    tm.tm_year = Y - 1900;
    tm.tm_mon = M - 1;
    tm.tm_mday = D;
    tm.tm_hour = h;
    tm.tm_min = m;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    if (t == (time_t)-1 || tm.tm_mday != D || tm.tm_mon != M - 1) return 0;  /* 擋掉 2 月 31 日之類 */
    *ft = (uint64_t)t * 10000000ULL + EPOCH_DIFF;
    if (date_only) *date_only = donly;
    return 1;
}

void settings_format_time(uint64_t ft, int date_only, char sep, char *out, size_t outsz)
{
    if (ft <= EPOCH_DIFF) { snprintf(out, outsz, "(無)"); return; }
    time_t t = (time_t)((ft - EPOCH_DIFF) / 10000000ULL);
    struct tm *lt = localtime(&t);
    if (!lt) { snprintf(out, outsz, "?"); return; }
    if (date_only)
        snprintf(out, outsz, "%04d-%02d-%02d", lt->tm_year + 1900, lt->tm_mon + 1, lt->tm_mday);
    else
        snprintf(out, outsz, "%04d-%02d-%02d%c%02d:%02d", lt->tm_year + 1900, lt->tm_mon + 1,
                 lt->tm_mday, sep, lt->tm_hour, lt->tm_min);
}

uint64_t settings_now(int to_minute)
{
    time_t t = time(NULL);
    if (to_minute) t -= t % 60;
    return (uint64_t)t * 10000000ULL + EPOCH_DIFF;
}

/* ---------------- 快照脈絡 ---------------- */

int settings_event_index(const char *value)
{
    for (int i = 0; i < SET_EVENT_COUNT; i++)
        if (ju_ieq(SET_EVENTS[i].value, value)) return i + 1;
    return 0;
}

int settings_expand_month(const char *text, char *out, size_t outsz)
{
    for (int i = 0; i < 7; i++)
        if (i == 4 ? text[i] != '-' : text[i] < '0' || text[i] > '9') return 0;
    if (text[7]) return 0;
    snprintf(out, outsz, "%s-01", text);
    return 1;
}

uint64_t settings_window_end(const Snapshot *s)
{
    if (!s->month) return 0;
    time_t t = (time_t)((s->time - EPOCH_DIFF) / 10000000ULL);
    struct tm *lt = localtime(&t);
    if (!lt) return s->time;
    /* 以月曆計算次月 1 日（mktime 會處理 12 月跨年） */
    struct tm nx = { 0 };
    nx.tm_year = lt->tm_year;
    nx.tm_mon = lt->tm_mon + 1;
    nx.tm_mday = 1;
    nx.tm_isdst = -1;
    time_t e = mktime(&nx);
    return e == (time_t)-1 ? s->time : (uint64_t)e * 10000000ULL + EPOCH_DIFF;
}

int settings_window_of(const Settings *st, uint64_t t)
{
    for (int i = 0; i < st->n; i++)
        if (st->s[i].month && t >= st->s[i].time && t < settings_window_end(&st->s[i])) return i;
    return -1;
}

void settings_format_month(uint64_t ft, char *out, size_t outsz)
{
    char d[32];
    settings_format_time(ft, 1, ' ', d, sizeof d);
    snprintf(out, outsz, "%.7s", d);
}

void settings_format_date(const Snapshot *s, int date_only, char sep, char *out, size_t outsz)
{
    if (!s->month) { settings_format_time(s->time, date_only, sep, out, outsz); return; }
    char m[16];
    settings_format_month(s->time, m, sizeof m);
    snprintf(out, outsz, "%s（確切日期不確定）", m);
}

/* ---------------- 數值 ---------------- */

static int is_auto_kind(SetKind k) { return k == SK_RATIO || k == SK_VOLT_AUTO; }

int settings_gpu_oc_only(const Snapshot *s)
{
    return s->has[SF_GPU_OC] && s->val[SF_GPU_OC] && !s->has[SF_GPU_CORE] && !s->has[SF_GPU_MEM] && !s->has[SF_GPU_PL];
}

int settings_enum_index(SetField f, const char *name)
{
    const char *const *names = SET_FIELDS[f].enum_names;
    for (int i = 0; names && names[i]; i++)
        if (ju_ieq(names[i], name)) return i;
    return -1;
}

void settings_enum_list(SetField f, char *out, size_t outsz)
{
    const char *const *names = SET_FIELDS[f].enum_names;
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; names && names[i] && o < outsz; i++) {
        int w = snprintf(out + o, outsz - o, "%s%s", i ? "、" : "", names[i]);
        if (w > 0) o += (size_t)w;
    }
}

/* 倍頻：小數轉成 ×100 的整數，必須是 0.25 的倍數 */
static int ratio_from_double(double d, long long *out)
{
    if (!(d > 0) || d > 1000) return 0;
    long long v = llround(d * 100.0);
    if (fabs(d * 100.0 - (double)v) > 1e-6 || v % 25 != 0) return 0;
    *out = v;
    return 1;
}

static void format_volt(long long v, char *out, size_t outsz)
{
    if (v % 10 == 0) snprintf(out, outsz, "%lld.%02lld", v / 1000, (v % 1000) / 10);
    else             snprintf(out, outsz, "%lld.%03lld", v / 1000, v % 1000);
}

void settings_format_value(SetField f, long long v, char *out, size_t outsz)
{
    const SetFieldDef *d = &SET_FIELDS[f];
    if (is_auto_kind(d->kind) && v == SET_AUTO) { snprintf(out, outsz, "auto"); return; }
    switch (d->kind) {
    case SK_BOOL: snprintf(out, outsz, "%s", v ? "on" : "off"); break;
    case SK_VOLT:
    case SK_VOLT_AUTO: format_volt(v, out, outsz); break;
    case SK_RATIO: snprintf(out, outsz, "%lld.%02lld", v / 100, v % 100); break;
    case SK_ENUM: {
        int n = 0;
        while (d->enum_names[n]) n++;
        snprintf(out, outsz, "%s", v >= 0 && v < n ? d->enum_names[v] : "?");
        break;
    }
    default: snprintf(out, outsz, "%lld", v); break;
    }
}

int settings_parse_value(SetField f, const char *text, long long *out)
{
    char *end;
    SetKind kind = SET_FIELDS[f].kind;
    if (is_auto_kind(kind) && ju_ieq(text, "auto")) { *out = SET_AUTO; return 1; }
    if (f == SF_BOOST && ju_ieq(text, "disabled")) { *out = 0; return 1; }
    switch (kind) {
    case SK_ENUM: {
        int i = settings_enum_index(f, text);
        if (i < 0) {   /* 也接受 1 起算的編號 */
            long long k = strtoll(text, &end, 10);
            int n = 0;
            while (SET_FIELDS[f].enum_names[n]) n++;
            if (end == text || *end || k < 1 || k > n) return 0;
            i = (int)k - 1;
        }
        *out = i;
        return 1;
    }
    case SK_RATIO: {
        double d = strtod(text, &end);
        if (end == text || *end) return 0;
        return ratio_from_double(d, out);
    }
    case SK_VOLT_AUTO:
        kind = SK_VOLT;
        /* fall through */
    default:
        break;
    }
    switch (kind) {
    case SK_BOOL:
        if (ju_ieq(text, "on") || ju_ieq(text, "y") || ju_ieq(text, "yes") || ju_ieq(text, "true") ||
            strcmp(text, "1") == 0) { *out = 1; return 1; }
        if (ju_ieq(text, "off") || ju_ieq(text, "n") || ju_ieq(text, "no") || ju_ieq(text, "false") ||
            strcmp(text, "0") == 0) { *out = 0; return 1; }
        return 0;
    case SK_VOLT: {
        double d = strtod(text, &end);
        if (end == text || *end || d <= 0 || d > 10) return 0;
        *out = llround(d * 1000.0);
        return 1;
    }
    default: {
        long long v = strtoll(text, &end, 10);
        if (end == text || *end) return 0;
        *out = v;
        return 1;
    }
    }
}

int settings_in_range(SetField f, long long v)
{
    if (v == SET_AUTO && is_auto_kind(SET_FIELDS[f].kind)) return 1;
    return v >= SET_FIELDS[f].lo && v <= SET_FIELDS[f].hi;
}

/* ---------------- 每核心 CO ---------------- */

int settings_co_stats(const Snapshot *s, CoStats *out)
{
    memset(out, 0, sizeof *out);
    if (!s->has[SF_CO_CORES]) return 0;
    out->n = s->nco;
    for (int i = 0; i < s->nco; i++) {
        if (s->co[i] == CO_UNKNOWN) continue;
        if (!out->known || s->co[i] < out->min) out->min = s->co[i];
        out->known++;
    }
    return 1;
}

cJSON *settings_co_text_to_json(const char *text)
{
    cJSON *arr = cJSON_CreateArray();
    const char *p = text;
    for (int i = 0;; i++) {
        const char *e = strchr(p, ',');
        const char *b = p, *z = e ? e : p + strlen(p);
        while (b < z && (*b == ' ' || *b == '\t')) b++;
        while (z > b && (z[-1] == ' ' || z[-1] == '\t')) z--;
        size_t n = (size_t)(z - b);
        char buf[32];
        snprintf(buf, sizeof buf, "%.*s", (int)(n < sizeof buf - 1 ? n : sizeof buf - 1), b);
        const char *d = buf + (buf[0] == '-' || buf[0] == '+');
        size_t nd = strspn(d, "0123456789");
        if ((n == 0 && i > 0 && e) || strcmp(buf, "?") == 0) cJSON_AddItemToArray(arr, cJSON_CreateNull());
        else if (nd > 0 && nd <= 9 && d[nd] == '\0' && n < sizeof buf - 1) cJSON_AddItemToArray(arr, cJSON_CreateNumber(atoi(buf)));
        else cJSON_AddItemToArray(arr, cJSON_CreateString(buf));
        if (!e) break;
        p = e + 1;
    }
    return arr;
}

int settings_co_from_json(const cJSON *arr, Snapshot *s, char *err, size_t errsz, char *warn, size_t warnsz)
{
    const SetFieldDef *d = &SET_FIELDS[SF_CO_CORES];
    err[0] = warn[0] = '\0';
    if (!cJSON_IsArray(arr)) {
        snprintf(err, errsz, "應為陣列，依核心編號排列，例如 [-25, -20, null]（null 表示不知道）");
        return 0;
    }
    int n = cJSON_GetArraySize(arr);
    if (n < 1 || n > CO_CORES_MAX) {
        snprintf(err, errsz, "應有 1～%d 核，目前是 %d 核（不知道請直接省略這個欄位）", CO_CORES_MAX, n);
        return 0;
    }
    int vals[CO_CORES_MAX], i = 0, known = 0, odd = -1;
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        if (cJSON_IsNull(e)) { vals[i++] = CO_UNKNOWN; continue; }
        if (cJSON_IsString(e) && !e->valuestring[0]) {
            snprintf(err, errsz, "的核心 %d 是空白（開頭或結尾多了逗號？）；不知道請填 ?（檔案中寫 null）", i);
            return 0;
        }
        if (!cJSON_IsNumber(e) || e->valuedouble != floor(e->valuedouble)) {
            snprintf(err, errsz, "的核心 %d 應為整數；不知道請填 ?（檔案中寫 null）", i);
            return 0;
        }
        if (e->valuedouble < CO_HARD_MIN || e->valuedouble > CO_HARD_MAX) {
            snprintf(err, errsz, "的核心 %d = %.0f 超出允許範圍 %d～%d，請確認是否漏了逗號", i, e->valuedouble, CO_HARD_MIN, CO_HARD_MAX);
            return 0;
        }
        vals[i] = (int)e->valuedouble;
        if (odd < 0 && !settings_in_range(SF_CO_CORES, vals[i])) odd = i;
        known++;
        i++;
    }
    if (!known) snprintf(warn, warnsz, "沒有任何已知核心，視為沒有記錄");
    else if (odd >= 0)
        snprintf(warn, warnsz, "的核心 %d = %d 超出常見範圍 %lld～%lld，請確認是否輸入錯誤", odd, vals[odd], d->lo, d->hi);
    s->has[SF_CO_CORES] = 1;
    s->nco = n;
    memcpy(s->co, vals, (size_t)n * sizeof vals[0]);
    return 1;
}

void settings_co_dist(const Snapshot *s, char *out, size_t outsz)
{
    enum { SHOW = 4 };   /* 最多列出幾種數值 */
    CoStats st;
    settings_co_stats(s, &st);
    size_t o = (size_t)snprintf(out, outsz, "共 %d 核：", st.n);
    int shown = 0, prev = CO_UNKNOWN, first = 1;
    for (int k = 0; k < SHOW && shown < st.known && o < outsz; k++) {
        int v = CO_HARD_MAX + 1, cnt = 0;   /* 比 prev 大的最小值 */
        for (int i = 0; i < s->nco; i++)
            if (s->co[i] != CO_UNKNOWN && s->co[i] > prev && s->co[i] < v) v = s->co[i];
        for (int i = 0; i < s->nco; i++) cnt += s->co[i] == v;
        o += (size_t)snprintf(out + o, outsz - o, "%s%d×%d", first ? "" : "、", v, cnt);
        shown += cnt;
        prev = v;
        first = 0;
    }
    if (shown < st.known && o < outsz) { o += (size_t)snprintf(out + o, outsz - o, "、其餘×%d", st.known - shown); }
    if (st.known < st.n && o < outsz) snprintf(out + o, outsz - o, "%s未知×%d", first ? "" : "、", st.n - st.known);
}

void settings_format_field(const Snapshot *s, SetField f, char *out, size_t outsz)
{
    if (SET_FIELDS[f].kind != SK_INT_LIST) { settings_format_value(f, s->val[f], out, outsz); return; }
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i < s->nco && o < outsz; i++) {
        if (s->co[i] == CO_UNKNOWN) o += (size_t)snprintf(out + o, outsz - o, "%s?", i ? "," : "");
        else o += (size_t)snprintf(out + o, outsz - o, "%s%d", i ? "," : "", s->co[i]);
    }
}

void settings_copy_field(Snapshot *dst, const Snapshot *src, SetField f)
{
    dst->has[f] = src->has[f];
    dst->val[f] = src->val[f];
    if (f == SF_CO_CORES) {
        dst->nco = src->nco;
        memcpy(dst->co, src->co, sizeof dst->co);
    }
}

/* ---------------- 載入與驗證 ---------------- */

void snapshot_free(Snapshot *s)
{
    free(s->label);
    free(s->note);
    free(s->bios_version);
    cJSON_Delete(s->extra);
    memset(s, 0, sizeof *s);
}

void settings_free(Settings *st)
{
    for (int i = 0; i < st->n; i++) snapshot_free(&st->s[i]);
    free(st->s);
    cJSON_Delete(st->doc);
    memset(st, 0, sizeof *st);
}

static int find_field(SetGroup g, const char *key)
{
    for (int f = 0; f < SF_COUNT; f++)
        if (SET_FIELDS[f].group == g && strcmp(SET_FIELDS[f].key, key) == 0) return f;
    return -1;
}

static int group_of_key(const char *key)
{
    for (int g = 0; g < G_COUNT; g++)
        if (strcmp(SET_GROUP_KEY[g], key) == 0) return g;
    return -1;
}

/* 解析一組欄位（ram／cpu／gpu）；傳回錯誤數 */
static int parse_group(const cJSON *obj, SetGroup g, int idx, const char *file, Snapshot *s, int *errors)
{
    int bad = 0;
    const char *gk = SET_GROUP_KEY[g];
    if (!cJSON_IsObject(obj)) {
        ju_report(errors, file, "第 %d 筆快照的 %s 應為物件", idx, gk);
        return 1;
    }
    const cJSON *e;
    cJSON_ArrayForEach(e, obj) {
        int f = find_field(g, e->string);
        if (f < 0) {
            ju_report(errors, file, "第 %d 筆快照 %s 有未知欄位 %s（欄位名稱一律小寫；其他資訊請放在 extra）",
                      idx, gk, e->string);
            bad++;
            continue;
        }
        long long v;
        SetKind kind = SET_FIELDS[f].kind;
        if (cJSON_IsString(e) && ju_ieq(e->valuestring, "auto") && !is_auto_kind(kind) && kind != SK_ENUM) {
            ju_report(errors, file, "第 %d 筆快照 %s.%s 不接受 \"auto\"（不知道請直接省略這個欄位）", idx, gk, e->string);
            bad++;
            continue;
        }
        if (is_auto_kind(kind) && cJSON_IsString(e) && ju_ieq(e->valuestring, "auto")) {
            s->has[f] = 1;
            s->val[f] = SET_AUTO;
            continue;
        }
        if (kind == SK_INT_LIST) {
            char err[256], warn[256];
            if (!settings_co_from_json(e, s, err, sizeof err, warn, sizeof warn)) {
                ju_report(errors, file, "第 %d 筆快照 %s.%s %s", idx, gk, e->string, err);
                bad++;
            } else if (warn[0]) {
                ju_report(NULL, file, "（警告）第 %d 筆快照 %s.%s %s", idx, gk, e->string, warn);
            }
            continue;
        }
        if (kind == SK_VOLT_AUTO) kind = SK_VOLT;
        switch (kind) {
        case SK_ENUM: {
            int i = cJSON_IsString(e) ? settings_enum_index((SetField)f, e->valuestring) : -1;
            if (i < 0) {
                char list[128];
                settings_enum_list((SetField)f, list, sizeof list);
                ju_report(errors, file, "第 %d 筆快照 %s.%s 的值不正確，可用的值：%s", idx, gk, e->string, list);
                bad++;
                continue;
            }
            v = i;
            break;
        }
        case SK_RATIO:
            if (!cJSON_IsNumber(e) || !ratio_from_double(e->valuedouble, &v)) {
                ju_report(errors, file, "第 %d 筆快照 %s.%s 應為 \"auto\" 或倍頻數字（步進 0.25，例如 47.5）",
                          idx, gk, e->string);
                bad++;
                continue;
            }
            break;
        case SK_BOOL:
            if (!cJSON_IsBool(e)) {
                ju_report(errors, file, "第 %d 筆快照 %s.%s 應為 true/false", idx, gk, e->string);
                bad++;
                continue;
            }
            v = cJSON_IsTrue(e);
            break;
        case SK_VOLT:
            if (!cJSON_IsNumber(e) || e->valuedouble <= 0 || e->valuedouble > 10) {
                ju_report(errors, file, "第 %d 筆快照 %s.%s 應為伏特數字（例如 1.40）", idx, gk, e->string);
                bad++;
                continue;
            }
            v = llround(e->valuedouble * 1000.0);
            break;
        default:
            if (!cJSON_IsNumber(e) || e->valuedouble != floor(e->valuedouble)) {
                ju_report(errors, file, "第 %d 筆快照 %s.%s 應為整數", idx, gk, e->string);
                bad++;
                continue;
            }
            v = (long long)e->valuedouble;
            break;
        }
        s->has[f] = 1;
        s->val[f] = v;
        if (!settings_in_range((SetField)f, v)) {
            char a[32], lo[32], hi[32];
            settings_format_value((SetField)f, v, a, sizeof a);
            settings_format_value((SetField)f, SET_FIELDS[f].lo, lo, sizeof lo);
            settings_format_value((SetField)f, SET_FIELDS[f].hi, hi, sizeof hi);
            ju_report(NULL, file, "（警告）第 %d 筆快照 %s.%s = %s 超出常見範圍 %s～%s，請確認是否輸入錯誤",
                      idx, gk, e->string, a, lo, hi);
        }
    }
    /* 兩種寫法描述同一件事：不猜哪一個才對（0 也是明確的值） */
    if (g == G_CPU && cJSON_GetObjectItemCaseSensitive(obj, SET_FIELDS[SF_CO].key) &&
        cJSON_GetObjectItemCaseSensitive(obj, SET_FIELDS[SF_CO_CORES].key)) {
        ju_report(errors, file, "第 %d 筆快照的 cpu.co_all_core 與 cpu.co_per_core 不能同時填寫；"
                  "全核都一樣請只留 co_all_core，每核心不同請只留 co_per_core", idx);
        bad++;
    }
    return bad;
}

static int parse_string_field(const cJSON *e, int idx, const char *file, char **dst, int *errors)
{
    if (!cJSON_IsString(e)) {
        ju_report(errors, file, "第 %d 筆快照的 %s 應為字串", idx, e->string);
        return 1;
    }
    *dst = dup_str(e->valuestring);
    return 0;
}

/* 彼此矛盾的組合：只警告，照常載入，也照常參與差異判定（不替使用者修正資料） */
static void warn_inconsistent(const Snapshot *s, int idx, const char *file)
{
    const int PL_DISABLED = 0, PL_AUTO = 1, PL_MANUAL = 2;
    if (s->has[SF_PBO] && !s->val[SF_PBO]) {
        if (s->has[SF_PBO_LIMITS] && s->val[SF_PBO_LIMITS] != PL_DISABLED && s->val[SF_PBO_LIMITS] != PL_AUTO)
            ju_report(NULL, file, "（警告）第 %d 筆快照 PBO 關閉，pbo_limits 通常不生效", idx);
        if (s->has[SF_BOOST] && s->val[SF_BOOST] > 0)
            ju_report(NULL, file, "（警告）第 %d 筆快照 PBO 關閉，boost_override 通常不生效", idx);
    }
    if ((s->has[SF_PPT] || s->has[SF_TDC] || s->has[SF_EDC]) &&
        !(s->has[SF_PBO_LIMITS] && s->val[SF_PBO_LIMITS] == PL_MANUAL))
        ju_report(NULL, file, "（警告）第 %d 筆快照填了 ppt／tdc／edc，但 pbo_limits 不是 manual，這些值通常不生效", idx);
    if (s->has[SF_GPU_OC] && !s->val[SF_GPU_OC] &&
        ((s->has[SF_GPU_CORE] && s->val[SF_GPU_CORE]) || (s->has[SF_GPU_MEM] && s->val[SF_GPU_MEM]) ||
         (s->has[SF_GPU_PL] && s->val[SF_GPU_PL] != 100)))
        ju_report(NULL, file, "（警告）第 %d 筆快照 gpu.oc 為 off，卻有 offset 或功耗上限不是 100，請確認", idx);
    if (s->has[SF_RATIO] && s->val[SF_RATIO] != SET_AUTO && s->has[SF_PBO] && s->val[SF_PBO])
        ju_report(NULL, file, "（警告）第 %d 筆快照同時有手動倍頻與 PBO 開啟，手動倍頻通常會停用 PBO，請確認", idx);
}

/* 解析一筆快照；傳回錯誤數 */
static int parse_snapshot(const cJSON *e, int idx, const char *file, Snapshot *s, int *errors)
{
    memset(s, 0, sizeof *s);
    s->src_index = idx;
    if (!cJSON_IsObject(e)) {
        ju_report(errors, file, "第 %d 筆快照應為物件", idx);
        return 1;
    }
    int bad = 0, has_time = 0;
    const char *at = "";
    const cJSON *k;
    cJSON_ArrayForEach(k, e) {
        const char *key = k->string;
        int g;
        if (strcmp(key, "applied_at") == 0) {
            if (!cJSON_IsString(k) || !settings_parse_time(k->valuestring, &s->time, &s->date_only)) {
                char full[16];
                ju_report(errors, file,
                          "第 %d 筆快照的 applied_at 格式錯誤（請用 \"2026-10-15\" 或 \"2026-10-15T21:30\"）%s", idx,
                          cJSON_IsString(k) && settings_expand_month(k->valuestring, full, sizeof full) ?
                          "；只記得月份時，檔案中請寫該月 01 日並加上 \"date_precision\": \"month\"，設定頁請勾選「只記到月份」" : "");
                bad++;
            } else {
                has_time = 1;
                at = k->valuestring;
            }
        } else if (strcmp(key, "date_precision") == 0) {
            if (cJSON_IsString(k) && (ju_ieq(k->valuestring, "day") || ju_ieq(k->valuestring, "month"))) {
                s->precision_set = 1;
                s->month = ju_ieq(k->valuestring, "month");
            } else {
                ju_report(errors, file, "第 %d 筆快照的 date_precision 值不正確（可用：day、month）", idx);
                bad++;
            }
        } else if (strcmp(key, "event") == 0) {
            s->event = cJSON_IsString(k) ? settings_event_index(k->valuestring) : 0;
            if (!s->event) {
                char list[160];
                size_t o = 0;
                for (int i = 0; i < SET_EVENT_COUNT && o < sizeof list; i++)
                    o += (size_t)snprintf(list + o, sizeof list - o, "%s%s", i ? "、" : "", SET_EVENTS[i].value);
                ju_report(errors, file, "第 %d 筆快照的 event 值不正確（可用：%s；沒有事件請省略這個欄位）", idx, list);
                bad++;
            }
        } else if (strcmp(key, "label") == 0) {
            bad += parse_string_field(k, idx, file, &s->label, errors);
        } else if (strcmp(key, "note") == 0) {
            bad += parse_string_field(k, idx, file, &s->note, errors);
        } else if (strcmp(key, "bios_version") == 0) {
            bad += parse_string_field(k, idx, file, &s->bios_version, errors);
        } else if (strcmp(key, "extra") == 0) {
            if (!cJSON_IsObject(k)) {
                ju_report(errors, file, "第 %d 筆快照的 extra 應為物件", idx);
                bad++;
            } else {
                s->extra = cJSON_Duplicate(k, 1);
            }
        } else if ((g = group_of_key(key)) >= 0) {
            bad += parse_group(k, (SetGroup)g, idx, file, s, errors);
        } else {
            ju_report(errors, file, "第 %d 筆快照有未知欄位 %s", idx, key);
            bad++;
        }
    }
    if (!has_time && !bad) {
        ju_report(errors, file, "第 %d 筆快照缺少 applied_at", idx);
        bad++;
    }
    if (has_time && s->month) {
        char day[16];
        settings_format_time(s->time, 1, ' ', day, sizeof day);
        if (!s->date_only || strcmp(day + 8, "01") != 0) {
            ju_report(errors, file, "第 %d 筆快照的 applied_at = %s 和 date_precision 不符：month 時必須是該月 01 日，"
                      "而且不含時刻（例如 \"%.7s-01\"）；記得確切日期時請改用 day（設定頁請取消勾選「只記到月份」）", idx, at, day);
            bad++;
        }
    }
    if (!bad) warn_inconsistent(s, idx, file);
    return bad;
}

static int cmp_snap(const void *a, const void *b)
{
    const Snapshot *x = a, *y = b;
    return (x->time > y->time) - (x->time < y->time);
}

int settings_from_json(const cJSON *root, const char *file, Settings *out, int *errors)
{
    memset(out, 0, sizeof *out);
    if (!cJSON_IsObject(root)) { ju_report(errors, file, "頂層應為物件"); return 1; }

    long long ver;
    if (!ju_parse_int(cJSON_GetObjectItemCaseSensitive(root, "version"), &ver)) {
        ju_report(errors, file, "缺少 version（目前為 %d）", SETTINGS_VERSION);
        return 1;
    }
    if (ver != SETTINGS_VERSION) {
        ju_report(errors, file, "不認得的 version %lld（這個版本的程式只支援 %d）", ver, SETTINGS_VERSION);
        return 1;
    }
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "snapshots");
    if (!cJSON_IsArray(arr)) { ju_report(errors, file, "缺少 snapshots 陣列"); return 1; }

    int cap = cJSON_GetArraySize(arr);
    out->s = calloc((size_t)(cap ? cap : 1), sizeof *out->s);
    if (!out->s) return 1;

    int bad = 0, idx = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        idx++;
        Snapshot s;
        if (parse_snapshot(e, idx, file, &s, errors)) {
            snapshot_free(&s);
            bad++;
            continue;
        }
        out->s[out->n++] = s;
    }
    if (out->n > 1) qsort(out->s, (size_t)out->n, sizeof *out->s, cmp_snap);
    for (int i = 1; i < out->n; i++) {
        if (out->s[i].time == out->s[i - 1].time) {
            ju_report(errors, file, "第 %d 筆和第 %d 筆快照的時間相同", out->s[i - 1].src_index, out->s[i].src_index);
            bad++;
        }
    }
    if (bad) { settings_free(out); return 1; }
    /* 只記到月份、同一個月又有其他快照：順序無法確認，以 month 那筆為最早 */
    for (int i = 0; i < out->n; i++) {
        uint64_t end = settings_window_end(&out->s[i]);
        for (int j = i + 1; end && j < out->n && out->s[j].time < end; j++) {
            char m[16];
            settings_format_month(out->s[i].time, m, sizeof m);
            ju_report(NULL, file, "（警告）第 %d 筆快照只記到 %s，同一個月還有第 %d 筆；會當成第 %d 筆在前。順序不對的話，請填確切日期",
                      out->s[i].src_index, m, out->s[j].src_index, out->s[i].src_index);
        }
    }
    out->doc = cJSON_Duplicate(root, 1);
    return 0;
}

SettingsStatus settings_load(const char *path, Settings *out, int *errors)
{
    memset(out, 0, sizeof *out);
    if (!u8_is_file(path)) return SETTINGS_MISSING;

    char err[256];
    const char *file = ju_basename(path);
    cJSON *doc = ju_load_file(path, err, sizeof err);
    if (!doc) { ju_report(errors, file, "%s", err); return SETTINGS_INVALID; }
    int rc = settings_from_json(doc, file, out, errors);
    cJSON_Delete(doc);
    return rc ? SETTINGS_INVALID : SETTINGS_OK;
}

/* ---------------- 寫回 ---------------- */

static cJSON *snapshot_to_json(const Snapshot *s)
{
    cJSON *o = cJSON_CreateObject();
    char t[32];
    settings_format_time(s->time, s->date_only, 'T', t, sizeof t);
    cJSON_AddStringToObject(o, "applied_at", t);
    if (s->precision_set) cJSON_AddStringToObject(o, "date_precision", s->month ? "month" : "day");
    if (s->event) cJSON_AddStringToObject(o, "event", SET_EVENTS[s->event - 1].value);
    if (s->label) cJSON_AddStringToObject(o, "label", s->label);
    for (int g = 0; g < G_COUNT; g++) {
        cJSON *grp = NULL;
        for (int f = 0; f < SF_COUNT; f++) {
            if (SET_FIELDS[f].group != (SetGroup)g || !s->has[f]) continue;
            if (!grp) grp = cJSON_AddObjectToObject(o, SET_GROUP_KEY[g]);
            SetKind kind = SET_FIELDS[f].kind;
            if (is_auto_kind(kind) && s->val[f] == SET_AUTO) {
                cJSON_AddStringToObject(grp, SET_FIELDS[f].key, "auto");
                continue;
            }
            switch (kind) {
            case SK_BOOL: cJSON_AddBoolToObject(grp, SET_FIELDS[f].key, s->val[f] != 0); break;
            case SK_ENUM: {
                char v[32];
                settings_format_value((SetField)f, s->val[f], v, sizeof v);
                cJSON_AddStringToObject(grp, SET_FIELDS[f].key, v);
                break;
            }
            case SK_RATIO:
            case SK_VOLT_AUTO:
            case SK_VOLT: {
                char v[32];
                settings_format_value((SetField)f, s->val[f], v, sizeof v);
                cJSON_AddRawToObject(grp, SET_FIELDS[f].key, v);
                break;
            }
            case SK_INT_LIST: {
                cJSON *a = cJSON_AddArrayToObject(grp, SET_FIELDS[f].key);
                for (int i = 0; i < s->nco; i++)
                    cJSON_AddItemToArray(a, s->co[i] == CO_UNKNOWN ? cJSON_CreateNull() : cJSON_CreateNumber(s->co[i]));
                break;
            }
            default: cJSON_AddNumberToObject(grp, SET_FIELDS[f].key, (double)s->val[f]); break;
            }
        }
    }
    if (s->bios_version) cJSON_AddStringToObject(o, "bios_version", s->bios_version);
    if (s->extra) cJSON_AddItemToObject(o, "extra", cJSON_Duplicate(s->extra, 1));
    if (s->note) cJSON_AddStringToObject(o, "note", s->note);
    return o;
}

int settings_save(const Settings *st, const char *path, char *err, size_t errsz)
{
    cJSON *doc = st->doc ? cJSON_Duplicate(st->doc, 1) : cJSON_CreateObject();
    if (!doc) { snprintf(err, errsz, "記憶體不足"); return 1; }
    cJSON_DeleteItemFromObjectCaseSensitive(doc, "version");
    cJSON_DeleteItemFromObjectCaseSensitive(doc, "snapshots");
    cJSON_AddNumberToObject(doc, "version", SETTINGS_VERSION);
    cJSON *arr = cJSON_AddArrayToObject(doc, "snapshots");
    for (int i = 0; i < st->n; i++) cJSON_AddItemToArray(arr, snapshot_to_json(&st->s[i]));

    int rc = settings_write_json(doc, path, err, errsz);
    cJSON_Delete(doc);
    return rc;
}

int settings_write_json(const cJSON *doc, const char *path, char *err, size_t errsz)
{
    char *raw = cJSON_Print(doc);
    if (!raw) { snprintf(err, errsz, "記憶體不足"); return 1; }
    /* cJSON 以 tab 縮排、冒號後接 tab；改成 2 個空格，方便使用者手動編輯。
     * JSON 字串內的 tab 一定會被跳脫成 \t，所以輸出中的原始 tab 都是排版用的。 */
    size_t rawlen = strlen(raw);
    char *text = malloc(rawlen * 2 + 1);
    if (!text) { free(raw); snprintf(err, errsz, "記憶體不足"); return 1; }
    size_t o = 0;
    for (const char *p = raw; *p; p++) {
        if (*p != '\t') { text[o++] = *p; continue; }
        if (p > raw && p[-1] == ':') { text[o++] = ' '; continue; }
        text[o++] = ' ';
        text[o++] = ' ';
    }
    text[o] = '\0';
    free(raw);

    char tmp[U8_PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    data_dir_prepare(path);
    FILE *f = u8_fopen(tmp, "wb");
    if (!f) { free(text); snprintf(err, errsz, "無法建立暫存檔 %s", tmp); return 1; }
    size_t len = strlen(text);
    int ok = fwrite(text, 1, len, f) == len && fputs("\n", f) >= 0;
    ok = (fflush(f) == 0) && ok;
    ok = (fclose(f) == 0) && ok;
    free(text);
    if (!ok) { u8_delete(tmp); snprintf(err, errsz, "寫入暫存檔失敗"); return 1; }
    if (!u8_replace(tmp, path)) {
        unsigned long e = GetLastError();
        u8_delete(tmp);
        snprintf(err, errsz, "無法取代 %s（錯誤碼 %lu）", path, e);
        return 1;
    }
    return 0;
}

int settings_insert(Settings *st, const Snapshot *s)
{
    for (int i = 0; i < st->n; i++)
        if (st->s[i].time == s->time) return 1;
    Snapshot *tmp = realloc(st->s, (size_t)(st->n + 1) * sizeof *st->s);
    if (!tmp) return 1;
    st->s = tmp;
    int pos = st->n;
    while (pos > 0 && st->s[pos - 1].time > s->time) pos--;
    memmove(&st->s[pos + 1], &st->s[pos], (size_t)(st->n - pos) * sizeof *st->s);
    st->s[pos] = *s;
    st->n++;
    return 0;
}

int settings_period_of(const Settings *st, uint64_t t)
{
    int k = -1;
    for (int i = 0; i < st->n && st->s[i].time <= t; i++) k = i;
    return k;
}

/* ---------------- 差異與方向 ---------------- */

const char *direction_name(Direction d)
{
    switch (d) {
    case DIR_AGGRESSIVE:   return "aggressive";
    case DIR_CONSERVATIVE: return "conservative";
    case DIR_MIXED:        return "mixed";
    case DIR_UNKNOWN:      return "unknown";
    default:               return "none";
    }
}

const char *direction_label(Direction d)
{
    switch (d) {
    case DIR_AGGRESSIVE:   return "激進";
    case DIR_CONSERVATIVE: return "保守";
    case DIR_MIXED:        return "混合";
    case DIR_UNKNOWN:      return "方向不明";
    default:               return "沒有改";
    }
}

static Direction combine(int aggr, int cons)
{
    if (aggr && cons) return DIR_MIXED;
    if (aggr) return DIR_AGGRESSIVE;
    if (cons) return DIR_CONSERVATIVE;
    return DIR_NONE;
}

/* 一項改動的方向：+1 激進、-1 保守、0 方向不明。呼叫端保證 va != vb。 */
static int change_vote(SetField f, long long va, long long vb)
{
    const SetFieldDef *d = &SET_FIELDS[f];
    switch (d->kind) {
    case SK_ENUM: {
        int ra = d->enum_rank[va], rb = d->enum_rank[vb];
        if (ra == ENUM_NO_RANK || rb == ENUM_NO_RANK || ra == rb) return 0;
        return rb > ra ? 1 : -1;
    }
    case SK_RATIO:   /* auto→手動倍頻算激進（全核手動倍頻幾乎都是超頻），手動→auto 算保守 */
        if (va == SET_AUTO) return 1;
        if (vb == SET_AUTO) return -1;
        break;
    case SK_VOLT_AUTO:   /* 手動電壓可能比 auto 高也可能低 */
        if (va == SET_AUTO || vb == SET_AUTO) return 0;
        break;
    default:
        break;
    }
    return ((vb > va) ? 1 : -1) == d->aggr_sign ? 1 : -1;
}

typedef enum { COC_SAME, COC_AGGR, COC_CONS, COC_MIXED, COC_INCOMPARABLE } CoChange;

/* 一邊的 CO：每核心，或把全核的值套用到每一核（n = 0 表示核心數由另一邊決定）。不知道時傳回 0。 */
static int co_side(const Snapshot *s, CoStats *st)
{
    if (settings_co_stats(s, st)) return st->known > 0;
    if (!s->has[SF_CO]) return 0;
    st->min = (int)s->val[SF_CO];
    st->known = 1;
    return 1;
}

static int co_at(const Snapshot *s, int i) { return s->has[SF_CO_CORES] ? s->co[i] : (int)s->val[SF_CO]; }

/* 任一邊是 co_per_core 時的比較（見 add-co-per-core design D5）：只比較兩邊都已知的核心。
 * 有改動時把摘要寫入 text（不含完整陣列）。 */
static CoChange co_diff(const Snapshot *a, const Snapshot *b, char *text, size_t sz)
{
    CoStats sa, sb;
    text[0] = '\0';
    if (!a->has[SF_CO_CORES] && !b->has[SF_CO_CORES]) return COC_SAME;
    if (!co_side(a, &sa) || !co_side(b, &sb)) return COC_SAME;
    if (sa.n && sb.n && sa.n != sb.n) {
        snprintf(text, sz, "co_per_core %d 核最低 %d→%d 核最低 %d（核心數不同，無法逐核比較）", sa.n, sa.min, sb.n, sb.min);
        return COC_INCOMPARABLE;
    }
    int n = sa.n ? sa.n : sb.n, up = 0, down = 0, same = 0, unk = 0;
    for (int i = 0; i < n; i++) {
        int x = co_at(a, i), y = co_at(b, i);
        if (x == CO_UNKNOWN || y == CO_UNKNOWN) unk++;
        else if (y > x) up++;
        else if (y < x) down++;
        else same++;
    }
    if (!up && !down) return COC_SAME;

    size_t o = 0;
    if (sa.n && sb.n) o += (size_t)snprintf(text, sz, "co_per_core 最低 %d→%d", sa.min, sb.min);
    else if (sb.n)    o += (size_t)snprintf(text, sz, "co_all_core %d→co_per_core 最低 %d", sa.min, sb.min);
    else              o += (size_t)snprintf(text, sz, "co_per_core 最低 %d→co_all_core %d", sa.min, sb.min);
    const struct { int cnt; const char *name; } part[] = { { down, "更負" }, { up, "較不負" }, { same, "不變" }, { unk, "無法比較" } };
    o += (size_t)snprintf(text + o, sz - o, "（%d 核：", n);
    int first = 1;
    for (int k = 0; k < 4; k++) {
        if (!part[k].cnt) continue;
        o += (size_t)snprintf(text + o, sz - o, "%s%d 核%s", first ? "" : "、", part[k].cnt, part[k].name);
        first = 0;
    }
    snprintf(text + o, sz - o, "）");
    return up && down ? COC_MIXED : up ? COC_CONS : COC_AGGR;
}

int settings_co_detail(const Snapshot *a, const Snapshot *b, char *out, size_t outsz)
{
    char t[256], va[CO_TEXT_MAX], vb[CO_TEXT_MAX];
    if (co_diff(a, b, t, sizeof t) == COC_SAME) return 0;
    SetField fa = a->has[SF_CO_CORES] ? SF_CO_CORES : SF_CO, fb = b->has[SF_CO_CORES] ? SF_CO_CORES : SF_CO;
    settings_format_field(a, fa, va, sizeof va);
    settings_format_field(b, fb, vb, sizeof vb);
    snprintf(out, outsz, "%s%s → %s%s", fa == SF_CO ? "全核 " : "", va, fb == SF_CO ? "全核 " : "", vb);
    return 1;
}

static void diff_append(SnapDiff *out, size_t *o, const char *text)
{
    if (*o >= sizeof out->text) return;
    int w = snprintf(out->text + *o, sizeof out->text - *o, "%s%s", *o ? "、" : "", text);
    if (w > 0) *o += (size_t)w;
}

void settings_diff(const Snapshot *a, const Snapshot *b, SnapDiff *out)
{
    memset(out, 0, sizeof *out);
    size_t o = 0;
    for (int g = 0; g < G_COUNT; g++) {
        int aggr[3] = { 0 }, cons[3] = { 0 };   /* 依 tier 分層 */
        int co_unclear = 0;                     /* 每核心 CO 有改動但核心數不同，無法比較 */
        for (int f = 0; f < SF_COUNT; f++) {
            const SetFieldDef *d = &SET_FIELDS[f];
            if (f == SF_CO_CORES && g == G_CPU) {
                char t[256];
                CoChange c = co_diff(a, b, t, sizeof t);
                if (c == COC_SAME) continue;
                out->changed[g] = 1;
                if (c == COC_AGGR || c == COC_MIXED) aggr[d->tier] = 1;   /* 有升有降：兩種方向都投，整組成為混合 */
                if (c == COC_CONS || c == COC_MIXED) cons[d->tier] = 1;
                co_unclear = c == COC_INCOMPARABLE;
                diff_append(out, &o, t);
                continue;
            }
            if (d->group != (SetGroup)g || !a->has[f] || !b->has[f] || a->val[f] == b->val[f]) continue;
            out->changed[g] = 1;
            int vote = change_vote((SetField)f, a->val[f], b->val[f]);   /* 方向不明（0）不參與判定 */
            if (vote > 0) aggr[d->tier] = 1;
            else if (vote < 0) cons[d->tier] = 1;

            char va[32], vb[32], t[128];
            settings_format_value((SetField)f, a->val[f], va, sizeof va);
            settings_format_value((SetField)f, b->val[f], vb, sizeof vb);
            snprintf(t, sizeof t, "%s %s→%s", d->key, va, vb);
            diff_append(out, &o, t);
        }
        out->dir[g] = DIR_NONE;
        for (int t = 2; t >= 0; t--)
            if (aggr[t] || cons[t]) {
                out->dir[g] = combine(aggr[t], cons[t]);
                /* CO 不知道變大還是變小時，不能說整組變保守（否則會誤觸發 fixed） */
                if (co_unclear && t <= SET_FIELDS[SF_CO_CORES].tier && out->dir[g] == DIR_CONSERVATIVE) out->dir[g] = DIR_UNKNOWN;
                break;
            }
        if (out->changed[g] && out->dir[g] == DIR_NONE) out->dir[g] = DIR_UNKNOWN;
        out->nchanged += out->changed[g];
    }
}
