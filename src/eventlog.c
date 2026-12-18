#include "eventlog.h"
#include "paths.h"

#include <windows.h>
#include <winevt.h>
#include <shlobj.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "settings.h"   /* 本地時間的解析與格式化 */

#define MINUTE_FT 600000000ULL   /* 1 分鐘的 FILETIME 單位數 */
#define NEAR_FT   (10 * MINUTE_FT)

static uint64_t absdiff(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }
int eventlog_near(uint64_t a, uint64_t b) { return absdiff(a, b) <= NEAR_FT; }

/* ---------------- 解析 ---------------- */

int eventlog_parse_bugcheck(const char *s, uint32_t *code, uint64_t params[4])
{
    unsigned long long c, p[4];
    if (!s || sscanf(s, " %llx ( %llx , %llx , %llx , %llx )", &c, &p[0], &p[1], &p[2], &p[3]) != 5) return 0;
    *code = (uint32_t)c;
    for (int i = 0; i < 4; i++) params[i] = p[i];
    return 1;
}

/* 取出 XML 中 attr='值' 或 attr="值" 的值 */
static int xml_attr(const char *xml, const char *attr, char *out, size_t outsz)
{
    const char *p = strstr(xml, attr);
    if (!p) return 0;
    p += strlen(attr);
    char q = *p;
    if (q != '\'' && q != '"') return 0;
    const char *e = strchr(++p, q);
    if (!e || (size_t)(e - p) >= outsz) return 0;
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = '\0';
    return 1;
}

/* 取出 <Data Name='name'>值</Data> 的值 */
static int xml_data(const char *xml, const char *name, char *out, size_t outsz)
{
    char key[64];
    const char *quotes = "'\"";
    for (int qi = 0; qi < 2; qi++) {
        snprintf(key, sizeof key, "<Data Name=%c%s%c>", quotes[qi], name, quotes[qi]);
        const char *p = strstr(xml, key);
        if (!p) continue;
        p += strlen(key);
        const char *e = strstr(p, "</Data>");
        if (!e) return 0;
        size_t len = (size_t)(e - p);
        if (len >= outsz) len = outsz - 1;
        memcpy(out, p, len);
        out[len] = '\0';
        return 1;
    }
    return 0;
}

/* "2026-09-20T06:52:14.1234567Z"（UTC）→ FILETIME */
static int parse_systime(const char *s, uint64_t *ft)
{
    int Y, M, D, h, m, sec;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
    SYSTEMTIME st = { 0 };
    st.wYear = (WORD)Y; st.wMonth = (WORD)M; st.wDay = (WORD)D;
    st.wHour = (WORD)h; st.wMinute = (WORD)m; st.wSecond = (WORD)sec;
    FILETIME f;
    if (!SystemTimeToFileTime(&st, &f)) return 0;
    *ft = ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime;
    return 1;
}

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '\\' || *p == '/') b = p + 1;
    return b;
}

/* ---------------- 清單 ---------------- */

int eventlog_add_bugcheck(EventLog *el, const EvBugcheck *b)
{
    EvBugcheck *tmp = realloc(el->bc, (size_t)(el->nbc + 1) * sizeof *el->bc);
    if (!tmp) return 1;
    el->bc = tmp;
    el->bc[el->nbc++] = *b;
    return 0;
}

int eventlog_add_shutdown(EventLog *el, uint64_t time, EvShutdownKind kind, uint32_t bugcheck41, const uint64_t params41[4])
{
    EvShutdown *tmp = realloc(el->sd, (size_t)(el->nsd + 1) * sizeof *el->sd);
    if (!tmp) return 1;
    el->sd = tmp;
    EvShutdown *s = &el->sd[el->nsd++];
    memset(s, 0, sizeof *s);
    s->time = time;
    s->has41 = kind == EV_KP41;
    s->has6008 = kind == EV_6008;
    s->has_whea = kind == EV_WHEA18;
    if (kind == EV_KP41) {
        s->bugcheck41 = bugcheck41;
        if (params41) memcpy(s->params41, params41, sizeof s->params41);
    }
    return 0;
}

int eventlog_add_gpu(EventLog *el, uint64_t time)
{
    EvGpuWave *tmp = realloc(el->gpu, (size_t)(el->ngpu + 1) * sizeof *el->gpu);
    if (!tmp) return 1;
    el->gpu = tmp;
    el->gpu[el->ngpu].first = el->gpu[el->ngpu].last = time;
    el->ngpu++;
    return 0;
}

static int cmp_bc(const void *a, const void *b)
{
    uint64_t x = ((const EvBugcheck *)a)->time, y = ((const EvBugcheck *)b)->time;
    return (x > y) - (x < y);
}

static int cmp_sd(const void *a, const void *b)
{
    uint64_t x = ((const EvShutdown *)a)->time, y = ((const EvShutdown *)b)->time;
    return (x > y) - (x < y);
}

static int cmp_gpu(const void *a, const void *b)
{
    uint64_t x = ((const EvGpuWave *)a)->first, y = ((const EvGpuWave *)b)->first;
    return (x > y) - (x < y);
}

static int cmp_wer(const void *a, const void *b)
{
    uint64_t x = ((const EvReport *)a)->time, y = ((const EvReport *)b)->time;
    return (x > y) - (x < y);
}

/* ---------------- 錯誤報告 ---------------- */

/* s 開頭是否為「MMDDYY-數字-數字.dmp」；是則傳回長度，否則 0 */
static size_t dump_name_len(const char *s)
{
    size_t i = 0;
    while (i < 6 && s[i] >= '0' && s[i] <= '9') i++;
    if (i != 6) return 0;
    for (int part = 0; part < 2; part++) {
        if (s[i++] != '-') return 0;
        size_t from = i;
        while (s[i] >= '0' && s[i] <= '9') i++;
        if (i == from) return 0;
    }
    if (_strnicmp(s + i, ".dmp", 4) != 0) return 0;
    i += 4;
    char e = s[i];
    if ((e >= '0' && e <= '9') || (e >= 'a' && e <= 'z') || (e >= 'A' && e <= 'Z') || e == '.') return 0;
    return i < EV_NAME_MAX ? i : 0;
}

/* 在附件清單中找第一個 minidump 檔名（前一個字元須是路徑分隔或空白） */
static void find_dump_name(const char *files, char out[EV_NAME_MAX])
{
    out[0] = '\0';
    for (const char *p = files; *p; p++) {
        if (p > files && !strchr("\\/ \t\r\n;", p[-1])) continue;
        size_t len = dump_name_len(p);
        if (!len) continue;
        memcpy(out, p, len);
        out[len] = '\0';
        return;
    }
}

/* 沒有 0x 的十六進位；整個字串都要合法 */
static int parse_hex(const char *s, uint64_t *v)
{
    size_t len = strlen(s);
    if (len == 0 || len > 16 || strspn(s, "0123456789abcdefABCDEF") != len) return 0;
    *v = strtoull(s, NULL, 16);
    return 1;
}

/* dump 檔名的日期 → 當天 00:00（本地時間） */
static int dump_name_date(const char *name, uint64_t *t)
{
    char d[16];
    snprintf(d, sizeof d, "20%.2s-%.2s-%.2s", name + 4, name, name + 2);
    int date_only;
    if (!settings_parse_time(d, t, &date_only)) return 0;
    char back[16];   /* 排除 02-31 這類會被順延的日期 */
    settings_format_time(*t, 1, ' ', back, sizeof back);
    return strcmp(d, back) == 0;
}

static void add_bad_report(EventLog *el, const char *id)
{
    for (int i = 0; id[0] && i < el->wer_bad; i++)
        if (strcmp(el->wer_bad_id[i], id) == 0) return;
    void *tmp = realloc(el->wer_bad_id, (size_t)(el->wer_bad + 1) * sizeof *el->wer_bad_id);
    if (!tmp) return;
    el->wer_bad_id = tmp;
    snprintf(el->wer_bad_id[el->wer_bad++], sizeof *el->wer_bad_id, "%s", id);
}

void eventlog_add_report(EventLog *el, const EvRawReport *raw, uint64_t folder_time)
{
    EvReport r;
    memset(&r, 0, sizeof r);
    uint64_t code = 0, day = 0;
    if (!parse_hex(raw->code, &code) || !code || code > UINT32_MAX || !dump_name_len(raw->dump) || !dump_name_date(raw->dump, &day)) {
        add_bad_report(el, raw->id);
        return;
    }
    r.code = (uint32_t)code;
    snprintf(r.dump, sizeof r.dump, "%s", raw->dump);
    r.has_params = 1;
    for (int i = 0; i < 4; i++) r.has_params = r.has_params && parse_hex(raw->params[i], &r.params[i]);
    if (!r.has_params) memset(r.params, 0, sizeof r.params);

    /* 資料夾的日期和檔名相同，或晚一天以內（過了午夜才重開機）才採用；否則只知道日期 */
    r.time = day;
    r.date_only = 1;
    if (folder_time) {
        char d[16];
        uint64_t fday;
        settings_format_time(folder_time, 1, ' ', d, sizeof d);
        if (settings_parse_time(d, &fday, NULL) && fday >= day && fday - day <= 25 * 60 * MINUTE_FT) {   /* 25 小時：容許日光節約時間 */
            r.time = folder_time;
            r.date_only = 0;
        }
    }
    for (int i = 0; i < el->nwer; i++) {
        if (_stricmp(el->wer[i].dump, r.dump) != 0) continue;
        if (el->wer[i].date_only && !r.date_only) { el->wer[i].time = r.time; el->wer[i].date_only = 0; }
        return;
    }
    EvReport *tmp = realloc(el->wer, (size_t)(el->nwer + 1) * sizeof *el->wer);
    if (!tmp) return;
    el->wer = tmp;
    el->wer[el->nwer++] = r;
}

/* 第 idx 個 <Data>（0 起）的值；供欄位沒有名稱的 Windows 版本使用 */
static int xml_data_at(const char *xml, int idx, char *out, size_t outsz)
{
    const char *p = strstr(xml, "<EventData");
    while (p && (p = strstr(p, "<Data")) != NULL) {
        char next = p[5];
        const char *gt = strchr(p, '>');
        if (!gt) return 0;
        if (next != '>' && next != ' ' && next != '/') { p = gt; continue; }
        int empty = gt[-1] == '/';
        const char *e = empty ? gt + 1 : strstr(gt, "</Data>");
        if (!e) return 0;
        if (idx-- == 0) {
            size_t len = empty ? 0 : (size_t)(e - gt - 1);
            if (len >= outsz) len = outsz - 1;
            memcpy(out, gt + 1, len);
            out[len] = '\0';
            return 1;
        }
        p = e;
    }
    return 0;
}

int eventlog_parse_report(const char *xml, EvRawReport *out)
{
    static const char *const P[5] = { "P1", "P2", "P3", "P4", "P5" };
    char name[32], files[4096] = "";
    memset(out, 0, sizeof *out);
    int named = xml_data(xml, "EventName", name, sizeof name);
    if (!named && !xml_data_at(xml, 2, name, sizeof name)) return 0;
    if (strcmp(name, "BlueScreen") != 0) return 0;
    for (int i = 0; i < 5; i++) {
        char *dst = i ? out->params[i - 1] : out->code;
        if (named) xml_data(xml, P[i], dst, sizeof out->code);
        else xml_data_at(xml, 5 + i, dst, sizeof out->code);
    }
    if (named) {
        xml_data(xml, "AttachedFiles", files, sizeof files);
        xml_data(xml, "StorePath", out->store, sizeof out->store);
        xml_data(xml, "ReportId", out->id, sizeof out->id);
    } else {
        xml_data_at(xml, 15, files, sizeof files);
        xml_data_at(xml, 16, out->store, sizeof out->store);
        xml_data_at(xml, 19, out->id, sizeof out->id);
    }
    find_dump_name(files, out->dump);
    return 1;
}

static const char *skip_long_prefix(const char *p) { return strncmp(p, "\\\\?\\", 4) == 0 ? p + 4 : p; }

int eventlog_report_path_ok(const char *store, const char *program_data)
{
    char base[U8_PATH_MAX];
    const char *p = skip_long_prefix(store);
    int n = snprintf(base, sizeof base, "%s\\Microsoft\\Windows\\WER\\", program_data);
    if (n < 0 || (size_t)n >= sizeof base || base[1] != ':') return 0;
    return _strnicmp(p, base, (size_t)n) == 0 && p[n] && !strstr(p, "..") && !strchr(p, '/');
}

/* 報告資料夾的建立時間；不開啟裡面的檔案。查不到或路徑不允許時傳回 0。 */
static uint64_t report_folder_time(const char *store)
{
    char base[U8_PATH_MAX];
    WCHAR pd[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    WCHAR w[600];
    if (SHGetFolderPathW(NULL, CSIDL_COMMON_APPDATA, NULL, 0, pd) != S_OK ||
        !WideCharToMultiByte(CP_UTF8, 0, pd, -1, base, sizeof base, NULL, NULL) || !eventlog_report_path_ok(store, base)) return 0;
    if (!MultiByteToWideChar(CP_UTF8, 0, skip_long_prefix(store), -1, w, 600)) return 0;
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &fa) || !(fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return ((uint64_t)fa.ftCreationTime.dwHighDateTime << 32) | fa.ftCreationTime.dwLowDateTime;
}

void eventlog_finish(EventLog *el)
{
    if (el->nwer > 1) qsort(el->wer, (size_t)el->nwer, sizeof *el->wer, cmp_wer);
    if (el->nbc > 1) qsort(el->bc, (size_t)el->nbc, sizeof *el->bc, cmp_bc);
    if (el->nsd > 1) qsort(el->sd, (size_t)el->nsd, sizeof *el->sd, cmp_sd);

    /* 同一個 dump 檔名重複記錄時只留第一筆 */
    int w = 0;
    for (int i = 0; i < el->nbc; i++) {
        int dup = 0;
        for (int j = 0; j < w && !dup; j++)
            dup = el->bc[i].dump[0] && _stricmp(el->bc[i].dump, el->bc[j].dump) == 0 &&
                  el->bc[i].code == el->bc[j].code;
        if (!dup) el->bc[w++] = el->bc[i];
    }
    el->nbc = w;

    /* 不正常關機：去掉藍屏造成的重開機（10 分鐘內有 Event 1001），相近的 41／6008 合併 */
    w = 0;
    for (int i = 0; i < el->nsd; i++) {
        int near_bc = 0;
        for (int j = 0; j < el->nbc && !near_bc; j++)
            if (absdiff(el->sd[i].time, el->bc[j].time) <= NEAR_FT) {
                near_bc = 1;
                el->bc[j].has_whea |= el->sd[i].has_whea;
            }
        if (near_bc) continue;
        if (w > 0 && el->sd[i].time - el->sd[w - 1].time <= NEAR_FT) {
            EvShutdown *p = &el->sd[w - 1];
            p->has41 |= el->sd[i].has41;
            p->has6008 |= el->sd[i].has6008;
            p->has_whea |= el->sd[i].has_whea;
            if (!p->bugcheck41) {
                p->bugcheck41 = el->sd[i].bugcheck41;
                memcpy(p->params41, el->sd[i].params41, sizeof p->params41);
            }
            continue;
        }
        el->sd[w++] = el->sd[i];
    }
    el->nsd = w;

    if (el->ngpu > 1) qsort(el->gpu, (size_t)el->ngpu, sizeof *el->gpu, cmp_gpu);
    w = 0;
    for (int i = 0; i < el->ngpu; i++) {
        if (w > 0 && el->gpu[i].first - el->gpu[w - 1].last <= NEAR_FT) el->gpu[w - 1].last = el->gpu[i].last;
        else el->gpu[w++] = el->gpu[i];
    }
    el->ngpu = w;
}

void eventlog_free(EventLog *el)
{
    free(el->bc);
    free(el->sd);
    free(el->gpu);
    free(el->wer);
    free(el->wer_bad_id);
    memset(el, 0, sizeof *el);
}

/* ---------------- 讀取 ---------------- */

typedef enum { Q_BUGCHECK, Q_KP41, Q_6008, Q_WHEA18, Q_GPU, Q_OLDEST, Q_REPORT } QueryKind;

/* 把一筆事件轉成 UTF-8 XML；呼叫端負責 free */
static char *render_xml(EVT_HANDLE ev)
{
    DWORD used = 0, props = 0;
    EvtRender(NULL, ev, EvtRenderEventXml, 0, NULL, &used, &props);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || used == 0) return NULL;
    WCHAR *w = malloc(used);
    if (!w) return NULL;
    if (!EvtRender(NULL, ev, EvtRenderEventXml, used, w, &used, &props)) { free(w); return NULL; }
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = len > 0 ? malloc((size_t)len) : NULL;
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, len, NULL, NULL);
    free(w);
    return s;
}

static void handle_event(EventLog *el, const char *xml, QueryKind kind)
{
    char buf[512];
    uint64_t t;
    if (kind == Q_REPORT) {   /* 不使用事件時間：那是重複寫入的時間 */
        EvRawReport raw;
        if (!eventlog_parse_report(xml, &raw)) return;
        for (int i = 0; i < el->nwer; i++)   /* 已有時間的重複報告：不必再查資料夾 */
            if (!el->wer[i].date_only && _stricmp(el->wer[i].dump, raw.dump) == 0) return;
        eventlog_add_report(el, &raw, report_folder_time(raw.store));
        return;
    }
    if (!xml_attr(xml, "SystemTime=", buf, sizeof buf) || !parse_systime(buf, &t)) return;
    switch (kind) {
    case Q_OLDEST:
        el->oldest = t;
        break;
    case Q_BUGCHECK: {
        EvBugcheck b = { 0 };
        b.time = t;
        if (!xml_data(xml, "param1", buf, sizeof buf) || !eventlog_parse_bugcheck(buf, &b.code, b.params)) return;
        if (xml_data(xml, "param2", buf, sizeof buf)) {
            const char *bn = base_name(buf);
            size_t len = strlen(bn);
            if (len >= sizeof b.dump) len = sizeof b.dump - 1;
            memcpy(b.dump, bn, len);
            b.dump[len] = '\0';
        }
        eventlog_add_bugcheck(el, &b);
        break;
    }
    case Q_KP41: {
        unsigned long code = 0;
        if (xml_data(xml, "BugcheckCode", buf, sizeof buf)) code = strtoul(buf, NULL, 10);
        uint64_t p[4] = { 0 };
        for (int i = 0; code && i < 4; i++) {
            char key[32];
            snprintf(key, sizeof key, "BugcheckParameter%d", i + 1);
            if (xml_data(xml, key, buf, sizeof buf)) p[i] = strtoull(buf, NULL, 0);
        }
        eventlog_add_shutdown(el, t, EV_KP41, (uint32_t)code, p);
        break;
    }
    case Q_6008:
        eventlog_add_shutdown(el, t, EV_6008, 0, NULL);
        break;
    case Q_WHEA18:   /* 只用時間：原始資料、處理器識別碼都不讀 */
        eventlog_add_shutdown(el, t, EV_WHEA18, 0, NULL);
        break;
    case Q_GPU:
        eventlog_add_gpu(el, t);
        break;
    case Q_REPORT:
        break;
    }
}

/* 執行一個查詢；max_events = 0 表示全部。失敗傳回 Win32 錯誤碼。 */
static DWORD run_query_in(EventLog *el, const WCHAR *channel, const WCHAR *xpath, QueryKind kind, int max_events)
{
    EVT_HANDLE q = EvtQuery(NULL, channel, xpath, EvtQueryChannelPath | EvtQueryForwardDirection);
    if (!q) return GetLastError();
    EVT_HANDLE evs[32];
    DWORD got = 0, err = 0;
    int seen = 0;
    while (!max_events || seen < max_events) {
        if (!EvtNext(q, 32, evs, INFINITE, 0, &got)) {
            err = GetLastError();
            if (err == ERROR_NO_MORE_ITEMS) err = 0;
            break;
        }
        for (DWORD i = 0; i < got; i++) {
            if (!max_events || seen < max_events) {
                char *xml = render_xml(evs[i]);
                if (xml) { handle_event(el, xml, kind); free(xml); }
                seen++;
            }
            EvtClose(evs[i]);
        }
    }
    EvtClose(q);
    return err;
}

static DWORD run_query(EventLog *el, const WCHAR *xpath, QueryKind kind, int max_events)
{
    return run_query_in(el, L"System", xpath, kind, max_events);
}

void eventlog_read(EventLog *el)
{
    memset(el, 0, sizeof *el);
    DWORD err = run_query(el, L"*", Q_OLDEST, 1);
    if (!err)
        err = run_query(el,
            L"*[System[Provider[@Name='Microsoft-Windows-WER-SystemErrorReporting'] and (EventID=1001)]]",
            Q_BUGCHECK, 0);
    if (!err)
        run_query(el, L"*[System[Provider[@Name='Microsoft-Windows-Kernel-Power'] and (EventID=41)]]", Q_KP41, 0);
    if (!err)
        run_query(el, L"*[System[Provider[@Name='EventLog'] and (EventID=6008)]]", Q_6008, 0);
    if (!err) {
        /* 這兩項失敗時照常診斷，只是沒有對應的證據與提醒 */
        if (run_query(el, L"*[System[Provider[@Name='Microsoft-Windows-WHEA-Logger'] and (EventID=18)]]", Q_WHEA18, 0)) el->extra_failed = 1;
        if (run_query(el, L"*[System[(Provider[@Name='nvlddmkm'] and (EventID=13 or EventID=153)) or "
                          L"(Provider[@Name='Display'] and (EventID=4101))]]", Q_GPU, 0)) el->extra_failed = 1;
        if (run_query_in(el, L"Application", L"*[System[Provider[@Name='Windows Error Reporting'] and (EventID=1001)] and "
                                             L"EventData[Data='BlueScreen']]", Q_REPORT, 0)) el->wer_failed = 1;
    }
    if (err) {
        snprintf(el->err, sizeof el->err, "讀取 System 事件紀錄失敗（錯誤碼 %lu）", (unsigned long)err);
        free(el->bc); free(el->sd);
        el->bc = NULL; el->sd = NULL; el->nbc = el->nsd = 0;
        return;
    }
    el->available = 1;
    eventlog_finish(el);
}
