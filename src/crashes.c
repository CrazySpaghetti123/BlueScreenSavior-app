#include "crashes.h"
#include "paths.h"

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jsonutil.h"
#include "settings.h"

#define HOURS_48 (48ULL * 36000000000ULL)

/* ---------------- 停止代碼 ---------------- */

const char *stopcode_name(uint32_t code)
{
    for (int i = 0; i < STOP_CODE_COUNT; i++)
        if (STOP_CODES[i].code == code) return STOP_CODES[i].name;
    return NULL;
}

/* 大寫，連續的空白、底線、連字號合成一個底線，去掉頭尾 */
static void normalize(const char *s, char *out, size_t outsz)
{
    size_t o = 0;
    int sep = 0;
    for (; *s; s++) {
        if (*s == ' ' || *s == '\t' || *s == '_' || *s == '-' || *s == '\r' || *s == '\n') { sep = o > 0; continue; }
        if (o + 2 >= outsz) { o = 0; break; }   /* 太長：不可能是代碼名稱 */
        if (sep) { out[o++] = '_'; sep = 0; }
        out[o++] = *s >= 'a' && *s <= 'z' ? (char)(*s - 'a' + 'A') : *s;
    }
    out[o] = '\0';
}

static int parse_code_hex(const char *s, int need_prefix, uint32_t *code)
{
    int prefix = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    if (need_prefix && !prefix) return 0;
    if (prefix) s += 2;
    size_t len = strlen(s);
    if (len == 0 || len > 8 || strspn(s, "0123456789abcdefABCDEF") != len) return 0;
    *code = (uint32_t)strtoul(s, NULL, 16);
    return *code != 0;
}

int stopcode_parse(const char *text, uint32_t *code)
{
    char a[128], b[128];
    normalize(text, a, sizeof a);
    if (!a[0]) return 0;
    for (int i = 0; i < STOP_CODE_COUNT; i++) {
        normalize(STOP_CODES[i].name, b, sizeof b);
        if (strcmp(a, b) == 0) { *code = STOP_CODES[i].code; return 1; }
    }
    return parse_code_hex(a, 0, code);
}

/* ---------------- 讀取與驗證 ---------------- */

void crashes_free(UserCrashes *u)
{
    free(u->c);
    memset(u, 0, sizeof *u);
}

const char *crashes_source_label(const UserCrash *c) { return c->memory ? "憑記憶" : "看照片"; }

void crashes_format_time(const UserCrash *c, char *out, size_t outsz) { settings_format_time(c->time, c->date_only, ' ', out, outsz); }

static int valid_module(const char *s)
{
    if (strlen(s) >= UC_MODULE_MAX) return 0;
    for (; *s; s++) if ((unsigned char)*s < 0x20) return 0;
    return 1;
}

int crashes_from_json(const cJSON *root, const char *file, uint64_t now, UserCrashes *out, int *errors)
{
    memset(out, 0, sizeof *out);
    int bad = 0;
    if (!cJSON_IsObject(root)) { ju_report(errors, file, "最外層必須是物件"); return 1; }
    const cJSON *k;
    cJSON_ArrayForEach(k, root)
        if (strcmp(k->string, "version") && strcmp(k->string, "crashes") && strcmp(k->string, "_note")) {
            ju_report(errors, file, "有未知欄位 %s", k->string);
            bad++;
        }
    long long ver;
    if (!cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(root, "version")) ||
        !ju_parse_int(cJSON_GetObjectItemCaseSensitive(root, "version"), &ver) || ver != CRASHES_VERSION) {
        ju_report(errors, file, "version 必須是 %d", CRASHES_VERSION);
        bad++;
    }
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "crashes"), *e;
    if (!cJSON_IsArray(arr)) { ju_report(errors, file, "缺少 crashes 陣列"); return 1; }
    int total = cJSON_GetArraySize(arr), idx = 0;
    out->c = calloc((size_t)(total ? total : 1), sizeof *out->c);
    if (!out->c) { ju_report(errors, file, "記憶體不足"); return 1; }
    cJSON_ArrayForEach(e, arr) {
        idx++;
        UserCrash *c = &out->c[out->n];
        memset(c, 0, sizeof *c);
        if (!cJSON_IsObject(e)) { ju_report(errors, file, "第 %d 筆補登必須是物件", idx); bad++; continue; }
        int has_time = 0, has_code = 0, has_source = 0, b0 = bad;
        cJSON_ArrayForEach(k, e) {
            const char *v = cJSON_IsString(k) ? k->valuestring : NULL;
            if (strcmp(k->string, "time") == 0) {
                has_time = 1;
                if (!v || !settings_parse_time(v, &c->time, &c->date_only)) {
                    ju_report(errors, file, "第 %d 筆補登的 time 格式錯誤（請用 \"2026-10-05\" 或 \"2026-10-05T21:30\"）", idx);
                    bad++;
                } else if (c->time > now) {
                    ju_report(errors, file, "第 %d 筆補登的 time 晚於現在（%s）", idx, v);
                    bad++;
                }
            } else if (strcmp(k->string, "code") == 0) {
                has_code = 1;
                if (!v || !parse_code_hex(v, 1, &c->code)) {
                    ju_report(errors, file, "第 %d 筆補登的 code 格式錯誤（請用十六進位字串，例如 \"0x124\"）", idx);
                    bad++;
                }
            } else if (strcmp(k->string, "source") == 0) {
                has_source = 1;
                c->memory = v && strcmp(v, "memory") == 0;
                if (!v || (strcmp(v, "memory") && strcmp(v, "photo"))) {
                    ju_report(errors, file, "第 %d 筆補登的 source 值不正確（可用：photo、memory）", idx);
                    bad++;
                }
            } else if (strcmp(k->string, "reported_module") == 0) {
                if (!v || !valid_module(v)) {
                    ju_report(errors, file, "第 %d 筆補登的 reported_module 必須是文字，不含換行，最多 %d 個位元組", idx, UC_MODULE_MAX - 1);
                    bad++;
                } else snprintf(c->module, sizeof c->module, "%s", v);
            } else {
                ju_report(errors, file, "第 %d 筆補登有未知欄位 %s", idx, k->string);
                bad++;
            }
        }
        if (!has_time || !has_code || !has_source) {
            ju_report(errors, file, "第 %d 筆補登缺少 %s", idx, !has_time ? "time" : !has_code ? "code" : "source");
            bad++;
        }
        if (bad == b0) out->n++;
    }
    if (bad) crashes_free(out);
    return bad != 0;
}

static CrashesStatus load_doc(const char *path, uint64_t now, UserCrashes *out, cJSON **doc, int *errors)
{
    memset(out, 0, sizeof *out);
    *doc = NULL;
    if (u8_attributes(path) == INVALID_FILE_ATTRIBUTES) return CRASHES_MISSING;
    char err[256];
    const char *file = ju_basename(path);
    cJSON *d = ju_load_file(path, err, sizeof err);
    if (!d) { ju_report(errors, file, "%s", err); return CRASHES_INVALID; }
    if (crashes_from_json(d, file, now, out, errors)) { cJSON_Delete(d); return CRASHES_INVALID; }
    *doc = d;
    return CRASHES_OK;
}

CrashesStatus crashes_load(const char *path, uint64_t now, UserCrashes *out, int *errors)
{
    cJSON *doc;
    CrashesStatus s = load_doc(path, now, out, &doc, errors);
    cJSON_Delete(doc);
    return s;
}

/* ---------------- 去重 ---------------- */

/* 補登的時間範圍 [lo, hi] */
static void range_of(const UserCrash *c, uint64_t *lo, uint64_t *hi)
{
    *lo = c->date_only ? c->time : c->time - UC_SLACK;
    *hi = c->date_only ? c->time + FILETIME_DAY - 1 : c->time + UC_SLACK;
}

static uint64_t gap(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

void crashes_match(const UserCrashes *u, const KnownCrash *known, int nk, UserMatch *out)
{
    for (int i = 0; i < u->n; i++) {
        const UserCrash *c = &u->c[i];
        UserMatch *m = &out[i];
        uint64_t lo, hi, best = UINT64_MAX;
        range_of(c, &lo, &hi);
        memset(m, 0, sizeof *m);
        for (int k = 0; k < nk; k++) {   /* 1. 重複：代碼相同；取時間最近的一筆 */
            const KnownCrash *x = &known[k];
            uint64_t end = x->kind == KN_DUMP ? hi : hi + HOURS_48;
            uint64_t last = x->kind == KN_DAY ? x->time + FILETIME_DAY - 1 : x->time;
            if (x->code != c->code || last < lo || x->time > end || gap(x->time, c->time) >= best) continue;
            best = gap(x->time, c->time);
            m->status = UC_DUPLICATE;
            m->hit = *x;
        }
        for (int k = 0; k < nk && m->status == UC_COUNTED && !c->date_only; k++) {   /* 2. 衝突：同一時刻有不同代碼 */
            const KnownCrash *x = &known[k];
            if (x->code == c->code || x->kind == KN_DAY || x->time < lo || x->time > hi) continue;
            m->status = UC_CONFLICT;
            m->hit = *x;
        }
        for (int j = 0; j < i && m->status == UC_COUNTED; j++) {   /* 3. 補登之間重複 */
            uint64_t l2, h2;
            range_of(&u->c[j], &l2, &h2);
            if (out[j].status != UC_COUNTED || u->c[j].code != c->code || h2 < lo || l2 > hi) continue;
            m->status = UC_DUP_USER;
            m->other = j;
        }
    }
}

const char *crashes_status_name(UserStatus s)
{
    switch (s) {
    case UC_COUNTED:   return "counted";
    case UC_DUPLICATE: return "duplicate";
    case UC_CONFLICT:  return "conflict";
    default:           return "duplicate_user";
    }
}

void crashes_match_text(const UserCrashes *u, int i, const UserMatch *m, char *out, size_t outsz)
{
    const UserCrash *c = &u->c[i];
    char t[32];
    settings_format_time(m->hit.time, m->hit.kind == KN_DAY, ' ', t, sizeof t);
    switch (m->status) {
    case UC_COUNTED:
        snprintf(out, outsz, "計入");
        break;
    case UC_DUPLICATE:
        snprintf(out, outsz, "和已有紀錄是同一次（%s 的 0x%02X，%s），不重複計入%s", t, m->hit.code,
                 m->hit.kind == KN_DUMP ? "有 dump" : "有事件紀錄或錯誤報告",
                 c->date_only ? "；如果其實是另一次，請補上時刻" : "");
        break;
    case UC_CONFLICT:
        snprintf(out, outsz, "同一段時間已有不同代碼的紀錄（%s 的 0x%02X），所以不計入；請檢查停止代碼或時間", t, m->hit.code);
        break;
    default:
        crashes_format_time(&u->c[m->other], t, sizeof t);
        snprintf(out, outsz, "和另一筆補登（%s 的 0x%02X）是同一次，只計一次", t, c->code);
        break;
    }
}

/* ---------------- 檢視與編輯 ---------------- */

static void add_msgs(cJSON *o, const SetMsgs *m)
{
    cJSON *e = cJSON_AddArrayToObject(o, "errors"), *w = cJSON_AddArrayToObject(o, "warnings");
    for (int i = 0; i < m->nerr; i++) cJSON_AddItemToArray(e, cJSON_CreateString(m->err[i]));
    for (int i = 0; i < m->nwarn; i++) cJSON_AddItemToArray(w, cJSON_CreateString(m->warn[i]));
}

cJSON *crashes_item_json(const UserCrash *c)
{
    cJSON *o = cJSON_CreateObject();
    char t[32], code[16];
    const char *name = stopcode_name(c->code);
    crashes_format_time(c, t, sizeof t);
    snprintf(code, sizeof code, "0x%02X", c->code);
    cJSON_AddStringToObject(o, "time", t);
    cJSON_AddBoolToObject(o, "date_only", c->date_only);
    cJSON_AddStringToObject(o, "code", code);
    cJSON_AddStringToObject(o, "name", name ? name : "");
    cJSON_AddStringToObject(o, "source", c->memory ? "memory" : "photo");
    cJSON_AddStringToObject(o, "source_label", crashes_source_label(c));
    cJSON_AddStringToObject(o, "reported_module", c->module);
    return o;
}

cJSON *crashes_view_json(const char *path, uint64_t now)
{
    cJSON *o = cJSON_CreateObject();
    SetMsgs m = { 0 };
    UserCrashes u;
    int errs = 0;
    char hash[32], t[32];
    settings_file_hash(path, hash, sizeof hash);
    settings_format_time(now, 0, 'T', t, sizeof t);
    ju_set_sink(setmsgs_sink, &m);
    CrashesStatus s = crashes_load(path, now, &u, &errs);
    ju_set_sink(NULL, NULL);
    cJSON_AddBoolToObject(o, "exists", s != CRASHES_MISSING);
    cJSON_AddStringToObject(o, "status", s == CRASHES_OK ? "ok" : s == CRASHES_MISSING ? "missing" : "invalid");
    cJSON_AddStringToObject(o, "hash", hash);
    cJSON_AddStringToObject(o, "now", t);
    add_msgs(o, &m);
    cJSON *arr = cJSON_AddArrayToObject(o, "crashes");
    for (int i = 0; i < u.n; i++) {
        cJSON *e = crashes_item_json(&u.c[i]);
        cJSON_AddNumberToObject(e, "index", i + 1);
        cJSON_AddItemToArray(arr, e);
    }
    crashes_free(&u);
    setmsgs_free(&m);
    return o;
}

/* 去掉頭尾空白；不是字串時為空字串 */
static void get_text(const cJSON *o, const char *key, char *out, size_t outsz)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    const char *s = cJSON_IsString(v) ? v->valuestring : "";
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) n--;
    if (n >= outsz) n = outsz - 1;
    memcpy(out, s, n);
    out[n] = '\0';
}

int crashes_draft(const cJSON *d, uint64_t now, UserCrash *c, SetMsgs *m)
{
    char buf[256], msg[512];
    int bad = 0;
    memset(c, 0, sizeof *c);
    get_text(d, "code", buf, sizeof buf);
    if (!buf[0]) { setmsgs_sink(m, 1, "停止代碼沒有填"); bad = 1; }
    else if (!stopcode_parse(buf, &c->code)) {
        snprintf(msg, sizeof msg, "停止代碼「%s」找不到：請核對拼字，或改填十六進位（例如 0x124）", buf);
        setmsgs_sink(m, 1, msg);
        bad = 1;
    }
    get_text(d, "time", buf, sizeof buf);
    if (!buf[0]) { setmsgs_sink(m, 1, "當機日期沒有填；不知道日期的當機無法補登"); bad = 1; }
    else if (!settings_parse_time(buf, &c->time, &c->date_only)) {
        setmsgs_sink(m, 1, "當機時間格式不對（請用 2026-10-05 或 2026-10-05 21:30）");
        bad = 1;
    } else if (c->time > now) { setmsgs_sink(m, 1, "當機時間晚於現在"); bad = 1; }
    get_text(d, "source", buf, sizeof buf);
    c->memory = strcmp(buf, "memory") == 0;
    if (!c->memory && strcmp(buf, "photo")) { setmsgs_sink(m, 1, "請選擇來源：看照片或憑記憶"); bad = 1; }
    const cJSON *mod = cJSON_GetObjectItemCaseSensitive(d, "reported_module");
    get_text(d, "reported_module", c->module, sizeof c->module);
    if (cJSON_IsString(mod) && (strlen(mod->valuestring) >= UC_MODULE_MAX || !valid_module(c->module))) {
        setmsgs_sink(m, 1, "失敗的項目太長，或含有換行");
        bad = 1;
    }
    return bad;
}

static SaveStatus fail(SaveResult *res, SaveStatus s, const char *msg)
{
    snprintf(res->err, sizeof res->err, "%s", msg);
    return res->status = s;
}

SaveStatus crashes_apply_edit(const char *path, const cJSON *req, uint64_t now, SaveResult *res)
{
    memset(res, 0, sizeof *res);
    const cJSON *base = cJSON_GetObjectItemCaseSensitive(req, "base"), *act = cJSON_GetObjectItemCaseSensitive(req, "action");
    const char *a = cJSON_IsString(act) ? act->valuestring : "";
    int add = strcmp(a, "add") == 0, remove = strcmp(a, "remove") == 0;
    if (!cJSON_IsString(base) || (!add && !remove)) return fail(res, SE_BAD_REQUEST, "編輯請求格式不對");

    UserCrash c;
    if (add && crashes_draft(cJSON_GetObjectItemCaseSensitive(req, "crash"), now, &c, &res->msgs)) return res->status = SE_INVALID;
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(req, "confirm"))) return res->status = SE_NEED_CONFIRM;

    /* 目前的檔案必須有效，而且和載入時相同 */
    UserCrashes u;
    cJSON *doc;
    int errs = 0;
    ju_set_sink(setmsgs_sink, &res->msgs);
    CrashesStatus st = load_doc(path, now, &u, &doc, &errs);
    ju_set_sink(NULL, NULL);
    int n = u.n;
    crashes_free(&u);
    if (st == CRASHES_INVALID) return res->status = SE_DISK_INVALID;
    char hash[32], err[256], msg[300];
    settings_file_hash(path, hash, sizeof hash);
    if (strcmp(hash, base->valuestring) != 0) {
        cJSON_Delete(doc);
        snprintf(msg, sizeof msg, "%s 在載入後被其他程式改過。為了不蓋掉那些修改，這次沒有存檔；請重新載入後再試。", ju_basename(path));
        return fail(res, SE_CONFLICT, msg);
    }
    if (!doc) {
        doc = cJSON_CreateObject();
        cJSON_AddNumberToObject(doc, "version", CRASHES_VERSION);
        cJSON_AddArrayToObject(doc, "crashes");
    }
    cJSON *arr = cJSON_GetObjectItemCaseSensitive(doc, "crashes");
    if (add) {
        char t[32], code[16];
        settings_format_time(c.time, c.date_only, 'T', t, sizeof t);
        snprintf(code, sizeof code, "0x%02X", c.code);
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "time", t);
        cJSON_AddStringToObject(e, "code", code);
        cJSON_AddStringToObject(e, "source", c.memory ? "memory" : "photo");
        if (c.module[0]) cJSON_AddStringToObject(e, "reported_module", c.module);
        cJSON_AddItemToArray(arr, e);
        n++;
    } else {
        const cJSON *ix = cJSON_GetObjectItemCaseSensitive(req, "index");
        if (!cJSON_IsNumber(ix) || ix->valueint < 1 || ix->valueint > n) {
            cJSON_Delete(doc);
            return fail(res, SE_BAD_REQUEST, "沒有這一筆補登");
        }
        cJSON_DeleteItemFromArray(arr, ix->valueint - 1);
        n--;
    }
    if (st == CRASHES_OK && settings_backup(path, res->backup, sizeof res->backup)) {
        res->backup[0] = '\0';
        cJSON_Delete(doc);
        return fail(res, SE_IO, "無法建立備份檔，這次沒有寫入任何東西");
    }
    int rc = settings_write_json(doc, path, err, sizeof err);
    cJSON_Delete(doc);
    if (rc) {
        snprintf(msg, sizeof msg, "寫入失敗：%s（原檔沒有被改動）", err);
        return fail(res, SE_IO, msg);
    }
    res->nsnap = n;
    return res->status = SE_OK;
}
