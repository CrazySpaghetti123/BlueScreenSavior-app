/*
 * analysis.c — 共用分析核心（見 analysis.h）。
 * 本檔的函式由 diagnose.c 原樣搬出；原本的全域變數改由 AnalysisCtx 傳入，行為不變。
 */
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "analysis.h"
#include "paths.h"
#include "timeline.h"
#include "version.h"

/* ---------------- 共用 ---------------- */

int is_dir(const char *path) { return u8_is_dir(path); }
int file_exists(const char *path) { return u8_is_file(path); }

/* 系統的 Minidump 資料夾路徑（%SystemRoot%\Minidump）；取不到傳回 0 */
int system_minidump_dir(char *out, size_t outsz)
{
    WCHAR win[MAX_PATH];
    UINT wl = GetWindowsDirectoryW(win, MAX_PATH);
    char *u = wl == 0 || wl >= MAX_PATH ? NULL : u8_from_wide(win);
    if (!u) return 0;
    snprintf(out, outsz, "%s\\Minidump", u);
    free(u);
    return 1;
}

/* 是否為系統的 Minidump 資料夾：Windows 會持續寫入，所以資料是即時的 */
int is_system_minidump_dir(const char *path)
{
    char sys[U8_PATH_MAX], full[U8_PATH_MAX];
    if (!system_minidump_dir(sys, sizeof sys) || !u8_full_path(path, full, sizeof full)) return 0;
    size_t len = strlen(full);
    while (len > 3 && (full[len - 1] == '\\' || full[len - 1] == '/')) full[--len] = '\0';
    return ju_ieq(full, sys);
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* 列出資料夾內符合 pattern 的檔案（完整路徑，依檔名排序）。呼叫端負責 free。 */
char **list_files(const char *dir, const char *pattern, int *count)
{
    char spec[U8_PATH_MAX];
    snprintf(spec, sizeof spec, "%s\\%s", dir, pattern);
    U8Find fd;
    char **list = NULL;
    int n = 0, cap = 0;
    if (u8_find_first(&fd, spec)) {
        do {
            if (fd.d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (n == cap) {
                cap = cap ? cap * 2 : 16;
                char **tmp = realloc(list, (size_t)cap * sizeof *list);
                if (!tmp) break;
                list = tmp;
            }
            size_t len = strlen(dir) + strlen(fd.name) + 2;
            list[n] = malloc(len);
            if (!list[n]) break;
            snprintf(list[n], len, "%s\\%s", dir, fd.name);
            n++;
        } while (u8_find_next(&fd));
        u8_find_close(&fd);
    }
    if (n > 1) qsort(list, (size_t)n, sizeof *list, cmp_str);
    *count = n;
    return list;
}

void free_list(char **list, int n)
{
    for (int i = 0; i < n; i++) free(list[i]);
    free(list);
}

static Observation obs_of(const Analysis *a)
{
    Observation o = { a->now, a->end_known, a->ev_state == EV_OK, a->ev_state == EV_OK ? a->cov_from : 0,
                      a->ev_state == EV_OK && a->ev ? last_hw_reset(a->ev, a->skip) : 0 };
    return o;
}

int count_event_only(Entry **es, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++) c += es[i]->src == SRC_EVENT;
    return c;
}

int count_report_only(Entry **es, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++) c += es[i]->report;
    return c;
}

int count_user(Entry **es, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++) c += es[i]->user;
    return c;
}

uint64_t first_known_crash(Entry **es, int n)
{
    for (int i = 0; i < n; i++)
        if (!es[i]->report && !es[i]->user) return es[i]->facts.system_time;
    return n ? es[0]->facts.system_time : 0;
}

/* ---------------- 事件紀錄合併 ---------------- */

#define MERGE_SLACK_FT  (5ULL * 600000000ULL)        /* 5 分鐘：時鐘誤差 */
#define MERGE_WINDOW_FT (48ULL * 36000000000ULL)     /* 48 小時：當機後到重開機的最長間隔 */

static int params_all_zero(const uint64_t p[4])
{
    return !p[0] && !p[1] && !p[2] && !p[3];
}

/* 事件 b 是否就是 dump e 那次當機（只用內容比對，用在 dump 被改名時） */
static int same_crash_by_content(const EvBugcheck *b, const Entry *e)
{
    if (b->code != e->facts.code || params_all_zero(b->params)) return 0;
    for (int i = 0; i < 4; i++)
        if (b->params[i] != e->facts.params[i]) return 0;
    uint64_t t = e->facts.system_time;
    return b->time + MERGE_SLACK_FT >= t && b->time <= t + MERGE_WINDOW_FT;
}

int cmp_entry_time(const void *a, const void *b);

/* 把 Event 1001 併入當機清單（*pes 須可 realloc）。先比 dump 檔名，再比錯誤代碼與參數；
 * 一個 dump 最多配一筆事件。只有 live（輸入就是系統 Minidump 資料夾）或至少配對到一筆時，
 * 事件紀錄才屬於這批資料，配不到的事件才會成為「只有事件紀錄」的當機。傳回是否屬於這批資料。 */
/* 把不正常關機中屬於當機的部分歸給該次當機（in_crash = 1）：
 * - 41 附帶代碼：48 小時內有較早、代碼相同的 dump 時是同一次；否則成為「只有事件紀錄」的當機。
 * - 硬體錯誤在 10 分鐘內有當機時，只附註在那次當機。 */
static void attach_shutdowns(const AnalysisCtx *ctx, EventLog *el, Entry ***pes, int *pn)
{
    Entry **es = *pes;
    int n = *pn;
    for (int j = 0; j < el->nsd; j++) {
        EvShutdown *s = &el->sd[j];
        if (!s->bugcheck41) continue;
        Entry *hit = NULL;
        for (int i = 0; i < n && !hit; i++) {
            uint64_t t = es[i]->facts.system_time;
            if (es[i]->src != SRC_EVENT && es[i]->facts.code == s->bugcheck41 &&
                s->time + MERGE_SLACK_FT >= t && s->time <= t + MERGE_WINDOW_FT)
                hit = es[i];
        }
        if (!hit) {
            Entry **tmp = realloc(es, (size_t)(n + 1) * sizeof *es);
            if (tmp) es = tmp;
            hit = tmp ? calloc(1, sizeof *hit) : NULL;
            if (!hit) continue;
            hit->src = SRC_EVENT;
            hit->kp41 = 1;
            hit->facts.code = s->bugcheck41;
            memcpy(hit->facts.params, s->params41, sizeof hit->facts.params);
            hit->facts.system_time = s->time;
            snprintf(hit->facts.path, sizeof hit->facts.path, "Kernel-Power 41");
            features_event(&ctx->tab, s->bugcheck41, s->time, &hit->fs);
            es[n++] = hit;
        }
        hit->has_whea |= s->has_whea;
        s->in_crash = 1;
    }
    for (int j = 0; j < el->nsd; j++) {
        EvShutdown *s = &el->sd[j];
        if (s->in_crash || !s->has_whea) continue;
        for (int i = 0; i < n && !s->in_crash; i++) {
            if (!eventlog_near(es[i]->facts.system_time, s->time)) continue;
            es[i]->has_whea = 1;
            s->in_crash = 1;
        }
    }
    if (n > 1) qsort(es, (size_t)n, sizeof *es, cmp_entry_time);
    *pes = es;
    *pn = n;
}

static int same_local_day(uint64_t a, uint64_t b)
{
    char x[32], y[32];
    settings_format_time(a, 1, ' ', x, sizeof x);
    settings_format_time(b, 1, ' ', y, sizeof y);
    return strcmp(x, y) == 0;
}

/* 檔名不同時，報告 r 是否就是當機 e。只有代碼與參數相同還不夠，時間也要符合。 */
static int same_crash_as_report(const EvReport *r, const Entry *e)
{
    uint64_t t = e->facts.system_time;
    if (r->code != e->facts.code) return 0;
    if (e->kp41) return r->date_only ? same_local_day(r->time, t) : eventlog_near(r->time, t);
    if (!r->has_params || params_all_zero(r->params)) return 0;
    for (int i = 0; i < 4; i++)
        if (r->params[i] != e->facts.params[i]) return 0;
    if (r->date_only) return same_local_day(r->time, t);
    return r->time + MERGE_SLACK_FT >= t && r->time <= t + MERGE_WINDOW_FT;
}

/* 併入錯誤報告：dump、1001、41 都沒有的，成為「僅錯誤報告」的當機。一次當機最多配一份報告。 */
static void attach_reports(const AnalysisCtx *ctx, EventLog *el, Entry ***pes, int *pn)
{
    if (!el->nwer) return;
    Entry **es = *pes;
    int n = *pn, n0 = n;
    char *claimed = calloc((size_t)(n0 + 1), 1), *used = calloc((size_t)el->nwer, 1);
    Entry **tmp = claimed && used ? realloc(es, (size_t)(n + el->nwer) * sizeof *es) : NULL;
    if (!tmp) { free(claimed); free(used); return; }
    es = tmp;
    for (int pass = 0; pass < 2; pass++)
        for (int j = 0; j < el->nwer; j++)
            for (int i = 0; i < n0 && !used[j]; i++) {
                if (claimed[i]) continue;
                if (pass == 0 ? ju_ieq(el->wer[j].dump, ju_basename(es[i]->facts.path)) : same_crash_as_report(&el->wer[j], es[i]))
                    claimed[i] = used[j] = 1;
            }
    for (int j = 0; j < el->nwer; j++) {
        const EvReport *r = &el->wer[j];
        if (used[j]) continue;
        Entry *e = calloc(1, sizeof *e);
        if (!e) break;
        e->src = SRC_EVENT;
        e->report = 1;
        e->no_params = !r->has_params;
        e->facts.code = r->code;
        memcpy(e->facts.params, r->params, sizeof e->facts.params);
        e->facts.system_time = r->time;
        snprintf(e->facts.path, sizeof e->facts.path, "%s", r->dump);
        features_event(&ctx->tab, r->code, r->time, &e->fs);
        e->fs.report_only = 1;
        e->fs.date_only = r->date_only;
        es[n++] = e;
        /* 10 分鐘內的硬體錯誤與不正常關機是這次當機的一部分 */
        for (int k = 0; !r->date_only && k < el->nsd; k++) {
            EvShutdown *s = &el->sd[k];
            if (s->in_crash || !eventlog_near(s->time, r->time)) continue;
            s->in_crash = IN_CRASH_REPORT;
            e->has_whea |= s->has_whea;
        }
    }
    free(claimed);
    free(used);
    if (n > 1) qsort(es, (size_t)n, sizeof *es, cmp_entry_time);
    *pes = es;
    *pn = n;
}

int merge_events(const AnalysisCtx *ctx, EventLog *el, Entry ***pes, int *pn, int live)
{
    Entry **es = *pes;
    int n = *pn, matched = 0;
    int *used = calloc((size_t)(el->nbc ? el->nbc : 1), sizeof *used);
    if (!used) return 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int j = 0; j < el->nbc; j++) {
            if (used[j]) continue;
            for (int i = 0; i < n; i++) {
                if (es[i]->src != SRC_DUMP) continue;
                int same = pass == 0
                    ? el->bc[j].dump[0] && ju_ieq(el->bc[j].dump, ju_basename(es[i]->facts.path))
                    : same_crash_by_content(&el->bc[j], es[i]);
                if (!same) continue;
                es[i]->src = SRC_BOTH;
                es[i]->has_whea = el->bc[j].has_whea;
                used[j] = 1;
                matched++;
                break;
            }
        }
    }
    int belongs = live || matched > 0;
    int extra = 0;
    if (belongs)
        for (int j = 0; j < el->nbc; j++) extra += !used[j];
    if (extra) {
        Entry **tmp = realloc(es, (size_t)(n + extra) * sizeof *es);
        if (tmp) {
            es = tmp;
            for (int j = 0; j < el->nbc; j++) {
                if (used[j]) continue;
                Entry *e = calloc(1, sizeof *e);
                if (!e) break;
                const EvBugcheck *b = &el->bc[j];
                e->src = SRC_EVENT;
                e->facts.code = b->code;
                memcpy(e->facts.params, b->params, sizeof e->facts.params);
                e->facts.system_time = b->time;
                snprintf(e->facts.path, sizeof e->facts.path, "%s", b->dump[0] ? ju_basename(b->dump) : "（沒有 dump 檔名）");
                e->has_whea = b->has_whea;
                features_event(&ctx->tab, b->code, b->time, &e->fs);
                es[n++] = e;
            }
            if (n > 1) qsort(es, (size_t)n, sizeof *es, cmp_entry_time);
        }
    }
    free(used);
    if (belongs) {
        attach_shutdowns(ctx, el, &es, &n);
        attach_reports(ctx, el, &es, &n);
    }
    *pes = es;
    *pn = n;
    return belongs;
}

/* ---------------- 使用者補登 ---------------- */

UserState decide_user_state(CrashesStatus st, int nuser, int disabled, int folder, EvState ev)
{
    if (st == CRASHES_INVALID) return disabled ? US_NONE : US_INVALID;
    if (st != CRASHES_OK || !nuser) return US_NONE;
    if (disabled) return US_DISABLED;
    if (!folder) return US_SINGLE;
    return ev == EV_MISMATCH ? US_MISMATCH : US_USED;
}

void attach_user_crashes(const AnalysisCtx *ctx, const UserCrashes *u, EventLog *el, Entry ***pes, int *pn, UserMatch *um)
{
    Entry **es = *pes;
    int n = *pn;
    KnownCrash *known = calloc((size_t)(n + 1), sizeof *known);
    Entry **tmp = known ? realloc(es, (size_t)(n + u->n + 1) * sizeof *es) : NULL;
    if (!tmp) { free(known); memset(um, 0, (size_t)u->n * sizeof *um); return; }
    es = tmp;
    for (int i = 0; i < n; i++) {
        known[i].time = es[i]->facts.system_time;
        known[i].code = es[i]->facts.code;
        known[i].kind = es[i]->src != SRC_EVENT ? KN_DUMP : es[i]->fs.date_only ? KN_DAY : KN_EVENT;
    }
    crashes_match(u, known, n, um);
    free(known);
    for (int i = 0; i < u->n; i++) {
        const UserCrash *c = &u->c[i];
        if (um[i].status != UC_COUNTED) continue;
        Entry *e = calloc(1, sizeof *e);
        if (!e) break;
        e->src = SRC_EVENT;
        e->user = e->no_params = 1;
        e->user_memory = c->memory;
        snprintf(e->user_module, sizeof e->user_module, "%s", c->module);
        e->facts.code = c->code;
        e->facts.system_time = c->time;
        features_event(&ctx->tab, c->code, c->time, &e->fs);
        e->fs.date_only = c->date_only;
        e->fs.slack = c->date_only ? 0 : UC_SLACK;
        es[n++] = e;
        if (!el) continue;
        e->user_no_record = !el->oldest || c->time >= el->oldest;
        /* 範圍內最近的一次不正常關機（或硬體錯誤重開機）是這次當機的一部分，不重複計算 */
        EvShutdown *hit = NULL;
        uint64_t best = UC_SLACK;
        for (int k = 0; !c->date_only && k < el->nsd; k++) {
            EvShutdown *s = &el->sd[k];
            uint64_t gap = s->time > c->time ? s->time - c->time : c->time - s->time;
            if (s->in_crash || gap > best) continue;
            best = gap;
            hit = s;
        }
        if (!hit) continue;
        hit->in_crash = IN_CRASH_USER;
        e->user_shutdown = 1;
        e->has_whea = hit->has_whea;
    }
    if (n > 1) qsort(es, (size_t)n, sizeof *es, cmp_entry_time);
    *pes = es;
    *pn = n;
}

static int is_hw_reset(const EvShutdown *s) { return s->has_whea && !s->in_crash; }

/* 從 from 起的硬體錯誤重開機次數；*latest 為最近一次（沒有時不變）。
 * skip：不採用某種來源時，歸給那些當機的硬體錯誤仍是單獨的重開機。 */
static int count_hw_resets(const EventLog *el, uint64_t from, int skip, uint64_t *latest)
{
    int c = 0;
    for (int i = 0; i < el->nsd; i++) {
        int in = el->sd[i].in_crash;
        int dropped = ((skip & SKIP_REPORTS) && in == IN_CRASH_REPORT) || ((skip & SKIP_USERS) && in == IN_CRASH_USER);
        int hw = is_hw_reset(&el->sd[i]) || (dropped && el->sd[i].has_whea);
        if (!hw || el->sd[i].time < from) continue;
        *latest = el->sd[i].time;
        c++;
    }
    return c;
}

uint64_t last_hw_reset(const EventLog *el, int skip)
{
    uint64_t t = 0;
    count_hw_resets(el, 0, skip, &t);
    return t;
}

/* 硬體錯誤特徵：只計第一次當機前 WHEA_LOOKBACK_DAYS 天起的事件。事件紀錄須屬於這批資料。 */
void apply_hardware_features(const AnalysisCtx *ctx, const EventLog *el, uint64_t first_crash, int skip, FeatureSet *hist)
{
    long long days;
    if (!rules_constant(&ctx->rs, "WHEA_LOOKBACK_DAYS", &days) || days < 0) days = 90;
    uint64_t back = (uint64_t)days * FILETIME_DAY, latest = 0;
    int c = count_hw_resets(el, first_crash > back ? first_crash - back : 0, skip, &latest);
    feat_set_int(hist, F_HW_RESET_COUNT, c);
    if (!c) return;
    char d[32];
    settings_format_time(latest, 1, ' ', d, sizeof d);
    feat_set_str(hist, F_HW_RESET_LATEST, d);
}

/* 上限群組規則命中但實際貢獻為 0：記下證據文字與原因（已由哪條規則計分，或已達上限） */
static void collect_uncounted(const AnalysisCtx *ctx, const Diagnosis *d, RepDiagnosis *out)
{
    for (int r = 0; r < ctx->rs.nrule; r++) {
        const Rule *rule = &ctx->rs.rules[r];
        if (!d->hit[r] || rule->cap_group < 0) continue;
        for (int x = 0; x < rule->neff; x++) {
            if (rule->eff[x].score == 0 || d->contrib[r][x] != 0) continue;
            const char *ids[8];
            int n = diag_yield_rules(d, &ctx->rs, r, rule->eff[x].cause, ids, 8);
            char reason[256] = "已達上限", ev[1024];
            if (n) {
                size_t o = (size_t)snprintf(reason, sizeof reason, "已由 ");
                for (int i = 0; i < n && o < sizeof reason; i++)
                    o += (size_t)snprintf(reason + o, sizeof reason - o, "%s%s", i ? "、" : "", ids[i]);
                if (o < sizeof reason) snprintf(reason + o, sizeof reason - o, " 計分");
            }
            render_evidence(rule, d->hit[r], ev, sizeof ev);
            RepUncounted *tmp = realloc(out->unc, (size_t)(out->nunc + 1) * sizeof *tmp);
            if (!tmp) return;
            out->unc = tmp;
            RepUncounted *u = &out->unc[out->nunc];
            u->text = _strdup(ev);
            u->reason = _strdup(reason);
            if (!u->text || !u->reason) { free(u->text); free(u->reason); return; }
            u->rule_id = rule->id;
            u->raw = rule->eff[x].score;
            out->nunc++;
        }
    }
}

/* 把診斷結果整理成報告資料；with_advice 時一併整理建議（只列和第一名同等級的原因） */
void collect_diagnosis(const AnalysisCtx *ctx, const Diagnosis *d, int with_advice, RepDiagnosis *out)
{
    memset(out, 0, sizeof *out);
    int top[REP_MAX_CAUSES];
    int n = diag_top(d, &ctx->rs, top, REP_MAX_CAUSES);
    for (int k = 0; k < n; k++) {
        int c = top[k];
        RepCause *rc = &out->cause[out->ncause++];
        rc->name = ju_text(ctx->rs.causes[c].name);
        rc->level = level_label(diag_level(&ctx->rs, d->score[c]));
        rc->score = d->score[c];
        for (int r = 0; r < ctx->rs.nrule; r++) {
            if (!d->hit[r]) continue;
            const Rule *rule = &ctx->rs.rules[r];
            for (int x = 0; x < rule->neff; x++) {
                if (rule->eff[x].cause != c || rule->eff[x].score == 0) continue;
                /* 上限群組規則：實際貢獻為 0 時不列為證據（--verbose 另列在「未另加分」） */
                if (rule->cap_group >= 0 && d->contrib[r][x] == 0) continue;
                char ev[1024];
                render_evidence(rule, d->hit[r], ev, sizeof ev);
                RepEvidence *tmp = realloc(rc->ev, (size_t)(rc->nev + 1) * sizeof *tmp);
                char *text = _strdup(ev);
                if (!tmp || !text) { if (tmp) rc->ev = tmp; free(text); continue; }
                rc->ev = tmp;
                RepEvidence *e = &rc->ev[rc->nev++];
                e->positive = rule->eff[x].score > 0;
                e->text = text;
                e->rule_id = rule->id;
                e->score = d->contrib[r][x];
                e->capped = rule->cap_group >= 0 && d->contrib[r][x] < rule->eff[x].score;
            }
        }
    }
    collect_uncounted(ctx, d, out);
    if (with_advice && n > 0) {
        Level top_lv = diag_level(&ctx->rs, d->score[top[0]]);
        for (int k = 0; k < n; k++) {
            int c = top[k];
            if (diag_level(&ctx->rs, d->score[c]) != top_lv) break;
            const char *adv = ju_text(ctx->rs.causes[c].advice);
            if (!*adv) continue;
            out->advice[out->nadvice].cause_name = ju_text(ctx->rs.causes[c].name);
            out->advice[out->nadvice].text = adv;
            out->nadvice++;
        }
    }
    int nhit = 0;
    for (int r = 0; r < ctx->rs.nrule; r++) nhit += d->hit[r] != NULL;
    out->hit = calloc((size_t)(nhit ? nhit : 1), sizeof *out->hit);
    if (out->hit)
        for (int r = 0; r < ctx->rs.nrule; r++)
            if (d->hit[r]) out->hit[out->nhit++] = ctx->rs.rules[r].id;
}

/* 判定觀察終點的依據。a->es 須已依時間排序。分析複製出來的資料夾時，以一般權限列出系統
 * Minidump 資料夾的檔名與修改時間（不需要開檔）：只有系統資料夾裡有這批資料中最新的 dump
 * （同檔名，用來確認是同一台電腦），且沒有比它更新的 dump，才算觀察到現在。不確定就不猜。 */
static EndBasis decide_observation_end(Analysis *a, const char *target)
{
    Entry **es = a->es;
    int n = a->n;
    a->end_newer = 0;
    a->end_latest[0] = '\0';
    if (is_system_minidump_dir(target)) return END_LIVE;
    if (n == 0) return END_SYS_UNAVAILABLE;
    snprintf(a->end_latest, sizeof a->end_latest, "%s", ju_basename(es[n - 1]->facts.path));

    char sys[U8_PATH_MAX], spec[U8_PATH_MAX + 16];
    if (!system_minidump_dir(sys, sizeof sys)) return END_SYS_UNAVAILABLE;
    snprintf(spec, sizeof spec, "%s\\*.dmp", sys);
    U8Find fd;
    if (!u8_find_first(&fd, spec))   /* 資料夾存在但沒有 dump → 找不到這批資料；其他錯誤 → 列不出來 */
        return GetLastError() == ERROR_FILE_NOT_FOUND ? END_SYS_MISMATCH : END_SYS_UNAVAILABLE;

    typedef struct { char name[MAX_PATH * 3 + 1]; uint64_t mtime; } SysDump;
    SysDump *list = NULL;
    int cnt = 0, cap = 0;
    do {
        if (fd.d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (cnt == cap) {
            cap = cap ? cap * 2 : 16;
            SysDump *tmp = realloc(list, (size_t)cap * sizeof *list);
            if (!tmp) break;
            list = tmp;
        }
        snprintf(list[cnt].name, sizeof list[cnt].name, "%s", fd.name);
        list[cnt].mtime = ((uint64_t)fd.d.ftLastWriteTime.dwHighDateTime << 32) | fd.d.ftLastWriteTime.dwLowDateTime;
        cnt++;
    } while (u8_find_next(&fd));
    u8_find_close(&fd);

    /* 用系統資料夾內的修改時間互相比較，不受「當機時間與寫檔時間差一兩分鐘」影響 */
    int found = -1;
    for (int i = 0; i < cnt; i++)
        if (ju_ieq(list[i].name, a->end_latest)) { found = i; break; }
    EndBasis b = END_SYS_MISMATCH;
    if (found >= 0) {
        for (int i = 0; i < cnt; i++) {
            if (list[i].mtime <= list[found].mtime) continue;
            int analyzed = 0;
            for (int k = 0; k < n && !analyzed; k++)
                analyzed = ju_ieq(list[i].name, ju_basename(es[k]->facts.path));
            if (!analyzed) a->end_newer++;
        }
        b = a->end_newer ? END_SYS_NEWER : END_SYS_CHECKED;
    }
    free(list);
    return b;
}

int cmp_entry_time(const void *a, const void *b)
{
    const Entry *x = *(Entry *const *)a, *y = *(Entry *const *)b;
    return (x->facts.system_time > y->facts.system_time) - (x->facts.system_time < y->facts.system_time);
}

/* ---------------- 組報告 ---------------- */

/* 觀察終點與依據（最後一個設定期間算到哪裡），兩行 */
static void add_observation_end(Report *r, const Analysis *a)
{
    char t[32];
    settings_format_time(a->now, 0, ' ', t, sizeof t);
    char *line = NULL;
    switch (a->end_basis) {
    case END_EVENTLOG:
        line = sb_strdup_printf("觀察終點：%s（依據：Windows 事件紀錄到現在都沒有更新的藍屏紀錄）", t);
        break;
    case END_LIVE:
        line = sb_strdup_printf("觀察終點：%s（依據：直接讀取系統 Minidump 資料夾）", t);
        break;
    case END_SYS_CHECKED:
        line = sb_strdup_printf("觀察終點：%s（依據：系統 Minidump 資料夾裡有這批資料中最新的 %s，而且沒有更新的 dump）",
                                t, a->end_latest);
        break;
    case END_SYS_NEWER:
        line = sb_strdup_printf("觀察終點：不確定（依據：系統 Minidump 資料夾有 %d 個比這批資料更新的 dump，這批資料不完整）",
                                a->end_newer);
        break;
    case END_SYS_MISMATCH:
        line = sb_strdup_printf("觀察終點：不確定（依據：系統 Minidump 資料夾裡找不到這批資料中最新的 %s，這批 dump 可能來自其他電腦或已被清理）",
                                a->end_latest);
        break;
    default:
        line = sb_strdup_printf("觀察終點：不確定（依據：列不出系統 Minidump 資料夾，無法確定最後一個 dump 之後是否還有當機）");
        break;
    }
    report_add_note(r, NOTE_OBS_END, line);

    const char *lim;
    if (a->end_basis == END_EVENTLOG)
        lim = "          限制：系統可能停用錯誤回報而沒有藍屏紀錄，事件紀錄也可能被清除或覆寫；沒有藍屏紀錄的不正常關機沒有計入";
    else if (a->end_known)
        lim = "          限制：dump 可能被清理工具刪除，系統也可能設定為不寫入 dump，所以仍可能漏算";
    else if (a->end_basis == END_SYS_NEWER)
        lim = "          所以這次不判斷「改了之後有沒有好」；請重新複製 C:\\Windows\\Minidump，或以系統管理員身分直接分析它";
    else
        lim = "          所以這次不判斷「改了之後有沒有好」";
    report_add_note(r, NOTE_OBS_LIMIT, _strdup(lim));
}

/* 「分析資料可能不完整」的提醒 */
static void add_data_notes(Report *r, const Analysis *a)
{
    int rep_only = count_report_only(a->es, a->n), nuser = count_user(a->es, a->n),
        ev_only = count_event_only(a->es, a->n) - rep_only - nuser;
    if (ev_only && a->event_only_mode && a->dumps_unreadable)
        report_add_note(r, NOTE_DATA, sb_strdup_printf("※ %d 次當機%s只有事件紀錄（dump 無法讀取），只依錯誤代碼與次數判斷",
                                                       ev_only, rep_only || nuser ? "" : "都"));
    else if (ev_only)
        report_add_note(r, NOTE_DATA, sb_strdup_printf("※ %d 次當機只剩事件紀錄（dump 已不在或沒有複製），只依錯誤代碼與次數判斷", ev_only));
    if (a->have_settings) {
        const char *tail = "只能依 dump 判斷：沒有 dump 不代表沒有當機，分析資料可能不完整，和設定有關的結論不確定";
        switch (a->ev_state) {
        case EV_DISABLED:
            report_add_note(r, NOTE_DATA, sb_strdup_printf("※ 已用 --no-events 停用事件紀錄，%s", tail));
            break;
        case EV_UNAVAILABLE:
            report_add_note(r, NOTE_DATA, sb_strdup_printf("※ 讀不到 Windows 事件紀錄（%s），%s",
                                                           a->ev && a->ev->err[0] ? a->ev->err : "原因不明", tail));
            break;
        case EV_MISMATCH:
            report_add_note(r, NOTE_DATA, sb_strdup_printf("※ 這批 dump 和本機事件紀錄對不上（可能來自別台電腦），沒有採用事件紀錄；%s", tail));
            break;
        case EV_OK:
            break;
        }
    }
    if (a->ev_state == EV_OK && a->cov_from) {
        uint64_t first = a->n > 0 ? a->es[0]->facts.system_time : 0;
        if (a->have_settings && a->st->s[0].time < first) first = a->st->s[0].time;
        if (first && first < a->cov_from) {
            char d[32];
            settings_format_time(a->cov_from, 1, ' ', d, sizeof d);
            report_add_note(r, NOTE_DATA, sb_strdup_printf("※ 事件紀錄只涵蓋 %s 起，之前的當機次數不確定", d));
        }
    }
}

/* 時間不精確的當機（僅錯誤報告、使用者補登）是否早於第一筆快照（當時的設定未知） */
static int before_settings(const Analysis *a, const Entry *e)
{
    return a->have_settings && settings_period_of(a->st, e->facts.system_time) < 0 && timeline_day_of(a->st, &e->fs) < 0;
}

/* 錯誤報告的提醒：次數與日期、保留範圍、未採計的筆數 */
static void add_report_notes(Report *r, const Analysis *a)
{
    if (a->ev_state != EV_OK || !a->ev) return;
    int total = count_report_only(a->es, a->n);
    for (int pre = 1; pre >= 0; pre--) {
        SBuf dates;
        sb_init(&dates);
        int c = 0;
        for (int i = 0; i < a->n; i++) {
            char d[32];
            if (!a->es[i]->report || before_settings(a, a->es[i]) != pre) continue;
            settings_format_time(a->es[i]->facts.system_time, 1, ' ', d, sizeof d);
            if (c < 5) sb_printf(&dates, "%s%s", c ? "、" : "", d);
            else if (c == 5) sb_puts(&dates, " 等");
            c++;
        }
        if (c) {
            total -= c;
            report_add_note(r, NOTE_DATA, sb_strdup_printf("※ 另從錯誤報告找到 %d 次%s藍屏（%s），%s%s", c, pre ? "較早的" : "",
                dates.p ? dates.p : "", pre ? "當時的設定未知，只計入總數與代碼" : "System 事件紀錄與 dump 都沒有，只依錯誤代碼與次數判斷",
                total ? "" : "。錯誤報告只保留一部分，沒找到不代表沒發生過"));
        }
        sb_free(&dates);
    }
    if (a->ev->wer_bad)
        report_add_note(r, NOTE_DATA, sb_strdup_printf("※ 有 %d 份藍屏錯誤報告的格式不符，沒有採計", a->ev->wer_bad));
    if (a->ev->wer_failed)
        report_add_note(r, NOTE_DATA, _strdup("※ 讀不到錯誤報告，無法確認是否有更早的藍屏"));
}

static void rank1_text(const RepRanks *k, char *out, size_t outsz)
{
    if (k->n) snprintf(out, outsz, "「%s」（信心：%s）", k->name[0], k->level[0]);
    else snprintf(out, outsz, "「無法判斷」");
}

/* 使用者補登的提醒：計入幾次、沒有計入的原因、對結論的影響 */
static void add_user_notes(Report *r, const Analysis *a)
{
    const UserCrashes *u = a->uc;
    const char *why = a->user_state == US_DISABLED ? "已用 --no-user-crashes 停用" :
                      a->user_state == US_SINGLE ? "只分析單一 dump 檔" :
                      a->user_state == US_MISMATCH ? "這批 dump 和本機事件紀錄對不上（可能來自別台電腦）" : NULL;
    if (a->user_state != US_USED && !why) return;
    if (why) report_add_note(r, NOTE_DATA, sb_strdup_printf("※ %s，沒有使用 %d 筆使用者補登的藍屏", why, u->n));

    r->users = calloc((size_t)(u->n ? u->n : 1), sizeof *r->users);
    if (r->users) {
        r->nusers = u->n;
        for (int i = 0; i < u->n; i++) {
            r->users[i].status = why ? "unused" : crashes_status_name(a->um[i].status);
            if (why) snprintf(r->users[i].text, sizeof r->users[i].text, "%s，沒有使用", why);
            else crashes_match_text(u, i, &a->um[i], r->users[i].text, sizeof r->users[i].text);
        }
    }
    if (why) return;
    if (r->nuser)
        report_add_note(r, NOTE_DATA, sb_strdup_printf(
            "※ 計入 %d 次使用者補登的藍屏：內容由使用者提供，沒有原始紀錄可以核對，只依錯誤代碼與次數判斷%s", r->nuser,
            a->ev_state == EV_OK ? "" : "。這次沒有事件紀錄可以比對，無法確認是否已有紀錄，或是否屬於這台電腦"));
    for (int i = 0; i < u->n; i++) {
        if (a->um[i].status == UC_COUNTED) continue;
        char t[32], why_not[320];
        crashes_format_time(&u->c[i], t, sizeof t);
        crashes_match_text(u, i, &a->um[i], why_not, sizeof why_not);
        report_add_note(r, NOTE_DATA, sb_strdup_printf("※ 使用者補登的 %s 0x%02X 未計入：%s", t, u->c[i].code, why_not));
    }
    if (r->user_compare == CMP_DIFFERENT) {
        char w[200], wo[200];
        rank1_text(&r->rank_with, w, sizeof w);
        rank1_text(&r->rank_without_user, wo, sizeof wo);
        if (strcmp(w, wo))
            report_add_note(r, NOTE_DATA, sb_strdup_printf(
                "※ 使用者補登的藍屏改變了結論：計入補登時，第一名是%s；不計入時是%s", w, wo));
        else
            report_add_note(r, NOTE_DATA, sb_strdup_printf(
                "※ 使用者補登的藍屏改變了第 2 名之後的原因（第一名都是%s），兩種結果並列在「可能原因」之後", w));
    }
}

/* 硬體錯誤與顯示卡事件的提醒（事件紀錄屬於這批資料時） */
static void add_hardware_notes(Report *r, const Analysis *a, const Timeline *tl)
{
    if (a->ev_state != EV_OK || !a->ev) return;
    char d[32];
    /* CPU 或記憶體較早的改動（之後只改了其他項目）也可能因硬體錯誤而不判斷 */
    int noted = 0;
    for (int part = 0; tl && part < G_COUNT && !noted; part++) {
        PartSpan sp;
        uint64_t latest = 0;
        if ((part != G_RAM && part != G_CPU) || !timeline_part_span(a->st, tl, part, &sp)) continue;
        if (sp.group == tl->ngroup - 1 || sp.crashes || sp.crashes_after || !tl->grp[sp.group - 1].crashes) continue;
        int c = count_hw_resets(a->ev, tl->grp[sp.group].sure_from, 0, &latest);
        if (!c) continue;
        settings_format_time(latest, 1, ' ', d, sizeof d);
        report_add_note(r, NOTE_DATA, sb_strdup_printf(
            "※ %s最後一次改動後仍有 %d 次硬體錯誤造成的重開機（最近一次 %s），所以不判斷「改了之後就沒再當機」",
            part == G_CPU ? "CPU " : "記憶體", c, d));
        noted = 1;
    }
    if (tl && !noted && tl->ngroup >= 2 && tl->grp[tl->ngroup - 1].crashes == 0) {
        uint64_t latest = 0;
        int c = count_hw_resets(a->ev, tl->grp[tl->ngroup - 1].sure_from, 0, &latest);
        if (c) {
            settings_format_time(latest, 1, ' ', d, sizeof d);
            report_add_note(r, NOTE_DATA, sb_strdup_printf(
                "※ 最後一次改動後仍有 %d 次硬體錯誤造成的重開機（最近一次 %s），所以不判斷「改了之後就沒再當機」", c, d));
        }
    }
    if (a->ev->ngpu) {
        int close = 0;
        for (int i = 0; i < a->ev->ngpu; i++) {
            int hit = 0;
            for (int k = 0; k < a->n && !hit; k++) {
                uint64_t t = a->es[k]->facts.system_time;
                hit = t + FILETIME_DAY >= a->ev->gpu[i].first && t <= a->ev->gpu[i].last + FILETIME_DAY;
            }
            close += hit;
        }
        settings_format_time(a->ev->gpu[a->ev->ngpu - 1].last, 1, ' ', d, sizeof d);
        if (close)
            report_add_note(r, NOTE_DATA, sb_strdup_printf(
                "※ 顯示卡驅動逾時或錯誤 %d 次（最近一次 %s），其中 %d 次離藍屏不到 24 小時；僅供參考，不計分", a->ev->ngpu, d, close));
        else
            report_add_note(r, NOTE_DATA, sb_strdup_printf(
                "※ 顯示卡驅動逾時或錯誤 %d 次（最近一次 %s），都離藍屏超過 24 小時，看不出時間關聯；僅供參考，不計分", a->ev->ngpu, d));
    }
    if (a->ev->extra_failed)
        report_add_note(r, NOTE_DATA, _strdup("※ 讀不到部分硬體錯誤或顯示卡事件；沒有相關提醒不代表沒有發生"));
}

/* 只出現在報告的醒目提醒：純事件紀錄、設定紀錄錯誤 */
static void add_mode_notes(Report *r, const Analysis *a)
{
    if (a->event_only_mode && r->nuser == a->n)
        report_add_note(r, NOTE_MODE, _strdup(
            "這份報告只用使用者補登的藍屏：只有錯誤代碼，沒有 dump 內容或事件紀錄，無法判斷出錯模組與位元翻轉，"
            "所以原因排名的信心可能偏低。"));
    else if (a->event_only_mode)
        report_add_note(r, NOTE_MODE, _strdup(r->nuser ?
            "這份報告只用 Windows 事件紀錄與使用者補登：沒有 dump 內容，無法判斷出錯模組與位元翻轉，"
            "所以原因排名的信心可能偏低。以系統管理員身分執行（在 diagnose.exe 上按右鍵 →「以系統管理員身分執行」）"
            "可以得到完整分析。" :
            "這份報告只用 Windows 事件紀錄：只有錯誤代碼與參數，沒有 dump 內容，無法判斷出錯模組與位元翻轉，"
            "所以原因排名的信心可能偏低。以系統管理員身分執行（在 diagnose.exe 上按右鍵 →「以系統管理員身分執行」）"
            "可以得到完整分析。"));
    if (a->st_status == SETTINGS_INVALID)
        report_add_note(r, NOTE_MODE, _strdup("設定紀錄有錯誤，這次沒有使用（請修正設定檔後重新產生報告）。"));
    if (a->user_state == US_INVALID)
        report_add_note(r, NOTE_MODE, _strdup("補登藍屏的紀錄（crashes.json）有錯誤，這次沒有使用任何補登（請修正檔案後重新診斷）。"));
}

/* 「，另有 N 次未計入」；0 次時為空字串 */
static void format_uncounted(int n, char *out, size_t outsz)
{
    out[0] = '\0';
    if (n) snprintf(out, outsz, "，另有 %d 次未計入", n);
}

/* 日期只記到月份的快照：該月的當機沒有計入任何設定期間 */
static void add_window_notes(Report *r, const Settings *st, const Timeline *tl)
{
    for (int k = 0; k < tl->nper; k++) {
        const Period *p = &tl->per[k];
        char m[16];
        if (p->uncounted_near)
            report_add_note(r, NOTE_DATA, sb_strdup_printf(
                "※ %d 次使用者補登的當機未計入任何設定期間：填寫的時間前後 30 分鐘內有設定 #%d，無法判斷是在改動之前還是之後"
                "（只影響和設定有關的判斷）", p->uncounted_near, k + 1));
        if (p->uncounted_day > p->uncounted_near) {
            char d[32];
            settings_format_time(st->s[k].time, 1, ' ', d, sizeof d);
            report_add_note(r, NOTE_DATA, sb_strdup_printf(
                "※ %d 次當機未計入任何設定期間：只知道發生在 %s，當天剛好有設定 #%d，無法判斷是在改動之前還是之後"
                "（只影響和設定有關的判斷）", p->uncounted_day - p->uncounted_near, d, k + 1));
        }
        if (p->uncounted == p->uncounted_day) continue;
        settings_format_month(st->s[k].time, m, sizeof m);
        report_add_note(r, NOTE_DATA, sb_strdup_printf(
            "※ %d 次當機未計入任何設定期間：#%d 的日期只記到 %s，無法判斷是在改動之前還是之後"
            "（只影響和設定有關的判斷；知道確切日期的話，改填後重新診斷）", p->uncounted - p->uncounted_day, k + 1, m));
    }
}

static void add_group_notes(Report *r, const Timeline *tl)
{
    for (int g = 0; g < tl->ngroup; g++) {
        const Group *gr = &tl->grp[g];
        if (gr->first == gr->last) continue;
        char un[48];
        format_uncounted(gr->uncounted, un, sizeof un);
        report_add_note(r, NOTE_GROUP, sb_strdup_printf("設定群組：#%d–#%d 記錄的欄位都相同，視為同一組設定（合計 %d 次當機%s）",
                                                        gr->first + 1, gr->last + 1, gr->crashes, un));
    }
}

/* win：落在哪一筆快照的不確定窗口（未計入設定期間），沒有為 NULL */
static void add_crash_item(Report *r, const Analysis *a, const Entry *e, const Snapshot *win, int win_no)
{
    char t[32];
    settings_format_time(e->facts.system_time, e->fs.date_only, ' ', t, sizeof t);
    const FeatureSet *fs = &e->fs;
    SBuf b;
    sb_init(&b);
    sb_printf(&b, "0x%02X", e->facts.code);
    if (e->user) {
        sb_printf(&b, "（使用者補登，%s；%s%s%s）", e->user_memory ? "憑記憶" : "看照片", e->fs.date_only ? "只知道日期" : "時間約略",
                  e->user_shutdown ? "；事件紀錄只有不正常關機，沒有這次藍屏" :
                  e->user_no_record ? "；事件紀錄沒有這次當機，只有使用者補登" : "",
                  before_settings(a, e) ? "；當時的設定未知" : "");
    } else if (e->report) {
        sb_printf(&b, "（僅錯誤報告，%s：%s 不在分析資料中%s%s）", e->fs.date_only ? "只知道日期" : "時間約略", ju_basename(e->facts.path),
                  e->no_params ? "；來源缺參數" : "", before_settings(a, e) ? "；當時的設定未知" : "");
    } else if (e->kp41) {
        sb_puts(&b, "（僅事件紀錄 Kernel-Power 41，時間約略，沒有 dump）");
    } else if (e->src == SRC_EVENT) {
        sb_printf(&b, "（僅事件紀錄，時間約略：%s 不在分析資料中）", ju_basename(e->facts.path));
    } else {
        if (fs->v[F_FAULT_MODULE].set) sb_printf(&b, "  %s", fs->v[F_FAULT_MODULE].s);
        if (fs->v[F_BITFLIP].i) sb_printf(&b, "（位元翻轉，接近 %s）", fs->v[F_BITFLIP_MODULE].s);
        sb_printf(&b, "　%s", ju_basename(e->facts.path));
    }
    if (e->has_whea) sb_puts(&b, "（同時記有處理器硬體錯誤）");
    if (win && e->fs.slack && timeline_day_of(a->st, &e->fs) == win_no - 1) {
        sb_printf(&b, "（未計入設定期間：前後 30 分鐘內有設定 #%d）", win_no);
    } else if (win && !win->month) {
        sb_printf(&b, "（未計入設定期間：當天剛好有設定 #%d）", win_no);
    } else if (win) {
        char m[16];
        settings_format_month(win->time, m, sizeof m);
        sb_printf(&b, "（未計入設定期間：#%d 的日期只記到 %s）", win_no, m);
    }
    TlItem *it = report_add_tl(r, TI_CRASH, t, b.p ? b.p : _strdup(""));
    if (it) it->event_only = e->src == SRC_EVENT;
}

static void add_shutdown_item(Report *r, const EvShutdown *sd)
{
    char t[32];
    settings_format_time(sd->time, 0, ' ', t, sizeof t);
    SBuf b;
    sb_init(&b);
    sb_puts(&b, is_hw_reset(sd) ? "處理器硬體錯誤造成重開機（沒有藍屏紀錄，不計入當機；時間約略）"
                                : "不正常關機（沒有藍屏紀錄，不計入當機；時間約略）");
    report_add_tl(r, TI_SHUTDOWN, t, b.p ? b.p : _strdup(""));
}

/* 依時間加入早於 limit 的當機與不正常關機；*ci、*si 為下一筆的索引 */
static void add_until(Report *r, const Analysis *a, int *ci, int *si, uint64_t limit)
{
    const EvShutdown *sd = a->ev_state == EV_OK && a->ev ? a->ev->sd : NULL;
    int nsd = sd ? a->ev->nsd : 0;
    for (;;) {
        while (*si < nsd && sd[*si].in_crash) (*si)++;   /* 已列在當機那一行 */
        int has_c = *ci < a->n && a->es[*ci]->facts.system_time < limit;
        int has_s = *si < nsd && sd[*si].time < limit;
        if (!has_c && !has_s) break;
        if (has_c && (!has_s || a->es[*ci]->facts.system_time <= sd[*si].time)) {
            const Entry *e = a->es[(*ci)++];
            int w = a->have_settings ? settings_window_of(a->st, e->facts.system_time) : -1;
            if (a->have_settings && w < 0) w = timeline_day_of(a->st, &e->fs);
            add_crash_item(r, a, e, w >= 0 ? &a->st->s[w] : NULL, w + 1);
        } else {
            add_shutdown_item(r, &sd[(*si)++]);
        }
    }
}

/* 期間或群組的次數敘述 */
static void format_count(const Analysis *a, CountState cs, int crashes, char *out, size_t outsz)
{
    if (cs == COUNT_PARTIAL) {
        char d[32];
        settings_format_time(a->cov_from, 1, ' ', d, sizeof d);
        snprintf(out, outsz, "找到 %d 次（事件紀錄只涵蓋 %s 起，之前的紀錄不完整）", crashes, d);
    } else {
        snprintf(out, outsz, "%d 次當機", crashes);
    }
}

static void add_timeline(Report *r, const Analysis *a, const Timeline *tl)
{
    int ci = 0, si = 0;
    if (!tl) {
        add_until(r, a, &ci, &si, UINT64_MAX);
        return;
    }
    const Settings *st = a->st;
    if (tl->unmatched)
        report_add_tl(r, TI_UNMATCHED, NULL, sb_strdup_printf("（以下 %d 次當機早於第一筆設定紀錄）", tl->unmatched));
    add_until(r, a, &ci, &si, st->s[0].time);

    for (int k = 0; k < st->n; k++) {
        const Snapshot *s = &st->s[k];
        const Period *p = &tl->per[k];
        char d[SNAP_DATE_MAX], cnt[160], un[48];
        settings_format_date(s, s->date_only, ' ', d, sizeof d);
        TlItem *it = report_add_tl(r, TI_SNAPSHOT, d, NULL);
        if (it) {
            it->snap = k + 1;
            it->date_only = s->date_only && !s->month;
            it->label = s->label && s->label[0] ? _strdup(s->label) : NULL;
        }
        if (s->event) report_add_tl(r, TI_EVENT, NULL, sb_strdup_printf("事件：%s", SET_EVENTS[s->event - 1].label));
        if (k > 0) {
            SnapDiff df;
            settings_diff(&st->s[k - 1], s, &df);
            if (df.text[0]) {
                SBuf b;
                sb_init(&b);
                sb_printf(&b, "%s（", df.text);
                int first = 1;
                for (int g = 0; g < G_COUNT; g++) {
                    if (!df.changed[g]) continue;
                    sb_printf(&b, "%s%s：%s", first ? "" : "、", SET_GROUP_LABEL[g], direction_label(df.dir[g]));
                    first = 0;
                }
                sb_puts(&b, "）");
                TlItem *ci = report_add_tl(r, TI_CHANGE, NULL, b.p ? b.p : _strdup(""));
                char full[CO_TEXT_MAX * 2 + 32];
                if (ci && settings_co_detail(&st->s[k - 1], s, full, sizeof full)) ci->detail = _strdup(full);
            } else {
                report_add_tl(r, TI_CHANGE, NULL, _strdup("記錄的欄位都和上一筆相同，視為同一組設定"));
            }
        }
        add_until(r, a, &ci, &si, k + 1 < st->n ? st->s[k + 1].time : UINT64_MAX);
        format_count(a, p->count, p->crashes, cnt, sizeof cnt);
        format_uncounted(p->uncounted, un, sizeof un);
        if (p->days_known && p->days_min && p->days == 0)
            report_add_tl(r, TI_PERIOD, NULL, sb_strdup_printf("期間天數不確定（設定日期不確定），%s%s", cnt, un));
        else if (p->days_known)
            report_add_tl(r, TI_PERIOD, NULL, sb_strdup_printf("期間%s %d 天%s，%s%s", p->days_min ? "至少" : "", p->days,
                                                               k == st->n - 1 ? "（到現在）" : "", cnt, un));
        else
            report_add_tl(r, TI_PERIOD, NULL, sb_strdup_printf("期間天數不確定（觀察終點不確定），目前已知 %d 次當機%s", p->crashes, un));

        const Group *gr = &tl->grp[p->group];
        if (gr->last == k && gr->first != k) {
            format_count(a, gr->count, gr->crashes, cnt, sizeof cnt);
            format_uncounted(gr->uncounted, un, sizeof un);
            if (gr->days_known && gr->days_min && gr->days == 0)
                report_add_tl(r, TI_GROUP, NULL, sb_strdup_printf("同一組設定（#%d–#%d）合計：天數不確定，%s%s",
                                                                  gr->first + 1, k + 1, cnt, un));
            else if (gr->days_known)
                report_add_tl(r, TI_GROUP, NULL, sb_strdup_printf("同一組設定（#%d–#%d）合計：%s%d 天，%s%s", gr->first + 1, k + 1,
                                                                  gr->days_min ? "至少 " : "", gr->days, cnt, un));
            else
                report_add_tl(r, TI_GROUP, NULL, sb_strdup_printf("同一組設定（#%d–#%d）合計：天數不確定，目前已知 %d 次當機%s",
                                                                  gr->first + 1, k + 1, gr->crashes, un));
        }
    }
}

static void add_crash_rows(const AnalysisCtx *ctx, Report *r, const Analysis *a)
{
    r->crashes = calloc((size_t)(a->n ? a->n : 1), sizeof *r->crashes);
    if (!r->crashes) return;
    for (int i = 0; i < a->n; i++) {
        const Entry *e = a->es[i];
        const FeatureSet *fs = &e->fs;
        RepCrash *c = &r->crashes[r->ncrashes++];
        settings_format_time(e->facts.system_time, fs->date_only, ' ', c->when, sizeof c->when);
        c->code = e->facts.code;
        const BugcheckInfo *bi = features_bugcheck(&ctx->tab, e->facts.code);
        c->name = bi ? bi->name : "";
        c->event_only = e->src == SRC_EVENT;
        c->kp41 = e->kp41;
        c->report_only = e->report;
        c->date_only = fs->date_only;
        snprintf(c->file, sizeof c->file, "%s", ju_basename(e->facts.path));
        if (e->user) {
            const char *nm = stopcode_name(e->facts.code);
            if (!bi && nm) c->name = nm;
            c->user = 1;
            c->user_memory = e->user_memory;
            snprintf(c->user_module, sizeof c->user_module, "%s", e->user_module);
        }
        c->has_params = !e->no_params;   /* dump 與 Event 1001 都一定有 4 個參數，使用者補登一定沒有 */
        memcpy(c->params, e->facts.params, sizeof c->params);
        c->known_code = bi != NULL;
        for (int k = 0; bi && k < 4; k++) {
            char generic[16];
            snprintf(generic, sizeof generic, "參數 %d", k + 1);
            c->param_label[k] = strcmp(bi->label[k], generic) ? bi->label[k] : NULL;
        }
        if (c->event_only) continue;
        if (fs->has_fault_ip) {
            c->has_fault = 1;
            c->fault_addr = fs->fault_ip;
            if (fs->v[F_FAULT_MODULE].set) {
                snprintf(c->fault_module, sizeof c->fault_module, "%s", fs->v[F_FAULT_MODULE].s);
                c->fault_base = fs->fault_ip - fs->fault_off;
            }
        }
        if (fs->v[F_FAULT_MODULE].set)
            snprintf(c->fault, sizeof c->fault, "%s + 0x%llx%s", fs->v[F_FAULT_MODULE].s,
                     (unsigned long long)fs->fault_off, fs->v[F_FAULT_MODULE_IS_OS].i ? "（Windows 內建）" : "（第三方）");
        else if (fs->has_fault_ip)
            snprintf(c->fault, sizeof c->fault, "0x%016llx（不在已載入的模組內）", (unsigned long long)fs->fault_ip);
        if (fs->v[F_BITFLIP].i)
            snprintf(c->bitflip, sizeof c->bitflip, "bit %lld，接近 %s", fs->v[F_BITFLIP_BIT].i, fs->v[F_BITFLIP_MODULE].s);
    }
}

/* 快照的設定數值（非自由文字），例如「RAM：freq 3466、tcl 18；CPU：pbo on」。
 * co_summary：每核心 CO 只寫最低值與分布，不列核心編號（去識別化用） */
static char *snapshot_values(const Snapshot *s, int co_summary)
{
    SBuf b;
    sb_init(&b);
    int any_group = 0;
    for (int g = 0; g < G_COUNT; g++) {
        int first = 1;
        if (g == G_GPU && settings_gpu_oc_only(s) && !s->has[SF_GPU_UV]) {
            sb_printf(&b, "%sGPU：有超頻（數值未記錄）", any_group ? "；" : "");
            any_group = 1;
            continue;
        }
        for (int f = 0; f < SF_COUNT; f++) {
            if (SET_FIELDS[f].group != (SetGroup)g || !s->has[f]) continue;
            char v[CO_TEXT_MAX];
            settings_format_field(s, (SetField)f, v, sizeof v);
            CoStats cs;
            if (co_summary && f == SF_CO_CORES && settings_co_stats(s, &cs)) {
                char dist[200];
                settings_co_dist(s, dist, sizeof dist);
                if (cs.known) snprintf(v, sizeof v, "最低 %d（%s）", cs.min, dist);
                else snprintf(v, sizeof v, "（%s）", dist);
            }
            if (first) sb_printf(&b, "%s%s：", any_group ? "；" : "", SET_GROUP_LABEL[g]);
            sb_printf(&b, "%s%s %s", first ? "" : "、", SET_FIELDS[f].key, v);
            first = 0;
            any_group = 1;
        }
    }
    if (!b.p) return _strdup("（沒有記錄任何數值）");
    return b.p;
}

static void add_snapshots(Report *r, const Analysis *a)
{
    if (!a->have_settings) return;
    r->snaps = calloc((size_t)a->st->n, sizeof *r->snaps);
    if (!r->snaps) return;
    for (int k = 0; k < a->st->n; k++) {
        const Snapshot *s = &a->st->s[k];
        RepSnapshot *rs = &r->snaps[r->nsnap++];
        rs->idx = k + 1;
        rs->date_only = s->date_only && !s->month;
        settings_format_date(s, s->date_only, ' ', rs->when, sizeof rs->when);
        rs->event = s->event ? SET_EVENTS[s->event - 1].label : NULL;
        rs->values = snapshot_values(s, 0);
        rs->values_anon = s->has[SF_CO_CORES] ? snapshot_values(s, 1) : NULL;
        rs->label = s->label && s->label[0] ? _strdup(s->label) : NULL;
        rs->note = s->note && s->note[0] ? _strdup(s->note) : NULL;
        rs->bios = s->bios_version && s->bios_version[0] ? _strdup(s->bios_version) : NULL;
        rs->extra = s->extra ? cJSON_PrintUnformatted(s->extra) : NULL;
    }
}

/* 權限與資料狀態（附錄用） */
static void describe_access(const Analysis *a, char *out, size_t outsz)
{
    int dumps = a->n - count_event_only(a->es, a->n);
    char ev[96];
    char d[32];
    switch (a->ev_state) {
    case EV_OK:
        if (a->cov_from) {
            settings_format_time(a->cov_from, 1, ' ', d, sizeof d);
            snprintf(ev, sizeof ev, "已合併（涵蓋 %s 起）", d);
        } else {
            snprintf(ev, sizeof ev, "已合併");
        }
        break;
    case EV_DISABLED:    snprintf(ev, sizeof ev, "未使用"); break;
    case EV_UNAVAILABLE: snprintf(ev, sizeof ev, "讀不到"); break;
    case EV_MISMATCH:    snprintf(ev, sizeof ev, "和這批 dump 對不上，未採用"); break;
    }
    if (a->event_only_mode)
        snprintf(out, outsz, "%s；dump 無法讀取或已不在（%d 個無法讀取），只用事件紀錄；事件紀錄：%s",
                 a->is_admin ? "系統管理員權限" : "一般權限", a->dumps_unreadable, ev);
    else
        snprintf(out, outsz, "%s；已讀取 %d 個 dump%s；事件紀錄：%s", a->is_admin ? "系統管理員權限" : "一般權限",
                 dumps, a->dumps_unreadable ? "（部分無法讀取）" : "", ev);
}

static void collect_ranks(const AnalysisCtx *ctx, const Diagnosis *d, RepRanks *out)
{
    int top[REP_MAX_CAUSES];
    out->n = diag_top(d, &ctx->rs, top, REP_MAX_CAUSES);
    for (int k = 0; k < out->n; k++) {
        out->name[k] = ju_text(ctx->rs.causes[top[k]].name);
        out->level[k] = level_label(diag_level(&ctx->rs, d->score[top[k]]));
    }
}

/* 排除某種來源（SKIP_REPORTS 或 SKIP_USERS）的當機後重新計算；列出原因的名次或信心不同時，報告並列兩者 */
static RepCompare compare_without(const AnalysisCtx *ctx, int skip, RepRanks *with, RepRanks *without,
                                  const Analysis *a, const Diagnosis *d)
{
    int drop = skip == SKIP_USERS ? count_user(a->es, a->n) : count_report_only(a->es, a->n);
    RepCompare res = CMP_SAME;
    if (!drop) return res;
    if (drop == a->n) return CMP_NONE_LEFT;
    Analysis b = *a;
    Diagnosis *d2 = malloc(sizeof *d2);
    FeatureSet *fs = malloc(2 * sizeof *fs);
    b.es = malloc((size_t)a->n * sizeof *b.es);
    if (d2 && fs && b.es) {
        b.n = 0;
        b.skip = skip;
        for (int i = 0; i < a->n; i++)
            if (!(skip == SKIP_USERS ? a->es[i]->user : a->es[i]->report)) b.es[b.n++] = a->es[i];
        analyze_overall(ctx, &b, &fs[0], &fs[1], d2);
        collect_ranks(ctx, d, with);
        collect_ranks(ctx, d2, without);
        int diff = with->n != without->n;
        for (int k = 0; !diff && k < with->n; k++)   /* 名稱與等級都來自同一份規則資料 */
            diff = strcmp(with->name[k], without->name[k]) || strcmp(with->level[k], without->level[k]);
        if (diff) res = CMP_DIFFERENT;
    }
    free(b.es);
    free(fs);
    free(d2);
    return res;
}

/* 由分析結果組出報告。d 須已計分；d->hit 指向的特徵須活到報告產生完畢。 */
void build_report(const AnalysisCtx *ctx, Report *r, const Analysis *a, const Diagnosis *d)
{
    report_init(r);
    settings_format_time(a->now, 0, ' ', r->generated, sizeof r->generated);
    r->tool_version = TOOL_VERSION;
    r->rules_version = ctx->rs.version && ctx->rs.version[0] ? ctx->rs.version : "（未標示）";
    snprintf(r->source, sizeof r->source, "%s", a->source);
    describe_access(a, r->access, sizeof r->access);
    r->event_only_mode = a->event_only_mode;
    r->ncrash = a->n;
    r->nreport_only = count_report_only(a->es, a->n);
    r->nuser = count_user(a->es, a->n);
    r->nevent_only = count_event_only(a->es, a->n) - r->nreport_only - r->nuser;
    if (a->n > 0) {
        char t[64];
        dump_format_time(a->es[0]->facts.system_time, t, sizeof t);
        snprintf(r->first, sizeof r->first, "%.10s", t);
        dump_format_time(a->es[a->n - 1]->facts.system_time, t, sizeof t);
        snprintf(r->last, sizeof r->last, "%.10s", t);
    }
    r->have_settings = a->have_settings;
    collect_diagnosis(ctx, d, 1, &r->diag);
    r->compare = compare_without(ctx, SKIP_REPORTS, &r->rank_with, &r->rank_without, a, d);
    r->user_compare = compare_without(ctx, SKIP_USERS, &r->rank_with, &r->rank_without_user, a, d);

    const FeatureSet **fsv = malloc((size_t)(a->n ? a->n : 1) * sizeof *fsv);
    Timeline tl;
    int have_tl = 0;
    if (fsv && a->have_settings) {
        for (int i = 0; i < a->n; i++) fsv[i] = &a->es[i]->fs;
        Observation obs = obs_of(a);
        have_tl = timeline_build(a->st, fsv, a->n, &obs, &tl) == 0;
    }
    if (a->have_settings) {
        add_observation_end(r, a);
        if (have_tl) add_group_notes(r, &tl);
    }
    add_data_notes(r, a);
    add_report_notes(r, a);
    add_user_notes(r, a);
    if (have_tl) add_window_notes(r, a->st, &tl);
    add_hardware_notes(r, a, have_tl ? &tl : NULL);
    add_mode_notes(r, a);
    add_timeline(r, a, have_tl ? &tl : NULL);
    add_crash_rows(ctx, r, a);
    add_snapshots(r, a);
    if (have_tl) timeline_free(&tl);
    free(fsv);
}

/* 整體分析：歷史特徵、設定特徵與診斷（hist、sfs 須活到報告產生完畢） */
void analyze_overall(const AnalysisCtx *ctx, const Analysis *a, FeatureSet *hist, FeatureSet *sfs, Diagnosis *d)
{
    const FeatureSet **fsv = malloc((size_t)(a->n ? a->n : 1) * sizeof *fsv);
    diag_init(d);
    if (!fsv) return;
    for (int i = 0; i < a->n; i++) fsv[i] = &a->es[i]->fs;
    features_history(fsv, a->n, hist);
    if (a->ev_state == EV_OK && a->ev && a->n) apply_hardware_features(ctx, a->ev, first_known_crash(a->es, a->n), a->skip, hist);
    for (int i = 0; i < a->n; i++) diag_apply(d, &ctx->rs, fsv[i], SCOPE_SINGLE);
    diag_apply(d, &ctx->rs, hist, SCOPE_HISTORY);
    if (a->have_settings) {
        Observation obs = obs_of(a);
        features_settings(a->st, fsv, a->n, &obs, sfs);
        diag_apply(d, &ctx->rs, sfs, SCOPE_SETTINGS);
    }
    diag_score(d, &ctx->rs);
    free(fsv);
}

/* ---------------- 載入分析資料 ---------------- */

static int is_admin(void)
{
    HANDLE tok;
    TOKEN_ELEVATION el;
    DWORD len = 0;
    int r = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        if (GetTokenInformation(tok, TokenElevation, &el, sizeof el, &len)) r = el.TokenIsElevated != 0;
        CloseHandle(tok);
    }
    return r;
}

void free_analysis(Analysis *a)
{
    for (int i = 0; i < a->n; i++) { dump_free(&a->es[i]->facts); free(a->es[i]); }
    free(a->es);
    free(a->um);
    a->um = NULL;
    a->es = NULL;
    a->n = 0;
}

/* 讀 dump、合併事件紀錄、判定觀察終點。report_mode 時：不逐一印出讀不到的檔案；來源是系統
 * Minidump 資料夾而一個 dump 都讀不到時，改用純事件紀錄。成功（有可分析的當機）傳回 0。 */
int load_analysis(AnalysisCtx *ctx, Analysis *a, const char *target, int report_mode)
{
    memset(a, 0, sizeof *a);
    a->now = ctx->now;
    a->st = &ctx->settings;
    a->have_settings = ctx->have_settings;
    a->st_status = ctx->settings_status;
    a->end_basis = END_SYS_UNAVAILABLE;
    a->ev_state = EV_DISABLED;
    a->ev = &ctx->events;
    a->is_admin = is_admin();
    a->folder = is_dir(target);
    int sys = a->folder && is_system_minidump_dir(target);
    if (sys) snprintf(a->source, sizeof a->source, "系統 Minidump 資料夾（%%SystemRoot%%\\Minidump）");
    else snprintf(a->source, sizeof a->source, "%s %s", a->folder ? "資料夾" : "dump 檔", ju_basename(target));

    char **files;
    int nfiles;
    if (a->folder) {
        files = list_files(target, "*.dmp", &nfiles);
        if (nfiles == 0 && !(report_mode && sys)) {
            fprintf(stderr, "%s 裡沒有 .dmp 檔\n", target);
            free(files);
            return 1;
        }
    } else {
        files = malloc(sizeof *files);
        files[0] = _strdup(target);
        nfiles = 1;
    }

    a->es = calloc((size_t)(nfiles ? nfiles : 1), sizeof *a->es);
    char first_err[600] = "";
    for (int i = 0; i < nfiles; i++) {
        Entry *e = calloc(1, sizeof *e);
        char err[256];
        if (!e) break;
        if (dump_parse(files[i], &e->facts, err, sizeof err)) {
            if (report_mode) {
                if (!a->dumps_unreadable++) snprintf(first_err, sizeof first_err, "%s：%s", ju_basename(files[i]), err);
            } else {
                printf("略過 %s：%s\n", ju_basename(files[i]), err);
            }
            free(e);
            continue;
        }
        features_compute(&ctx->tab, &e->facts, &e->fs);
        a->es[a->n++] = e;
    }
    free_list(files, nfiles);
    if (report_mode && a->dumps_unreadable)
        printf("有 %d 個 dump 無法讀取（例如 %s）\n", a->dumps_unreadable, first_err);

    if (a->n > 1) qsort(a->es, (size_t)a->n, sizeof *a->es, cmp_entry_time);

    /* 事件紀錄：找回 dump 已被清理（或沒有複製）的當機；純事件紀錄報告也從這裡來 */
    int event_only_ok = report_mode && sys && a->n == 0;
    if (a->folder && (a->n > 0 || event_only_ok) && !ctx->no_events) {
        eventlog_read(&ctx->events);
        if (!ctx->events.available) a->ev_state = EV_UNAVAILABLE;
        else if (merge_events(ctx, &ctx->events, &a->es, &a->n, sys)) a->ev_state = EV_OK;
        else a->ev_state = EV_MISMATCH;
        a->cov_from = ctx->events.oldest;
    }
    if (a->folder && a->have_settings) {
        if (a->ev_state == EV_OK) a->end_basis = END_EVENTLOG;
        else a->end_basis = decide_observation_end(a, target);
        a->end_known = a->end_basis == END_EVENTLOG || a->end_basis == END_LIVE || a->end_basis == END_SYS_CHECKED;
    }
    /* 使用者補登：只補上面三種來源都沒有的當機。放在判定觀察終點之後，終點不受補登影響 */
    a->uc = &ctx->crashes;
    a->user_state = decide_user_state(ctx->crashes_status, ctx->crashes.n, ctx->no_user_crashes, a->folder, a->ev_state);
    if (a->user_state == US_USED) {
        a->um = calloc((size_t)ctx->crashes.n, sizeof *a->um);
        if (a->um && (a->n > 0 || event_only_ok))
            attach_user_crashes(ctx, &ctx->crashes, a->ev_state == EV_OK ? &ctx->events : NULL, &a->es, &a->n, a->um);
        else a->user_state = US_NONE;
    }
    a->event_only_mode = a->n > 0 && count_event_only(a->es, a->n) == a->n;
    return a->n > 0 ? 0 : 1;
}

/* ---------------- 報告檔案 ---------------- */

/* 寫檔：先寫暫存檔再改名，不留下寫一半的報告。成功傳回 0。 */
static int write_file_atomic(const WCHAR *path, const char *data, size_t len)
{
    WCHAR tmp[MAX_PATH + 8];
    if (wcslen(path) + 5 >= MAX_PATH + 8) return 1;
    swprintf(tmp, MAX_PATH + 8, L"%ls.tmp", path);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 1;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &wrote, NULL) && wrote == len;
    ok = FlushFileBuffers(h) && ok;
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        return 1;
    }
    return 0;
}

static int wfile_exists(const WCHAR *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

/* 在 dir 中選一個還沒用過的檔名基底（不含副檔名）：BSOD-report-YYYYMMDD-HHMM[-k] */
static void pick_base(const WCHAR *dir, WCHAR *base, size_t basesz)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    WCHAR stem[64];
    swprintf(stem, 64, L"BSOD-report-%04u%02u%02u-%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    for (int k = 1; k < 1000; k++) {
        if (k == 1) swprintf(base, basesz, L"%ls\\%ls", dir, stem);
        else swprintf(base, basesz, L"%ls\\%ls-%d", dir, stem, k);
        WCHAR h[MAX_PATH + 16], t[MAX_PATH + 16];
        swprintf(h, MAX_PATH + 16, L"%ls.html", base);
        swprintf(t, MAX_PATH + 16, L"%ls.txt", base);
        if (!wfile_exists(h) && !wfile_exists(t)) return;
    }
}

/* 把兩份報告寫到 dir（不存在時建立）。成功傳回 0，並把完整路徑寫入 html、txt。 */
int write_reports_to(const WCHAR *dir, const SBuf *hb, const SBuf *tb, WCHAR *html, WCHAR *txt, size_t sz,
                            const WCHAR *explicit_base)
{
    WCHAR base[MAX_PATH];
    if (explicit_base) {
        swprintf(base, MAX_PATH, L"%ls", explicit_base);
    } else {
        int e = SHCreateDirectoryExW(NULL, dir, NULL);   /* 上層（例如被移走的「文件」）不存在時也一起建立 */
        if (e != ERROR_SUCCESS && e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) return 1;
        pick_base(dir, base, MAX_PATH);
    }
    swprintf(html, sz, L"%ls.html", base);
    swprintf(txt, sz, L"%ls.txt", base);
    if (write_file_atomic(html, hb->p, hb->len)) return 1;
    if (write_file_atomic(txt, tb->p, tb->len)) { DeleteFileW(html); return 1; }
    return 0;
}

void default_rules_dir(char *out, size_t outsz)
{
    char dir[U8_PATH_MAX];
    if (exe_dir(dir, sizeof dir)) {
        snprintf(out, outsz, "%s\\rules", dir);
        char probe[U8_PATH_MAX + 32];
        snprintf(probe, sizeof probe, "%s\\rules.json", out);
        if (file_exists(probe)) return;
    }
    snprintf(out, outsz, "rules");  /* 退回目前資料夾 */
}

/* ---------------- 給視窗程式的高階介面 ---------------- */

int default_reports_dir(int k, WCHAR *out, size_t outsz)
{
    char dd[U8_PATH_MAX];
    WCHAR dir[MAX_PATH];
    if (data_dir(dd, sizeof dd) && k-- == 0)
        return exe_dir_w(dir, MAX_PATH) && swprintf(out, outsz, L"%ls\\reports", dir) > 0;
    return k == 0 && documents_dir_w(dir, MAX_PATH) && swprintf(out, outsz, L"%ls\\BSOD-Reports", dir) > 0;
}

int save_reports_default(const SBuf *hb, const SBuf *tb, WCHAR *html, WCHAR *txt, size_t sz)
{
    WCHAR dir[MAX_PATH + 16];
    for (int k = 0; k < 2; k++)
        if (default_reports_dir(k, dir, MAX_PATH + 16) && write_reports_to(dir, hb, tb, html, txt, sz, NULL) == 0) return 0;
    return 1;
}

int analysis_ctx_init(AnalysisCtx *ctx, const char *rules_dir, const char *settings_path, const char *crashes_path,
                      int no_events, int *rule_errors)
{
    memset(ctx, 0, sizeof *ctx);
    ctx->settings_status = SETTINGS_MISSING;
    ctx->crashes_status = CRASHES_MISSING;
    ctx->no_events = no_events;

    char rdir[U8_PATH_MAX], causes_path[U8_PATH_MAX + 16], rules_path[U8_PATH_MAX + 16], spath[U8_PATH_MAX + 16];
    if (rules_dir) snprintf(rdir, sizeof rdir, "%s", rules_dir);
    else default_rules_dir(rdir, sizeof rdir);
    snprintf(causes_path, sizeof causes_path, "%s\\causes.json", rdir);
    snprintf(rules_path, sizeof rules_path, "%s\\rules.json", rdir);
    if (settings_path) snprintf(spath, sizeof spath, "%s", settings_path);
    else default_settings_path(spath, sizeof spath);

    int errors = 0;
    if (features_load_tables(&ctx->tab, rdir, &errors) || rules_load(&ctx->rs, causes_path, rules_path, &errors)) {
        if (rule_errors) *rule_errors = errors;
        return 2;
    }
    if (rule_errors) *rule_errors = errors;
    int serr = 0;
    ctx->now = settings_now(0);
    ctx->settings_status = settings_load(spath, &ctx->settings, &serr);
    ctx->have_settings = ctx->settings_status == SETTINGS_OK && ctx->settings.n > 0;
    if (crashes_path) snprintf(spath, sizeof spath, "%s", crashes_path);
    else default_crashes_path(spath, sizeof spath);
    ctx->crashes_status = crashes_load(spath, ctx->now, &ctx->crashes, &serr);
    return 0;
}

void analysis_ctx_free(AnalysisCtx *ctx)
{
    settings_free(&ctx->settings);
    crashes_free(&ctx->crashes);
    rules_free(&ctx->rs);
    features_free_tables(&ctx->tab);
    eventlog_free(&ctx->events);
}

RunResult analysis_run(AnalysisCtx *ctx, const char *target, Report *out)
{
    char sys[U8_PATH_MAX];
    if (!target) {
        if (!system_minidump_dir(sys, sizeof sys)) return RUN_NO_MINIDUMP_DIR;
        target = sys;
    }
    Analysis a;
    if (load_analysis(ctx, &a, target, 1)) {
        RunResult r = is_dir(target) && is_system_minidump_dir(target) ? RUN_NO_DATA_SYSTEM : RUN_NO_DATA;
        free_analysis(&a);
        eventlog_free(&ctx->events);
        return r;
    }
    FeatureSet hist, sfs;
    Diagnosis d;
    analyze_overall(ctx, &a, &hist, &sfs, &d);
    build_report(ctx, out, &a, &d);
    free_analysis(&a);
    eventlog_free(&ctx->events);
    return RUN_OK;
}
