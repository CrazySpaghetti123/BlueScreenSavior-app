/*
 * features.h — 特徵層：把 dump 事實轉成規則可用的具名特徵
 */
#ifndef FEATURES_H
#define FEATURES_H

#include <stdint.h>
#include "cJSON.h"
#include "dump.h"

typedef enum {
    /* 單次特徵 */
    F_CODE,
    F_CODE_NAME,
    F_FAULT_MODULE,
    F_FAULT_MODULE_IS_OS,
    F_FAULT_MODULE_IS_THIRD_PARTY,
    F_BITFLIP,
    F_BITFLIP_MODULE,
    F_BITFLIP_BIT,
    /* 歷史特徵 */
    F_DUMP_COUNT,
    F_DISTINCT_CODES,
    F_ALL_FAULT_IN_OS,
    F_BITFLIP_COUNT,
    F_TOP_THIRD_PARTY,
    F_TOP_THIRD_PARTY_COUNT,
    F_SPAN_DAYS,
    F_CRASH_COUNT,
    F_EVENT_ONLY_COUNT,
    F_WHEA_BUGCHECK_COUNT,
    F_HW_RESET_COUNT,           /* 硬體錯誤重開機；事件紀錄不可用時沒有值 */
    F_HW_RESET_LATEST,
    /* 設定特徵（需要設定紀錄） */
    F_SETTINGS_COUNT,
    F_UNMATCHED_CRASH_COUNT,
    F_ONSET_QUIET_DAYS,
    F_ONSET_RAM_CHANGED,
    F_ONSET_CPU_CHANGED,
    F_ONSET_GPU_CHANGED,
    F_ONSET_CHANGE_COUNT,
    F_ONSET_RAM_DIRECTION,
    F_ONSET_CPU_DIRECTION,
    F_ONSET_GPU_DIRECTION,
    F_ONSET_DATE,
    F_ONSET_DIFF,
    F_LATEST_CRASH_COUNT,
    F_LATEST_DAYS,
    F_PREV_CRASH_COUNT,
    F_LATEST_RAM_CHANGED,
    F_LATEST_CPU_CHANGED,
    F_LATEST_GPU_CHANGED,
    F_LATEST_CHANGE_COUNT,
    F_LATEST_RAM_DIRECTION,
    F_LATEST_CPU_DIRECTION,
    F_LATEST_GPU_DIRECTION,
    F_LATEST_DATE,
    F_LATEST_DIFF,
    /* 當機期間設定：只從當機次數 >= 1 的期間取值；_at 說明被選中的期間 */
    F_CRASH_CPU_BOOST,
    F_CRASH_CPU_BOOST_AT,
    F_CRASH_CPU_CO,
    F_CRASH_CPU_CO_AT,
    F_CRASH_RAM_PROFILE,
    F_CRASH_RAM_PROFILE_AT,
    F_CRASH_GPU_OC,
    F_CRASH_GPU_OC_AT,
    F_CRASH_GPU_UNDERVOLT,
    F_CRASH_GPU_UNDERVOLT_AT,
    /* 當機期間最負的 CO 來自每核心時設定（和 F_CRASH_CPU_CO 不會同時有值） */
    F_CRASH_CPU_CO_CORE_MIN,
    F_CRASH_CPU_CO_CORE_DIST,
    F_CRASH_CPU_CO_CORE_AT,
    /* 快照脈絡：日期不確定而未計入的當機、改動那筆的事件。事件與方向文字只能用在證據（見 feature_text_only） */
    F_UNCOUNTED_CRASH_COUNT,
    F_ONSET_EVENT,
    F_LATEST_EVENT,
    /* 記憶體、CPU 各自的最後一次改動（PartSpan） */
    F_RAM_LAST_CRASH_COUNT,
    F_RAM_LAST_DAYS,
    F_RAM_LAST_PREV_CRASH_COUNT,
    F_RAM_LAST_CHANGE_COUNT,
    F_RAM_LAST_DIRECTION,
    F_RAM_LAST_DATE,
    F_RAM_LAST_DIFF,
    F_RAM_LAST_EVENT,
    F_CPU_LAST_CRASH_COUNT,
    F_CPU_LAST_DAYS,
    F_CPU_LAST_PREV_CRASH_COUNT,
    F_CPU_LAST_CHANGE_COUNT,
    F_CPU_LAST_DIRECTION,
    F_CPU_LAST_DATE,
    F_CPU_LAST_DIFF,
    F_CPU_LAST_EVENT,
    F_ONSET_RAM_DIRECTION_TEXT,
    F_ONSET_CPU_DIRECTION_TEXT,
    F_COUNT
} FeatureId;

typedef enum { FT_INT, FT_BOOL, FT_STR } FeatType;

/* 特徵範圍：規則只能使用和自己 scope 相同範圍的特徵 */
typedef enum { FS_SINGLE, FS_HISTORY, FS_SETTINGS } FeatScope;

typedef struct {
    const char *name;
    FeatType    type;
    FeatScope   scope;
} FeatDef;

extern const FeatDef FEATURES[F_COUNT];

/* 依名稱查特徵編號，找不到傳回 -1 */
int feature_lookup(const char *name);

/* 1 = 只能用在證據文字與 evidence_variants，不能當規則條件（不影響命中與分數） */
int feature_text_only(int id);

const char *feat_scope_name(FeatScope s);   /* "single"、"history"、"settings" */

#define FEAT_STR_MAX DUMP_NAME_MAX

typedef struct {
    int       set;              /* 0 = 沒有值（條件一律不成立） */
    long long i;                /* FT_INT、FT_BOOL */
    char      s[FEAT_STR_MAX];  /* FT_STR */
} FeatVal;

typedef struct {
    FeatVal v[F_COUNT];
    /* 以下只供顯示，規則不使用 */
    uint64_t time;              /* FILETIME */
    int      has_fault_ip;      /* 此 code 有「出錯指令位址」參數 */
    uint64_t fault_ip;
    uint64_t fault_off;         /* fault_module 內的偏移 */
    int      event_only;        /* 1 = 只有事件紀錄、沒有 dump 內容（模組與位元翻轉特徵沒有值） */
    int      report_only;       /* 1 = 只有錯誤報告（event_only 也是 1） */
    int      date_only;         /* 1 = 只知道日期，time 為當天 00:00（本地） */
    uint64_t slack;             /* 時間的誤差（使用者補登寫到分鐘時為前後 30 分鐘）；0 = 不考慮 */
} FeatureSet;

/* ---- 參數說明表與內建模組清單 ---- */

typedef enum { ROLE_RAW, ROLE_FAULT_IP, ROLE_REF_ADDR, ROLE_IRQL, ROLE_SUBTYPE } ParamRole;

typedef struct {
    uint32_t     code;
    const char  *name;
    const cJSON *desc;          /* 多語系物件 */
    ParamRole    role[4];
    const char  *label[4];
} BugcheckInfo;

typedef struct {
    cJSON        *bc_doc;
    cJSON        *os_doc;
    BugcheckInfo *bc;
    int           nbc;
    const char  **os;
    int           nos;
} FeatureTables;

/* 載入 dir/bugchecks.json 與 dir/os_modules.json。致命錯誤傳回非 0；個別項目錯誤累加 *errors。 */
int features_load_tables(FeatureTables *t, const char *dir, int *errors);
void features_free_tables(FeatureTables *t);

const BugcheckInfo *features_bugcheck(const FeatureTables *t, uint32_t code);
int features_is_os_module(const FeatureTables *t, const char *name);

/* 單次特徵 */
void features_compute(const FeatureTables *t, const DumpFacts *f, FeatureSet *out);

/* 只有事件紀錄的當機：只有 code 與 code_name，模組與位元翻轉特徵沒有值（不是 false） */
void features_event(const FeatureTables *t, uint32_t code, uint64_t time, FeatureSet *out);

/* 歷史特徵（dumps 須已依時間排序；可以包含只有事件紀錄的當機） */
void features_history(const FeatureSet *const *dumps, int n, FeatureSet *out);

/* 從 JSON 物件直接設定特徵（測試用）。成功傳回 0。 */
int features_from_json(FeatureSet *fs, const cJSON *obj, char *err, size_t errsz);

/* 設定特徵值（供 timeline.c 等使用）；字串超過 FEAT_STR_MAX 時在 UTF-8 字元邊界截斷並加「…」 */
void feat_set_int(FeatureSet *fs, int id, long long v);
void feat_set_bool(FeatureSet *fs, int id, int v);
void feat_set_str(FeatureSet *fs, int id, const char *s);

/* 特徵值轉文字（code 以 0x 十六進位表示） */
void feature_to_string(const FeatureSet *fs, int id, char *out, size_t outsz);

#endif
