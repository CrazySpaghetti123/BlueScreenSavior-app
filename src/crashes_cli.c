/*
 * crashes_cli.c — 補登藍屏的命令列操作
 *
 *   diagnose.exe crashes add [--crashes <檔>]      一問一答補登一次藍屏（確認後才寫入）
 *   diagnose.exe crashes list [--crashes <檔>]     列出補登
 *   diagnose.exe crashes remove <編號> [--crashes <檔>]
 *
 * 驗證、備份與寫入都由 crashes.c 處理，和視窗程式的「補登藍屏」頁相同。
 * 已知限制：和 settings add 一樣，主控台輸入只接受 ASCII。
 */
#include "settings_cli.h"

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crashes.h"
#include "settings.h"

static void usage(void)
{
    fprintf(stderr,
            "用法：\n"
            "  diagnose.exe crashes add [--crashes <檔案>]\n"
            "      補登一次藍屏。只需要補 dump、事件紀錄和錯誤報告都沒有的當機；重複的不會多算\n"
            "  diagnose.exe crashes list [--crashes <檔案>]\n"
            "  diagnose.exe crashes remove <編號> [--crashes <檔案>]\n"
            "      編號是 crashes list 列出的 #N\n");
}

static const char *text_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static void print_item(const cJSON *c)
{
    const char *name = text_of(c, "name"), *mod = text_of(c, "reported_module");
    printf("  停止代碼　　：%s %s\n", text_of(c, "code"), name[0] ? name : "（名稱不明）");
    printf("  時間　　　　：%s%s\n", text_of(c, "time"), cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "date_only")) ? "（只知道日期）" : "");
    printf("  來源　　　　：%s\n", text_of(c, "source_label"));
    if (mod[0]) printf("  失敗的項目　：%s（只顯示，不計分）\n", mod);
}

static void print_msgs(const cJSON *arr)
{
    const cJSON *m;
    cJSON_ArrayForEach(m, arr) fprintf(stderr, "  %s\n", m->valuestring);
}

/* 載入檢視資料；檔案無效時印出錯誤並傳回 NULL */
static cJSON *load_view(const char *path)
{
    cJSON *v = crashes_view_json(path, settings_now(0));
    if (strcmp(text_of(v, "status"), "invalid")) return v;
    fprintf(stderr, "補登藍屏的紀錄有錯誤，為了不覆蓋你的檔案，請先修正 %s：\n", path);
    print_msgs(cJSON_GetObjectItemCaseSensitive(v, "errors"));
    cJSON_Delete(v);
    return NULL;
}

/* 送出已確認的請求（取得 req 所有權）。傳回結束碼。 */
static int apply(const char *path, cJSON *req, const char *done)
{
    SaveResult r;
    cJSON_AddTrueToObject(req, "confirm");
    SaveStatus s = crashes_apply_edit(path, req, settings_now(0), &r);
    cJSON_Delete(req);
    if (s == SE_OK) {
        printf("%s（共 %d 筆）：%s\n", done, r.nsnap, path);
        if (r.backup[0]) printf("原檔備份在 %s\n", r.backup);
    } else {
        fprintf(stderr, "沒有寫入：%s\n", r.err);
        for (int i = 0; i < r.msgs.nerr; i++) fprintf(stderr, "  %s\n", r.msgs.err[i]);
    }
    save_result_free(&r);
    return s != SE_OK;
}

static int cancelled(void)
{
    printf("已取消，沒有寫入任何東西\n");
    return 1;
}

static int cmd_add(const char *path)
{
    cJSON *view = load_view(path);
    if (!view) return 1;
    char code[256], when[64], mod[256];
    printf("補登一次藍屏。只需要補 dump、Windows 事件紀錄和錯誤報告都沒有的當機；已有紀錄的不會重複計算。\n\n");
    uint32_t cv;
    for (;;) {
        if (!cli_read_line("停止代碼（名稱或十六進位，例如 WHEA_UNCORRECTABLE_ERROR 或 0x124）：", code, sizeof code)) { cJSON_Delete(view); return cancelled(); }
        if (stopcode_parse(code, &cv)) break;
        printf("  找不到這個停止代碼：請核對拼字，或改填十六進位\n");
    }
    for (;;) {
        uint64_t t;
        int only;
        if (!cli_read_line("當機時間（2026-10-05 或 2026-10-05T21:30）：", when, sizeof when)) { cJSON_Delete(view); return cancelled(); }
        if (!settings_parse_time(when, &t, &only)) printf("  格式不對，請再填一次；不知道日期的當機無法補登\n");
        else if (t > settings_now(0)) printf("  時間晚於現在，請再填一次\n");
        else break;
    }
    int photo = cli_ask_yes_no("是看著照片填的嗎？憑記憶請選 n (y/n) ", 0);
    if (photo < 0 || !cli_read_line("畫面上「失敗的項目」（選填，Enter 略過）：", mod, sizeof mod)) { cJSON_Delete(view); return cancelled(); }

    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "code", code);
    cJSON_AddStringToObject(d, "time", when);
    cJSON_AddStringToObject(d, "source", photo ? "photo" : "memory");
    cJSON_AddStringToObject(d, "reported_module", mod);
    UserCrash c;
    SetMsgs m = { 0 };
    if (crashes_draft(d, settings_now(0), &c, &m)) {
        for (int i = 0; i < m.nerr; i++) fprintf(stderr, "  %s\n", m.err[i]);
        setmsgs_free(&m);
        cJSON_Delete(d);
        cJSON_Delete(view);
        fprintf(stderr, "沒有寫入任何東西\n");
        return 1;
    }
    setmsgs_free(&m);
    cJSON *item = crashes_item_json(&c);
    printf("\n即將補登：\n");
    print_item(item);
    cJSON_Delete(item);
    if (cli_ask_yes_no("這是這台電腦的當機，確定要補登嗎？(y/N) ", 0) != 1) {
        cJSON_Delete(d);
        cJSON_Delete(view);
        return cancelled();
    }
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "base", text_of(view, "hash"));
    cJSON_AddStringToObject(req, "action", "add");
    cJSON_AddItemToObject(req, "crash", d);
    cJSON_Delete(view);
    int rc = apply(path, req, "已補登");
    if (!rc) printf("重新執行診斷就會使用；是否計入（或和已有紀錄重複）會寫在診斷結果中。\n");
    return rc;
}

static int cmd_list(const char *path)
{
    cJSON *view = load_view(path);
    if (!view) return 1;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(view, "crashes"), *c;
    printf("補登的藍屏：%s（共 %d 筆）\n", path, cJSON_GetArraySize(arr));
    cJSON_ArrayForEach(c, arr) {
        printf("\n#%d\n", cJSON_GetObjectItemCaseSensitive(c, "index")->valueint);
        print_item(c);
    }
    if (!cJSON_GetArraySize(arr)) printf("還沒有補登。執行 diagnose.exe crashes add 補登一次藍屏\n");
    cJSON_Delete(view);
    return 0;
}

static int cmd_remove(const char *path, const char *num)
{
    char *end;
    long ix = strtol(num, &end, 10);
    cJSON *view = load_view(path);
    if (!view) return 1;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(view, "crashes");
    if (*end || ix < 1 || ix > cJSON_GetArraySize(arr)) {
        fprintf(stderr, "沒有第 %s 筆補登；請用 crashes list 查看編號\n", num);
        cJSON_Delete(view);
        return 1;
    }
    printf("即將刪除 #%ld：\n", ix);
    print_item(cJSON_GetArrayItem(arr, (int)ix - 1));
    int yes = cli_ask_yes_no("確定要刪除嗎？(y/N) ", 0) == 1;
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "base", text_of(view, "hash"));
    cJSON_AddStringToObject(req, "action", "remove");
    cJSON_AddNumberToObject(req, "index", (double)ix);
    cJSON_Delete(view);
    if (yes) return apply(path, req, "已刪除");
    cJSON_Delete(req);
    return cancelled();
}

int crashes_cli_main(int argc, char **argv, const char *default_path)
{
    const char *path = default_path, *sub = NULL, *arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--crashes") == 0 && i + 1 < argc) path = argv[++i];
        else if (!sub && argv[i][0] != '-') sub = argv[i];
        else if (sub && !arg && argv[i][0] != '-') arg = argv[i];
        else { usage(); return 1; }
    }
    if (sub && strcmp(sub, "add") == 0 && !arg) return cmd_add(path);
    if (sub && strcmp(sub, "list") == 0 && !arg) return cmd_list(path);
    if (sub && strcmp(sub, "remove") == 0 && arg) return cmd_remove(path, arg);
    usage();
    return 1;
}
