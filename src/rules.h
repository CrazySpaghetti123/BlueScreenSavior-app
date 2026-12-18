/*
 * rules.h — 規則引擎：載入並驗證 JSON 規則、比對特徵、計分與信心等級
 */
#ifndef RULES_H
#define RULES_H

#include <stddef.h>
#include "cJSON.h"
#include "features.h"

#define MAX_RULES    256
#define MAX_CAUSES   32
#define MAX_CONDS    8
#define MAX_EFFECTS  8
#define MAX_VALUES   16
#define MAX_CAP_GROUPS 8
#define MAX_VARIANTS 4

/* 順序與 FeatScope 相同，以便檢查特徵範圍 */
typedef enum { SCOPE_SINGLE, SCOPE_HISTORY, SCOPE_SETTINGS } RuleScope;
typedef enum { OP_EQ, OP_NE, OP_IN, OP_GTE, OP_LTE } CondOp;
typedef enum { LEVEL_NONE, LEVEL_LOW, LEVEL_MEDIUM, LEVEL_HIGH } Level;

typedef struct {
    int         feat;
    CondOp      op;
    int         nvals;
    long long   iv[MAX_VALUES];     /* FT_INT、FT_BOOL */
    const char *sv[MAX_VALUES];     /* FT_STR */
} Cond;

typedef struct {
    int cause;
    int score;
} Effect;

/* 證據變體：條件成立時改用這份文字；只影響文字，不影響命中與分數 */
typedef struct {
    Cond         cond;
    const cJSON *evidence;
} Variant;

typedef struct {
    const char  *id;
    RuleScope    scope;
    Cond         conds[MAX_CONDS];
    int          ncond;
    Effect       eff[MAX_EFFECTS];
    int          neff;
    const cJSON *evidence;          /* 多語系物件 */
    Variant      var[MAX_VARIANTS]; /* evidence_variants：依序採用第一個條件成立的 */
    int          nvar;
    int          cap_group;         /* 所屬上限群組的索引，-1 = 不屬於任何群組 */
} Rule;

/* 上限群組：群組內規則給同一原因的分數合計不超過 cap，而且只補差額——
 * 同 scope（yield_scope）、不屬於任何群組的命中規則已給該原因的正分會先扣掉 */
typedef struct {
    const char *name;
    int         cap;
    int         weak_max;           /* 群組內單一 effect 的分數上限 */
    RuleScope   yield_scope;
} CapGroup;

typedef struct {
    const char  *id;
    const cJSON *name;
    const cJSON *advice;
} Cause;

typedef struct {
    cJSON *causes_doc;
    cJSON *rules_doc;
    const cJSON *constants;       /* rules.json 的 constants：門檻與分數，規則以 "$名稱" 引用 */
    const char  *version;         /* rules.json 的 version（選填）；沒有時為 "" */
    Cause  causes[MAX_CAUSES];
    int    ncause;
    Rule   rules[MAX_RULES];
    int    nrule;
    CapGroup groups[MAX_CAP_GROUPS];
    int    ngroup;
    int    thr_high, thr_medium;
} RuleSet;

/* 載入原因與規則。致命錯誤（檔案不存在、JSON 語法錯誤）傳回非 0；
 * 個別規則有錯會被略過並累加 *errors。 */
int  rules_load(RuleSet *rs, const char *causes_path, const char *rules_path, int *errors);
void rules_free(RuleSet *rs);

int rules_find_cause(const RuleSet *rs, const char *id);
int rules_find_rule(const RuleSet *rs, const char *id);
int rules_match(const Rule *r, const FeatureSet *fs);

/* ---- 診斷結果 ---- */

typedef struct {
    const FeatureSet *hit[MAX_RULES];   /* 命中時記錄第一個命中的特徵集，未命中為 NULL */
    int               score[MAX_CAUSES];
    int               contrib[MAX_RULES][MAX_EFFECTS];  /* 每個 effect 的實際貢獻（群組規則套用上限後） */
} Diagnosis;

void  diag_init(Diagnosis *d);
/* 套用指定 scope 的規則；已命中的規則不會重複計分 */
void  diag_apply(Diagnosis *d, const RuleSet *rs, const FeatureSet *fs, RuleScope scope);
/* 依命中規則重新計算各原因分數與每個 effect 的實際貢獻 */
void  diag_score(Diagnosis *d, const RuleSet *rs);
/* rules.json constants 中的整數；沒有定義或不是整數時傳回 0 */
int   rules_constant(const RuleSet *rs, const char *name, long long *out);
/* 規則 r 的實際貢獻合計（沒有命中為 0） */
int   diag_rule_contrib(const Diagnosis *d, const RuleSet *rs, int r);
/* 群組規則 r 對原因 cause 被扣掉的原因：列出已替該原因計正分的非群組規則（最多 max 條），傳回條數；
 * 0 表示是被群組上限截掉 */
int   diag_yield_rules(const Diagnosis *d, const RuleSet *rs, int r, int cause, const char **ids, int max);
/* 取出分數 > 0 的原因，依分數由高到低排序，最多 max 個；傳回個數 */
int   diag_top(const Diagnosis *d, const RuleSet *rs, int *out, int max);
Level diag_level(const RuleSet *rs, int score);
const char *level_label(Level lv);
Level level_parse(const char *s);       /* "low"/"medium"/"high"，不合法傳回 LEVEL_NONE */

/* 選出證據文字（含變體），並把 {特徵名稱} 換成實際值 */
void render_evidence(const Rule *r, const FeatureSet *fs, char *out, size_t outsz);

#endif
