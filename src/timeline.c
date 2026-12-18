#include "timeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int days_between(uint64_t a, uint64_t b) { return b > a ? (int)((b - a) / FILETIME_DAY) : 0; }

static int same_day(uint64_t a, uint64_t b)
{
    char x[32], y[32];
    settings_format_time(a, 1, ' ', x, sizeof x);
    settings_format_time(b, 1, ' ', y, sizeof y);
    return strcmp(x, y) == 0;
}

/* 當機 d 的時間範圍是否包含 t */
static int covers(const FeatureSet *d, uint64_t t)
{
    if (d->date_only) return same_day(t, d->time);
    return d->slack && t + d->slack >= d->time && t <= d->time + d->slack;
}

int timeline_day_of(const Settings *st, const FeatureSet *d)
{
    if (!d->date_only && !d->slack) return -1;
    for (int k = 0; k < st->n; k++)
        if (covers(d, st->s[k].time)) return k;
    return -1;
}

/* 時間不精確的當機，從哪一天起才確定已經過去：範圍結束的隔天 00:00（本地） */
static uint64_t settled_from(const FeatureSet *d)
{
    char x[32];
    uint64_t day;
    if (d->date_only) return d->time + FILETIME_DAY;
    settings_format_time(d->time + d->slack, 1, ' ', x, sizeof x);
    return (settings_parse_time(x, &day, NULL) ? day : d->time + d->slack) + FILETIME_DAY;
}

int timeline_build(const Settings *st, const FeatureSet *const *d, int n, const Observation *obs,
                   Timeline *tl)
{
    memset(tl, 0, sizeof *tl);
    tl->nper = st->n;
    tl->ncrash = n;
    tl->per = calloc((size_t)(st->n ? st->n : 1), sizeof *tl->per);
    tl->grp = calloc((size_t)(st->n ? st->n : 1), sizeof *tl->grp);
    tl->period_of = calloc((size_t)(n ? n : 1), sizeof *tl->period_of);
    tl->window_of = calloc((size_t)(n ? n : 1), sizeof *tl->window_of);
    if (!tl->per || !tl->grp || !tl->period_of || !tl->window_of) { timeline_free(tl); return 1; }

    for (int k = 0; k < st->n; k++) {
        Period *p = &tl->per[k];
        p->start = p->sure_from = st->s[k].time;
        int last = k + 1 >= st->n;
        int w = settings_window_of(st, p->start);
        if (w >= 0) p->sure_from = settings_window_end(&st->s[w]);
        int vague = 0;
        for (int i = 0; w < 0 && i < n; i++) {   /* 範圍內有時間不精確的當機：隔天起才確定 */
            if (!covers(d[i], p->start)) continue;
            uint64_t from = settled_from(d[i]);
            if (from > p->sure_from) p->sure_from = from;
            vague = 1;
        }
        if (vague) w = k;
        p->days_min = w >= 0 || (!last && st->s[k + 1].month);
        p->days_known = !last || obs->end_known;
        p->end = !last ? st->s[k + 1].time : (obs->end_known ? obs->now : 0);
        p->days = p->days_known ? days_between(p->sure_from, p->end) : 0;
        if (!obs->cov_known) p->count = COUNT_UNVERIFIED;
        else p->count = obs->cov_from && p->start < obs->cov_from ? COUNT_PARTIAL : COUNT_EXACT;
    }
    for (int i = 0; i < n; i++) {
        int w = settings_window_of(st, d[i]->time);
        if (w < 0 && (w = timeline_day_of(st, d[i])) >= 0) {
            tl->per[w].uncounted_day++;
            tl->per[w].uncounted_near += !d[i]->date_only;
        }
        tl->window_of[i] = w;
        if (w >= 0) {   /* 不知道在改動之前還是之後：不歸給任何期間 */
            tl->period_of[i] = -1;
            tl->per[w].uncounted++;
            tl->uncounted++;
            continue;
        }
        int k = settings_period_of(st, d[i]->time);
        tl->period_of[i] = k;
        if (k < 0) tl->unmatched++;
        else tl->per[k].crashes++;
    }

    /* 設定群組：和上一筆沒有任何可比較的改動時，併入同一組 */
    for (int k = 0; k < st->n; k++) {
        int same = 0;
        if (k > 0) {
            SnapDiff df;
            settings_diff(&st->s[k - 1], &st->s[k], &df);
            same = df.nchanged == 0;
        }
        if (!same) {
            Group *g = &tl->grp[tl->ngroup++];
            g->first = k;
            g->start = tl->per[k].start;
            g->sure_from = g->quiet_from = tl->per[k].sure_from;
            g->count = tl->per[k].count;
        }
        Group *g = &tl->grp[tl->ngroup - 1];
        const Period *p = &tl->per[k];
        g->last = k;
        g->end = p->end;
        g->days_known = p->days_known;
        g->days = p->days_known ? days_between(g->sure_from, g->end) : 0;
        g->days_min = g->sure_from != g->start || (k + 1 < st->n && st->s[k + 1].month);
        if (p->sure_from != p->start) g->quiet_from = p->sure_from;   /* 只有不確定窗口會延後；確切日期的快照不會 */
        g->crashes += p->crashes;
        g->uncounted += p->uncounted;
        if (p->count == COUNT_PARTIAL) g->count = COUNT_PARTIAL;
        tl->per[k].group = tl->ngroup - 1;
    }
    return 0;
}

void timeline_free(Timeline *tl)
{
    free(tl->per);
    free(tl->grp);
    free(tl->period_of);
    free(tl->window_of);
    memset(tl, 0, sizeof *tl);
}

int timeline_part_span(const Settings *st, const Timeline *tl, int part, PartSpan *sp)
{
    int other = part == G_RAM ? G_CPU : G_RAM, start = 0, stop = tl->ngroup;
    for (int i = tl->ngroup - 1; i >= 1 && !start; i--) {
        SnapDiff df;
        settings_diff(&st->s[tl->grp[i].first - 1], &st->s[tl->grp[i].first], &df);
        if (df.changed[part]) start = i;
        else if (df.changed[other]) stop = i;   /* 由後往前，最後留下的是起點之後的第一個 */
    }
    if (!start) return 0;
    memset(sp, 0, sizeof *sp);
    sp->group = start;
    sp->last = stop - 1;
    sp->end = tl->grp[stop - 1].end;
    for (int i = start; i < tl->ngroup; i++) {
        /* 較晚群組的 month 窗口：不知道在那次改動之前或之後，但一定在起點之後 */
        int c = tl->grp[i].crashes + (i > start ? tl->grp[i].uncounted : 0);
        if (i < stop) sp->crashes += c;
        else sp->crashes_after += c;
    }
    return 1;
}

static const int CHANGED_ID[2][G_COUNT] = {
    { F_ONSET_RAM_CHANGED,  F_ONSET_CPU_CHANGED,  F_ONSET_GPU_CHANGED },
    { F_LATEST_RAM_CHANGED, F_LATEST_CPU_CHANGED, F_LATEST_GPU_CHANGED },
};
static const int DIR_ID[2][G_COUNT] = {
    { F_ONSET_RAM_DIRECTION,  F_ONSET_CPU_DIRECTION,  F_ONSET_GPU_DIRECTION },
    { F_LATEST_RAM_DIRECTION, F_LATEST_CPU_DIRECTION, F_LATEST_GPU_DIRECTION },
};

static const char *direction_text(Direction d)
{
    switch (d) {
    case DIR_AGGRESSIVE:   return "變激進";
    case DIR_CONSERVATIVE: return "變保守";
    case DIR_MIXED:        return "有升有降";
    case DIR_UNKNOWN:      return "改變（方向不明）";
    default:               return "沒有改動";
    }
}

/* which：0 = onset、1 = latest。把快照 k-1 → k 的差異寫入特徵。 */
static void set_change(FeatureSet *out, const Settings *st, int k, int which)
{
    SnapDiff df;
    settings_diff(&st->s[k - 1], &st->s[k], &df);
    for (int g = 0; g < G_COUNT; g++) {
        feat_set_bool(out, CHANGED_ID[which][g], df.changed[g]);
        feat_set_str(out, DIR_ID[which][g], direction_name(df.dir[g]));
    }
    if (!which) {
        feat_set_str(out, F_ONSET_RAM_DIRECTION_TEXT, direction_text(df.dir[G_RAM]));
        feat_set_str(out, F_ONSET_CPU_DIRECTION_TEXT, direction_text(df.dir[G_CPU]));
    }
    if (st->s[k].event) feat_set_str(out, which ? F_LATEST_EVENT : F_ONSET_EVENT, SET_EVENTS[st->s[k].event - 1].value);
    feat_set_int(out, which ? F_LATEST_CHANGE_COUNT : F_ONSET_CHANGE_COUNT, df.nchanged);
    feat_set_str(out, which ? F_LATEST_DIFF : F_ONSET_DIFF, df.text[0] ? df.text : "（沒有可比較的改動）");
}

/* 群組 L 的起始日期。沒有當機而且起算點因 month 窗口延後時，寫明從哪個月結束後起算。 */
static void group_date(const Settings *st, const Group *L, int crashes, char *out, size_t outsz)
{
    const Snapshot *ls = &st->s[L->first];
    char date[SNAP_DATE_MAX], m[16];
    settings_format_date(ls, 1, 'T', date, sizeof date);
    if (crashes || L->quiet_from == L->start) {
        snprintf(out, outsz, "%s", date);
    } else if (ls->month && settings_window_end(ls) == L->quiet_from) {
        settings_format_month(ls->time, m, sizeof m);
        snprintf(out, outsz, "%s（確切日期不確定，天數從該月結束後起算）", m);
    } else {
        char day[32];
        settings_format_month(L->quiet_from - FILETIME_DAY, m, sizeof m);   /* 窗口的最後一天 */
        settings_format_time(L->quiet_from - FILETIME_DAY, 1, ' ', day, sizeof day);
        snprintf(out, outsz, "%s（天數從 %s 結束後起算）", date,
                 settings_window_of(st, L->quiet_from - FILETIME_DAY) >= 0 ? m : day);
    }
}

/* ram_last_* 或 cpu_last_*：這一邊自己的最後一次改動 */
static void part_features(FeatureSet *out, const Settings *st, const Timeline *tl, int part, const Observation *obs)
{
    static const struct { int crash_count, days, prev, changes, dir, date, diff, event; } ID[2] = {
        { F_RAM_LAST_CRASH_COUNT, F_RAM_LAST_DAYS, F_RAM_LAST_PREV_CRASH_COUNT, F_RAM_LAST_CHANGE_COUNT,
          F_RAM_LAST_DIRECTION, F_RAM_LAST_DATE, F_RAM_LAST_DIFF, F_RAM_LAST_EVENT },
        { F_CPU_LAST_CRASH_COUNT, F_CPU_LAST_DAYS, F_CPU_LAST_PREV_CRASH_COUNT, F_CPU_LAST_CHANGE_COUNT,
          F_CPU_LAST_DIRECTION, F_CPU_LAST_DATE, F_CPU_LAST_DIFF, F_CPU_LAST_EVENT },
    };
    PartSpan sp;
    if (!timeline_part_span(st, tl, part, &sp)) return;
    int x = part == G_CPU;
    const Group *g = &tl->grp[sp.group];
    /* 涵蓋不完整只會發生在較早的群組，所以看起點群組就夠了 */
    if (!(g->count == COUNT_PARTIAL && sp.crashes == 0)) feat_set_int(out, ID[x].crash_count, sp.crashes);
    /* 期間結束後還有當機，或起點之後仍有硬體錯誤重開機：不能說「改了之後就好了」 */
    int hw_after = obs->hw_last && obs->hw_last >= g->sure_from;
    if (obs->end_known && !hw_after && !sp.crashes_after)
        feat_set_int(out, ID[x].days, days_between(g->quiet_from, sp.end));
    feat_set_int(out, ID[x].prev, tl->grp[sp.group - 1].crashes);

    SnapDiff df;
    char date[128];
    const Snapshot *s = &st->s[g->first];
    settings_diff(s - 1, s, &df);
    group_date(st, g, sp.crashes, date, sizeof date);
    feat_set_int(out, ID[x].changes, df.nchanged);
    feat_set_str(out, ID[x].dir, direction_name(df.dir[part]));
    feat_set_str(out, ID[x].date, date);
    feat_set_str(out, ID[x].diff, df.text);
    if (s->event) feat_set_str(out, ID[x].event, SET_EVENTS[s->event - 1].value);
}

/* ---- 當機期間設定 ----
 * 只看當機次數 >= 1 的期間（以期間為單位，不是群組）。每個訊號取最強的值；
 * 同樣強時取當機次數較多的期間，再同樣時取較晚的期間。 */

typedef struct { int k; long long strength; } CrashPick;

static void crash_consider(CrashPick *p, const Timeline *tl, int k, long long strength)
{
    if (p->k < 0 || strength > p->strength ||
        (strength == p->strength && tl->per[k].crashes >= tl->per[p->k].crashes)) {
        p->k = k;
        p->strength = strength;
    }
}

/* 例如「#2，2026-10-19 起，5 次當機」；with_limits 時，該期間 PBO Limits 為 motherboard 就附註 */
static void crash_at(FeatureSet *out, int id, const Settings *st, const Timeline *tl, int k, int with_limits)
{
    char date[SNAP_DATE_MAX], text[200];
    const Period *p = &tl->per[k];
    settings_format_date(&st->s[k], 1, ' ', date, sizeof date);
    snprintf(text, sizeof text, "#%d，%s%s起，%s%d 次當機", k + 1, date, st->s[k].month ? "" : " ",
             p->count == COUNT_PARTIAL ? "至少 " : "", p->crashes);
    const Snapshot *s = &st->s[k];
    if (with_limits && s->has[SF_PBO_LIMITS] &&
        s->val[SF_PBO_LIMITS] == settings_enum_index(SF_PBO_LIMITS, "motherboard")) {
        size_t len = strlen(text);
        snprintf(text + len, sizeof text - len, "；同期 PBO Limits：motherboard");
    }
    feat_set_str(out, id, text);
}

static void crash_state_features(FeatureSet *out, const Settings *st, const Timeline *tl)
{
    CrashPick boost = { -1, 0 }, co = { -1, 0 }, prof = { -1, 0 }, oc = { -1, 0 }, uv = { -1, 0 };
    int xmp = settings_enum_index(SF_RAM_PROFILE, "xmp"), expo = settings_enum_index(SF_RAM_PROFILE, "expo");
    for (int k = 0; k < st->n; k++) {
        if (tl->per[k].crashes < 1) continue;
        const Snapshot *s = &st->s[k];
        int pbo_off = s->has[SF_PBO] && !s->val[SF_PBO];   /* PBO 明確關閉：boost 與 CO 通常不生效 */
        /* boost 0（關閉）、CO 0 或正值不算訊號 */
        if (!pbo_off && s->has[SF_BOOST] && s->val[SF_BOOST] > 0) crash_consider(&boost, tl, k, s->val[SF_BOOST]);
        if (!pbo_off && s->has[SF_CO] && s->val[SF_CO] < 0)       crash_consider(&co, tl, k, -s->val[SF_CO]);
        CoStats cs;   /* 每核心：取最負的已知核心，和全核一起比較（同一筆快照不會兩者都有） */
        if (!pbo_off && settings_co_stats(s, &cs) && cs.known && cs.min < 0) crash_consider(&co, tl, k, -cs.min);
        if (s->has[SF_RAM_PROFILE] && (s->val[SF_RAM_PROFILE] == xmp || s->val[SF_RAM_PROFILE] == expo))
            crash_consider(&prof, tl, k, 0);
        if (s->has[SF_GPU_OC] && s->val[SF_GPU_OC]) crash_consider(&oc, tl, k, 0);
        if (s->has[SF_GPU_UV] && s->val[SF_GPU_UV]) crash_consider(&uv, tl, k, 0);
    }
    /* 是否達到門檻由規則判斷（例如 boost 50、CO -5 有值但不會命中） */
    if (boost.k >= 0) {
        feat_set_int(out, F_CRASH_CPU_BOOST, st->s[boost.k].val[SF_BOOST]);
        crash_at(out, F_CRASH_CPU_BOOST_AT, st, tl, boost.k, 1);
    }
    CoStats cs;
    if (co.k >= 0 && settings_co_stats(&st->s[co.k], &cs)) {
        char dist[FEAT_STR_MAX];
        settings_co_dist(&st->s[co.k], dist, sizeof dist);
        feat_set_int(out, F_CRASH_CPU_CO_CORE_MIN, cs.min);
        feat_set_str(out, F_CRASH_CPU_CO_CORE_DIST, dist);
        crash_at(out, F_CRASH_CPU_CO_CORE_AT, st, tl, co.k, 1);
    } else if (co.k >= 0) {
        feat_set_int(out, F_CRASH_CPU_CO, st->s[co.k].val[SF_CO]);
        crash_at(out, F_CRASH_CPU_CO_AT, st, tl, co.k, 1);
    }
    if (prof.k >= 0) {
        char name[32];
        settings_format_value(SF_RAM_PROFILE, st->s[prof.k].val[SF_RAM_PROFILE], name, sizeof name);
        feat_set_str(out, F_CRASH_RAM_PROFILE, name);
        crash_at(out, F_CRASH_RAM_PROFILE_AT, st, tl, prof.k, 0);
    }
    if (oc.k >= 0) {
        feat_set_bool(out, F_CRASH_GPU_OC, 1);
        crash_at(out, F_CRASH_GPU_OC_AT, st, tl, oc.k, 0);
    }
    if (uv.k >= 0) {
        feat_set_bool(out, F_CRASH_GPU_UNDERVOLT, 1);
        crash_at(out, F_CRASH_GPU_UNDERVOLT_AT, st, tl, uv.k, 0);
    }
}

void features_settings(const Settings *st, const FeatureSet *const *d, int n, const Observation *obs,
                       FeatureSet *out)
{
    memset(out, 0, sizeof *out);
    out->time = obs->now;
    Timeline tl;
    if (st->n == 0 || timeline_build(st, d, n, obs, &tl)) return;

    feat_set_int(out, F_SETTINGS_COUNT, st->n);
    feat_set_int(out, F_UNMATCHED_CRASH_COUNT, tl.unmatched);
    feat_set_int(out, F_UNCOUNTED_CRASH_COUNT, tl.uncounted);

    char date[SNAP_DATE_MAX];

    /* onset：第一個有當機的群組 g；需 g >= 1、沒有未對應的當機（之前的群組自然都是 0 次），
     * 而且之前的群組次數都不是「已知不完整」（否則「之前沒當機」只是沒看到） */
    int g = -1;
    for (int i = 0; i < tl.ngroup; i++)
        if (tl.grp[i].crashes > 0) { g = i; break; }
    int quiet_ok = g >= 1 && tl.unmatched == 0;
    for (int i = 0; quiet_ok && i < g; i++)
        if (tl.grp[i].count == COUNT_PARTIAL) quiet_ok = 0;
    /* 未計入的當機早於第一次計入的當機：它可能發生在改動之前，不能說「改了之後才開始」 */
    uint64_t first_counted = UINT64_MAX;
    for (int i = 0; i < n; i++)
        if (tl.period_of[i] >= 0 && d[i]->time < first_counted) first_counted = d[i]->time;
    for (int i = 0; i < n; i++)
        if (tl.window_of[i] >= 0 && d[i]->time < first_counted) quiet_ok = 0;
    if (quiet_ok) {
        int k = tl.grp[g].first;
        feat_set_int(out, F_ONSET_QUIET_DAYS, tl.grp[g - 1].days);
        set_change(out, st, k, 0);
        settings_format_date(&st->s[k], 1, 'T', date, sizeof date);
        feat_set_str(out, F_ONSET_DATE, date);
    }

    /* latest：最後一個群組 */
    const Group *L = &tl.grp[tl.ngroup - 1];
    if (!(L->count == COUNT_PARTIAL && L->crashes == 0))   /* 已知不完整又沒看到當機：不能說 0 次 */
        feat_set_int(out, F_LATEST_CRASH_COUNT, L->crashes);
    /* 終點不確定時不設值。從 quiet_from 起算：更早的當機可能沒有計入，不能宣稱「都沒有再當機」 */
    /* 最後一次改動後仍有硬體錯誤重開機：不是當機，但也不能說「改了之後就好了」，所以不設天數 */
    int hw_after = obs->hw_last && obs->hw_last >= L->sure_from;
    if (L->days_known && !hw_after) feat_set_int(out, F_LATEST_DAYS, days_between(L->quiet_from, L->end));
    char text[128];
    group_date(st, L, L->crashes, text, sizeof text);
    feat_set_str(out, F_LATEST_DATE, text);
    if (tl.ngroup >= 2) {
        feat_set_int(out, F_PREV_CRASH_COUNT, tl.grp[tl.ngroup - 2].crashes);
        set_change(out, st, L->first, 1);
    }
    part_features(out, st, &tl, G_RAM, obs);
    part_features(out, st, &tl, G_CPU, obs);
    crash_state_features(out, st, &tl);
    timeline_free(&tl);
}
