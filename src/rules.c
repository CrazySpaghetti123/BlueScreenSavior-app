#include "rules.h"

#include <stdio.h>
#include <string.h>

#include "jsonutil.h"

/* ---------------- 載入原因 ---------------- */

static int load_causes(RuleSet *rs, const char *path, int *errors)
{
    char err[256];
    const char *file = ju_basename(path);
    rs->causes_doc = ju_load_file(path, err, sizeof err);
    if (!rs->causes_doc) { ju_report(errors, file, "%s", err); return 1; }

    rs->thr_high = 60;
    rs->thr_medium = 30;
    const cJSON *lv = cJSON_GetObjectItemCaseSensitive(rs->causes_doc, "levels");
    if (lv) {
        long long h, m;
        if (ju_parse_int(cJSON_GetObjectItemCaseSensitive(lv, "high"), &h) &&
            ju_parse_int(cJSON_GetObjectItemCaseSensitive(lv, "medium"), &m) && h > m && m > 0) {
            rs->thr_high = (int)h;
            rs->thr_medium = (int)m;
        } else {
            ju_report(errors, file, "levels 須為 high > medium > 0，改用預設值 60／30");
        }
    }

    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(rs->causes_doc, "causes");
    if (!cJSON_IsArray(arr)) { ju_report(errors, file, "缺少 causes 陣列"); return 1; }
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(e, "id");
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(e, "name");
        if (!cJSON_IsString(id) || !*ju_text(name)) {
            ju_report(errors, file, "有一個原因缺少 id 或 name，已略過");
            continue;
        }
        if (rules_find_cause(rs, id->valuestring) >= 0) {
            ju_report(errors, file, "原因 %s 重複，已略過後者", id->valuestring);
            continue;
        }
        if (rs->ncause >= MAX_CAUSES) { ju_report(errors, file, "原因超過 %d 個", MAX_CAUSES); break; }
        Cause *c = &rs->causes[rs->ncause++];
        c->id = id->valuestring;
        c->name = name;
        c->advice = cJSON_GetObjectItemCaseSensitive(e, "advice");
    }
    if (rs->ncause == 0) { ju_report(errors, file, "沒有任何有效的原因"); return 1; }
    return 0;
}

/* ---------------- 載入規則 ---------------- */

static int parse_op(const char *s, CondOp *op)
{
    static const struct { const char *s; CondOp op; } T[] = {
        { "eq", OP_EQ }, { "ne", OP_NE }, { "in", OP_IN }, { "gte", OP_GTE }, { "lte", OP_LTE },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        if (strcmp(s, T[i].s) == 0) { *op = T[i].op; return 1; }
    return 0;
}

/* 解析整數；字串 "$名稱" 會換成 rules.json constants 中的值。
 * 成功傳回 1；格式錯誤傳回 0；常數未定義傳回 -1。 */
static int parse_num(const RuleSet *rs, const cJSON *v, long long *out)
{
    if (cJSON_IsString(v) && v->valuestring[0] == '$') {
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(rs->constants, v->valuestring + 1);
        if (!c) return -1;
        return ju_parse_int(c, out);
    }
    return ju_parse_int(v, out);
}

int rules_constant(const RuleSet *rs, const char *name, long long *out)
{
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(rs->constants, name);
    return c && ju_parse_int(c, out);
}

/* 依特徵型別解析一個條件值，成功傳回 1；常數未定義傳回 -1 */
static int parse_value(const RuleSet *rs, const cJSON *v, FeatType type, long long *iv, const char **sv)
{
    switch (type) {
    case FT_INT:  return parse_num(rs, v, iv);
    case FT_BOOL: if (!cJSON_IsBool(v)) return 0; *iv = cJSON_IsTrue(v); return 1;
    case FT_STR:  if (!cJSON_IsString(v)) return 0; *sv = v->valuestring; return 1;
    }
    return 0;
}

static const char *TYPE_HINT[] = { "整數或 \"0x..\" 字串", "true/false", "字串" };

static int value_error(int rc, const cJSON *v, const char *feat, FeatType type, char *why, size_t whysz)
{
    if (rc < 0) snprintf(why, whysz, "使用未定義的常數 %s（請在 rules.json 的 constants 中定義）", v->valuestring);
    else snprintf(why, whysz, "特徵 %s 的值應為%s", feat, TYPE_HINT[type]);
    return 0;
}

/* 特徵範圍必須和規則 scope 相同 */
static int check_scope(int feat, RuleScope scope, const char *where, char *why, size_t whysz)
{
    if ((int)FEATURES[feat].scope == (int)scope) return 1;
    snprintf(why, whysz, "（scope %s）%s使用了 %s 範圍的特徵 %s，這樣永遠不會命中",
             feat_scope_name((FeatScope)scope), where, feat_scope_name(FEATURES[feat].scope), FEATURES[feat].name);
    return 0;
}

/* 解析一個條件；失敗時寫入 why 並傳回 0 */
static int parse_cond(const RuleSet *rs, RuleScope scope, const cJSON *c, Cond *out, char *why, size_t whysz)
{
    const cJSON *feat = cJSON_GetObjectItemCaseSensitive(c, "feature");
    const cJSON *op   = cJSON_GetObjectItemCaseSensitive(c, "op");
    const cJSON *val  = cJSON_GetObjectItemCaseSensitive(c, "value");
    if (!cJSON_IsString(feat) || !cJSON_IsString(op) || !val) {
        snprintf(why, whysz, "條件缺少 feature、op 或 value");
        return 0;
    }
    out->feat = feature_lookup(feat->valuestring);
    if (out->feat < 0) {
        snprintf(why, whysz, "使用未知特徵 %s", feat->valuestring);
        return 0;
    }
    if (!check_scope(out->feat, scope, "條件", why, whysz)) return 0;
    if (!parse_op(op->valuestring, &out->op)) {
        snprintf(why, whysz, "使用未知運算子 %s（可用：eq、ne、in、gte、lte）", op->valuestring);
        return 0;
    }
    FeatType type = FEATURES[out->feat].type;
    if ((out->op == OP_GTE || out->op == OP_LTE) && type != FT_INT) {
        snprintf(why, whysz, "特徵 %s 不是整數，不能用 %s", feat->valuestring, op->valuestring);
        return 0;
    }

    if (out->op == OP_IN) {
        if (!cJSON_IsArray(val) || cJSON_GetArraySize(val) == 0 || cJSON_GetArraySize(val) > MAX_VALUES) {
            snprintf(why, whysz, "in 的 value 必須是 1～%d 個值的陣列", MAX_VALUES);
            return 0;
        }
        const cJSON *v;
        cJSON_ArrayForEach(v, val) {
            int rc = parse_value(rs, v, type, &out->iv[out->nvals], &out->sv[out->nvals]);
            if (rc != 1) return value_error(rc, v, feat->valuestring, type, why, whysz);
            out->nvals++;
        }
    } else {
        int rc = parse_value(rs, val, type, &out->iv[0], &out->sv[0]);
        if (rc != 1) return value_error(rc, val, feat->valuestring, type, why, whysz);
        out->nvals = 1;
    }
    return 1;
}

/* 檢查證據文字中的 {佔位符} 都是已知特徵，且範圍和規則相同 */
static int check_placeholders(const char *s, RuleScope scope, char *why, size_t whysz)
{
    for (const char *p = s; (p = strchr(p, '{')) != NULL; p++) {
        const char *q = strchr(p, '}');
        if (!q) { snprintf(why, whysz, "證據文字中的 { 沒有對應的 }"); return 0; }
        char name[64];
        size_t n = (size_t)(q - p - 1);
        if (n >= sizeof name) n = sizeof name - 1;
        memcpy(name, p + 1, n);
        name[n] = '\0';
        int id = feature_lookup(name);
        if (id < 0) {
            snprintf(why, whysz, "證據文字使用未知特徵 {%s}", name);
            return 0;
        }
        if (!check_scope(id, scope, "證據文字", why, whysz)) return 0;
        p = q;
    }
    return 1;
}

/* 證據物件：至少要有 zh-TW，各語言的佔位符都要正確 */
static int check_evidence(const cJSON *ev, const char *what, RuleScope scope, char *why, size_t whysz)
{
    const cJSON *zh = cJSON_GetObjectItemCaseSensitive(ev, "zh-TW");
    if (!cJSON_IsString(zh) || !zh->valuestring[0]) { snprintf(why, whysz, "%s 缺少 zh-TW 文字", what); return 0; }
    const cJSON *t;
    cJSON_ArrayForEach(t, ev)
        if (cJSON_IsString(t) && !check_placeholders(t->valuestring, scope, why, whysz)) return 0;
    return 1;
}

static int parse_scope(const cJSON *v, RuleScope *out)
{
    if (!cJSON_IsString(v)) return 0;
    if (strcmp(v->valuestring, "single") == 0)   { *out = SCOPE_SINGLE;   return 1; }
    if (strcmp(v->valuestring, "history") == 0)  { *out = SCOPE_HISTORY;  return 1; }
    if (strcmp(v->valuestring, "settings") == 0) { *out = SCOPE_SETTINGS; return 1; }
    return 0;
}

static int find_group(const RuleSet *rs, const char *name)
{
    for (int i = 0; i < rs->ngroup; i++)
        if (strcmp(rs->groups[i].name, name) == 0) return i;
    return -1;
}

/* 解析一個上限群組；失敗時寫入 why 並傳回 0 */
static int parse_group(const RuleSet *rs, const cJSON *e, CapGroup *g, char *why, size_t whysz)
{
    long long cap, weak;
    const cJSON *vc = cJSON_GetObjectItemCaseSensitive(e, "cap");
    const cJSON *vw = cJSON_GetObjectItemCaseSensitive(e, "weak_max");
    int rc = vc ? parse_num(rs, vc, &cap) : 0, rw = vw ? parse_num(rs, vw, &weak) : 0;
    if (rc < 0 || rw < 0) {
        snprintf(why, whysz, "使用未定義的常數 %s（請在 rules.json 的 constants 中定義）",
                 (rc < 0 ? vc : vw)->valuestring);
        return 0;
    }
    if (rc != 1 || rw != 1 || cap <= 0 || weak <= 0 || weak > cap) {
        snprintf(why, whysz, "cap 與 weak_max 必須是正整數，而且 weak_max 不大於 cap");
        return 0;
    }
    if (!parse_scope(cJSON_GetObjectItemCaseSensitive(e, "yield_to_scope"), &g->yield_scope)) {
        snprintf(why, whysz, "yield_to_scope 必須是 single、history 或 settings");
        return 0;
    }
    g->name = e->string;
    g->cap = (int)cap;
    g->weak_max = (int)weak;
    return 1;
}

/* 解析一條規則；失敗時寫入 why 並傳回 0 */
static int parse_rule(const RuleSet *rs, const cJSON *e, Rule *r, char *why, size_t whysz)
{
    memset(r, 0, sizeof *r);
    r->id = "?";
    r->cap_group = -1;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(e, "id");
    if (!cJSON_IsString(id) || !id->valuestring[0]) { snprintf(why, whysz, "缺少 id"); return 0; }
    r->id = id->valuestring;
    if (rules_find_rule(rs, r->id) >= 0) { snprintf(why, whysz, "id 重複"); return 0; }

    if (!parse_scope(cJSON_GetObjectItemCaseSensitive(e, "scope"), &r->scope)) {
        snprintf(why, whysz, "scope 必須是 single、history 或 settings");
        return 0;
    }

    const cJSON *when = cJSON_GetObjectItemCaseSensitive(e, "when");
    if (!cJSON_IsArray(when) || cJSON_GetArraySize(when) == 0 || cJSON_GetArraySize(when) > MAX_CONDS) {
        snprintf(why, whysz, "when 必須是 1～%d 個條件的陣列", MAX_CONDS);
        return 0;
    }
    const cJSON *c;
    cJSON_ArrayForEach(c, when)
    {
        Cond *cd = &r->conds[r->ncond++];
        if (!parse_cond(rs, r->scope, c, cd, why, whysz)) return 0;
        if (feature_text_only(cd->feat)) {
            snprintf(why, whysz, "條件不能使用特徵 %s（只能用在證據文字與 evidence_variants）", FEATURES[cd->feat].name);
            return 0;
        }
    }

    const cJSON *effects = cJSON_GetObjectItemCaseSensitive(e, "effects");
    if (!cJSON_IsArray(effects) || cJSON_GetArraySize(effects) == 0 ||
        cJSON_GetArraySize(effects) > MAX_EFFECTS) {
        snprintf(why, whysz, "effects 必須是 1～%d 個效果的陣列", MAX_EFFECTS);
        return 0;
    }
    cJSON_ArrayForEach(c, effects) {
        const cJSON *cause = cJSON_GetObjectItemCaseSensitive(c, "cause");
        const cJSON *sc = cJSON_GetObjectItemCaseSensitive(c, "score");
        long long score;
        int rc = parse_num(rs, sc, &score);
        if (rc < 0) {
            snprintf(why, whysz, "使用未定義的常數 %s（請在 rules.json 的 constants 中定義）", sc->valuestring);
            return 0;
        }
        if (!cJSON_IsString(cause) || rc != 1) {
            snprintf(why, whysz, "效果缺少 cause 或 score");
            return 0;
        }
        int ci = rules_find_cause(rs, cause->valuestring);
        if (ci < 0) { snprintf(why, whysz, "使用未知原因 %s（請見 causes.json）", cause->valuestring); return 0; }
        r->eff[r->neff].cause = ci;
        r->eff[r->neff].score = (int)score;
        r->neff++;
    }

    const cJSON *grp = cJSON_GetObjectItemCaseSensitive(e, "cap_group");
    if (grp) {
        if (!cJSON_IsString(grp)) { snprintf(why, whysz, "cap_group 應為字串"); return 0; }
        r->cap_group = find_group(rs, grp->valuestring);
        if (r->cap_group < 0) {
            snprintf(why, whysz, "引用不存在的上限群組 %s（請在 rules.json 的 cap_groups 中定義）", grp->valuestring);
            return 0;
        }
        const CapGroup *g = &rs->groups[r->cap_group];
        for (int k = 0; k < r->neff; k++) {
            if (r->eff[k].score < 0) {
                snprintf(why, whysz, "屬於上限群組 %s，分數不能為負（%d）", g->name, r->eff[k].score);
                return 0;
            }
            if (r->eff[k].score > g->weak_max) {
                snprintf(why, whysz, "分數 %d 超過上限群組 %s 的單一訊號上限 %d", r->eff[k].score, g->name, g->weak_max);
                return 0;
            }
        }
    }

    r->evidence = cJSON_GetObjectItemCaseSensitive(e, "evidence");
    if (!check_evidence(r->evidence, "evidence", r->scope, why, whysz)) return 0;

    const cJSON *vars = cJSON_GetObjectItemCaseSensitive(e, "evidence_variants");
    if (vars && (!cJSON_IsArray(vars) || cJSON_GetArraySize(vars) == 0 || cJSON_GetArraySize(vars) > MAX_VARIANTS)) {
        snprintf(why, whysz, "evidence_variants 必須是 1～%d 個變體的陣列", MAX_VARIANTS);
        return 0;
    }
    cJSON_ArrayForEach(c, vars) {
        Variant *v = &r->var[r->nvar++];
        if (!parse_cond(rs, r->scope, cJSON_GetObjectItemCaseSensitive(c, "when"), &v->cond, why, whysz)) return 0;
        v->evidence = cJSON_GetObjectItemCaseSensitive(c, "evidence");
        if (!check_evidence(v->evidence, "evidence_variants 的 evidence", r->scope, why, whysz)) return 0;
    }
    return 1;
}

int rules_load(RuleSet *rs, const char *causes_path, const char *rules_path, int *errors)
{
    memset(rs, 0, sizeof *rs);
    if (load_causes(rs, causes_path, errors)) return 1;

    char err[256];
    const char *file = ju_basename(rules_path);
    rs->rules_doc = ju_load_file(rules_path, err, sizeof err);
    if (!rs->rules_doc) { ju_report(errors, file, "%s", err); return 1; }
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(rs->rules_doc, "rules");
    if (!cJSON_IsArray(arr)) { ju_report(errors, file, "缺少 rules 陣列"); return 1; }

    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(rs->rules_doc, "version");
    rs->version = cJSON_IsString(ver) ? ver->valuestring : "";
    if (ver && !cJSON_IsString(ver)) ju_report(errors, file, "version 應為字串，已忽略");

    /* constants：集中放門檻與分數，方便之後用真實案例校正 */
    rs->constants = cJSON_GetObjectItemCaseSensitive(rs->rules_doc, "constants");
    const cJSON *e;
    if (rs->constants && !cJSON_IsObject(rs->constants)) {
        ju_report(errors, file, "constants 應為物件，已忽略");
        rs->constants = NULL;
    }
    cJSON_ArrayForEach(e, rs->constants) {
        long long v;
        if (e->string[0] != '_' && !ju_parse_int(e, &v))
            ju_report(errors, file, "常數 %s 應為整數", e->string);
    }

    /* cap_groups：選填；有錯的群組略過，引用它的規則也會因此被略過 */
    const cJSON *groups = cJSON_GetObjectItemCaseSensitive(rs->rules_doc, "cap_groups");
    if (groups && !cJSON_IsObject(groups)) {
        ju_report(errors, file, "cap_groups 應為物件，已忽略");
        groups = NULL;
    }
    cJSON_ArrayForEach(e, groups) {
        if (e->string[0] == '_') continue;
        if (rs->ngroup >= MAX_CAP_GROUPS) { ju_report(errors, file, "上限群組超過 %d 個", MAX_CAP_GROUPS); break; }
        if (find_group(rs, e->string) >= 0) { ju_report(errors, file, "上限群組 %s 重複，已略過後者", e->string); continue; }
        char why[256];
        if (parse_group(rs, e, &rs->groups[rs->ngroup], why, sizeof why)) rs->ngroup++;
        else ju_report(errors, file, "上限群組 %s %s，已略過", e->string, why);
    }

    cJSON_ArrayForEach(e, arr) {
        if (rs->nrule >= MAX_RULES) { ju_report(errors, file, "規則超過 %d 條", MAX_RULES); break; }
        char why[256];
        Rule *r = &rs->rules[rs->nrule];
        if (parse_rule(rs, e, r, why, sizeof why)) rs->nrule++;
        else ju_report(errors, file, "規則 %s %s，已略過", r->id, why);
    }
    return 0;
}

void rules_free(RuleSet *rs)
{
    cJSON_Delete(rs->causes_doc);
    cJSON_Delete(rs->rules_doc);
    rs->causes_doc = rs->rules_doc = NULL;
}

int rules_find_cause(const RuleSet *rs, const char *id)
{
    for (int i = 0; i < rs->ncause; i++)
        if (strcmp(rs->causes[i].id, id) == 0) return i;
    return -1;
}

int rules_find_rule(const RuleSet *rs, const char *id)
{
    for (int i = 0; i < rs->nrule; i++)
        if (strcmp(rs->rules[i].id, id) == 0) return i;
    return -1;
}

/* ---------------- 比對 ---------------- */

static int value_eq(const Cond *c, int k, const FeatVal *v)
{
    if (FEATURES[c->feat].type == FT_STR) return ju_ieq(v->s, c->sv[k]);
    return v->i == c->iv[k];
}

static int cond_match(const Cond *c, const FeatureSet *fs)
{
    const FeatVal *v = &fs->v[c->feat];
    if (!v->set) return 0;  /* 沒有值的特徵：任何條件都不成立 */
    switch (c->op) {
    case OP_EQ:  return value_eq(c, 0, v);
    case OP_NE:  return !value_eq(c, 0, v);
    case OP_GTE: return v->i >= c->iv[0];
    case OP_LTE: return v->i <= c->iv[0];
    case OP_IN:
        for (int k = 0; k < c->nvals; k++)
            if (value_eq(c, k, v)) return 1;
        return 0;
    }
    return 0;
}

int rules_match(const Rule *r, const FeatureSet *fs)
{
    for (int i = 0; i < r->ncond; i++)
        if (!cond_match(&r->conds[i], fs)) return 0;
    return 1;
}

/* ---------------- 診斷 ---------------- */

void diag_init(Diagnosis *d) { memset(d, 0, sizeof *d); }

void diag_apply(Diagnosis *d, const RuleSet *rs, const FeatureSet *fs, RuleScope scope)
{
    for (int i = 0; i < rs->nrule; i++)
        if (!d->hit[i] && rs->rules[i].scope == scope && rules_match(&rs->rules[i], fs))
            d->hit[i] = fs;
}

/* 不屬於任何群組、scope 為 scope 的命中規則給原因 c 的正分合計 */
static int other_positive(const Diagnosis *d, const RuleSet *rs, RuleScope scope, int c)
{
    int sum = 0;
    for (int i = 0; i < rs->nrule; i++) {
        const Rule *r = &rs->rules[i];
        if (!d->hit[i] || r->cap_group >= 0 || r->scope != scope) continue;
        for (int k = 0; k < r->neff; k++)
            if (r->eff[k].cause == c && r->eff[k].score > 0) sum += r->eff[k].score;
    }
    return sum;
}

void diag_score(Diagnosis *d, const RuleSet *rs)
{
    memset(d->score, 0, sizeof d->score);
    memset(d->contrib, 0, sizeof d->contrib);
    /* 不屬於群組的規則：照舊直接加總 */
    for (int i = 0; i < rs->nrule; i++) {
        const Rule *r = &rs->rules[i];
        if (!d->hit[i] || r->cap_group >= 0) continue;
        for (int k = 0; k < r->neff; k++) {
            d->score[r->eff[k].cause] += r->eff[k].score;
            d->contrib[i][k] = r->eff[k].score;
        }
    }
    /* 群組規則：每個原因 effective = min(raw, cap, max(0, cap - other))，依規則檔順序分配 */
    for (int g = 0; g < rs->ngroup; g++) {
        const CapGroup *G = &rs->groups[g];
        for (int c = 0; c < rs->ncause; c++) {
            int raw = 0;
            for (int i = 0; i < rs->nrule; i++) {
                const Rule *r = &rs->rules[i];
                if (!d->hit[i] || r->cap_group != g) continue;
                for (int k = 0; k < r->neff; k++)
                    if (r->eff[k].cause == c) raw += r->eff[k].score;
            }
            if (raw == 0) continue;
            int room = G->cap - other_positive(d, rs, G->yield_scope, c);
            int eff = raw;
            if (eff > G->cap) eff = G->cap;
            if (eff > room) eff = room > 0 ? room : 0;
            d->score[c] += eff;
            for (int i = 0; i < rs->nrule; i++) {
                const Rule *r = &rs->rules[i];
                if (!d->hit[i] || r->cap_group != g) continue;
                for (int k = 0; k < r->neff; k++) {
                    if (r->eff[k].cause != c) continue;
                    int give = r->eff[k].score < eff ? r->eff[k].score : eff;
                    d->contrib[i][k] = give;
                    eff -= give;
                }
            }
        }
    }
}

int diag_rule_contrib(const Diagnosis *d, const RuleSet *rs, int r)
{
    int sum = 0;
    if (d->hit[r])
        for (int k = 0; k < rs->rules[r].neff; k++) sum += d->contrib[r][k];
    return sum;
}

int diag_yield_rules(const Diagnosis *d, const RuleSet *rs, int r, int cause, const char **ids, int max)
{
    int g = rs->rules[r].cap_group, n = 0;
    if (g < 0) return 0;
    for (int i = 0; i < rs->nrule && n < max; i++) {
        const Rule *o = &rs->rules[i];
        if (!d->hit[i] || o->cap_group >= 0 || o->scope != rs->groups[g].yield_scope) continue;
        for (int k = 0; k < o->neff; k++)
            if (o->eff[k].cause == cause && o->eff[k].score > 0) { ids[n++] = o->id; break; }
    }
    return n;
}

int diag_top(const Diagnosis *d, const RuleSet *rs, int *out, int max)
{
    int idx[MAX_CAUSES], n = 0;
    for (int c = 0; c < rs->ncause; c++)
        if (d->score[c] > 0) idx[n++] = c;
    /* 穩定插入排序（由高到低）；同分保留 causes.json 的順序 */
    for (int i = 1; i < n; i++) {
        int k = idx[i], j = i;
        while (j > 0 && d->score[idx[j - 1]] < d->score[k]) { idx[j] = idx[j - 1]; j--; }
        idx[j] = k;
    }
    if (n > max) n = max;
    memcpy(out, idx, (size_t)n * sizeof *out);
    return n;
}

Level diag_level(const RuleSet *rs, int score)
{
    if (score >= rs->thr_high)   return LEVEL_HIGH;
    if (score >= rs->thr_medium) return LEVEL_MEDIUM;
    if (score > 0)               return LEVEL_LOW;
    return LEVEL_NONE;
}

const char *level_label(Level lv)
{
    switch (lv) {
    case LEVEL_HIGH:   return "高";
    case LEVEL_MEDIUM: return "中";
    case LEVEL_LOW:    return "低";
    default:           return "無";
    }
}

Level level_parse(const char *s)
{
    if (strcmp(s, "high") == 0)   return LEVEL_HIGH;
    if (strcmp(s, "medium") == 0) return LEVEL_MEDIUM;
    if (strcmp(s, "low") == 0)    return LEVEL_LOW;
    return LEVEL_NONE;
}

void render_evidence(const Rule *r, const FeatureSet *fs, char *out, size_t outsz)
{
    const cJSON *doc = r->evidence;
    for (int i = 0; i < r->nvar; i++)
        if (cond_match(&r->var[i].cond, fs)) { doc = r->var[i].evidence; break; }
    const char *s = ju_text(doc);
    size_t o = 0;
    if (outsz == 0) return;
    while (*s && o + 1 < outsz) {
        const char *q;
        if (*s == '{' && (q = strchr(s, '}')) != NULL && (size_t)(q - s) < 64) {
            char name[64], val[FEAT_STR_MAX + 8];
            size_t n = (size_t)(q - s - 1);
            memcpy(name, s + 1, n);
            name[n] = '\0';
            int id = feature_lookup(name);
            if (id >= 0) {
                feature_to_string(fs, id, val, sizeof val);
                for (const char *p = val; *p && o + 1 < outsz; p++) out[o++] = *p;
                s = q + 1;
                continue;
            }
        }
        out[o++] = *s++;
    }
    out[o] = '\0';
}
