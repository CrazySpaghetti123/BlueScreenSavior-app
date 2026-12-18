/*
 * settings_cli.c — 設定紀錄的命令列操作
 *
 *   diagnose.exe settings add [--at <時間>] [--settings <檔>]   一問一答新增一筆快照
 *   diagnose.exe settings list [--settings <檔>]                列出所有快照
 *   diagnose.exe settings migrate [--dry-run] [--settings <檔>] 把 extra 中可精確解析的資訊搬到新欄位
 *
 * 已知限制：主控台的輸入編碼是 CP950，用 fgets 讀不到可靠的 UTF-8，所以 label、note、
 * bios_version 只接受 ASCII；中文備註請直接編輯 settings.json。改用 ReadConsoleW 留待圖形介面階段。
 */
#include "settings_cli.h"

#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "jsonutil.h"
#include "paths.h"
#include "settings.h"
#include "settings_edit.h"

#define LINE_MAX_LEN 512

static void cli_usage(void)
{
    fprintf(stderr,
            "用法：\n"
            "  diagnose.exe settings add [--at <時間>] [--settings <檔案>]\n"
            "      改完 BIOS 後記一筆；--at 用來補記過去的改動，例如 --at 2026-10-15 或 --at 2026-10-15T21:30；\n"
            "      只記得月份時用 --at 2026-09\n"
            "  diagnose.exe settings list [--settings <檔案>]\n"
            "  diagnose.exe settings migrate [--dry-run] [--settings <檔案>]\n"
            "      把 extra 中寫好的 PBO Limits、Boost Override、每核心 CO 等搬到新欄位（先預覽、寫入前備份，不改 note／extra）\n");
}

/* 讀一行並去掉頭尾空白。EOF 傳回 0。 */
int cli_read_line(const char *prompt, char *buf, size_t sz)
{
    printf("%s", prompt);
    fflush(stdout);
    if (!fgets(buf, (int)sz, stdin)) return 0;
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = '\0';
    size_t s = 0;
    while (buf[s] == ' ' || buf[s] == '\t') s++;
    if (s) memmove(buf, buf + s, n - s + 1);
    return 1;
}

static int is_ascii(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s >= 0x80) return 0;
    return 1;
}

static char *dup_or_null(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* 詢問文字欄位：Enter = 沿用 def、"-" = 清除。結果寫入 *out（malloc 或 NULL）。EOF 傳回 0。 */
static int ask_text(const char *title, const char *def, const char *path, char **out)
{
    char prompt[256], buf[LINE_MAX_LEN];
    snprintf(prompt, sizeof prompt, "%s [%s]: ", title, def ? def : "");
    for (;;) {
        if (!cli_read_line(prompt, buf, sizeof buf)) return 0;
        if (!buf[0]) { *out = dup_or_null(def); return 1; }
        if (strcmp(buf, "-") == 0) { *out = NULL; return 1; }
        if (!is_ascii(buf)) {
            printf("  這裡只能輸入英數字元。中文備註請直接編輯 %s\n", path);
            continue;
        }
        *out = dup_or_null(buf);
        return 1;
    }
}

/* 詢問數值欄位；prev 可為 NULL。EOF 傳回 0。 */
static int ask_field(SetField f, const Snapshot *prev, Snapshot *ns)
{
    char prompt[384], cur[32] = "不知道", buf[LINE_MAX_LEN], choices[160] = "";
    if (prev && prev->has[f]) settings_format_value(f, prev->val[f], cur, sizeof cur);
    if (SET_FIELDS[f].kind == SK_ENUM) {   /* 例如「（1 disabled／2 auto／3 manual／4 motherboard）」 */
        size_t o = 0;
        for (int i = 0; SET_FIELDS[f].enum_names[i] && o < sizeof choices; i++) {
            int w = snprintf(choices + o, sizeof choices - o, "%s%d %s%s", i ? "／" : "（", i + 1,
                             SET_FIELDS[f].enum_names[i], SET_FIELDS[f].enum_names[i + 1] ? "" : "）");
            if (w > 0) o += (size_t)w;
        }
    }
    snprintf(prompt, sizeof prompt, "  %s%s [%s]: ", SET_FIELDS[f].prompt, choices, cur);
    for (;;) {
        if (!cli_read_line(prompt, buf, sizeof buf)) return 0;
        if (!buf[0]) {
            if (prev && prev->has[f]) { ns->has[f] = 1; ns->val[f] = prev->val[f]; }
            return 1;
        }
        if (strcmp(buf, "-") == 0) { ns->has[f] = 0; return 1; }
        long long v;
        if (!settings_parse_value(f, buf, &v)) {
            SetKind k = SET_FIELDS[f].kind;
            printf("  格式不對，請再輸入一次%s\n",
                   k == SK_BOOL ? "（on 或 off）" :
                   k == SK_VOLT ? "（伏特，例如 1.40）" :
                   k == SK_VOLT_AUTO ? "（auto 或伏特，例如 1.30）" :
                   k == SK_RATIO ? "（auto 或倍頻，步進 0.25，例如 47.5）" :
                   k == SK_ENUM ? "（輸入名稱或編號）" :
                   f == SF_BOOST ? "（整數 MHz，例如 +100；關閉請輸入 0 或 disabled）" : "（整數）");
            continue;
        }
        if (!settings_in_range(f, v)) {
            char lo[32], hi[32];
            settings_format_value(f, SET_FIELDS[f].lo, lo, sizeof lo);
            settings_format_value(f, SET_FIELDS[f].hi, hi, sizeof hi);
            printf("  （這個值超出常見範圍 %s～%s，仍會記錄；請確認沒有打錯）\n", lo, hi);
        }
        ns->has[f] = 1;
        ns->val[f] = v;
        return 1;
    }
}

/* Curve Optimizer：一題接受全核數字或每核心清單，兩種寫法只會留下一種。EOF 傳回 0。 */
static int ask_co(const Snapshot *prev, Snapshot *ns)
{
    char prompt[CO_TEXT_MAX + 256], cur[CO_TEXT_MAX] = "不知道", buf[LINE_MAX_LEN];
    SetField pf = prev && prev->has[SF_CO_CORES] ? SF_CO_CORES : SF_CO;
    if (prev && prev->has[pf]) settings_format_field(prev, pf, cur, sizeof cur);
    snprintf(prompt, sizeof prompt,
             "  Curve Optimizer（全核填一個數字，例如 -20；每核心從核心 0 起用逗號分隔，不知道填 ?，例如 -25,-20,?） [%s]: ", cur);
    for (;;) {
        if (!cli_read_line(prompt, buf, sizeof buf)) return 0;
        if (!buf[0]) {
            if (prev) settings_copy_field(ns, prev, pf);
            return 1;
        }
        ns->has[SF_CO] = ns->has[SF_CO_CORES] = 0;
        if (strcmp(buf, "-") == 0) return 1;
        if (strchr(buf, ',')) {
            char err[256], warn[256];
            cJSON *arr = settings_co_text_to_json(buf);
            int ok = settings_co_from_json(arr, ns, err, sizeof err, warn, sizeof warn);
            cJSON_Delete(arr);
            if (!ok) { printf("  co_per_core %s，請再輸入一次\n", err); continue; }
            if (warn[0]) printf("  （co_per_core %s；仍會記錄）\n", warn);
            return 1;
        }
        long long v;
        if (!settings_parse_value(SF_CO, buf, &v)) {
            printf("  格式不對，請再輸入一次（一個整數，或逗號分隔的清單）\n");
            continue;
        }
        if (!settings_in_range(SF_CO, v))
            printf("  （這個值超出常見範圍 %lld～%lld，仍會記錄；請確認沒有打錯）\n", SET_FIELDS[SF_CO].lo, SET_FIELDS[SF_CO].hi);
        ns->has[SF_CO] = 1;
        ns->val[SF_CO] = v;
        return 1;
    }
}

/* 是非題；Enter = def。EOF 傳回 -1。 */
int cli_ask_yes_no(const char *prompt, int def)
{
    char buf[LINE_MAX_LEN];
    for (;;) {
        if (!cli_read_line(prompt, buf, sizeof buf)) return -1;
        if (!buf[0]) return def;
        if (ju_ieq(buf, "y") || ju_ieq(buf, "yes")) return 1;
        if (ju_ieq(buf, "n") || ju_ieq(buf, "no")) return 0;
        printf("  請輸入 y 或 n\n");
    }
}

/* 事件：Enter = 沒有事件（不沿用上一筆）。EOF 傳回 0。 */
static int ask_event(Snapshot *ns)
{
    char prompt[256] = "事件 event（選填；", buf[LINE_MAX_LEN];
    size_t o = strlen(prompt);
    for (int i = 0; i < SET_EVENT_COUNT && o < sizeof prompt; i++)
        o += (size_t)snprintf(prompt + o, sizeof prompt - o, "%s%d %s：%s", i ? "／" : "", i + 1, SET_EVENTS[i].value, SET_EVENTS[i].label);
    if (o < sizeof prompt) snprintf(prompt + o, sizeof prompt - o, "） [無]: ");
    for (;;) {
        if (!cli_read_line(prompt, buf, sizeof buf)) return 0;
        if (!buf[0] || strcmp(buf, "-") == 0) return 1;
        char *end;
        long k = strtol(buf, &end, 10);
        ns->event = *end == '\0' && k >= 1 && k <= SET_EVENT_COUNT ? (int)k : settings_event_index(buf);
        if (ns->event) break;
        printf("  沒有這個事件，請輸入名稱或編號；沒有事件請直接按 Enter\n");
    }
    if (strcmp(SET_EVENTS[ns->event - 1].value, "bios_update_reset") == 0)
        printf("  ※ BIOS 更新重置通常會清掉超頻設定，以下請逐項確認；方括號內仍是上一筆的值\n");
    return 1;
}

/* 欄位明確為 off（布林 0）；不知道不算 */
static int is_off(const Snapshot *s, SetField f) { return s->has[f] && s->val[f] == 0; }

/* 詢問一組欄位。有上一筆時先問「和上一筆一樣嗎」；進階欄位依前面的答案才問，
 * 因條件而略過的欄位一律留空（不知道），不沿用上一筆、也不自動填值。EOF 傳回 0。 */
static int ask_group(SetGroup g, const Snapshot *prev, Snapshot *ns)
{
    char q[128];
    int ok = 1;
    if (prev) {
        snprintf(q, sizeof q, "[%s] 和上一筆一樣嗎？[Y/n]: ", SET_GROUP_LABEL[g]);
        int same = cli_ask_yes_no(q, 1);
        if (same < 0) return 0;
        if (same) {
            for (int f = 0; f < SF_COUNT; f++)
                if (SET_FIELDS[f].group == g) settings_copy_field(ns, prev, (SetField)f);
            return 1;
        }
    } else if (g == G_GPU) {
        int fill = cli_ask_yes_no("[GPU] 要填顯示卡設定嗎？[y/N]: ", 0);
        if (fill < 0) return 0;
        if (!fill) return 1;
    } else {
        printf("[%s]\n", SET_GROUP_LABEL[g]);
    }

    switch (g) {
    case G_RAM: {
        static const SetField order[] = { SF_RAM_PROFILE, SF_FREQ, SF_FCLK, SF_TCL, SF_TRCD, SF_TRP, SF_TRAS, SF_TRFC, SF_VDIMM };
        for (size_t i = 0; ok && i < sizeof order / sizeof order[0]; i++) ok = ask_field(order[i], prev, ns);
        break;
    }
    case G_CPU:
        ok = ask_field(SF_RATIO, prev, ns);
        if (ok && ns->has[SF_RATIO] && ns->val[SF_RATIO] != SET_AUTO) {
            ok = ask_field(SF_VCORE, prev, ns);   /* 手動倍頻：略過 PBO 相關題目 */
        } else if (ok) {
            ok = ask_field(SF_PBO, prev, ns);
            if (ok && !is_off(ns, SF_PBO)) {
                ok = ask_field(SF_PBO_LIMITS, prev, ns);
                if (ok && ns->has[SF_PBO_LIMITS] && ns->val[SF_PBO_LIMITS] == settings_enum_index(SF_PBO_LIMITS, "manual")) {
                    if (ok) ok = ask_field(SF_PPT, prev, ns);
                    if (ok) ok = ask_field(SF_TDC, prev, ns);
                    if (ok) ok = ask_field(SF_EDC, prev, ns);
                }
                if (ok) ok = ask_field(SF_BOOST, prev, ns);
                if (ok) ok = ask_co(prev, ns);
            }
        }
        if (ok) ok = ask_field(SF_VSOC, prev, ns);
        break;
    case G_GPU:
        ok = ask_field(SF_GPU_OC, prev, ns);
        if (ok && !is_off(ns, SF_GPU_OC)) {
            if (ok) ok = ask_field(SF_GPU_CORE, prev, ns);
            if (ok) ok = ask_field(SF_GPU_MEM, prev, ns);
            if (ok) ok = ask_field(SF_GPU_PL, prev, ns);
            if (ok) ok = ask_field(SF_GPU_UV, prev, ns);
        }
        break;
    default:
        break;
    }
    return ok;
}

static void print_diff(const Snapshot *prev, const Snapshot *ns)
{
    if (!prev) { printf("這是第一筆設定紀錄。\n"); return; }
    SnapDiff df;
    settings_diff(prev, ns, &df);
    if (!df.text[0]) { printf("改動：記錄的欄位都和上一筆相同\n"); return; }
    printf("改動：%s（", df.text);
    int first = 1;
    for (int g = 0; g < G_COUNT; g++) {
        if (!df.changed[g]) continue;
        printf("%s%s：%s", first ? "" : "、", SET_GROUP_LABEL[g], direction_label(df.dir[g]));
        first = 0;
    }
    printf("）\n");
    if (df.nchanged >= 2)
        printf("※ 一次改了 %d 組設定。之後如果開始當機，會比較難判斷是哪一項造成的\n", df.nchanged);
}

static int cmd_add(const char *path, const char *at)
{
    Settings st;
    int errs = 0;
    SettingsStatus ss = settings_load(path, &st, &errs);
    if (ss == SETTINGS_INVALID) {
        fprintf(stderr, "設定紀錄有錯誤，請先修正 %s（這次沒有寫入任何東西）\n", path);
        return 1;
    }

    Snapshot ns;
    memset(&ns, 0, sizeof ns);
    char full[16];
    if (at) {
        if (settings_expand_month(at, full, sizeof full)) {   /* 只給月份：記為該月 01 日、精度 month */
            at = full;
            ns.month = ns.precision_set = 1;
        }
        if (!settings_parse_time(at, &ns.time, &ns.date_only)) {
            fprintf(stderr, "--at 的時間格式不對，請用 2026-10-15、2026-10-15T21:30，或只記得月份時用 2026-09\n");
            settings_free(&st);
            return 1;
        }
    } else {
        ns.time = settings_now(1);
    }
    for (int i = 0; i < st.n; i++) {
        if (st.s[i].time == ns.time) {
            fprintf(stderr, "已經有一筆同一時間的紀錄（#%d），請換個時間\n", i + 1);
            settings_free(&st);
            return 1;
        }
    }
    int pk = settings_period_of(&st, ns.time);
    const Snapshot *prev = pk >= 0 ? &st.s[pk] : NULL;

    char when[SNAP_DATE_MAX];
    settings_format_date(&ns, ns.date_only, ' ', when, sizeof when);
    printf("新增設定紀錄：%s%s\n", when, at ? "（補記）" : "（現在）");
    if (at && pk < st.n - 1)
        printf("※ 這筆比最後一筆紀錄早，預設值取自時間上的前一筆%s\n", prev ? "" : "（沒有，所以全部是空的）");
    printf("直接按 Enter 沿用方括號內的值；輸入 - 表示不知道。\n");
    printf("名稱與備註只能用英數字元，中文備註請直接編輯 %s\n\n", path);

    int ok = ask_text("名稱 label（例如 RAM 3466 CL18）", NULL, path, &ns.label);
    if (ok) ok = ask_event(&ns);
    for (int g = 0; ok && g < G_COUNT; g++) ok = ask_group((SetGroup)g, prev, &ns);
    if (ok) ok = ask_text("BIOS 版本 bios_version（選填）", prev ? prev->bios_version : NULL, path, &ns.bios_version);
    if (ok) ok = ask_text("備註 note（選填）", NULL, path, &ns.note);
    if (!ok) {
        printf("\n已取消，沒有寫入任何東西\n");
        snapshot_free(&ns);
        settings_free(&st);
        return 1;
    }
    if (prev && prev->extra) {
        ns.extra = cJSON_Duplicate(prev->extra, 1);
        printf("（extra 欄位沿用上一筆）\n");
    }

    /* 同一個月另有快照而其中一筆只記到月份：順序無法確認 */
    for (int i = 0; i < st.n; i++) {
        const Snapshot *e = &st.s[i];
        uint64_t we = settings_window_end(e), wn = settings_window_end(&ns);
        if ((we && ns.time >= e->time && ns.time < we) || (wn && e->time >= ns.time && e->time < wn))
            printf("※ 同一個月還有 #%d，而其中一筆只記到月份；會當成只記到月份的那筆在前。順序不對的話，請改用確切日期\n", i + 1);
    }

    printf("\n");
    print_diff(prev, &ns);
    char buf[LINE_MAX_LEN];
    if (!cli_read_line("寫入？(y/N) ", buf, sizeof buf) || !(ju_ieq(buf, "y") || ju_ieq(buf, "yes"))) {
        printf("已取消，沒有寫入任何東西\n");
        snapshot_free(&ns);
        settings_free(&st);
        return 1;
    }

    char err[256];
    if (settings_insert(&st, &ns)) {
        fprintf(stderr, "無法加入這筆紀錄\n");
        snapshot_free(&ns);
        settings_free(&st);
        return 1;
    }
    /* ns 的字串與 extra 已交給 st */
    if (settings_save(&st, path, err, sizeof err)) {
        fprintf(stderr, "寫入失敗：%s（原檔沒有被改動）\n", err);
        settings_free(&st);
        return 1;
    }
    printf("已寫入 %s，目前共 %d 筆紀錄\n", path, st.n);
    settings_free(&st);
    return 0;
}

static void fmt_field(const Snapshot *s, SetField f, char *out, size_t outsz)
{
    if (s->has[f]) settings_format_value(f, s->val[f], out, outsz);
    else snprintf(out, outsz, "?");
}

static int cmd_list(const char *path)
{
    Settings st;
    int errs = 0;
    SettingsStatus ss = settings_load(path, &st, &errs);
    if (ss == SETTINGS_INVALID) return 1;
    if (ss == SETTINGS_MISSING || st.n == 0) {
        printf("還沒有設定紀錄（%s）。改完 BIOS 後執行 diagnose.exe settings add 記一筆。\n", path);
        settings_free(&st);
        return 0;
    }
    printf("設定紀錄：%s（共 %d 筆）\n", path, st.n);
    for (int i = 0; i < st.n; i++) {
        const Snapshot *s = &st.s[i];
        char t[SNAP_DATE_MAX], fr[16], cl[16], co[64], pbo[16], gc[48];
        settings_format_date(s, s->date_only, ' ', t, sizeof t);
        fmt_field(s, SF_FREQ, fr, sizeof fr);
        fmt_field(s, SF_TCL, cl, sizeof cl);
        fmt_field(s, SF_CO, co, sizeof co);
        CoStats cs;
        if (settings_co_stats(s, &cs)) {
            if (cs.known) snprintf(co, sizeof co, "每核心最低 %d（%d 核）", cs.min, cs.n);
            else snprintf(co, sizeof co, "每核心都不知道（%d 核）", cs.n);
        }
        fmt_field(s, SF_PBO, pbo, sizeof pbo);
        fmt_field(s, SF_GPU_CORE, gc, sizeof gc);
        printf("#%-2d %-16s  %s\n", i + 1, t, s->label && s->label[0] ? s->label : "（未命名）");
        if (s->event) printf("     事件：%s\n", SET_EVENTS[s->event - 1].label);
        /* 新欄位只在有值時才附加，沒有新欄位的檔案輸出和以前相同 */
        char cpu_extra[96] = "", v[32];
        size_t o = 0;
        if (s->has[SF_RATIO] && s->val[SF_RATIO] != SET_AUTO) {
            fmt_field(s, SF_RATIO, v, sizeof v);
            o += (size_t)snprintf(cpu_extra + o, sizeof cpu_extra - o, "　倍頻 %s", v);
        }
        if (s->has[SF_PBO_LIMITS] && o < sizeof cpu_extra) {
            fmt_field(s, SF_PBO_LIMITS, v, sizeof v);
            o += (size_t)snprintf(cpu_extra + o, sizeof cpu_extra - o, "　Limits %s", v);
        }
        if (s->has[SF_BOOST] && o < sizeof cpu_extra) {
            fmt_field(s, SF_BOOST, v, sizeof v);
            snprintf(cpu_extra + o, sizeof cpu_extra - o, "　Boost %s", v);
        }
        if (settings_gpu_oc_only(s)) snprintf(gc, sizeof gc, "有超頻（數值未記錄）");
        printf("     RAM %s CL%s　CO %s　PBO %s%s　GPU 核心 %s\n", fr, cl, co, pbo, cpu_extra, gc);
    }
    settings_free(&st);
    return 0;
}

/* ---------------- settings migrate ---------------- */

/* extra 中可以搬到新欄位的鍵（不分大小寫） */
static const struct { const char *key; SetField field; } MIGRATE_KEYS[] = {
    { "pbo_limits",                   SF_PBO_LIMITS },
    { "max_cpu_boost_clock_override", SF_BOOST },
    { "boost_override",               SF_BOOST },
    { "ram_profile",                  SF_RAM_PROFILE },
    { "memory_profile",               SF_RAM_PROFILE },
    { "cpu_ratio",                    SF_RATIO },
    { "ratio",                        SF_RATIO },
    { "co_per_core",                  SF_CO_CORES },
};

/* 自由文字中可能和新欄位有關的關鍵字（只用來提示，不解析值） */
static const char *const HINT_WORDS[] = {
    "pbo limits", "limits=", "boost", "ratio", "overclock", "xmp", "expo", "gpu",
    "倍頻", "顯卡", "超頻",
};

static void lower_ascii(const char *s, char *out, size_t outsz)
{
    size_t i = 0;
    for (; s[i] && i + 1 < outsz; i++) out[i] = (s[i] >= 'A' && s[i] <= 'Z') ? (char)(s[i] - 'A' + 'a') : s[i];
    out[i] = '\0';
}

static void trim_copy(const char *s, char *out, size_t outsz)
{
    while (*s == ' ') s++;
    snprintf(out, outsz, "%s", s);
    size_t n = strlen(out);
    while (n > 0 && out[n - 1] == ' ') out[--n] = '\0';
}

/* 精確解析 extra 的值；無法確定時傳回 0（不猜） */
static int migrate_value(SetField f, const cJSON *item, long long *out)
{
    char buf[64], low[64];
    if (cJSON_IsNumber(item)) {
        snprintf(buf, sizeof buf, "%.10g", item->valuedouble);
    } else if (cJSON_IsString(item)) {
        trim_copy(item->valuestring, buf, sizeof buf);
    } else {
        return 0;
    }
    lower_ascii(buf, low, sizeof low);
    size_t n = strlen(low);
    switch (f) {
    case SF_BOOST: {   /* "+100 MHz"、"100"、"100MHz"、"Disabled"；"Auto" 在不同主機板意思不同，不搬 */
        if (strcmp(low, "disabled") == 0) { *out = 0; return 1; }
        if (n >= 3 && strcmp(low + n - 3, "mhz") == 0) { low[n - 3] = '\0'; trim_copy(low, buf, sizeof buf); snprintf(low, sizeof low, "%s", buf); }
        const char *p = low[0] == '+' ? low + 1 : low;
        char *end;
        if (!*p || *p < '0' || *p > '9') return 0;
        long long v = strtoll(p, &end, 10);
        if (*end) return 0;
        *out = v;
        return 1;
    }
    case SF_RATIO:   /* "47.5"、"47.5x"、"Auto" */
        if (n > 1 && low[n - 1] == 'x') low[n - 1] = '\0';
        return settings_parse_value(f, low, out);
    default:         /* 列舉：只接受清單內的名稱，不接受編號 */
        if (SET_FIELDS[f].kind == SK_ENUM) {
            int i = settings_enum_index(f, low);
            if (i < 0) return 0;
            *out = i;
            return 1;
        }
        return settings_parse_value(f, low, out);
    }
}

/* extra.co_per_core：逗號分隔字串或陣列。整串都精確、至少 2 核、至少一核已知才接受；
 * 單一數字可能是指全核，不猜。 */
static int migrate_co(const cJSON *item, Snapshot *out)
{
    char err[256], warn[256];
    CoStats cs;
    cJSON *arr = cJSON_IsString(item) ? settings_co_text_to_json(item->valuestring) : cJSON_Duplicate(item, 1);
    memset(out, 0, sizeof *out);
    int ok = arr && settings_co_from_json(arr, out, err, sizeof err, warn, sizeof warn) &&
             settings_co_stats(out, &cs) && cs.n >= 2 && cs.known >= 1;
    cJSON_Delete(arr);
    return ok;
}

/* 原文片段：最多約 60 個位元組，切在 UTF-8 字元邊界 */
static void snippet(const char *s, char *out, size_t outsz)
{
    size_t n = strlen(s), lim = 60;
    if (n <= lim) { snprintf(out, outsz, "%s", s); return; }
    while (lim > 0 && ((unsigned char)s[lim] & 0xC0) == 0x80) lim--;
    snprintf(out, outsz, "%.*s…", (int)lim, s);
}

typedef struct { char *p; size_t len, cap; int count; } SBufLite;

static void lite_printf(SBufLite *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void lite_printf(SBufLite *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) return;
    if (b->len + (size_t)need + 1 > b->cap) {
        size_t cap = (b->cap ? b->cap * 2 : 256) + (size_t)need;
        char *p = realloc(b->p, cap);
        if (!p) return;
        b->p = p;
        b->cap = cap;
    }
    va_start(ap, fmt);
    vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    b->len += (size_t)need;
    b->count++;
}

static void hint_text(SBufLite *h, int idx, const char *where, const char *text)
{
    if (!text || !text[0]) return;
    char low[4096];
    lower_ascii(text, low, sizeof low);
    for (size_t k = 0; k < sizeof HINT_WORDS / sizeof HINT_WORDS[0]; k++) {
        if (!strstr(low, HINT_WORDS[k])) continue;
        char sn[128];
        snippet(text, sn, sizeof sn);
        lite_printf(h, "  #%d %s：%s\n", idx, where, sn);
        return;
    }
}

static int cmd_migrate(const char *path, int dry_run)
{
    Settings st;
    int errs = 0;
    SettingsStatus ss = settings_load(path, &st, &errs);
    if (ss == SETTINGS_INVALID) {
        fprintf(stderr, "設定紀錄有錯誤，請先修正 %s（這次沒有寫入任何東西）\n", path);
        return 1;
    }
    if (ss == SETTINGS_MISSING) {
        fprintf(stderr, "找不到設定紀錄 %s\n", path);
        return 1;
    }

    typedef struct { int snap; SetField f; long long v; const cJSON *src; } Move;   /* src：每核心 CO 的來源（在 st 的 extra 中） */
    Move *moves = calloc((size_t)(st.n * SF_COUNT + 1), sizeof *moves);
    if (!moves) { settings_free(&st); return 1; }
    int nmove = 0;
    SBufLite plan = { 0 }, conflict = { 0 }, unparsed = { 0 }, hints = { 0 };

    for (int i = 0; i < st.n; i++) {
        const Snapshot *s = &st.s[i];
        int idx = i + 1;
        hint_text(&hints, idx, "label", s->label);
        hint_text(&hints, idx, "note", s->note);
        const cJSON *item;
        cJSON_ArrayForEach(item, s->extra) {
            int m = -1;
            for (size_t k = 0; k < sizeof MIGRATE_KEYS / sizeof MIGRATE_KEYS[0] && m < 0; k++)
                if (ju_ieq(item->string, MIGRATE_KEYS[k].key)) m = (int)k;
            if (m < 0) {
                char where[96];
                snprintf(where, sizeof where, "extra.%s", item->string);
                if (cJSON_IsString(item)) hint_text(&hints, idx, where, item->valuestring);
                continue;
            }
            SetField f = MIGRATE_KEYS[m].field;
            char raw[96], tgt[64], cur[CO_TEXT_MAX], nv[CO_TEXT_MAX];
            snippet(cJSON_IsString(item) ? item->valuestring : "（不是文字或數字）", raw, sizeof raw);
            if (cJSON_IsNumber(item)) snprintf(raw, sizeof raw, "%.10g", item->valuedouble);
            snprintf(tgt, sizeof tgt, "%s.%s", SET_GROUP_KEY[SET_FIELDS[f].group], SET_FIELDS[f].key);
            if (f == SF_CO_CORES) {
                Snapshot c, h;
                if (cJSON_IsArray(item)) {
                    char *a = cJSON_PrintUnformatted(item);
                    snippet(a ? a : "", raw, sizeof raw);
                    free(a);
                }
                if (!migrate_co(item, &c)) {
                    lite_printf(&unparsed, "  #%d extra.%s = \"%s\"（無法精確判斷 %s 的值）\n", idx, item->string, raw, tgt);
                    continue;
                }
                settings_format_field(&c, f, nv, sizeof nv);
                if (s->has[SF_CO]) {
                    lite_printf(&conflict, "  #%d cpu.co_all_core 已是 %lld，extra.%s 寫 \"%s\"（全核與每核心只能擇一，不搬）\n",
                                idx, s->val[SF_CO], item->string, raw);
                    continue;
                }
                const Snapshot *hs = s->has[f] ? s : NULL;
                for (int k = 0; k < nmove && !hs; k++)
                    if (moves[k].snap == i && moves[k].f == f && migrate_co(moves[k].src, &h)) hs = &h;
                if (hs) {
                    settings_format_field(hs, f, cur, sizeof cur);
                    if (strcmp(cur, nv) != 0)
                        lite_printf(&conflict, "  #%d %s 已是 %s，extra.%s 寫 \"%s\"（不覆蓋）\n", idx, tgt, cur, item->string, raw);
                    continue;
                }
                moves[nmove++] = (Move){ i, f, 0, item };
                lite_printf(&plan, "  #%d %s ← extra.%s \"%s\" → %s\n", idx, tgt, item->string, raw, nv);
                continue;
            }
            long long v;
            if (!migrate_value(f, item, &v)) {
                lite_printf(&unparsed, "  #%d extra.%s = \"%s\"（無法精確判斷 %s 的值）\n", idx, item->string, raw, tgt);
                continue;
            }
            settings_format_value(f, v, nv, sizeof nv);
            /* 已有值（檔案原本就有，或同一筆快照中先處理的鍵已排入）時不覆蓋 */
            int have = s->has[f];
            long long hv = s->val[f];
            for (int k = 0; k < nmove && !have; k++)
                if (moves[k].snap == i && moves[k].f == f) { have = 1; hv = moves[k].v; }
            if (have) {
                if (hv != v) {
                    settings_format_value(f, hv, cur, sizeof cur);
                    lite_printf(&conflict, "  #%d %s 已是 %s，extra.%s 寫 \"%s\"（不覆蓋）\n", idx, tgt, cur, item->string, raw);
                }
                continue;
            }
            moves[nmove++] = (Move){ i, f, v, NULL };
            lite_printf(&plan, "  #%d %s ← extra.%s \"%s\" → %s\n", idx, tgt, item->string, raw, nv);
        }
    }

    printf("設定紀錄：%s（共 %d 筆）\n\n", path, st.n);
    printf("可以自動搬入新欄位（%d 項）：\n%s", nmove, plan.p ? plan.p : "  （沒有）\n");
    if (conflict.count) printf("\n已有值、和 extra 不同（不會覆蓋，請自行確認）：\n%s", conflict.p);
    if (unparsed.count) printf("\n無法自動判斷（不會搬）：\n%s", unparsed.p);
    if (hints.count)
        printf("\n請自行確認：以下自由文字可能含有可填入新欄位的資訊，程式不會解析或自動填入：\n%s", hints.p);
    printf("\nlabel、note、extra 一律原樣保留，不會刪除或改寫。\n");

    int rc = 0;
    char buf[LINE_MAX_LEN], bak[U8_PATH_MAX + 32], err[256];
    if (nmove == 0) {
        printf("沒有可以自動搬入的項目，檔案沒有改動。\n");
    } else if (dry_run) {
        printf("（--dry-run：只預覽，沒有寫入）\n");
    } else if (!cli_read_line("寫入？(y/N) ", buf, sizeof buf) || !(ju_ieq(buf, "y") || ju_ieq(buf, "yes"))) {
        printf("已取消，沒有寫入任何東西\n");
    } else if (settings_backup(path, bak, sizeof bak)) {
        fprintf(stderr, "無法建立備份檔，這次沒有寫入任何東西\n");
        rc = 1;
    } else {
        for (int k = 0; k < nmove; k++) {
            Snapshot c;
            if (moves[k].src) {
                if (migrate_co(moves[k].src, &c)) settings_copy_field(&st.s[moves[k].snap], &c, moves[k].f);
                continue;
            }
            st.s[moves[k].snap].has[moves[k].f] = 1;
            st.s[moves[k].snap].val[moves[k].f] = moves[k].v;
        }
        if (settings_save(&st, path, err, sizeof err)) {
            fprintf(stderr, "寫入失敗：%s（原檔沒有被改動；備份在 %s）\n", err, bak);
            rc = 1;
        } else {
            printf("已寫入 %s（搬入 %d 項）。原檔備份在 %s\n", path, nmove, bak);
        }
    }
    free(plan.p);
    free(conflict.p);
    free(unparsed.p);
    free(hints.p);
    free(moves);
    settings_free(&st);
    return rc;
}

int settings_cli_main(int argc, char **argv, const char *default_path)
{
    const char *path = default_path, *at = NULL, *sub = NULL;
    int dry_run = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--settings") == 0 && i + 1 < argc) path = argv[++i];
        else if (strcmp(argv[i], "--at") == 0 && i + 1 < argc) at = argv[++i];
        else if (strcmp(argv[i], "--dry-run") == 0) dry_run = 1;
        else if (!sub && argv[i][0] != '-') sub = argv[i];
        else { cli_usage(); return 1; }
    }
    if (sub && strcmp(sub, "add") == 0 && !dry_run) return cmd_add(path, at);
    if (sub && strcmp(sub, "list") == 0 && !at && !dry_run) return cmd_list(path);
    if (sub && strcmp(sub, "migrate") == 0 && !at) return cmd_migrate(path, dry_run);
    cli_usage();
    return 1;
}
