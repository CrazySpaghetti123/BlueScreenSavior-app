#include "features.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jsonutil.h"

const FeatDef FEATURES[F_COUNT] = {
    [F_CODE]                      = { "code",                   FT_INT,  FS_SINGLE },
    [F_CODE_NAME]                 = { "code_name",              FT_STR,  FS_SINGLE },
    [F_FAULT_MODULE]              = { "fault_module",           FT_STR,  FS_SINGLE },
    [F_FAULT_MODULE_IS_OS]        = { "fault_module_is_os",     FT_BOOL, FS_SINGLE },
    [F_FAULT_MODULE_IS_THIRD_PARTY]= { "fault_module_is_third_party",FT_BOOL, FS_SINGLE },
    [F_BITFLIP]                   = { "bitflip",                FT_BOOL, FS_SINGLE },
    [F_BITFLIP_MODULE]            = { "bitflip_module",         FT_STR,  FS_SINGLE },
    [F_BITFLIP_BIT]               = { "bitflip_bit",            FT_INT,  FS_SINGLE },
    [F_DUMP_COUNT]                = { "dump_count",             FT_INT,  FS_HISTORY },
    [F_DISTINCT_CODES]            = { "distinct_codes",         FT_INT,  FS_HISTORY },
    [F_ALL_FAULT_IN_OS]           = { "all_fault_in_os",        FT_BOOL, FS_HISTORY },
    [F_BITFLIP_COUNT]             = { "bitflip_count",          FT_INT,  FS_HISTORY },
    [F_TOP_THIRD_PARTY]           = { "top_third_party",        FT_STR,  FS_HISTORY },
    [F_TOP_THIRD_PARTY_COUNT]     = { "top_third_party_count",  FT_INT,  FS_HISTORY },
    [F_SPAN_DAYS]                 = { "span_days",              FT_INT,  FS_HISTORY },
    [F_CRASH_COUNT]               = { "crash_count",            FT_INT,  FS_HISTORY },
    [F_EVENT_ONLY_COUNT]          = { "event_only_count",       FT_INT,  FS_HISTORY },
    [F_WHEA_BUGCHECK_COUNT]       = { "whea_bugcheck_count",    FT_INT,  FS_HISTORY },
    [F_HW_RESET_COUNT]            = { "hw_reset_count",         FT_INT,  FS_HISTORY },
    [F_HW_RESET_LATEST]           = { "hw_reset_latest",        FT_STR,  FS_HISTORY },
    [F_SETTINGS_COUNT]            = { "settings_count",         FT_INT,  FS_SETTINGS },
    [F_UNMATCHED_CRASH_COUNT]     = { "unmatched_crash_count",  FT_INT,  FS_SETTINGS },
    [F_ONSET_QUIET_DAYS]          = { "onset_quiet_days",       FT_INT,  FS_SETTINGS },
    [F_ONSET_RAM_CHANGED]         = { "onset_ram_changed",      FT_BOOL, FS_SETTINGS },
    [F_ONSET_CPU_CHANGED]         = { "onset_cpu_changed",      FT_BOOL, FS_SETTINGS },
    [F_ONSET_GPU_CHANGED]         = { "onset_gpu_changed",      FT_BOOL, FS_SETTINGS },
    [F_ONSET_CHANGE_COUNT]        = { "onset_change_count",     FT_INT,  FS_SETTINGS },
    [F_ONSET_RAM_DIRECTION]       = { "onset_ram_direction",    FT_STR,  FS_SETTINGS },
    [F_ONSET_CPU_DIRECTION]       = { "onset_cpu_direction",    FT_STR,  FS_SETTINGS },
    [F_ONSET_GPU_DIRECTION]       = { "onset_gpu_direction",    FT_STR,  FS_SETTINGS },
    [F_ONSET_DATE]                = { "onset_date",             FT_STR,  FS_SETTINGS },
    [F_ONSET_DIFF]                = { "onset_diff",             FT_STR,  FS_SETTINGS },
    [F_LATEST_CRASH_COUNT]        = { "latest_crash_count",     FT_INT,  FS_SETTINGS },
    [F_LATEST_DAYS]               = { "latest_days",            FT_INT,  FS_SETTINGS },
    [F_PREV_CRASH_COUNT]          = { "prev_crash_count",       FT_INT,  FS_SETTINGS },
    [F_LATEST_RAM_CHANGED]        = { "latest_ram_changed",     FT_BOOL, FS_SETTINGS },
    [F_LATEST_CPU_CHANGED]        = { "latest_cpu_changed",     FT_BOOL, FS_SETTINGS },
    [F_LATEST_GPU_CHANGED]        = { "latest_gpu_changed",     FT_BOOL, FS_SETTINGS },
    [F_LATEST_CHANGE_COUNT]       = { "latest_change_count",    FT_INT,  FS_SETTINGS },
    [F_LATEST_RAM_DIRECTION]      = { "latest_ram_direction",   FT_STR,  FS_SETTINGS },
    [F_LATEST_CPU_DIRECTION]      = { "latest_cpu_direction",   FT_STR,  FS_SETTINGS },
    [F_LATEST_GPU_DIRECTION]      = { "latest_gpu_direction",   FT_STR,  FS_SETTINGS },
    [F_LATEST_DATE]               = { "latest_date",            FT_STR,  FS_SETTINGS },
    [F_LATEST_DIFF]               = { "latest_diff",            FT_STR,  FS_SETTINGS },
    [F_CRASH_CPU_BOOST]           = { "crash_cpu_boost",        FT_INT,  FS_SETTINGS },
    [F_CRASH_CPU_BOOST_AT]        = { "crash_cpu_boost_at",     FT_STR,  FS_SETTINGS },
    [F_CRASH_CPU_CO]              = { "crash_cpu_co",           FT_INT,  FS_SETTINGS },
    [F_CRASH_CPU_CO_AT]           = { "crash_cpu_co_at",        FT_STR,  FS_SETTINGS },
    [F_CRASH_RAM_PROFILE]         = { "crash_ram_profile",      FT_STR,  FS_SETTINGS },
    [F_CRASH_RAM_PROFILE_AT]      = { "crash_ram_profile_at",   FT_STR,  FS_SETTINGS },
    [F_CRASH_GPU_OC]              = { "crash_gpu_oc",           FT_BOOL, FS_SETTINGS },
    [F_CRASH_GPU_OC_AT]           = { "crash_gpu_oc_at",        FT_STR,  FS_SETTINGS },
    [F_CRASH_GPU_UNDERVOLT]       = { "crash_gpu_undervolt",    FT_BOOL, FS_SETTINGS },
    [F_CRASH_GPU_UNDERVOLT_AT]    = { "crash_gpu_undervolt_at", FT_STR,  FS_SETTINGS },
    [F_CRASH_CPU_CO_CORE_MIN]     = { "crash_cpu_co_core_min",  FT_INT,  FS_SETTINGS },
    [F_CRASH_CPU_CO_CORE_DIST]    = { "crash_cpu_co_core_dist", FT_STR,  FS_SETTINGS },
    [F_CRASH_CPU_CO_CORE_AT]      = { "crash_cpu_co_core_at",   FT_STR,  FS_SETTINGS },
    [F_UNCOUNTED_CRASH_COUNT]     = { "uncounted_crash_count",  FT_INT,  FS_SETTINGS },
    [F_ONSET_EVENT]               = { "onset_event",            FT_STR,  FS_SETTINGS },
    [F_LATEST_EVENT]              = { "latest_event",           FT_STR,  FS_SETTINGS },
    [F_RAM_LAST_CRASH_COUNT] =      { "ram_last_crash_count",    FT_INT, FS_SETTINGS },
    [F_RAM_LAST_DAYS] =             { "ram_last_days",           FT_INT, FS_SETTINGS },
    [F_RAM_LAST_PREV_CRASH_COUNT] = { "ram_last_prev_crash_count", FT_INT, FS_SETTINGS },
    [F_RAM_LAST_CHANGE_COUNT] =     { "ram_last_change_count",   FT_INT, FS_SETTINGS },
    [F_RAM_LAST_DIRECTION] =        { "ram_last_direction",      FT_STR, FS_SETTINGS },
    [F_RAM_LAST_DATE] =             { "ram_last_date",           FT_STR, FS_SETTINGS },
    [F_RAM_LAST_DIFF] =             { "ram_last_diff",           FT_STR, FS_SETTINGS },
    [F_RAM_LAST_EVENT] =            { "ram_last_event",          FT_STR, FS_SETTINGS },
    [F_CPU_LAST_CRASH_COUNT] =      { "cpu_last_crash_count",    FT_INT, FS_SETTINGS },
    [F_CPU_LAST_DAYS] =             { "cpu_last_days",           FT_INT, FS_SETTINGS },
    [F_CPU_LAST_PREV_CRASH_COUNT] = { "cpu_last_prev_crash_count", FT_INT, FS_SETTINGS },
    [F_CPU_LAST_CHANGE_COUNT] =     { "cpu_last_change_count",   FT_INT, FS_SETTINGS },
    [F_CPU_LAST_DIRECTION] =        { "cpu_last_direction",      FT_STR, FS_SETTINGS },
    [F_CPU_LAST_DATE] =             { "cpu_last_date",           FT_STR, FS_SETTINGS },
    [F_CPU_LAST_DIFF] =             { "cpu_last_diff",           FT_STR, FS_SETTINGS },
    [F_CPU_LAST_EVENT] =            { "cpu_last_event",          FT_STR, FS_SETTINGS },
    [F_ONSET_RAM_DIRECTION_TEXT]  = { "onset_ram_direction_text", FT_STR, FS_SETTINGS },
    [F_ONSET_CPU_DIRECTION_TEXT]  = { "onset_cpu_direction_text", FT_STR, FS_SETTINGS },
};

/* 核心位址空間的起點；位元翻轉的結果必須落在這之上 */
#define KERNEL_SPACE_START 0xFFFF800000000000ULL
#define FILETIME_PER_DAY   864000000000ULL

int feature_lookup(const char *name)
{
    for (int i = 0; i < F_COUNT; i++)
        if (strcmp(FEATURES[i].name, name) == 0) return i;
    return -1;
}

int feature_text_only(int id)
{
    return id == F_ONSET_EVENT || id == F_LATEST_EVENT || id == F_RAM_LAST_EVENT || id == F_CPU_LAST_EVENT ||
           id == F_ONSET_RAM_DIRECTION_TEXT || id == F_ONSET_CPU_DIRECTION_TEXT;
}

const char *feat_scope_name(FeatScope s)
{
    switch (s) {
    case FS_HISTORY:  return "history";
    case FS_SETTINGS: return "settings";
    default:          return "single";
    }
}

void feat_set_int(FeatureSet *fs, int id, long long v)  { fs->v[id].set = 1; fs->v[id].i = v; }
void feat_set_bool(FeatureSet *fs, int id, int v)       { fs->v[id].set = 1; fs->v[id].i = v ? 1 : 0; }
void feat_set_str(FeatureSet *fs, int id, const char *s)
{
    char *d = fs->v[id].s;
    size_t len = strlen(s);
    fs->v[id].set = 1;
    if (len < FEAT_STR_MAX) { memcpy(d, s, len + 1); return; }
    /* 太長：在 UTF-8 字元邊界截斷，加上「…」（3 bytes） */
    size_t cut = FEAT_STR_MAX - 4;
    while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
    memcpy(d, s, cut);
    static const char ELLIPSIS[] = { (char)0xE2, (char)0x80, (char)0xA6, 0 };  /* UTF-8 的「…」 */
    memcpy(d + cut, ELLIPSIS, sizeof ELLIPSIS);
}

#define set_int  feat_set_int
#define set_bool feat_set_bool
#define set_str  feat_set_str

/* ---------------- 資料表 ---------------- */

static ParamRole parse_role(const char *s, int *ok)
{
    *ok = 1;
    if (strcmp(s, "fault_ip") == 0) return ROLE_FAULT_IP;
    if (strcmp(s, "ref_addr") == 0) return ROLE_REF_ADDR;
    if (strcmp(s, "irql") == 0)     return ROLE_IRQL;
    if (strcmp(s, "subtype") == 0)  return ROLE_SUBTYPE;
    if (strcmp(s, "raw") == 0)      return ROLE_RAW;
    *ok = 0;
    return ROLE_RAW;
}

static int load_bugchecks(FeatureTables *t, const char *path, int *errors)
{
    char err[256];
    const char *file = ju_basename(path);
    t->bc_doc = ju_load_file(path, err, sizeof err);
    if (!t->bc_doc) { ju_report(errors, file, "%s", err); return 1; }

    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(t->bc_doc, "bugchecks");
    if (!cJSON_IsArray(arr)) { ju_report(errors, file, "缺少 bugchecks 陣列"); return 1; }

    t->bc = calloc((size_t)cJSON_GetArraySize(arr) + 1, sizeof *t->bc);
    if (!t->bc) return 1;

    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        BugcheckInfo bi = { 0 };
        long long code;
        const cJSON *name   = cJSON_GetObjectItemCaseSensitive(e, "name");
        const cJSON *params = cJSON_GetObjectItemCaseSensitive(e, "params");
        if (!ju_parse_int(cJSON_GetObjectItemCaseSensitive(e, "code"), &code) || !cJSON_IsString(name)) {
            ju_report(errors, file, "有一筆缺少 code 或 name，已略過");
            continue;
        }
        if (!cJSON_IsArray(params) || cJSON_GetArraySize(params) != 4) {
            ju_report(errors, file, "%s 的 params 必須剛好 4 個，已略過", name->valuestring);
            continue;
        }
        bi.code = (uint32_t)code;
        bi.name = name->valuestring;
        bi.desc = cJSON_GetObjectItemCaseSensitive(e, "desc");
        int bad = 0;
        for (int i = 0; i < 4; i++) {
            const cJSON *p    = cJSON_GetArrayItem(params, i);
            const cJSON *role = cJSON_GetObjectItemCaseSensitive(p, "role");
            const cJSON *lab  = cJSON_GetObjectItemCaseSensitive(p, "label");
            int ok = 0;
            if (cJSON_IsString(role)) bi.role[i] = parse_role(role->valuestring, &ok);
            if (!ok) {
                ju_report(errors, file, "%s 參數 %d 的 role 不合法", bi.name, i + 1);
                bad = 1;
            }
            bi.label[i] = cJSON_IsString(lab) ? lab->valuestring : "";
        }
        if (bad) continue;
        if (features_bugcheck(t, bi.code)) {
            ju_report(errors, file, "code 0x%X 重複，已略過後者", bi.code);
            continue;
        }
        t->bc[t->nbc++] = bi;
    }
    return 0;
}

static int load_os_modules(FeatureTables *t, const char *path, int *errors)
{
    char err[256];
    const char *file = ju_basename(path);
    t->os_doc = ju_load_file(path, err, sizeof err);
    if (!t->os_doc) { ju_report(errors, file, "%s", err); return 1; }

    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(t->os_doc, "modules");
    if (!cJSON_IsArray(arr)) { ju_report(errors, file, "缺少 modules 陣列"); return 1; }

    t->os = calloc((size_t)cJSON_GetArraySize(arr) + 1, sizeof *t->os);
    if (!t->os) return 1;
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        if (cJSON_IsString(e)) t->os[t->nos++] = e->valuestring;
        else ju_report(errors, file, "modules 內有非字串項目，已略過");
    }
    return 0;
}

int features_load_tables(FeatureTables *t, const char *dir, int *errors)
{
    char path[DUMP_PATH_MAX];
    memset(t, 0, sizeof *t);
    snprintf(path, sizeof path, "%s/bugchecks.json", dir);
    if (load_bugchecks(t, path, errors)) return 1;
    snprintf(path, sizeof path, "%s/os_modules.json", dir);
    if (load_os_modules(t, path, errors)) return 1;
    return 0;
}

void features_free_tables(FeatureTables *t)
{
    cJSON_Delete(t->bc_doc);
    cJSON_Delete(t->os_doc);
    free(t->bc);
    free(t->os);
    memset(t, 0, sizeof *t);
}

const BugcheckInfo *features_bugcheck(const FeatureTables *t, uint32_t code)
{
    for (int i = 0; i < t->nbc; i++)
        if (t->bc[i].code == code) return &t->bc[i];
    return NULL;
}

int features_is_os_module(const FeatureTables *t, const char *name)
{
    for (int i = 0; i < t->nos; i++)
        if (ju_ieq(t->os[i], name)) return 1;
    return 0;
}

/* ---------------- 單次特徵 ---------------- */

/* 位址不在任何模組內時，逐一翻轉每個位元，看是否會落進某模組。找到傳回 1。 */
static int find_bitflip(const DumpFacts *f, uint64_t addr, const DumpDriver **mod, int *bit)
{
    if (dump_find_module(f, addr)) return 0;
    for (int b = 0; b < 64; b++) {
        uint64_t flipped = addr ^ (1ULL << b);
        if (flipped < KERNEL_SPACE_START) continue;
        const DumpDriver *m = dump_find_module(f, flipped);
        if (m) { *mod = m; *bit = b; return 1; }
    }
    return 0;
}

void features_compute(const FeatureTables *t, const DumpFacts *f, FeatureSet *out)
{
    memset(out, 0, sizeof *out);
    out->time = f->system_time;
    set_int(out, F_CODE, f->code);
    set_bool(out, F_FAULT_MODULE_IS_OS, 0);
    set_bool(out, F_FAULT_MODULE_IS_THIRD_PARTY, 0);
    set_bool(out, F_BITFLIP, 0);

    const BugcheckInfo *bi = features_bugcheck(t, f->code);
    if (!bi) return;  /* 未收錄的 code：只有 code 與原始參數 */
    set_str(out, F_CODE_NAME, bi->name);

    /* 出錯模組：只看 role = fault_ip 的參數（不使用 CONTEXT.Rip） */
    for (int i = 0; i < 4; i++) {
        if (bi->role[i] != ROLE_FAULT_IP) continue;
        out->has_fault_ip = 1;
        out->fault_ip = f->params[i];
        const DumpDriver *m = dump_find_module(f, f->params[i]);
        if (m && m->name[0]) {
            int os = features_is_os_module(t, m->name);
            set_str(out, F_FAULT_MODULE, m->name);
            set_bool(out, F_FAULT_MODULE_IS_OS, os);
            set_bool(out, F_FAULT_MODULE_IS_THIRD_PARTY, !os);
            out->fault_off = f->params[i] - m->base;
        }
        break;
    }

    /* 位元翻轉：先看 fault_ip，再看 ref_addr */
    const ParamRole order[2] = { ROLE_FAULT_IP, ROLE_REF_ADDR };
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 4; i++) {
            if (bi->role[i] != order[pass]) continue;
            const DumpDriver *m;
            int bit;
            if (find_bitflip(f, f->params[i], &m, &bit)) {
                set_bool(out, F_BITFLIP, 1);
                set_str(out, F_BITFLIP_MODULE, m->name[0] ? m->name : "<未知模組>");
                set_int(out, F_BITFLIP_BIT, bit);
                return;
            }
        }
    }
}

void features_event(const FeatureTables *t, uint32_t code, uint64_t time, FeatureSet *out)
{
    memset(out, 0, sizeof *out);
    out->time = time;
    out->event_only = 1;
    set_int(out, F_CODE, code);
    const BugcheckInfo *bi = features_bugcheck(t, code);
    if (bi) set_str(out, F_CODE_NAME, bi->name);
}

/* ---------------- 歷史特徵 ---------------- */

void features_history(const FeatureSet *const *d, int n, FeatureSet *out)
{
    memset(out, 0, sizeof *out);
    int event_only = 0;
    for (int i = 0; i < n; i++) event_only += d[i]->event_only != 0;
    set_int(out, F_DUMP_COUNT, n - event_only);   /* 有 dump 內容的當機 */
    set_int(out, F_CRASH_COUNT, n);
    set_int(out, F_EVENT_ONLY_COUNT, event_only);

    int distinct = 0, with_fault = 0, all_os = 1, flips = 0, whea = 0;
    for (int i = 0; i < n; i++) {
        whea += d[i]->v[F_CODE].i == 0x124;
        int seen = 0;
        for (int j = 0; j < i; j++)
            if (d[j]->v[F_CODE].i == d[i]->v[F_CODE].i) { seen = 1; break; }
        if (!seen) distinct++;

        if (d[i]->v[F_FAULT_MODULE].set) {
            with_fault++;
            if (!d[i]->v[F_FAULT_MODULE_IS_OS].i) all_os = 0;
        }
        if (d[i]->v[F_BITFLIP].i) flips++;
    }
    set_int(out, F_DISTINCT_CODES, distinct);
    set_int(out, F_WHEA_BUGCHECK_COUNT, whea);
    set_bool(out, F_ALL_FAULT_IN_OS, with_fault > 0 && all_os);  /* 沒有任何出錯模組時不算成立 */
    set_int(out, F_BITFLIP_COUNT, flips);

    /* 最常出現的第三方出錯模組（同票取最早出現者） */
    int best = -1, best_cnt = 0;
    for (int i = 0; i < n; i++) {
        if (!d[i]->v[F_FAULT_MODULE_IS_THIRD_PARTY].i) continue;
        int cnt = 0;
        for (int j = 0; j < n; j++)
            if (d[j]->v[F_FAULT_MODULE_IS_THIRD_PARTY].i &&
                ju_ieq(d[j]->v[F_FAULT_MODULE].s, d[i]->v[F_FAULT_MODULE].s))
                cnt++;
        if (cnt > best_cnt) { best = i; best_cnt = cnt; }
    }
    set_int(out, F_TOP_THIRD_PARTY_COUNT, best_cnt);
    if (best >= 0) set_str(out, F_TOP_THIRD_PARTY, d[best]->v[F_FAULT_MODULE].s);

    uint64_t tmin = 0, tmax = 0;
    for (int i = 0; i < n; i++) {
        uint64_t tm = d[i]->time;
        if (!tm) continue;
        if (!tmin || tm < tmin) tmin = tm;
        if (tm > tmax) tmax = tm;
    }
    set_int(out, F_SPAN_DAYS, tmin ? (long long)((tmax - tmin) / FILETIME_PER_DAY) : 0);
    out->time = tmax;
}

/* ---------------- 測試與顯示 ---------------- */

int features_from_json(FeatureSet *fs, const cJSON *obj, char *err, size_t errsz)
{
    memset(fs, 0, sizeof *fs);
    const cJSON *e;
    cJSON_ArrayForEach(e, obj) {
        int id = feature_lookup(e->string);
        if (id < 0) { snprintf(err, errsz, "未知特徵 %s", e->string); return 1; }
        switch (FEATURES[id].type) {
        case FT_INT: {
            long long v;
            if (!ju_parse_int(e, &v)) { snprintf(err, errsz, "特徵 %s 應為整數", e->string); return 1; }
            set_int(fs, id, v);
            break;
        }
        case FT_BOOL:
            if (!cJSON_IsBool(e)) { snprintf(err, errsz, "特徵 %s 應為 true/false", e->string); return 1; }
            set_bool(fs, id, cJSON_IsTrue(e));
            break;
        case FT_STR:
            if (!cJSON_IsString(e)) { snprintf(err, errsz, "特徵 %s 應為字串", e->string); return 1; }
            set_str(fs, id, e->valuestring);
            break;
        }
    }
    return 0;
}

void feature_to_string(const FeatureSet *fs, int id, char *out, size_t outsz)
{
    const FeatVal *v = &fs->v[id];
    if (!v->set) { snprintf(out, outsz, "?"); return; }
    switch (FEATURES[id].type) {
    case FT_INT:
        if (id == F_CODE) snprintf(out, outsz, "0x%02llX", (unsigned long long)v->i);
        else snprintf(out, outsz, "%lld", v->i);
        break;
    case FT_BOOL: snprintf(out, outsz, "%s", v->i ? "true" : "false"); break;
    case FT_STR:  snprintf(out, outsz, "%s", v->s); break;
    }
}
