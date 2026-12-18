/*
 * gui.c — 藍屏翻譯機視窗程式（BlueScreenSavior.exe）
 *
 * Win32 外殼加 WebView2：開啟就在背景用共用分析核心（analysis.c）診斷，畫面顯示的就是
 * report_write_html 產生的同一份完整 HTML 報告。不呼叫 diagnose.exe。
 *
 * 用法：
 *   BlueScreenSavior.exe [資料夾] [--settings <檔>] [--crashes <檔>] [--no-events] [--no-user-crashes]
 *   BlueScreenSavior.exe --render-to <檔> [資料夾] [同上的選項]
 *       不開視窗，把畫面會顯示的 HTML 寫到檔案（回歸測試用）。結束碼：0 成功、1 沒有可分析的資料、
 *       2 規則資料無法載入或寫檔失敗。
 *
 * 只供驗證的選項（人工檢查與自動截圖用，不寫進說明文件）：
 *   --selftest <紀錄檔>  顯示完成後記錄版面寬度、測試連結攔截與重複按「重新診斷」，然後自動關閉
 *   --shot <檔.bmp>      搭配 --selftest：關閉前擷取本視窗（原生部分）與網頁內容（<檔>-web.png；
 *                        報告頁另有藍屏重建預覽收合與展開的 -rebuilt.png、-rebuilt-open.png）
 *   --selftest-export    搭配 --selftest：關閉前匯出到預設位置；只搭配 BSS_TEST_HOME 或程式的複本使用
 *   --selftest-settings  搭配 --selftest：自動操作設定紀錄頁（格式錯誤、新增、刪除、存檔）；只對設定檔的副本使用
 *   --selftest-crashes   搭配 --selftest：自動操作補登藍屏頁（填錯、取消、補登、重複、刪除）；只對 --crashes 指定的副本使用
 *   --selftest-help      搭配 --selftest：自動操作說明與（簡易視窗的）下載按鈕
 *   --check-loader       不開視窗，只寫出、核對並載入內嵌的 loader。結束碼：0 成功、1 失敗
 *   --udf <資料夾>       指定 WebView2 使用者資料夾（模擬無法寫入）
 *   --loader <dll>       指定 loader 路徑，不用內嵌的（模擬無法載入）
 *   環境變數 BSS_TEST_HOME：見 paths.h，測試時不碰真正的使用者資料
 */
#define COBJMACROS
#include <windows.h>
#include <objidl.h>
#include <oaidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "analysis.h"
#include "crashes.h"
#include "paths.h"
#include "resources.h"
#include "settings_edit.h"
#include "version.h"

/* WebView2.h 以 EXTERN_C __declspec(selectany) 定義 IID；C 模式下 GCC 對「extern 又有初值」逐一警告。
 * 在 include 前把 EXTERN_C 設為空白：函式宣告與 IID 定義都不受影響（見 phase0-results.md）。 */
#undef EXTERN_C
#define EXTERN_C
#include "WebView2.h"

#define APP_TITLE L"藍屏翻譯機"

enum { ID_RERUN = 101, ID_FOLDER, ID_EXPORT, ID_SETTINGS, ID_CRASHES, ID_HELP, ID_ADMIN, ID_BAR_ADMIN, ID_OPEN_BROWSER,
       ID_GET_RUNTIME, ID_OPEN_DATA,
       ID_EXP_DEFAULT = 201, ID_EXP_DEFAULT_ANON, ID_EXP_OTHER, ID_EXP_OTHER_ANON };
enum { WM_APP_DONE = WM_APP + 1 };
enum { TIMER_SELFTEST = 1, TIMER_SELFTEST_TIMEOUT, TIMER_SST, TIMER_SHOT };
enum { VIEW_REPORT, VIEW_SETTINGS, VIEW_CRASHES, VIEW_HELP };

#define RUNTIME_URL L"https://developer.microsoft.com/microsoft-edge/webview2/"
#define LOADER_VERSION L"1.0.4370.26"   /* third_party/webview2/VERSION.txt */


/* 分析結果（背景執行緒產生，主執行緒取得所有權） */
enum { RES_RULES_FAIL = 100, RES_REPORT_FAIL = 101 };
typedef struct {
    int     rc;               /* RunResult，或 RES_* */
    SBuf    html, html_anon, txt;
    int     event_only;       /* 純事件紀錄報告 */
    wchar_t summary[4096];    /* 退路視窗用：結論與資料提醒 */
    wchar_t source[320];
    int     has_co_lim;       /* 規則庫載入成功，co_mild、co_strong 有意義 */
    RepUser  *users;          /* 每筆補登的處理結果；crashes_hash 是分析時的檔案內容 */
    int       nusers;
    char      crashes_hash[32];
    long long co_mild, co_strong;   /* 設定頁每核心 CO 摘要的門檻（rules.json constants） */
} Result;

typedef struct {
    char *target;             /* UTF-8；NULL = 系統 Minidump 資料夾 */
    int   user_pick;          /* 由「選擇資料夾」啟動 */
} Job;

/* ---------------- 狀態 ---------------- */

static HINSTANCE g_inst;
static HWND g_hwnd, g_btn_rerun, g_btn_folder, g_btn_export, g_btn_settings, g_btn_crashes, g_btn_help, g_btn_admin, g_status;
static HWND g_bar_text, g_bar_admin;                 /* 黃色提示列（底色由主視窗的 WM_PAINT 畫） */
static HWND g_fb_text, g_fb_open, g_fb_runtime, g_fb_data;   /* 退路：原生簡易視窗 */
static int g_fb_need_runtime, g_fb_help;              /* 缺少 Runtime；簡易視窗正在顯示說明 */
static HFONT g_font;
static HBRUSH g_bar_brush;
static int g_is_admin, g_busy, g_bar_visible, g_fallback;
static wchar_t g_fallback_reason[512];

static ICoreWebView2Controller *g_ctrl;
static ICoreWebView2 *g_wv;
static wchar_t *g_page;                               /* 目前要顯示的頁面 HTML */
static wchar_t g_page_file_uri[MAX_PATH + 32];         /* 過大的頁面改寫到暫存檔時的網址 */
static int g_view = VIEW_REPORT;                       /* 目前顯示診斷報告、設定紀錄頁或補登藍屏頁 */
static wchar_t *g_settings_page;                       /* 設定紀錄頁（資源組成，只建立一次） */
static wchar_t *g_crashes_page;                        /* 補登藍屏頁（同上） */
static wchar_t *g_help_page;                           /* 說明頁（同上） */
static int g_page_dirty;                               /* 設定頁或補登頁有未存檔的內容 */

static Result *g_result;                              /* 目前顯示的診斷結果；NULL = 尚無 */
static char *g_target;                                /* 目前的分析來源（UTF-8），NULL = 系統 */
static wchar_t *g_target_w;                           /* 同上，寬字元（重新啟動時傳遞） */
static char *g_prev_target;                           /* 選擇資料夾前的來源（沒有 dump 時還原） */
static wchar_t *g_prev_target_w;
static char g_settings_arg[U8_PATH_MAX];              /* --settings（UTF-8），空字串 = 預設 */
static wchar_t g_settings_arg_w[MAX_PATH];
static char g_crashes_arg[U8_PATH_MAX];               /* --crashes，同上 */
static wchar_t g_crashes_arg_w[MAX_PATH];
static int g_no_events, g_no_user_crashes;
static int g_has_co_lim;                              /* 見 Result.has_co_lim */
static long long g_co_mild, g_co_strong;

/* 驗證用 */
static FILE *g_selftest;
static wchar_t g_shot[MAX_PATH], g_udf_arg[MAX_PATH], g_loader_arg[MAX_PATH];
static int g_st_rerun_ignored = -1, g_st_metrics, g_st_link, g_st_newwin, g_st_done, g_st_export;
static int g_st_settings, g_st_crashes, g_st_help, g_sst_step = -1;

static void stlog(const wchar_t *fmt, ...)
{
    if (!g_selftest) return;
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 2047, fmt, ap);
    va_end(ap);
    buf[2047] = 0;
    char *u = u8_from_wide(buf);
    if (u) { fprintf(g_selftest, "%s\n", u); fflush(g_selftest); free(u); }
}

/* ---------------- 字串 ---------------- */

static wchar_t *u8w(const char *s) { return u8_to_wide(s ? s : ""); }

static void html_escape_append(SBuf *b, const char *s)
{
    for (; *s; s++) {
        switch (*s) {
        case '<': sb_puts(b, "&lt;"); break;
        case '>': sb_puts(b, "&gt;"); break;
        case '&': sb_puts(b, "&amp;"); break;
        case '"': sb_puts(b, "&quot;"); break;
        default: sb_putn(b, s, 1);
        }
    }
}

/* 簡單說明頁（分析中、沒有資料等），樣式接近報告 */
static wchar_t *info_page(const char *title, const char *body_html)
{
    SBuf b;
    sb_init(&b);
    sb_puts(&b, "<!DOCTYPE html><html lang=\"zh-Hant\"><head><meta charset=\"utf-8\"><title>");
    html_escape_append(&b, title);
    sb_puts(&b, "</title><style>body{font-family:\"Microsoft JhengHei\",sans-serif;max-width:960px;margin:2em auto;"
                "padding:0 1em;color:#1f2328;line-height:1.7;background:#fff}h1{font-size:1.4em}"
                ".box{background:#f6f8fa;border-left:6px solid #0969da;padding:.6em 1em}li{margin:.3em 0}</style></head><body><h1>");
    html_escape_append(&b, title);
    sb_puts(&b, "</h1>");
    sb_puts(&b, body_html);
    sb_puts(&b, "</body></html>");
    wchar_t *w = u8w(b.p);
    sb_free(&b);
    return w;
}

/* ---------------- 分析（背景執行緒與 --render-to 共用） ---------------- */

static void summary_append(Result *r, const char *u8)
{
    wchar_t *w = u8w(u8);
    if (!w) return;
    size_t len = wcslen(r->summary);
    _snwprintf(r->summary + len, 4096 - len - 1, L"%ls\r\n", w);
    free(w);
}

static const void *resource_data(int id, size_t *len)
{
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    *len = r ? SizeofResource(NULL, r) : 0;
    return g ? LockResource(g) : NULL;
}

/* 內嵌的規則檔（和 rules\ 的檔案相同）；不讀程式旁的 rules\，避免新版程式用到舊規則 */
static const char *embedded_rule(const char *name, size_t *len)
{
    static const struct { const char *name; int id; } R[] = {
        { "causes.json", RES_RULES_CAUSES }, { "rules.json", RES_RULES_RULES },
        { "bugchecks.json", RES_RULES_BUGCHECKS }, { "os_modules.json", RES_RULES_OS_MODULES } };
    for (size_t i = 0; i < sizeof R / sizeof R[0]; i++)
        if (!strcmp(name, R[i].name)) return resource_data(R[i].id, len);
    return NULL;
}

/* 補登紀錄的路徑：--crashes，否則預設位置（和 diagnose.exe 相同） */
static void crashes_path(char *out, size_t outsz)
{
    if (g_crashes_arg[0]) snprintf(out, outsz, "%s", g_crashes_arg);
    else default_crashes_path(out, outsz);
}

static Result *do_analysis(const char *target, const char *settings, int no_events)
{
    Result *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    sb_init(&r->html);
    sb_init(&r->html_anon);
    sb_init(&r->txt);

    AnalysisCtx ctx;
    char cpath[U8_PATH_MAX];
    crashes_path(cpath, sizeof cpath);
    settings_file_hash(cpath, r->crashes_hash, sizeof r->crashes_hash);
    if (analysis_ctx_init(&ctx, JU_EMBEDDED_DIR, settings && settings[0] ? settings : NULL, cpath, no_events, NULL)) {
        r->rc = RES_RULES_FAIL;
        analysis_ctx_free(&ctx);
        return r;
    }
    r->has_co_lim = rules_constant(&ctx.rs, "CRASH_CO_MILD", &r->co_mild) &&
                    rules_constant(&ctx.rs, "CRASH_CO_STRONG", &r->co_strong);
    ctx.no_user_crashes = g_no_user_crashes;
    Report rep;
    RunResult rr = analysis_run(&ctx, target, &rep);
    r->rc = (int)rr;
    if (rr == RUN_OK) {
        report_write_html(&r->html, &rep, 0);
        report_write_html(&r->html_anon, &rep, 1);
        report_write_text(&r->txt, &rep);
        char err[256];
        if (r->html.oom || r->html_anon.oom || r->txt.oom || !r->html.p || !r->txt.p ||
            report_check_html(r->html.p, r->html.len, err, sizeof err) ||
            report_check_html(r->html_anon.p, r->html_anon.len, err, sizeof err) ||
            report_check_text(r->txt.p, r->txt.len, err, sizeof err)) {
            r->rc = RES_REPORT_FAIL;
        }
        /* 和 diagnose.exe report 結束時印出的摘要相同 */
        char line[1024];
        if (rep.diag.ncause)
            snprintf(line, sizeof line, "結論：最可能的原因是「%s」（信心：%s）", rep.diag.cause[0].name, rep.diag.cause[0].level);
        else
            snprintf(line, sizeof line, "結論：目前的規則無法判斷");
        summary_append(r, line);
        for (int i = 0; i < rep.nnote; i++)
            if (rep.notes[i].kind == NOTE_MODE) { snprintf(line, sizeof line, "！ %s", rep.notes[i].text); summary_append(r, line); }
        for (int i = 0; i < rep.nnote; i++)
            if (rep.notes[i].kind == NOTE_DATA) summary_append(r, rep.notes[i].text);
        r->event_only = rep.event_only_mode;
        wchar_t *src = u8w(rep.source);
        if (src) { _snwprintf(r->source, 319, L"%ls", src); free(src); }
        r->users = rep.users;   /* 取得所有權 */
        r->nusers = rep.nusers;
        rep.users = NULL;
        report_free(&rep);
    }
    analysis_ctx_free(&ctx);
    return r;
}

static void result_free(Result *r)
{
    if (!r) return;
    sb_free(&r->html);
    sb_free(&r->html_anon);
    sb_free(&r->txt);
    free(r->users);
    free(r);
}

static DWORD WINAPI worker(LPVOID p)
{
    Job *j = p;
    Result *r = do_analysis(j->target, g_settings_arg, g_no_events);   /* 是否保留畫面由主執行緒決定 */
    if (!PostMessageW(g_hwnd, WM_APP_DONE, (WPARAM)j, (LPARAM)r)) { result_free(r); free(j->target); free(j); }
    return 0;
}

/* ---------------- 畫面配置 ---------------- */

static double scale(void)
{
    UINT dpi = g_hwnd ? GetDpiForWindow(g_hwnd) : GetDpiForSystem();
    return (dpi ? dpi : 96) / 96.0;
}
static int px(double v) { return (int)(v * scale() + 0.5); }

static void update_font(void)
{
    if (g_font) DeleteObject(g_font);
    g_font = CreateFontW(-px(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                         L"Microsoft JhengHei UI");
    HWND all[] = { g_btn_rerun, g_btn_folder, g_btn_export, g_btn_settings, g_btn_crashes, g_btn_help, g_btn_admin, g_status, g_bar_text,
                   g_bar_admin, g_fb_text, g_fb_open, g_fb_runtime, g_fb_data };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        if (all[i]) SendMessageW(all[i], WM_SETFONT, (WPARAM)g_font, TRUE);
}

static int toolbar_h(void) { return px(42); }
static int bar_h(void) { return g_bar_visible ? px(40) : 0; }

static void layout(void)
{
    if (!g_hwnd) return;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    int pad = px(7), bh = px(28), x = pad;
    int w[6] = { px(100), px(120), px(110), px(130), px(130), px(90) };
    HWND b[6] = { g_btn_rerun, g_btn_folder, g_btn_export, g_btn_settings, g_btn_crashes, g_btn_help };
    for (int i = 0; i < 6; i++) { MoveWindow(b[i], x, pad, w[i], bh, TRUE); x += w[i] + pad; }
    int admin_w = px(210);
    int show_admin = !g_is_admin && !g_bar_visible;
    ShowWindow(g_btn_admin, show_admin ? SW_SHOW : SW_HIDE);
    if (show_admin) { MoveWindow(g_btn_admin, x, pad, admin_w, bh, TRUE); x += admin_w + pad; }
    MoveWindow(g_status, x + pad, pad + px(5), rc.right - x - pad * 2, bh - px(5), TRUE);

    int top = toolbar_h();
    ShowWindow(g_bar_text, g_bar_visible ? SW_SHOW : SW_HIDE);
    ShowWindow(g_bar_admin, g_bar_visible ? SW_SHOW : SW_HIDE);
    if (g_bar_visible) {
        MoveWindow(g_bar_admin, rc.right - admin_w - pad, top + px(6), admin_w, bh, TRUE);
        MoveWindow(g_bar_text, pad * 2, top + px(10), rc.right - admin_w - pad * 5, bh, TRUE);
    }
    top += bar_h();
    InvalidateRect(g_hwnd, NULL, TRUE);
    if (g_ctrl) {
        RECT v = rc;
        v.top = top;
        ICoreWebView2Controller_put_Bounds(g_ctrl, v);
    }
    if (g_fb_text) {
        MoveWindow(g_fb_text, pad * 2, top + pad * 2, rc.right - pad * 4, rc.bottom - top - pad * 6 - bh, TRUE);
        HWND fb[3] = { g_fb_open, g_fb_runtime, g_fb_data };
        int show[3] = { !g_fb_help, !g_fb_help && g_fb_need_runtime, g_fb_help }, fx = pad * 2;
        for (int i = 0; i < 3; i++) {
            ShowWindow(fb[i], show[i] ? SW_SHOW : SW_HIDE);
            if (!show[i]) continue;
            MoveWindow(fb[i], fx, rc.bottom - pad * 2 - bh, px(260), bh, TRUE);
            fx += px(260) + pad;
        }
    }
}

static void set_busy(int busy)
{
    g_busy = busy;
    EnableWindow(g_btn_rerun, !busy);
    EnableWindow(g_btn_folder, !busy);
    EnableWindow(g_btn_export, !busy && g_result && g_result->rc == RUN_OK);
    EnableWindow(g_btn_settings, !g_fallback);
    EnableWindow(g_btn_crashes, !g_fallback);
    if (g_fb_open) EnableWindow(g_fb_open, !busy && g_result && g_result->rc == RUN_OK);
}

static void set_status(const wchar_t *s) { SetWindowTextW(g_status, s); }

/* ---------------- WebView2 顯示 ---------------- */

static void apply_view_settings(void);

static void navigate_current(void)
{
    if (!g_wv) return;
    apply_view_settings();
    if (g_view != VIEW_REPORT) {
        const wchar_t *page = g_view == VIEW_SETTINGS ? g_settings_page : g_view == VIEW_CRASHES ? g_crashes_page : g_help_page;
        g_page_file_uri[0] = 0;
        if (page) ICoreWebView2_NavigateToString(g_wv, page);
        return;
    }
    if (!g_page) return;
    size_t len = wcslen(g_page);
    g_page_file_uri[0] = 0;
    if (len < 700000) {   /* NavigateToString 的上限是 2 MB（UTF-16），保留餘裕 */
        ICoreWebView2_NavigateToString(g_wv, g_page);
        return;
    }
    /* 過大的報告：寫到暫存資料夾再開啟（只允許瀏覽這一個檔案） */
    wchar_t dir[MAX_PATH], path[MAX_PATH + 32];
    if (!GetTempPathW(MAX_PATH, dir)) return;
    swprintf(path, MAX_PATH + 32, L"%lsBlueScreenSavior-view.html", dir);
    char *u = u8_from_wide(g_page);
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (u && h != INVALID_HANDLE_VALUE) {
        DWORD wr;
        WriteFile(h, u, (DWORD)strlen(u), &wr, NULL);
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(u);
    DWORD n = MAX_PATH + 32;
    if (UrlCreateFromPathW(path, g_page_file_uri, &n, 0) == S_OK) ICoreWebView2_Navigate(g_wv, g_page_file_uri);
}

static void show_fallback_text(void);

/* 更新報告頁；正在看設定頁時只保存，切回報告時才顯示（不打斷設定頁的編輯） */
static void set_page(wchar_t *page)
{
    free(g_page);
    g_page = page;
    if (g_fallback) show_fallback_text();
    else if (g_view == VIEW_REPORT) navigate_current();
}

static int is_external(const wchar_t *u)
{
    return u && (!wcsncmp(u, L"http://", 7) || !wcsncmp(u, L"https://", 8) || !wcsncmp(u, L"mailto:", 7));
}

static void open_external(const wchar_t *u)
{
    if (g_selftest) { stlog(L"連結：交給預設瀏覽器（測試模式不實際開啟）%ls", u); return; }
    ShellExecuteW(g_hwnd, L"open", u, NULL, NULL, SW_SHOWNORMAL);
}

/* 共用 COM 物件骨架（靜態物件，參考計數固定） */
#define HANDLER_BASE(Name, IFACE)                                                          \
    static HRESULT STDMETHODCALLTYPE Name##_QI(IFACE *This, REFIID riid, void **ppv)       \
    {                                                                                      \
        if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_##IFACE)) {           \
            *ppv = This;                                                                   \
            return S_OK;                                                                   \
        }                                                                                  \
        *ppv = NULL;                                                                       \
        return E_NOINTERFACE;                                                              \
    }                                                                                      \
    static ULONG STDMETHODCALLTYPE Name##_AddRef(IFACE *This) { (void)This; return 1; }     \
    static ULONG STDMETHODCALLTYPE Name##_Release(IFACE *This) { (void)This; return 1; }

/* uri 是否為 page 本身或它的頁內連結（page#…） */
static int same_page(const wchar_t *uri, const wchar_t *page)
{
    size_t n = wcslen(page);
    return n && !_wcsnicmp(uri, page, n) && (!uri[n] || uri[n] == L'#');
}

/* 導覽：只允許本頁與頁內連結（NavigateToString 的 data: 網址、about:blank、過大報告的暫存檔），
 * 外部網址一律取消並交給預設瀏覽器 */
HANDLER_BASE(NavStart, ICoreWebView2NavigationStartingEventHandler)
static HRESULT STDMETHODCALLTYPE NavStart_Invoke(ICoreWebView2NavigationStartingEventHandler *This,
                                                 ICoreWebView2 *sender, ICoreWebView2NavigationStartingEventArgs *args)
{
    (void)This; (void)sender;
    LPWSTR uri = NULL;
    ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &uri);
    int allowed = uri && (!wcsncmp(uri, L"data:", 5) || same_page(uri, L"about:blank") || same_page(uri, g_page_file_uri));
    if (!allowed) {
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
        g_st_link = 1;
        if (is_external(uri)) open_external(uri);
        else stlog(L"連結：擋下非外部網址 %ls", uri ? uri : L"(null)");
    }
    CoTaskMemFree(uri);
    return S_OK;
}
static ICoreWebView2NavigationStartingEventHandlerVtbl NavStart_vt = { NavStart_QI, NavStart_AddRef, NavStart_Release, NavStart_Invoke };
static ICoreWebView2NavigationStartingEventHandler NavStart_obj = { &NavStart_vt };

HANDLER_BASE(NewWin, ICoreWebView2NewWindowRequestedEventHandler)
static HRESULT STDMETHODCALLTYPE NewWin_Invoke(ICoreWebView2NewWindowRequestedEventHandler *This,
                                               ICoreWebView2 *sender, ICoreWebView2NewWindowRequestedEventArgs *args)
{
    (void)This; (void)sender;
    LPWSTR uri = NULL;
    ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &uri);
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);   /* 不開新視窗 */
    g_st_newwin = 1;
    if (is_external(uri)) open_external(uri);
    CoTaskMemFree(uri);
    return S_OK;
}
static ICoreWebView2NewWindowRequestedEventHandlerVtbl NewWin_vt = { NewWin_QI, NewWin_AddRef, NewWin_Release, NewWin_Invoke };
static ICoreWebView2NewWindowRequestedEventHandler NewWin_obj = { &NewWin_vt };

/* 頁面送來的訊息：設定頁與補登頁的操作；驗證模式另外回報版面寬度 */
static void on_settings_message(const wchar_t *json);
static void on_crashes_message(const wchar_t *json);
static void on_help_message(const wchar_t *json);

HANDLER_BASE(Msg, ICoreWebView2WebMessageReceivedEventHandler)
static HRESULT STDMETHODCALLTYPE Msg_Invoke(ICoreWebView2WebMessageReceivedEventHandler *This,
                                            ICoreWebView2 *sender, ICoreWebView2WebMessageReceivedEventArgs *args)
{
    (void)This; (void)sender;
    LPWSTR j = NULL;
    ICoreWebView2WebMessageReceivedEventArgs_get_WebMessageAsJson(args, &j);
    if (j && g_selftest && wcsstr(j, L"\"jump\"")) {
        stlog(L"頁內連結：%ls", j);
    } else if (j && g_selftest && wcsstr(j, L"\"metrics\"") && g_view != VIEW_REPORT) {
        stlog(L"%ls版面：%ls", g_view == VIEW_SETTINGS ? L"設定頁" : g_view == VIEW_CRASHES ? L"補登頁" : L"說明頁", j);
    } else if (j && g_view == VIEW_SETTINGS) {
        on_settings_message(j);   /* 報告頁沒有 script，也不接受訊息：只處理設定頁與補登頁送來的 */
    } else if (j && g_view == VIEW_CRASHES) {
        on_crashes_message(j);
    } else if (j && g_view == VIEW_HELP) {
        on_help_message(j);
    } else if (j && !g_st_metrics && wcsstr(j, L"\"metrics\"") && wcsstr(j, L"診斷報告")) {
        stlog(L"版面：%ls", j);
        g_st_metrics = 1;
        ICoreWebView2_ExecuteScript(g_wv, L"document.getElementById('st-link').click();"
                                          L"setTimeout(function(){document.getElementById('st-blank').click();},300);", NULL);
        SetTimer(g_hwnd, TIMER_SELFTEST, 1500, NULL);
    }
    CoTaskMemFree(j);
    return S_OK;
}
static ICoreWebView2WebMessageReceivedEventHandlerVtbl Msg_vt = { Msg_QI, Msg_AddRef, Msg_Release, Msg_Invoke };
static ICoreWebView2WebMessageReceivedEventHandler Msg_obj = { &Msg_vt };

static const wchar_t *SELFTEST_JS =
    L"window.__st=function(){if(window.__stDone)return;window.__stDone=1;"
    L"var d=document.documentElement;"
    L"var a=document.createElement('a');a.id='st-link';a.href='https://example.com/selftest';"
    L"var b=document.createElement('a');b.id='st-blank';b.href='https://example.org/selftest';b.target='_blank';"
    L"document.body.appendChild(a);document.body.appendChild(b);"
    L"var w=null,wr=0;Array.prototype.forEach.call(document.body.querySelectorAll('*'),function(e){"
    L"var r=e.getBoundingClientRect().right;if(r>wr){wr=r;w=e;}});"
    L"window.chrome.webview.postMessage({type:'metrics',title:document.title,scrollWidth:d.scrollWidth,"
    L"clientWidth:d.clientWidth,horizontalScroll:d.scrollWidth>d.clientWidth,dpr:window.devicePixelRatio,"
    L"widest:w?(w.tagName+'.'+w.className+' '+Math.round(wr)+' '+(w.textContent||'').slice(0,60)):''});};"
    L"document.addEventListener('DOMContentLoaded',function(){window.__st();});";

/* 驗證模式：導覽完成時再要求一次量測（DOMContentLoaded 的訊息偶爾收不到） */
HANDLER_BASE(NavDone, ICoreWebView2NavigationCompletedEventHandler)
static HRESULT STDMETHODCALLTYPE NavDone_Invoke(ICoreWebView2NavigationCompletedEventHandler *This,
                                                ICoreWebView2 *sender, ICoreWebView2NavigationCompletedEventArgs *args)
{
    (void)This; (void)sender; (void)args;
    if (g_wv) ICoreWebView2_ExecuteScript(g_wv, L"window.__st&&window.__st();", NULL);
    return S_OK;
}
static ICoreWebView2NavigationCompletedEventHandlerVtbl NavDone_vt = { NavDone_QI, NavDone_AddRef, NavDone_Release, NavDone_Invoke };
static ICoreWebView2NavigationCompletedEventHandler NavDone_obj = { &NavDone_vt };

static void enter_fallback(const wchar_t *why);
static HWND mkbtn(const wchar_t *text, int id);

HANDLER_BASE(Ctrl, ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)
static HRESULT STDMETHODCALLTYPE Ctrl_Invoke(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *This,
                                             HRESULT hr, ICoreWebView2Controller *ctrl)
{
    (void)This;
    if (FAILED(hr) || !ctrl) {
        wchar_t w[160];
        swprintf(w, 160, L"無法建立內嵌網頁元件（0x%08lx）", (unsigned long)hr);
        enter_fallback(w);
        return S_OK;
    }
    g_ctrl = ctrl;
    ICoreWebView2Controller_AddRef(ctrl);
    ICoreWebView2Controller_get_CoreWebView2(ctrl, &g_wv);
    ICoreWebView2Settings *st = NULL;
    if (SUCCEEDED(ICoreWebView2_get_Settings(g_wv, &st)) && st) {
        /* script 與訊息依畫面開關（apply_view_settings）：報告頁關閉，設定頁開啟 */
        ICoreWebView2Settings_put_AreDevToolsEnabled(st, FALSE);
        ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(st, TRUE);
        ICoreWebView2Settings_put_IsStatusBarEnabled(st, FALSE);
        ICoreWebView2Settings_Release(st);
    }
    EventRegistrationToken tok;
    ICoreWebView2_add_NavigationStarting(g_wv, &NavStart_obj, &tok);
    ICoreWebView2_add_NewWindowRequested(g_wv, &NewWin_obj, &tok);
    ICoreWebView2_add_WebMessageReceived(g_wv, &Msg_obj, &tok);
    if (g_selftest) {
        ICoreWebView2_add_NavigationCompleted(g_wv, &NavDone_obj, &tok);
        ICoreWebView2_AddScriptToExecuteOnDocumentCreated(g_wv, SELFTEST_JS, NULL);
    }
    layout();
    navigate_current();
    stlog(L"WebView2 已建立");
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl Ctrl_vt = { Ctrl_QI, Ctrl_AddRef, Ctrl_Release, Ctrl_Invoke };
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandler Ctrl_obj = { &Ctrl_vt };

HANDLER_BASE(Env, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)
static HRESULT STDMETHODCALLTYPE Env_Invoke(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *This,
                                            HRESULT hr, ICoreWebView2Environment *env)
{
    (void)This;
    if (FAILED(hr) || !env) {
        wchar_t w[160];
        swprintf(w, 160, L"無法啟動內嵌網頁元件（0x%08lx）", (unsigned long)hr);
        enter_fallback(w);
        return S_OK;
    }
    ICoreWebView2Environment_CreateCoreWebView2Controller(env, g_hwnd, &Ctrl_obj);
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl Env_vt = { Env_QI, Env_AddRef, Env_Release, Env_Invoke };
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler Env_obj = { &Env_vt };

typedef HRESULT (STDAPICALLTYPE *PFN_CreateEnv)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
                                               ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);
typedef HRESULT (STDAPICALLTYPE *PFN_GetVer)(PCWSTR, LPWSTR *);

/* 資料夾可寫入（不存在時建立）。WebView2 的使用者資料夾無法寫入時，建立控制項會等十幾秒才失敗，
 * 所以先檢查。 */
static int dir_writable(const wchar_t *dir)
{
    int r = SHCreateDirectoryExW(NULL, dir, NULL);
    if (r != ERROR_SUCCESS && r != ERROR_ALREADY_EXISTS && r != ERROR_FILE_EXISTS) return 0;
    wchar_t probe[MAX_PATH + 32];
    swprintf(probe, MAX_PATH + 32, L"%ls\\write-test.tmp", dir);
    HANDLE h = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
}

static int pick_user_data_dir(wchar_t *out, size_t outsz)
{
    if (g_udf_arg[0]) {
        swprintf(out, outsz, L"%ls", g_udf_arg);
        return dir_writable(out);
    }
    wchar_t base[MAX_PATH];
    if (local_data_dir_w(base, MAX_PATH)) {
        swprintf(out, outsz, L"%ls\\WebView2", base);
        if (dir_writable(out)) return 1;
    }
    if (GetTempPathW(MAX_PATH, base)) {   /* 退路：暫存資料夾 */
        swprintf(out, outsz, L"%lsBlueScreenSavior\\WebView2", base);
        if (dir_writable(out)) return 1;
    }
    return 0;
}

/* 以「其他人只能讀」開啟檔案並和內嵌的 loader 逐位元組比對。相同時傳回保持開啟的 handle：
 * 在關閉之前，其他程式不能修改、取代或搬走這個檔案。 */
static HANDLE open_verified(const wchar_t *path, const void *data, size_t len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return h;
    LARGE_INTEGER sz;
    char *buf = malloc(len);
    DWORD got = 0;
    int same = buf && GetFileSizeEx(h, &sz) && sz.QuadPart == (LONGLONG)len && ReadFile(h, buf, (DWORD)len, &got, NULL) &&
               got == len && !memcmp(buf, data, len);
    free(buf);
    if (same) return h;
    CloseHandle(h);
    return INVALID_HANDLE_VALUE;
}

static int write_loader(const wchar_t *path, const void *data, size_t len)
{
    wchar_t tmp[MAX_PATH + 128];
    swprintf(tmp, MAX_PATH + 128, L"%ls.%lu.tmp", path, (unsigned long)GetCurrentProcessId());
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &wr, NULL) && wr == len;
    CloseHandle(h);
    if (ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) return 1;
    DeleteFileW(tmp);
    return 0;
}

/* 把內嵌的 WebView2Loader.dll 寫到 %LOCALAPPDATA%（不行時用暫存資料夾），核對後載入。
 * 程式可能以系統管理員身分執行，而這個資料夾一般權限就能寫入，所以從核對到載入完成都不讓檔案被換掉。
 * 失敗傳回 NULL。 */
static HMODULE load_embedded_loader(void)
{
    size_t len;
    const void *data = resource_data(RES_LOADER, &len);
    for (int k = 0; data && k < 2; k++) {
        wchar_t base[MAX_PATH + 32], dir[MAX_PATH + 64], path[MAX_PATH + 96];
        if (k == 0) {
            if (!local_data_dir_w(base, MAX_PATH + 32)) continue;
        } else {
            wchar_t t[MAX_PATH + 1];
            DWORD n = GetTempPathW(MAX_PATH + 1, t);
            if (!n || n > MAX_PATH) continue;
            swprintf(base, MAX_PATH + 32, L"%lsBlueScreenSavior", t);
        }
        swprintf(dir, MAX_PATH + 64, L"%ls\\loader\\" LOADER_VERSION, base);
        swprintf(path, MAX_PATH + 96, L"%ls\\WebView2Loader.dll", dir);
        SHCreateDirectoryExW(NULL, dir, NULL);
        HANDLE h = open_verified(path, data, len);
        for (int i = 0; i < 2 && h == INVALID_HANDLE_VALUE; i++) {   /* 還沒有，或內容不對：重寫 */
            if (!write_loader(path, data, len)) break;
            h = open_verified(path, data, len);
        }
        if (h == INVALID_HANDLE_VALUE) continue;
        /* 用 handle 的真實路徑載入：路徑中即使有連結，載入的也是核對過的那個檔案 */
        wchar_t real[1024];
        DWORD n = GetFinalPathNameByHandleW(h, real, 1024, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        HMODULE m = NULL;
        if (n && n < 1024) {
            const wchar_t *p = !wcsncmp(real, L"\\\\?\\", 4) && real[5] == L':' ? real + 4 : real;
            m = LoadLibraryExW(p, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);   /* 它的相依只從 System32 找 */
            stlog(L"loader：%ls（%ls）", p, m ? L"已核對並載入" : L"載入失敗");
        }
        CloseHandle(h);
        if (m) return m;
    }
    return NULL;
}

static void init_webview(void)
{
    wchar_t udf[MAX_PATH + 64];
    if (!pick_user_data_dir(udf, MAX_PATH + 64)) {
        enter_fallback(L"內嵌網頁元件的資料夾無法寫入（%LOCALAPPDATA% 與暫存資料夾都不行）");
        return;
    }
    HMODULE ld = g_loader_arg[0] ? LoadLibraryExW(g_loader_arg, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : load_embedded_loader();
    if (!ld) {
        enter_fallback(L"無法準備內嵌網頁元件：WebView2Loader.dll 無法寫到 %LOCALAPPDATA%\\BlueScreenSavior 或暫存資料夾，"
                       L"或被防毒軟體阻擋。這不是缺少 WebView2 Runtime");
        return;
    }
    PFN_GetVer getver = (PFN_GetVer)(void *)GetProcAddress(ld, "GetAvailableCoreWebView2BrowserVersionString");
    PFN_CreateEnv create = (PFN_CreateEnv)(void *)GetProcAddress(ld, "CreateCoreWebView2EnvironmentWithOptions");
    if (!getver || !create) { enter_fallback(L"WebView2Loader.dll 版本不符"); return; }
    LPWSTR ver = NULL;
    HRESULT hr = getver(NULL, &ver);
    if (FAILED(hr) || !ver) {
        wchar_t w[160];
        g_fb_need_runtime = 1;
        swprintf(w, 160, L"這台電腦沒有安裝 Microsoft Edge WebView2 Runtime（0x%08lx）", (unsigned long)hr);
        enter_fallback(w);
        return;
    }
    stlog(L"WebView2 Runtime %ls，使用者資料夾 %ls", ver, udf);
    CoTaskMemFree(ver);
    hr = create(NULL, udf, NULL, &Env_obj);
    if (FAILED(hr)) {
        wchar_t w[160];
        swprintf(w, 160, L"無法啟動內嵌網頁元件（0x%08lx）", (unsigned long)hr);
        enter_fallback(w);
    }
}

/* ---------------- 退路：原生簡易視窗 ---------------- */

static wchar_t *help_text(void);

static void show_fallback_text(void)
{
    if (!g_fb_text) return;
    if (g_fb_help) {
        wchar_t *h = help_text();
        SetWindowTextW(g_fb_text, h ? h : L"");
        free(h);
        return;
    }
    wchar_t text[6144];
    const wchar_t *body;
    if (g_busy) body = L"正在分析…";
    else if (!g_result) body = L"";
    else if (g_result->rc == RUN_OK) body = g_result->summary;
    else if (g_result->rc == RUN_NO_DATA_SYSTEM) {
        body = L"沒有可分析的資料：系統 Minidump 資料夾的 dump 讀不到（或沒有 dump），Windows 事件紀錄也沒有藍屏紀錄。\r\n"
               L"可以這樣做：\r\n"
               L"  1. 按上方「以系統管理員身分重新啟動」\r\n"
               L"  2. 把 C:\\Windows\\Minidump 的 .dmp 複製到其他資料夾，再按「選擇資料夾…」";
    } else if (g_result->rc == RES_RULES_FAIL) body = L"無法載入內嵌的規則資料，無法診斷。程式檔案可能不完整，請重新下載。";
    else body = L"沒有可分析的 dump，不產生報告。";
    swprintf(text, 6144,
             L"這台電腦無法使用內嵌網頁元件，改用簡易畫面。\r\n原因：%ls\r\n\r\n%ls\r\n\r\n"
             L"完整報告（時間軸、每次當機、設定明細）：按下方「用瀏覽器開啟完整報告」。\r\n"
             L"設定紀錄與補登藍屏：內嵌網頁元件可以使用後才能在這裡編輯。\r\n%ls",
             g_fallback_reason, body,
             g_fb_need_runtime ? L"\r\n要使用全部功能：按下方「下載 WebView2 Runtime」開啟微軟官方網頁，安裝 Evergreen 版本，再重新開啟本程式。"
                                 L"本程式不會自動下載或安裝任何東西。" : L"");
    SetWindowTextW(g_fb_text, text);
}

static void enter_fallback(const wchar_t *why)
{
    if (g_fallback) return;
    g_fallback = 1;
    swprintf(g_fallback_reason, 512, L"%ls", why);
    stlog(L"退路：%ls", why);
    if (g_ctrl) { ICoreWebView2Controller_Close(g_ctrl); ICoreWebView2Controller_Release(g_ctrl); g_ctrl = NULL; g_wv = NULL; }
    g_fb_text = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                0, 0, 10, 10, g_hwnd, NULL, g_inst, NULL);
    g_fb_open = mkbtn(L"用瀏覽器開啟完整報告", ID_OPEN_BROWSER);
    g_fb_runtime = mkbtn(L"下載 WebView2 Runtime", ID_GET_RUNTIME);
    g_fb_data = mkbtn(L"開啟資料資料夾", ID_OPEN_DATA);
    g_view = VIEW_REPORT;
    SetWindowTextW(g_btn_help, L"說明");
    update_font();
    set_busy(g_busy);
    layout();
    show_fallback_text();
    if (g_selftest && !g_busy && g_result) SetTimer(g_hwnd, TIMER_SELFTEST, 800, NULL);
}

/* ---------------- 動作 ---------------- */

static void notify_settings_busy(void);

static void start_analysis(const char *target, int user_pick)
{
    if (g_busy) {
        stlog(L"重複按「重新診斷」：分析進行中，忽略");
        g_st_rerun_ignored = 1;
        return;
    }
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    j->target = target ? _strdup(target) : NULL;
    j->user_pick = user_pick;
    set_busy(1);
    wchar_t st[400];
    wchar_t *tw = target ? u8_to_wide(target) : NULL;
    swprintf(st, 400, L"正在分析：%ls", tw ? tw : L"系統 Minidump 資料夾");
    set_status(st);
    free(tw);
    set_page(info_page("正在分析…", "<div class=\"box\">正在讀取 dump 與 Windows 事件紀錄，請稍候。</div>"));
    HANDLE h = CreateThread(NULL, 0, worker, j, 0, NULL);
    if (!h) { free(j->target); free(j); set_busy(0); set_status(L"無法啟動分析"); notify_settings_busy(); return; }
    CloseHandle(h);
    notify_settings_busy();
    if (g_selftest && g_st_rerun_ignored < 0) {
        g_st_rerun_ignored = 0;
        SendMessageW(g_hwnd, WM_COMMAND, MAKEWPARAM(ID_RERUN, BN_CLICKED), (LPARAM)g_btn_rerun);   /* 驗證重複按 */
    }
}

static wchar_t *no_data_page(int rc)
{
    if (rc == RUN_NO_DATA_SYSTEM)
        return info_page("沒有可分析的資料",
                         "<div class=\"box\">系統 Minidump 資料夾的 dump 讀不到（或沒有 dump），Windows 事件紀錄也沒有藍屏紀錄，"
                         "所以這次沒有診斷結論。</div><p>可以這樣做：</p><ol>"
                         "<li>按上方「以系統管理員身分重新啟動」，讀取系統 Minidump 資料夾的 dump。</li>"
                         "<li>把 <code>C:\\Windows\\Minidump</code> 的 .dmp 複製到其他資料夾，再按「選擇資料夾…」分析它。</li>"
                         "<li>記得或拍下了藍屏畫面：按上方「補登藍屏」，把停止代碼與日期填進去，也可以診斷。</li></ol>");
    if (rc == RUN_NO_MINIDUMP_DIR)
        return info_page("沒有可分析的資料", "<div class=\"box\">找不到系統的 Minidump 資料夾。</div>"
                                            "<p>可以把 dump 複製到其他資料夾，再按「選擇資料夾…」分析它。</p>");
    if (rc == RES_RULES_FAIL)
        return info_page("無法診斷", "<div class=\"box\">無法載入內嵌的規則資料：程式檔案可能不完整，請重新下載。</div>");
    if (rc == RES_REPORT_FAIL)
        return info_page("無法診斷", "<div class=\"box\">報告格式檢查失敗（程式錯誤），沒有顯示報告。</div>");
    return info_page("沒有可分析的資料", "<div class=\"box\">這個來源沒有可分析的 dump，不產生報告。</div>"
                                        "<p>請按「選擇資料夾…」選擇含有 .dmp 檔的資料夾，或按「重新診斷」。</p>");
}

static void show_result(void)
{
    Result *r = g_result;
    g_bar_visible = r && r->rc == RUN_OK && r->event_only;
    wchar_t st[512];
    if (r && r->rc == RUN_OK) {
        swprintf(st, 512, L"分析完成：%ls　（%ls）", r->source, g_is_admin ? L"系統管理員權限" : L"一般權限");
        set_status(st);
        wchar_t *w = u8w(r->html.p);
        set_page(w);
    } else {
        set_status(r && r->rc == RES_RULES_FAIL ? L"無法載入規則資料" : L"沒有可分析的資料");
        set_page(no_data_page(r ? r->rc : RUN_NO_DATA));
    }
    layout();
}

static void on_done(Job *j, Result *r)
{
    int keep_previous = j->user_pick && r && r->rc == RUN_NO_DATA && g_result;
    set_busy(0);
    if (keep_previous) {
        /* 選擇的資料夾沒有 dump：保留目前畫面與來源 */
        result_free(r);
        free(g_target); g_target = g_prev_target; g_prev_target = NULL;
        free(g_target_w); g_target_w = g_prev_target_w; g_prev_target_w = NULL;
        show_result();
        set_busy(0);
        MessageBoxW(g_hwnd, L"這個資料夾沒有可分析的 dump（.dmp 檔），保留目前的畫面。", APP_TITLE, MB_OK | MB_ICONINFORMATION);
    } else {
        result_free(g_result);
        g_result = r;
        free(g_prev_target); g_prev_target = NULL;
        free(g_prev_target_w); g_prev_target_w = NULL;
        show_result();
        set_busy(0);
    }
    free(j->target);
    free(j);
    notify_settings_busy();
    if (g_fallback) show_fallback_text();
    stlog(L"分析完成：rc=%d，純事件紀錄=%d，報告 %u 位元組", g_result ? g_result->rc : -1,
          g_result ? g_result->event_only : 0, g_result ? (unsigned)g_result->html.len : 0);
    if (g_selftest && g_fallback) SetTimer(g_hwnd, TIMER_SELFTEST, 800, NULL);
    if (g_selftest && !g_fallback && g_result && g_result->rc != RUN_OK) SetTimer(g_hwnd, TIMER_SELFTEST, 1500, NULL);
}

static int pick_folder(wchar_t *out, size_t outsz, const wchar_t *title)
{
    IFileOpenDialog *dlg = NULL;
    int ok = 0;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dlg)))
        return 0;
    DWORD opt = 0;
    IFileOpenDialog_GetOptions(dlg, &opt);
    IFileOpenDialog_SetOptions(dlg, opt | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IFileOpenDialog_SetTitle(dlg, title);
    if (SUCCEEDED(IFileOpenDialog_Show(dlg, g_hwnd))) {
        IShellItem *it = NULL;
        if (SUCCEEDED(IFileOpenDialog_GetResult(dlg, &it)) && it) {
            LPWSTR p = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p)) && p) {
                swprintf(out, outsz, L"%ls", p);
                CoTaskMemFree(p);
                ok = 1;
            }
            IShellItem_Release(it);
        }
    }
    IFileOpenDialog_Release(dlg);
    return ok;
}

static void on_choose_folder(void)
{
    wchar_t dir[MAX_PATH];
    if (!pick_folder(dir, MAX_PATH, L"選擇含有 dump（.dmp）的資料夾")) return;
    char *u = u8_from_wide(dir);
    if (!u) return;
    free(g_prev_target); g_prev_target = g_target;
    free(g_prev_target_w); g_prev_target_w = g_target_w;
    g_target = u;
    g_target_w = _wcsdup(dir);
    start_analysis(g_target, 1);
}

static void open_folder_select(const wchar_t *file)
{
    if (g_selftest) { stlog(L"匯出：已寫出 %ls（測試模式不開資料夾）", file); return; }
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(file);
    if (pidl) {
        SHOpenFolderAndSelectItems(pidl, 0, NULL, 0);
        ILFree(pidl);
    }
}

/* 預設的匯出位置，給使用者看的文字 */
static void reports_where(wchar_t *out, size_t outsz)
{
    if (!default_reports_dir(0, out, outsz)) swprintf(out, outsz, L"「文件」下的 BSOD-Reports");
}

static void on_export(int cmd)
{
    if (!g_result || g_result->rc != RUN_OK) return;
    int anon = cmd == ID_EXP_DEFAULT_ANON || cmd == ID_EXP_OTHER_ANON;
    const SBuf *hb = anon ? &g_result->html_anon : &g_result->html;
    WCHAR html[MAX_PATH + 16], txt[MAX_PATH + 16];
    int rc;
    wchar_t where[MAX_PATH + 64];
    if (cmd == ID_EXP_OTHER || cmd == ID_EXP_OTHER_ANON) {
        wchar_t dir[MAX_PATH];
        if (!pick_folder(dir, MAX_PATH, L"選擇報告要存放的資料夾")) return;
        swprintf(where, MAX_PATH + 64, L"%ls", dir);
        rc = write_reports_to(dir, hb, &g_result->txt, html, txt, MAX_PATH + 16, NULL);
    } else {
        reports_where(where, MAX_PATH + 64);
        rc = save_reports_default(hb, &g_result->txt, html, txt, MAX_PATH + 16);
    }
    if (rc) {
        wchar_t msg[MAX_PATH + 160];
        swprintf(msg, MAX_PATH + 160, L"無法寫入報告檔案（%ls）。沒有留下不完整的檔案。請改用「另存到其他資料夾…」。", where);
        MessageBoxW(g_hwnd, msg, APP_TITLE, MB_OK | MB_ICONWARNING);
        return;
    }
    wchar_t st[MAX_PATH + 64];
    swprintf(st, MAX_PATH + 64, L"已匯出：%ls", html);
    set_status(st);
    open_folder_select(html);
}

static void show_export_menu(void)
{
    HMENU m = CreatePopupMenu();
    wchar_t where[MAX_PATH + 64], item[MAX_PATH * 2 + 256];
    reports_where(where, MAX_PATH + 64);
    size_t o = (size_t)swprintf(item, MAX_PATH * 2 + 256, L"匯出到預設位置（");
    for (const wchar_t *p = where; *p; p++) {   /* 選單中 & 是快速鍵標記，要寫成 && */
        if (*p == L'&') item[o++] = L'&';
        item[o++] = *p;
    }
    wcscpy(item + o, L"）");
    AppendMenuW(m, MF_STRING, ID_EXP_DEFAULT, item);
    AppendMenuW(m, MF_STRING, ID_EXP_DEFAULT_ANON, L"匯出到預設位置，完整報告也去識別化");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_EXP_OTHER, L"另存到其他資料夾…");
    AppendMenuW(m, MF_STRING, ID_EXP_OTHER_ANON, L"另存到其他資料夾，完整報告也去識別化…");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"（論壇貼文版 .txt 一律去識別化）");
    RECT r;
    GetWindowRect(g_btn_export, &r);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, r.left, r.bottom, 0, g_hwnd, NULL);
    DestroyMenu(m);
    if (cmd) on_export(cmd);
}

static void settings_path(char *out, size_t outsz);

/* 以系統管理員身分重新啟動自己：成功才關閉；取消 UAC 時保留視窗 */
static void on_restart_admin(void)
{
    wchar_t exe[MAX_PATH], params[MAX_PATH * 4] = L"";
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) return;
    size_t o = 0;
    if (g_target_w) {   /* D:\ 這類結尾的反斜線要重複，否則會把後面的引號跳脫掉 */
        size_t n = wcslen(g_target_w);
        o += (size_t)swprintf(params + o, MAX_PATH * 4 - o, L"\"%ls%ls\" ", g_target_w, n && g_target_w[n - 1] == L'\\' ? L"\\" : L"");
    }
    /* 一律傳遞實際使用的路徑：以另一個管理員帳號提升權限時，%LOCALAPPDATA% 會變成那個帳號的 */
    char set[U8_PATH_MAX], cra[U8_PATH_MAX];
    settings_path(set, sizeof set);
    crashes_path(cra, sizeof cra);
    data_dir_prepare(set);
    const char *opt[2] = { "--settings", "--crashes" }, *val[2] = { set, cra };
    for (int i = 0; i < 2; i++) {
        wchar_t *v = u8w(val[i]), full[MAX_PATH];
        DWORD n = v ? GetFullPathNameW(v, MAX_PATH, full, NULL) : 0;
        if (n && n < MAX_PATH) o += (size_t)swprintf(params + o, MAX_PATH * 4 - o, L"%hs \"%ls\" ", opt[i], full);
        free(v);
    }
    if (g_no_user_crashes) o += (size_t)swprintf(params + o, MAX_PATH * 4 - o, L"--no-user-crashes ");
    if (g_no_events) swprintf(params + o, MAX_PATH * 4 - o, L"--no-events");
    if (g_selftest) { stlog(L"重新啟動的參數（測試模式不實際提升權限）：%ls", params); return; }
    SHELLEXECUTEINFOW si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.hwnd = g_hwnd;
    si.lpVerb = L"runas";
    si.lpFile = exe;
    si.lpParameters = params;
    si.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&si)) {
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        return;
    }
    DWORD e = GetLastError();
    set_status(L"未取得系統管理員權限");
    MessageBoxW(g_hwnd, e == ERROR_CANCELLED ? L"未取得系統管理員權限（已取消）。目前的畫面保留不變。"
                                             : L"未取得系統管理員權限，無法重新啟動。目前的畫面保留不變。",
                APP_TITLE, MB_OK | MB_ICONINFORMATION);
}

static void on_open_browser(void)
{
    if (!g_result || g_result->rc != RUN_OK) return;
    WCHAR html[MAX_PATH + 16], txt[MAX_PATH + 16];
    if (save_reports_default(&g_result->html, &g_result->txt, html, txt, MAX_PATH + 16)) {
        MessageBoxW(g_hwnd, L"無法寫入報告檔案（預設的資料夾都無法寫入）。請改用「匯出報告…」另存到其他資料夾。",
                    APP_TITLE, MB_OK | MB_ICONWARNING);
        return;
    }
    if (g_selftest) { stlog(L"退路：已寫出報告 %ls（測試模式不開瀏覽器）", html); return; }
    ShellExecuteW(g_hwnd, L"open", html, NULL, NULL, SW_SHOWNORMAL);
}

/* ---------------- 驗證用截圖 ---------------- */

static void save_native_shot(void)
{
    RECT rc;
    GetWindowRect(g_hwnd, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HDC sdc = GetDC(NULL), mdc = CreateCompatibleDC(sdc);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(mdc, bmp);
    /* 只擷取本視窗（不從螢幕複製，避免拍到擋在前面的其他視窗）。WebView2 區域在此為黑色，
     * 網頁內容另用 CapturePreview 存成 -web.png。 */
    BOOL ok = PrintWindow(g_hwnd, mdc, 0);
    GdiFlush();
    int stride = (w * 3 + 3) & ~3;
    FILE *fp = _wfopen(g_shot, L"wb");
    if (fp) {
        BITMAPFILEHEADER fh;
        memset(&fh, 0, sizeof fh);
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader;
        fh.bfSize = fh.bfOffBits + (DWORD)(stride * h);
        fwrite(&fh, sizeof fh, 1, fp);
        fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, fp);
        fwrite(bits, (size_t)(stride * h), 1, fp);
        fclose(fp);
    }
    SelectObject(mdc, old);
    DeleteObject(bmp);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);
    stlog(L"截圖（視窗）：%dx%d，PrintWindow=%d", w, h, ok);
}

static IStream *g_cap_stream;
static void (*g_cap_after)(void);   /* 網頁截圖完成後要做的事 */

static void selftest_close(void)
{
    stlog(L"檢查：重複按重新診斷被忽略=%ls；版面量測=%ls；外部連結攔截=%ls；新視窗攔截=%ls；退路=%d",
          g_st_rerun_ignored == 1 ? L"是" : L"否", g_st_metrics ? L"有" : L"無",
          g_st_link ? L"是" : L"否", g_st_newwin ? L"是" : L"否", g_fallback);
    PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

HANDLER_BASE(Cap, ICoreWebView2CapturePreviewCompletedHandler)
static HRESULT STDMETHODCALLTYPE Cap_Invoke(ICoreWebView2CapturePreviewCompletedHandler *This, HRESULT hr)
{
    (void)This;
    if (g_cap_stream) { IStream_Release(g_cap_stream); g_cap_stream = NULL; }
    stlog(L"截圖（網頁內容）：hr=0x%08lx", (unsigned long)hr);
    if (g_cap_after) g_cap_after();
    return S_OK;
}
static ICoreWebView2CapturePreviewCompletedHandlerVtbl Cap_vt = { Cap_QI, Cap_AddRef, Cap_Release, Cap_Invoke };
static ICoreWebView2CapturePreviewCompletedHandler Cap_obj = { &Cap_vt };

/* 網頁內容截圖到 <--shot><suffix>；完成（或無法截圖）後呼叫 after */
static void capture_web(const wchar_t *suffix, void (*after)(void))
{
    wchar_t web[MAX_PATH + 32];
    swprintf(web, MAX_PATH + 32, L"%ls%ls", g_shot, suffix);
    g_cap_after = after;
    if (g_shot[0] && g_wv &&
        SUCCEEDED(SHCreateStreamOnFileEx(web, STGM_CREATE | STGM_WRITE, FILE_ATTRIBUTE_NORMAL, TRUE, NULL, &g_cap_stream)) &&
        SUCCEEDED(ICoreWebView2_CapturePreview(g_wv, COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, g_cap_stream, &Cap_obj)))
        return;
    if (g_cap_stream) { IStream_Release(g_cap_stream); g_cap_stream = NULL; }
    if (after) after();
}

/* 報告頁的藍屏重建預覽：先點報告上方的連結，擷取跳到的位置（只有最近一次展開），再展開最後兩筆擷取一次 */
static int g_shot_step;
static void shot_rebuilt(void)
{
    static const wchar_t *const js[2] = {
        L"var a=document.querySelector('a[href=\"#rebuilt\"]');if(a)a.click();"
        L"setTimeout(function(){var h=document.getElementById('rebuilt');window.chrome.webview.postMessage({type:'jump',link:!!a,"
        L"scrollY:Math.round(window.scrollY),headingTop:h?Math.round(h.getBoundingClientRect().top):null,"
        L"total:document.querySelectorAll('details.rebuilt').length,open:document.querySelectorAll('details.rebuilt[open]').length});},200);",
        L"var d=document.querySelectorAll('details.rebuilt');for(var i=Math.max(0,d.length-2);i<d.length;i++)d[i].open=true;"
        L"if(d.length)d[Math.max(0,d.length-2)].scrollIntoView();",
    };
    if (g_shot_step >= 2 || g_view != VIEW_REPORT || !g_result || g_result->rc != RUN_OK) { selftest_close(); return; }
    ICoreWebView2_ExecuteScript(g_wv, js[g_shot_step], NULL);
    SetTimer(g_hwnd, TIMER_SHOT, 500, NULL);   /* 等畫面更新後再擷取 */
}

static void selftest_finish(void)
{
    if (g_st_done) return;
    g_st_done = 1;
    if (g_st_export && g_result && g_result->rc == RUN_OK) {   /* 會寫到預設位置 */
        if (g_fallback) on_open_browser();
        else { on_export(ID_EXP_DEFAULT); on_export(ID_EXP_DEFAULT_ANON); }
    }
    if (g_shot[0]) {
        save_native_shot();
        capture_web(L"-web.png", g_wv ? shot_rebuilt : selftest_close);   /* 完成後關閉 */
        return;
    }
    selftest_close();
}

/* ---------------- 設定紀錄頁（階段 2） ---------------- */

/* 設定紀錄的路徑：--settings，否則預設位置（和 diagnose.exe 相同） */
static void settings_path(char *out, size_t outsz)
{
    if (g_settings_arg[0]) snprintf(out, outsz, "%s", g_settings_arg);
    else default_settings_path(out, outsz);
}

/* 設定檔所在資料夾可以寫入（只會建立預設的 BlueScreenSavior 資料夾） */
static int settings_dir_writable(const char *path)
{
    data_dir_prepare(path);
    wchar_t *w = u8_to_wide(path), probe[MAX_PATH + 64];
    if (!w) return 0;
    wchar_t dir[MAX_PATH];
    swprintf(dir, MAX_PATH, L"%ls", w);
    free(w);
    for (wchar_t *p = dir; *p; p++) if (*p == L'/') *p = L'\\';   /* PathRemoveFileSpec 只認得反斜線 */
    PathRemoveFileSpecW(dir);
    if (!dir[0]) swprintf(dir, MAX_PATH, L".");
    if (!PathIsDirectoryW(dir)) return 0;
    swprintf(probe, MAX_PATH + 64, L"%ls\\bss-write-test-%lu.tmp", dir, (unsigned long)GetCurrentProcessId());
    HANDLE h = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
}

static char *load_resource_text(int id)
{
    size_t n;
    const char *p = resource_data(id, &n);
    if (!p) return NULL;
    char *s = malloc(n + 1);
    if (s) { memcpy(s, p, n); s[n] = 0; }
    return s;
}

/* 設定頁、補登頁或說明頁：html 中的 CSS、JS 預留位置換成資源內容（共用同一份 CSS） */
static wchar_t *build_page(int html_id, int js_id)
{
    char *html = load_resource_text(html_id), *css = load_resource_text(RES_SETTINGS_CSS),
         *js = load_resource_text(js_id);
    wchar_t *out = NULL;
    char *c = html ? strstr(html, "/*@CSS@*/") : NULL, *j = html ? strstr(html, "/*@JS@*/") : NULL;
    if (html && css && js && c && j && c < j) {
        SBuf b;
        sb_init(&b);
        sb_putn(&b, html, (size_t)(c - html));
        sb_puts(&b, css);
        sb_putn(&b, c + 9, (size_t)(j - (c + 9)));
        sb_puts(&b, js);
        sb_puts(&b, j + 8);
        if (!b.oom && b.p) out = u8w(b.p);
        sb_free(&b);
    }
    free(html);
    free(css);
    free(js);
    return out;
}

/* 報告頁：關閉 script 與訊息（報告本來就沒有 script）；設定頁與補登頁：開啟。設定在下一次導覽生效。 */
static void apply_view_settings(void)
{
    static int state = -1;   /* 只在值改變時設定 */
    BOOL on = g_view != VIEW_REPORT || g_selftest;
    ICoreWebView2Settings *st = NULL;
    if (on == state || !g_wv || FAILED(ICoreWebView2_get_Settings(g_wv, &st)) || !st) return;
    ICoreWebView2Settings_put_IsScriptEnabled(st, on);
    ICoreWebView2Settings_put_IsWebMessageEnabled(st, on);
    ICoreWebView2Settings_Release(st);
    state = on;
}

static void post_json(cJSON *o)
{
    char *u = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    wchar_t *w = u ? u8w(u) : NULL;
    if (w && g_wv && g_view != VIEW_REPORT) ICoreWebView2_PostWebMessageAsJson(g_wv, w);
    free(w);
    free(u);
}

/* 資料夾能否寫入，與無法寫入時的說明（設定頁與補登頁共用） */
static void add_writable(cJSON *o, const char *path, const char *option, const char *file)
{
    int writable = settings_dir_writable(path);
    char msg[1200];
    cJSON_AddBoolToObject(o, "writable", writable);
    if (writable) return;
    snprintf(msg, sizeof msg,
             "檔案所在的資料夾無法寫入，所以無法存檔。請把整個資料夾移到可以寫入的位置（例如「文件」或桌面）再開啟程式；"
             "或把程式旁的 settings.json、crashes.json 移到 %%LOCALAPPDATA%%\\BlueScreenSavior\\；"
             "也可以用 %s 指定其他位置的 %s。", option, file);
    cJSON_AddStringToObject(o, "unwritable", msg);
}

static void send_settings_data(const char *notice)
{
    char path[U8_PATH_MAX];
    settings_path(path, sizeof path);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "data");
    cJSON_AddItemToObject(o, "fields", settings_fields_json());
    cJSON *view = settings_view_json(path);
    cJSON_AddItemToObject(o, "view", view);
    cJSON_AddStringToObject(o, "path", path);
    cJSON_AddBoolToObject(o, "exists", cJSON_IsTrue(cJSON_GetObjectItem(view, "exists")));
    add_writable(o, path, "--settings", "settings.json");
    cJSON_AddBoolToObject(o, "busy", g_busy);
    if (notice) cJSON_AddStringToObject(o, "notice", notice);
    stlog(L"設定頁：載入資料（%d 筆快照，狀態 %hs）", cJSON_GetArraySize(cJSON_GetObjectItem(view, "snapshots")),
          cJSON_GetObjectItem(view, "status")->valuestring);
    post_json(o);
}

static void add_msg_arrays(cJSON *o, const SaveResult *r)
{
    cJSON *e = cJSON_AddArrayToObject(o, "errors"), *w = cJSON_AddArrayToObject(o, "warnings");
    for (int i = 0; i < r->msgs.nerr; i++) cJSON_AddItemToArray(e, cJSON_CreateString(r->msgs.err[i]));
    for (int i = 0; i < r->msgs.nwarn; i++) cJSON_AddItemToArray(w, cJSON_CreateString(r->msgs.warn[i]));
    cJSON_AddStringToObject(o, "err", r->err);   /* 核心的說明文字是 UTF-8 */
}

static void stlog_result(const wchar_t *what, const SaveResult *r)
{
    if (!g_selftest) return;
    stlog(L"%ls：%hs（錯誤 %d、警告 %d）", what, save_status_name(r->status), r->msgs.nerr, r->msgs.nwarn);
    for (int i = 0; i < r->msgs.nerr; i++) {
        wchar_t *w = u8w(r->msgs.err[i]);
        stlog(L"  錯誤：%ls", w ? w : L"");
        free(w);
    }
    for (int i = 0; i < r->msgs.nwarn; i++) {
        wchar_t *w = u8w(r->msgs.warn[i]);
        stlog(L"  警告：%ls", w ? w : L"");
        free(w);
    }
}

static void start_analysis(const char *target, int user_pick);

static void on_settings_save(const cJSON *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "save");
    if (g_busy) {   /* 分析中會讀設定檔：等完成再存 */
        cJSON_AddStringToObject(o, "status", "busy");
        stlog(L"設定頁存檔：分析進行中，請稍候");
        post_json(o);
        return;
    }
    char path[U8_PATH_MAX];
    settings_path(path, sizeof path);
    SaveResult r;
    settings_apply_edit(path, req, 0, &r, NULL);
    stlog_result(L"設定頁存檔", &r);
    cJSON_AddStringToObject(o, "status", save_status_name(r.status));
    add_msg_arrays(o, &r);
    post_json(o);
    if (r.status == SE_OK) {
        char notice[U8_PATH_MAX + 400];
        if (r.backup[0])
            snprintf(notice, sizeof notice, "已存檔（共 %d 筆快照）。原本的檔案備份在 %s。正在依新的設定紀錄重新診斷…", r.nsnap, r.backup);
        else
            snprintf(notice, sizeof notice, "已建立設定紀錄（共 %d 筆快照）。正在依新的設定紀錄重新診斷…", r.nsnap);
        if (g_selftest) { wchar_t *w = u8w(notice); stlog(L"%ls", w ? w : L""); free(w); }
        g_page_dirty = 0;
        send_settings_data(notice);
        start_analysis(g_target, 0);   /* 存檔後自動重新診斷 */
    }
    save_result_free(&r);
}

static void on_settings_message(const wchar_t *json)
{
    char *u = u8_from_wide(json);
    cJSON *m = u ? cJSON_Parse(u) : NULL;
    free(u);
    const cJSON *t = cJSON_GetObjectItem(m, "type");
    const char *type = cJSON_IsString(t) ? t->valuestring : "";
    if (!strcmp(type, "ready") || !strcmp(type, "reload")) {
        g_page_dirty = 0;
        send_settings_data(NULL);
    } else if (!strcmp(type, "dirty")) {
        g_page_dirty = cJSON_IsTrue(cJSON_GetObjectItem(m, "dirty"));
    } else if (!strcmp(type, "check")) {
        char path[U8_PATH_MAX];
        settings_path(path, sizeof path);
        SaveResult r;
        cJSON *preview = NULL;
        settings_apply_edit(path, cJSON_GetObjectItem(m, "req"), 1, &r, &preview);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "type", "check");
        cJSON_AddItemToObject(o, "seq", cJSON_Duplicate(cJSON_GetObjectItem(m, "seq"), 1));
        cJSON_AddStringToObject(o, "status", save_status_name(r.status));
        add_msg_arrays(o, &r);
        if (preview) cJSON_AddItemToObject(o, "preview", preview);
        post_json(o);
        save_result_free(&r);
    } else if (!strcmp(type, "co")) {   /* 每核心 CO 輸入時的摘要：只計算，不寫入 */
        const cJSON *x = cJSON_GetObjectItem(m, "text");
        cJSON *o = settings_co_summary(cJSON_IsString(x) ? x->valuestring : "", g_has_co_lim ? &g_co_mild : NULL,
                                       g_has_co_lim ? &g_co_strong : NULL);
        cJSON_AddStringToObject(o, "type", "co");
        cJSON_AddItemToObject(o, "row", cJSON_Duplicate(cJSON_GetObjectItem(m, "row"), 1));
        post_json(o);
    } else if (!strcmp(type, "save")) {
        on_settings_save(cJSON_GetObjectItem(m, "req"));
    } else if (!strcmp(type, "stlog") && g_selftest) {
        const cJSON *x = cJSON_GetObjectItem(m, "text");
        wchar_t *w = cJSON_IsString(x) ? u8w(x->valuestring) : NULL;
        stlog(L"設定頁（測試）：%ls", w ? w : L"");
        free(w);
    }
    cJSON_Delete(m);
}

/* ---------------- 補登藍屏頁 ---------------- */

/* notice：存檔結果；updated：診斷完成的說明，頁面會接在存檔結果之後（都可為 NULL） */
static void send_crashes_data(const char *notice, const char *updated)
{
    char path[U8_PATH_MAX], hash[32];
    crashes_path(path, sizeof path);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "data");
    cJSON *view = crashes_view_json(path, settings_now(0));
    cJSON_AddItemToObject(o, "view", view);
    cJSON *codes = cJSON_AddArrayToObject(o, "codes");
    for (int i = 0; i < STOP_CODE_COUNT; i++) {
        char hex[16];
        cJSON *c = cJSON_CreateObject();
        snprintf(hex, sizeof hex, "0x%02X", STOP_CODES[i].code);
        cJSON_AddStringToObject(c, "code", hex);
        cJSON_AddStringToObject(c, "name", STOP_CODES[i].name);
        cJSON_AddItemToArray(codes, c);
    }
    /* 去重結果取自最近一次診斷；檔案在那之後改過就不顯示舊的結果 */
    settings_file_hash(path, hash, sizeof hash);
    if (!g_busy && g_result && g_result->nusers && !strcmp(hash, g_result->crashes_hash)) {
        cJSON *st = cJSON_AddArrayToObject(o, "statuses");
        for (int i = 0; i < g_result->nusers; i++) {
            cJSON *c = cJSON_CreateObject();
            cJSON_AddStringToObject(c, "status", g_result->users[i].status);
            cJSON_AddStringToObject(c, "text", g_result->users[i].text);
            cJSON_AddItemToArray(st, c);
        }
    }
    cJSON_AddStringToObject(o, "path", path);
    add_writable(o, path, "--crashes", "crashes.json");
    cJSON_AddBoolToObject(o, "busy", g_busy);
    if (notice) cJSON_AddStringToObject(o, "notice", notice);
    if (updated) cJSON_AddStringToObject(o, "updated", updated);
    stlog(L"補登頁：載入資料（%d 筆，狀態 %hs）", cJSON_GetArraySize(cJSON_GetObjectItem(view, "crashes")),
          cJSON_GetObjectItem(view, "status")->valuestring);
    post_json(o);
}

static void on_crashes_save(const cJSON *req)
{
    const cJSON *act = cJSON_GetObjectItem(req, "action");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "save");
    cJSON_AddStringToObject(o, "action", cJSON_IsString(act) ? act->valuestring : "");
    if (g_busy) {   /* 分析中會讀補登檔：等完成再存 */
        cJSON_AddStringToObject(o, "status", "busy");
        post_json(o);
        return;
    }
    char path[U8_PATH_MAX];
    crashes_path(path, sizeof path);
    SaveResult r;
    crashes_apply_edit(path, req, settings_now(0), &r);
    stlog_result(L"補登頁存檔", &r);
    cJSON_AddStringToObject(o, "status", save_status_name(r.status));
    add_msg_arrays(o, &r);
    post_json(o);
    if (r.status == SE_OK) {
        char notice[U8_PATH_MAX + 400];
        snprintf(notice, sizeof notice, "已存檔（共 %d 筆補登）。%s%s%s正在重新診斷…", r.nsnap,
                 r.backup[0] ? "原本的檔案備份在 " : "", r.backup, r.backup[0] ? "。" : "");
        g_page_dirty = 0;
        start_analysis(g_target, 0);   /* 先開始診斷，清單才會標示「診斷中」而不是舊的結果 */
        send_crashes_data(notice, NULL);
    }
    save_result_free(&r);
}

static void on_crashes_message(const wchar_t *json)
{
    char *u = u8_from_wide(json);
    cJSON *m = u ? cJSON_Parse(u) : NULL;
    free(u);
    const cJSON *t = cJSON_GetObjectItem(m, "type");
    const char *type = cJSON_IsString(t) ? t->valuestring : "";
    if (!strcmp(type, "ready") || !strcmp(type, "reload")) {
        send_crashes_data(NULL, NULL);
    } else if (!strcmp(type, "dirty")) {
        g_page_dirty = cJSON_IsTrue(cJSON_GetObjectItem(m, "dirty"));
    } else if (!strcmp(type, "check")) {   /* 只驗證，不寫入 */
        const cJSON *d = cJSON_GetObjectItem(m, "draft");
        UserCrash c;
        SaveResult r;
        memset(&r, 0, sizeof r);
        r.status = crashes_draft(d, settings_now(0), &c, &r.msgs) ? SE_INVALID : SE_NEED_CONFIRM;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "type", "check");
        cJSON_AddStringToObject(o, "status", save_status_name(r.status));
        add_msg_arrays(o, &r);
        cJSON_AddItemToObject(o, "draft", cJSON_Duplicate(d, 1));
        if (r.status == SE_NEED_CONFIRM) cJSON_AddItemToObject(o, "item", crashes_item_json(&c));
        stlog_result(L"補登頁檢查", &r);
        post_json(o);
        save_result_free(&r);
    } else if (!strcmp(type, "save")) {
        on_crashes_save(cJSON_GetObjectItem(m, "req"));
    } else if (!strcmp(type, "stlog") && g_selftest) {
        const cJSON *x = cJSON_GetObjectItem(m, "text");
        wchar_t *w = cJSON_IsString(x) ? u8w(x->valuestring) : NULL;
        stlog(L"補登頁（測試）：%ls", w ? w : L"");
        free(w);
    }
    cJSON_Delete(m);
}

/* 分析狀態告訴設定頁與補登頁（分析中不能存檔；完成時附上新的結論） */
static void notify_settings_busy(void)
{
    if (g_view == VIEW_REPORT || !g_wv) return;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "busy");
    cJSON_AddBoolToObject(o, "busy", g_busy);
    if (!g_busy && g_result) {
        char *line = NULL;
        if (g_result->rc == RUN_OK) {
            wchar_t first[1024];
            swprintf(first, 1024, L"%ls", g_result->summary);
            wchar_t *nl = wcsstr(first, L"\r\n");
            if (nl) *nl = 0;
            line = u8_from_wide(first);
        }
        char text[1400];
        snprintf(text, sizeof text, "診斷已依目前的%s更新。%s%s按上方「返回診斷報告」查看完整報告。",
                 g_view == VIEW_CRASHES ? "補登" : "設定紀錄",
                 line ? line : "沒有可分析的資料。", line ? "。" : "");
        free(line);
        if (g_view == VIEW_CRASHES) {   /* 補登頁：連同新的去重結果一起更新 */
            cJSON_Delete(o);
            send_crashes_data(NULL, text);
            return;
        }
        cJSON_AddStringToObject(o, "text", text);
    }
    post_json(o);
}

/* 切換畫面。離開有未存檔內容的設定頁或補登頁前先確認。傳回 0 表示使用者取消。 */
static int confirm_discard_settings(void)
{
    if (g_view == VIEW_REPORT || !g_page_dirty || g_selftest) return 1;
    return MessageBoxW(g_hwnd, g_view == VIEW_SETTINGS ? L"設定紀錄有未存檔的變更。要放棄這些變更嗎？"
                                                       : L"補登的內容還沒有存檔。要放棄嗎？", APP_TITLE,
                       MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}

static void show_view(int view)
{
    if (g_fallback) {   /* 簡易視窗只有診斷結果與說明 */
        g_fb_help = view == VIEW_HELP && !g_fb_help;
        SetWindowTextW(g_btn_help, g_fb_help ? L"返回結果" : L"說明");
        layout();
        show_fallback_text();
        return;
    }
    if (view == g_view || !g_wv) return;
    if (!confirm_discard_settings()) return;
    if (view == VIEW_SETTINGS && !g_settings_page) {
        g_settings_page = build_page(RES_SETTINGS_HTML, RES_SETTINGS_JS);
        if (!g_settings_page) { MessageBoxW(g_hwnd, L"無法載入設定紀錄頁（程式資源損壞）。", APP_TITLE, MB_OK | MB_ICONWARNING); return; }
    }
    if (view == VIEW_CRASHES && !g_crashes_page) {
        g_crashes_page = build_page(RES_CRASHES_HTML, RES_CRASHES_JS);
        if (!g_crashes_page) { MessageBoxW(g_hwnd, L"無法載入補登藍屏頁（程式資源損壞）。", APP_TITLE, MB_OK | MB_ICONWARNING); return; }
    }
    if (view == VIEW_HELP && !g_help_page) {
        g_help_page = build_page(RES_HELP_HTML, RES_HELP_JS);
        if (!g_help_page) { MessageBoxW(g_hwnd, L"無法載入說明頁（程式資源損壞）。", APP_TITLE, MB_OK | MB_ICONWARNING); return; }
    }
    g_view = view;
    g_page_dirty = 0;
    SetWindowTextW(g_btn_help, view == VIEW_HELP ? L"返回報告" : L"說明");
    SetWindowTextW(g_btn_crashes, view == VIEW_CRASHES ? L"返回診斷報告" : L"補登藍屏");
    SetWindowTextW(g_btn_settings, view == VIEW_SETTINGS ? L"返回診斷報告" : L"設定紀錄");
    stlog(L"畫面：%ls", view == VIEW_SETTINGS ? L"設定紀錄頁" : view == VIEW_CRASHES ? L"補登藍屏頁" : view == VIEW_HELP ? L"說明頁" : L"診斷報告");
    navigate_current();
}

/* ---------------- 說明 ---------------- */

static void on_open_data(void)
{
    char path[U8_PATH_MAX];
    settings_path(path, sizeof path);
    data_dir_prepare(path);
    wchar_t *w = u8w(path), dir[MAX_PATH] = L"";
    if (w) GetFullPathNameW(w, MAX_PATH, dir, NULL);
    free(w);
    PathRemoveFileSpecW(dir);
    if (g_selftest) { stlog(L"開啟資料資料夾（測試模式不實際開啟）：%ls，存在=%d", dir, PathIsDirectoryW(dir) != 0); return; }
    if ((INT_PTR)ShellExecuteW(g_hwnd, L"open", dir, NULL, NULL, SW_SHOWNORMAL) <= 32)
        MessageBoxW(g_hwnd, L"無法開啟資料資料夾；可能還沒有建立。存檔後就會建立。", APP_TITLE, MB_OK | MB_ICONINFORMATION);
}

static cJSON *help_section(cJSON *arr, const char *title, const char *const *lines)
{
    cJSON *s = cJSON_CreateObject(), *l = cJSON_AddArrayToObject(s, "lines");
    cJSON_AddStringToObject(s, "title", title);
    for (; lines && *lines; lines++) cJSON_AddItemToArray(l, cJSON_CreateString(*lines));
    cJSON_AddItemToArray(arr, s);
    return s;
}

/* 說明的內容：說明頁與簡易視窗共用 */
static cJSON *help_json(void)
{
    char dir[U8_PATH_MAX], set[U8_PATH_MAX], cra[U8_PATH_MAX], a[U8_PATH_MAX + 64], b[U8_PATH_MAX + 64],
         c[U8_PATH_MAX + 64], d[U8_PATH_MAX + 200];
    wchar_t w[MAX_PATH + 64];
    int portable = data_dir(dir, sizeof dir);
    settings_path(set, sizeof set);
    crashes_path(cra, sizeof cra);
    snprintf(a, sizeof a, "設定紀錄：%s", set);
    snprintf(b, sizeof b, "補登的藍屏：%s", cra);
    reports_where(w, MAX_PATH + 64);
    char *u = u8_from_wide(w);
    snprintf(c, sizeof c, "匯出的報告：%s", u ? u : "");
    free(u);
    u = local_data_dir_w(w, MAX_PATH) ? u8_from_wide(w) : NULL;
    snprintf(d, sizeof d, "移除：%s%s%s", portable ? "刪除程式所在的資料夾，以及 " : "刪除 BlueScreenSavior.exe，以及 ", u ? u : "",
             portable ? "（內嵌網頁元件的快取）。" : "（設定紀錄、補登的藍屏，以及內嵌網頁元件的快取）。");
    free(u);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "data");
    cJSON *arr = cJSON_AddArrayToObject(o, "sections");
    help_section(arr, "版本", (const char *[]){ TOOL_NAME " " TOOL_VERSION, NULL });
    help_section(arr, "怎麼使用", (const char *[]){
        "開啟程式就會自動診斷。一般權限讀不到 dump，只能用 Windows 事件紀錄，信心較低；按「以系統管理員身分重新啟動」可以得到完整分析。",
        "「設定紀錄」：記錄每次改的 BIOS／超頻設定，才能判斷哪次改動後開始不穩。",
        "「補登藍屏」：報告裡找不到、但你記得或拍下畫面的藍屏，可以自己補進去。",
        "「匯出報告…」：產生完整報告，以及可以貼到論壇的去識別化文字版。",
        "「選擇資料夾…」：分析複製出來的 dump，例如別人傳來的。",
        "所有分析都在這台電腦上進行，不會上傳任何資料。", NULL });
    cJSON *s = help_section(arr, "你的資料放在哪裡", (const char *[]){ a, b, c, "這些檔案含有個人資訊，分享前請先確認。", NULL });
    cJSON_AddTrueToObject(s, "open");
    help_section(arr, "換新版與移除", (const char *[]){
        "換新版：用新的 BlueScreenSavior.exe 取代舊的，資料會保留。",
        "從舊的 zip 版換過來：把新的 BlueScreenSavior.exe 放進原本的資料夾，就會繼續使用那裡的 settings.json 與 crashes.json。",
        d, "匯出的報告不在上面的資料夾時，不會一起刪除。", NULL });
    static const struct { const char *title; int id; } LIC[] = {
        { "授權：Microsoft Edge WebView2 SDK", RES_LICENSE_WEBVIEW2 },
        { "第三方聲明：Microsoft Edge WebView2 SDK", RES_NOTICE_WEBVIEW2 },
        { "授權：cJSON", RES_LICENSE_CJSON } };
    for (size_t i = 0; i < sizeof LIC / sizeof LIC[0]; i++) {
        char *t = load_resource_text(LIC[i].id);
        cJSON_AddStringToObject(help_section(arr, LIC[i].title, NULL), "license", t ? t : "");
        free(t);
    }
    return o;
}

/* 同一份說明的純文字版（簡易視窗） */
static wchar_t *help_text(void)
{
    cJSON *o = help_json();
    const cJSON *s, *l;
    SBuf b;
    sb_init(&b);
    cJSON_ArrayForEach(s, cJSON_GetObjectItem(o, "sections")) {
        sb_puts(&b, "【");
        sb_puts(&b, cJSON_GetObjectItem(s, "title")->valuestring);
        sb_puts(&b, "】\r\n");
        cJSON_ArrayForEach(l, cJSON_GetObjectItem(s, "lines")) {
            sb_puts(&b, "・");
            sb_puts(&b, l->valuestring);
            sb_puts(&b, "\r\n");
        }
        const cJSON *lic = cJSON_GetObjectItem(s, "license");
        for (const char *p = lic ? lic->valuestring : ""; *p; p++) {   /* EDIT 控制項需要 CRLF */
            if (*p == '\r') continue;
            if (*p == '\n') sb_puts(&b, "\r\n");
            else sb_putn(&b, p, 1);
        }
        sb_puts(&b, "\r\n");
    }
    cJSON_Delete(o);
    wchar_t *w = b.oom || !b.p ? NULL : u8w(b.p);
    sb_free(&b);
    return w;
}

static void on_help_message(const wchar_t *json)
{
    if (g_selftest && wcsstr(json, L"\"stlog\"")) stlog(L"說明頁（測試）：%ls", json);
    else if (wcsstr(json, L"\"open-data\"")) on_open_data();
    else if (wcsstr(json, L"\"ready\"")) post_json(help_json());
}

/* ---- 驗證：自動操作設定頁（--selftest-settings，只對設定檔的副本使用） ---- */

static const wchar_t *SST_PRELUDE =
    L"function __set(r,id,v){var e=document.querySelector('[data-row=\"'+r+'\"][data-id=\"'+id+'\"]');"
    L"if(!e){post({type:'stlog',text:'找不到欄位 '+id});return;}e.value=v;e.dispatchEvent(new Event('input',{bubbles:true}));}"
    L"function __n(){return document.querySelectorAll('.snap').length;}"
    L"function __click(sel){var e=document.querySelector(sel);if(e&&!e.disabled){e.click();return 1;}return 0;}";

static void sst_js(const wchar_t *body)
{
    size_t n = wcslen(SST_PRELUDE) + wcslen(body) + 1;
    wchar_t *js = malloc(n * sizeof *js);
    if (!js) return;
    swprintf(js, n, L"%ls%ls", SST_PRELUDE, body);
    ICoreWebView2_ExecuteScript(g_wv, js, NULL);
    free(js);
}

static void sst_wait(UINT ms) { SetTimer(g_hwnd, TIMER_SST, ms, NULL); }
static void sst_after_capture(void) { sst_wait(200); }

static void sst_step(void)
{
    int step = ++g_sst_step;
    switch (step) {
    case 0: show_view(VIEW_SETTINGS); sst_wait(2500); break;
    case 1: capture_web(L"-s1-list.png", sst_after_capture); break;
    case 2:   /* 格式錯誤：最後一筆的 ram.freq 填 auto 後存檔 → 應被擋下 */
        sst_js(L"var n=__n()-1;__click('[data-act=edit][data-row=\"'+n+'\"]');__set(n,'ram.freq','auto');"
               L"post({type:'stlog',text:'把 #'+(n+1)+' 的 ram.freq 改成 auto 後按存檔'});__click('#btn-save');");
        sst_wait(1500);
        break;
    case 3: capture_web(L"-s2-error.png", sst_after_capture); break;
    case 4: sst_js(L"__click('#btn-discard');"); sst_wait(1500); break;
    case 5:   /* 新增：帶入上一筆，只把 boost_override 改成 0 */
        sst_js(L"__click('#btn-add');var n=__n()-1;__set(n,'label','GUI 測試：關閉 Boost Override');"
               L"__set(n,'cpu.boost_override','0');post({type:'stlog',text:'新增 #'+(n+1)+'，boost_override 改成 0'});");
        sst_wait(1500);
        break;
    case 6: capture_web(L"-s3-add.png", sst_after_capture); break;
    case 7:   /* 每核心 CO：全核也有值時要提示擇一 */
        sst_js(L"var n=__n()-1;__set(n,'cpu.co_all_core','-20');__set(n,'cpu.co_per_core','-25,-20,?,-5');"
               L"document.querySelector('[data-row=\"'+n+'\"][data-id=\"cpu.co_per_core\"]').scrollIntoView({block:'center'});"
               L"post({type:'stlog',text:'#'+(n+1)+' 同時填 co_all_core 與 co_per_core'});");
        sst_wait(1500);
        break;
    case 8:
        sst_js(L"post({type:'stlog',text:'摘要：'+document.getElementById('cosum-'+(__n()-1)).textContent});");
        capture_web(L"-s3b-co-both.png", sst_after_capture);
        break;
    case 9:
        sst_js(L"var n=__n()-1;__set(n,'cpu.co_all_core','');post({type:'stlog',text:'清空 co_all_core'});");
        sst_wait(1500);
        break;
    case 10:
        sst_js(L"post({type:'stlog',text:'摘要：'+document.getElementById('cosum-'+(__n()-1)).textContent});");
        capture_web(L"-s3c-co-ok.png", sst_after_capture);
        break;
    case 11:   /* 只記到月份：勾選、取消（還原日期）、再勾選；事件選 BIOS 更新重置 */
        sst_js(L"var n=__n()-1,q=function(id){return document.querySelector('[data-row=\"'+n+'\"][data-id=\"'+id+'\"]');};"
               L"var a=q('applied_at').value;q('month').click();var b=q('applied_at').value;q('month').click();var c=q('applied_at').value;"
               L"q('month').click();post({type:'stlog',text:'月份勾選：'+(a.length>7)+' / '+b+' / 取消後還原 '+(a===c)+' / 再勾選 '+q('applied_at').value});"
               L"q('event').value='bios_update_reset';q('event').dispatchEvent(new Event('change',{bubbles:true}));"
               L"post({type:'stlog',text:'事件提示：'+document.getElementById('evhint-'+n).textContent+'；標題：'+document.getElementById('snap-'+n).querySelector('.time').textContent});"
               L"q('applied_at').scrollIntoView({block:'center'});");
        sst_wait(1500);
        break;
    case 12: capture_web(L"-s3d-month-event.png", sst_after_capture); break;
    case 13:   /* 勾選卻填了 18 日：存檔應被擋下 */
        sst_js(L"var n=__n()-1;__set(n,'applied_at','2026-09-18');__click('#btn-save');");
        sst_wait(1500);
        break;
    case 14:
        sst_js(L"post({type:'stlog',text:'勾選又填 18 日：'+document.getElementById('msgs').textContent});");
        capture_web(L"-s3e-month-error.png", sst_after_capture);
        break;
    case 15: sst_js(L"__set(__n()-1,'applied_at','2027-01');"); sst_wait(1500); break;
    case 16: sst_js(L"post({type:'stlog',text:'改回月份後的訊息：'+document.getElementById('msgs').textContent});"); sst_wait(300); break;
    case 17: sst_js(L"__click('#btn-save');"); sst_wait(1500); break;
    case 18:
        sst_js(L"if(__click('#btn-confirm'))post({type:'stlog',text:'有提醒：按「確認並存檔」'});");
        sst_wait(6000);   /* 存檔後重新診斷 */
        break;
    case 19: capture_web(L"-s4-saved.png", sst_after_capture); break;
    case 20: sst_js(L"__click('[data-act=del][data-row=\"'+(__n()-1)+'\"]');"); sst_wait(800); break;
    case 21: capture_web(L"-s5-delete-confirm.png", sst_after_capture); break;
    case 22:   /* 先取消、再確定刪除，然後存檔 */
        sst_js(L"var a=__n();__click('#btn-del-no');var b=__n();"
               L"__click('[data-act=del][data-row=\"'+(b-1)+'\"]');__click('#btn-del-yes');var c=__n();"
               L"post({type:'stlog',text:'刪除確認：取消前 '+a+' 筆、取消後 '+b+' 筆、確定刪除後 '+c+' 筆'});"
               L"__click('#btn-save');");
        sst_wait(1500);
        break;
    case 23:
        sst_js(L"if(__click('#btn-confirm'))post({type:'stlog',text:'有提醒：按「確認並存檔」'});");
        sst_wait(6000);
        break;
    case 24: capture_web(L"-s6-deleted.png", sst_after_capture); break;
    case 25: show_view(VIEW_REPORT); sst_wait(2500); break;
    default: selftest_finish(); break;
    }
}

/* ---- 驗證：自動操作補登頁（--selftest-crashes，只對 --crashes 指定的副本使用） ---- */

static const wchar_t *CST_PRELUDE =
    L"function __s(id,v){var e=document.getElementById(id);if(e.type==='radio')e.checked=true;else e.value=v;e.dispatchEvent(new Event('input',{bubbles:true}));}"
    L"function __c(sel){var e=document.querySelector(sel);if(e&&!e.disabled){e.click();return 1;}return 0;}"
    L"function __l(t){post({type:'stlog',text:t});}"
    L"function __t(){var r=[];document.querySelectorAll('#list .snap').forEach(function(e){r.push(e.textContent);});return r.length+' 筆：'+r.join(' / ');}";

static void cst_js(const wchar_t *body)
{
    size_t n = wcslen(CST_PRELUDE) + wcslen(body) + 1;
    wchar_t *js = malloc(n * sizeof *js);
    if (!js) return;
    swprintf(js, n, L"%ls%ls", CST_PRELUDE, body);
    ICoreWebView2_ExecuteScript(g_wv, js, NULL);
    free(js);
}

static void cst_file_state(const wchar_t *what)
{
    char path[U8_PATH_MAX], hash[32];
    crashes_path(path, sizeof path);
    settings_file_hash(path, hash, sizeof hash);
    stlog(L"補登檔（%ls）：%hs", what, hash);
}

static void cst_step(void)
{
    int step = ++g_sst_step;
    switch (step) {
    case 0: cst_file_state(L"開始"); SendMessageW(g_hwnd, WM_COMMAND, MAKEWPARAM(ID_CRASHES, BN_CLICKED), (LPARAM)g_btn_crashes); sst_wait(2500); break;
    case 1: capture_web(L"-c1-empty.png", sst_after_capture); break;
    case 2: cst_js(L"__s('f-code','WHEA_UNCORECTABLE_EROR');__c('#btn-next');"); sst_wait(800); break;
    case 3: cst_js(L"__l('填錯：'+document.getElementById('confirm').textContent);"); capture_web(L"-c2-error.png", sst_after_capture); break;
    case 4:
        cst_js(L"__s('f-code','whea uncorrectable error');__s('f-date','2026-11-03');__s('f-time','20:00');__s('f-memory');"
               L"__s('f-module','example.sys');__c('#btn-next');");
        sst_wait(800);
        break;
    case 5:   /* 沒有勾選「這是這台電腦的當機」時不能存 */
        cst_js(L"__l('確認頁：'+document.getElementById('confirm').textContent);__l('沒勾選就按確認：'+(__c('#btn-save')?'有反應':'按鈕停用'));");
        capture_web(L"-c3-confirm.png", sst_after_capture);
        break;
    case 6: cst_js(L"__c('#btn-cancel');__l('取消後 '+__t());"); sst_wait(500); break;
    case 7: cst_file_state(L"取消後"); cst_js(L"__c('#btn-next');"); sst_wait(800); break;
    case 8: cst_js(L"__c('#f-mine');__l('勾選後確認：'+__c('#btn-save'));"); sst_wait(6000); break;
    case 9: cst_file_state(L"補登後"); cst_js(L"__l('補登後 '+__t());__l('表單已清空：'+(document.getElementById('f-code').value===''));"); capture_web(L"-c4-saved.png", sst_after_capture); break;
    case 10: cst_js(L"__s('f-code','0x124');__s('f-date','2026-11-03');__s('f-photo');__c('#btn-next');"); sst_wait(800); break;
    case 11: cst_js(L"__c('#f-mine');__c('#btn-save');"); sst_wait(6000); break;
    case 12: cst_js(L"__l('重複補登後 '+__t());document.getElementById('list').scrollIntoView();"); sst_wait(300); break;
    case 13: capture_web(L"-c5-duplicate.png", sst_after_capture); break;
    case 14: cst_js(L"__c('[data-del=\"2\"]');__c('#btn-del-no');__l('取消刪除後 '+document.querySelectorAll('#list .snap').length+' 筆');__c('[data-del=\"2\"]');"); sst_wait(500); break;
    case 15: capture_web(L"-c6-delete.png", sst_after_capture); break;
    case 16: cst_js(L"__c('#btn-del-yes');"); sst_wait(6000); break;
    case 17: cst_js(L"__l('刪除後 '+__t());"); save_native_shot(); sst_wait(300); break;
    case 18: show_view(VIEW_REPORT); sst_wait(2500); break;
    default: selftest_finish(); break;
    }
}

/* ---- 驗證：說明與簡易視窗的按鈕（--selftest-help） ---- */

static void hst_step(void)
{
    static wchar_t base[MAX_PATH];
    int step = ++g_sst_step;
    if (g_fallback) {   /* 診斷結果 → 下載按鈕 → 說明 → 開啟資料夾 → 返回 */
        if (step == 0) {
            wcscpy(base, g_shot);
            if (base[0]) save_native_shot();
            stlog(L"下載按鈕：%ls", IsWindowVisible(g_fb_runtime) ? L"顯示" : L"隱藏");
            if (IsWindowVisible(g_fb_runtime)) SendMessageW(g_fb_runtime, BM_CLICK, 0, 0);
            SendMessageW(g_btn_help, BM_CLICK, 0, 0);
            sst_wait(500);
        } else if (step == 1) {
            if (base[0]) { swprintf(g_shot, MAX_PATH, L"%ls-help.bmp", base); save_native_shot(); }
            stlog(L"說明文字：%d 字", GetWindowTextLengthW(g_fb_text));
            SendMessageW(g_fb_data, BM_CLICK, 0, 0);
            SendMessageW(g_btn_admin, BM_CLICK, 0, 0);
            SendMessageW(g_btn_help, BM_CLICK, 0, 0);
            stlog(L"返回後：%ls", IsWindowVisible(g_fb_open) ? L"診斷結果" : L"仍在說明");
            sst_wait(300);
        } else { g_shot[0] = 0; selftest_finish(); }
        return;
    }
    switch (step) {
    case 0: SendMessageW(g_btn_help, BM_CLICK, 0, 0); sst_wait(2500); break;
    case 1: capture_web(L"-h1-help.png", sst_after_capture); break;
    case 2:
        ICoreWebView2_ExecuteScript(g_wv, L"post({type:'stlog',text:document.getElementById('list').textContent.slice(0,1200)});"
                                          L"document.querySelectorAll('details').forEach(function(d){d.open=true;});"
                                          L"document.getElementById('btn-open').click();document.querySelector('details').scrollIntoView();", NULL);
        sst_wait(800);
        break;
    case 3: capture_web(L"-h2-license.png", sst_after_capture); break;
    case 4: SendMessageW(g_btn_help, BM_CLICK, 0, 0); sst_wait(2500); break;
    default: selftest_finish(); break;
    }
}

/* ---------------- 視窗 ---------------- */

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_SIZE:
        layout();
        return 0;
    case WM_DPICHANGED: {
        RECT *r = (RECT *)l;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        update_font();
        layout();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mi = (MINMAXINFO *)l;
        int full = GetSystemMetrics(SM_CXSCREEN);   /* 放得下工具列的所有按鈕 */
        mi->ptMinTrackSize.x = px(970) < full ? px(970) : full;
        mi->ptMinTrackSize.y = px(420);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        if ((HWND)l == g_bar_text) {
            SetBkColor((HDC)w, RGB(0xff, 0xf8, 0xc5));
            return (LRESULT)g_bar_brush;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (g_bar_visible) {
            RECT rc, bar;
            GetClientRect(h, &rc);
            SetRect(&bar, 0, toolbar_h(), rc.right, toolbar_h() + bar_h());
            FillRect(dc, &bar, g_bar_brush);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_RERUN: start_analysis(g_target, 0); return 0;
        case ID_FOLDER: if (!g_busy) on_choose_folder(); return 0;
        case ID_EXPORT: if (!g_busy) show_export_menu(); return 0;
        case ID_SETTINGS: show_view(g_view == VIEW_SETTINGS ? VIEW_REPORT : VIEW_SETTINGS); return 0;
        case ID_CRASHES: show_view(g_view == VIEW_CRASHES ? VIEW_REPORT : VIEW_CRASHES); return 0;
        case ID_HELP: show_view(g_view == VIEW_HELP ? VIEW_REPORT : VIEW_HELP); return 0;
        case ID_GET_RUNTIME: open_external(RUNTIME_URL); return 0;
        case ID_OPEN_DATA: on_open_data(); return 0;
        case ID_ADMIN:
        case ID_BAR_ADMIN: on_restart_admin(); return 0;
        case ID_OPEN_BROWSER: on_open_browser(); return 0;
        }
        break;
    case WM_APP_DONE:
        if (l) {
            const Result *nr = (const Result *)l;
            g_has_co_lim = nr->has_co_lim;
            g_co_mild = nr->co_mild;
            g_co_strong = nr->co_strong;
        }
        on_done((Job *)w, (Result *)l);
        return 0;
    case WM_TIMER:
        if (w == TIMER_SELFTEST) {
            KillTimer(h, TIMER_SELFTEST);
            if (g_st_settings && g_sst_step < 0 && g_wv) sst_step();   /* 先自動操作設定頁，最後才收尾 */
            else if (g_st_crashes && g_sst_step < 0 && g_wv) cst_step();
            else if (g_st_help && g_sst_step < 0) hst_step();
            else selftest_finish();
        } else if (w == TIMER_SST) { KillTimer(h, TIMER_SST); if (g_st_crashes) cst_step(); else if (g_st_help) hst_step(); else sst_step(); }
        else if (w == TIMER_SHOT) {
            KillTimer(h, TIMER_SHOT);
            capture_web(g_shot_step++ ? L"-rebuilt-open.png" : L"-rebuilt.png", shot_rebuilt);
        }
        else if (w == TIMER_SELFTEST_TIMEOUT) { stlog(L"逾時：60 秒內沒有完成"); selftest_finish(); }
        return 0;
    case WM_CLOSE:
        if (!confirm_discard_settings()) return 0;
        stlog(L"視窗關閉");
        if (g_ctrl) { ICoreWebView2Controller_Close(g_ctrl); ICoreWebView2Controller_Release(g_ctrl); g_ctrl = NULL; g_wv = NULL; }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static HWND mkbtn(const wchar_t *text, int id)
{
    return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, g_hwnd,
                           (HMENU)(INT_PTR)id, g_inst, NULL);
}

static void create_window(void)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = g_inst;
    wc.lpszClassName = L"BlueScreenSaviorMain";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    /* 資源 1＝assets/app.ico；大、小圖示各取對應尺寸，避免由大圖縮小而模糊 */
    wc.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                 GetSystemMetrics(SM_CYICON), 0);
    wc.hIconSm = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    if (!wc.hIcon) wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    RegisterClassExW(&wc);

    /* 預設寬度：報告本文最寬 960 CSS px，但「設定紀錄明細」表格（含 extra 原文）的最小寬度可能超過本文，
     * 而本文置中，所以視窗要比本文寬得多才不會出現水平捲軸（實測個人資料約需可視寬 1344）。
     * 不改報告 CSS（會改變 CLI 匯出的 HTML）；超過螢幕工作區時縮小。 */
    double s = GetDpiForSystem() / 96.0;
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int ww = (int)(1400 * s), wh = (int)(860 * s);
    int maxw = wa.right - wa.left, maxh = wa.bottom - wa.top;
    if (ww > maxw) ww = maxw;
    if (wh > maxh) wh = maxh;
    int x = wa.left + (maxw - ww) / 2, y = wa.top + (maxh - wh) / 2;
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, APP_TITLE, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, ww, wh,
                             NULL, NULL, g_inst, NULL);
    g_btn_rerun = mkbtn(L"重新診斷", ID_RERUN);
    g_btn_folder = mkbtn(L"選擇資料夾…", ID_FOLDER);
    g_btn_export = mkbtn(L"匯出報告…", ID_EXPORT);
    g_btn_settings = mkbtn(L"設定紀錄", ID_SETTINGS);
    g_btn_crashes = mkbtn(L"補登藍屏", ID_CRASHES);
    g_btn_help = mkbtn(L"說明", ID_HELP);
    g_btn_admin = mkbtn(L"以系統管理員身分重新啟動", ID_ADMIN);
    g_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
                               0, 0, 10, 10, g_hwnd, NULL, g_inst, NULL);
    g_bar_brush = CreateSolidBrush(RGB(0xff, 0xf8, 0xc5));
    g_bar_text = CreateWindowExW(0, L"STATIC",
                                 L"只用 Windows 事件紀錄（讀不到 dump）：無法判斷出錯模組與位元翻轉，原因排名的信心可能偏低。",
                                 WS_CHILD | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS, 0, 0, 10, 10, g_hwnd, NULL, g_inst, NULL);
    g_bar_admin = mkbtn(L"以系統管理員身分重新啟動", ID_BAR_ADMIN);
    ShowWindow(g_bar_admin, SW_HIDE);
    update_font();
    layout();
}

/* ---------------- --render-to ---------------- */

static int render_to(const wchar_t *out)
{
    Result *r = do_analysis(g_target, g_settings_arg, g_no_events);
    if (!r) return 2;
    int rc;
    if (r->rc == RUN_OK) {
        HANDLE h = CreateFileW(out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD wr = 0;
        BOOL ok = h != INVALID_HANDLE_VALUE && WriteFile(h, r->html.p, (DWORD)r->html.len, &wr, NULL) && wr == r->html.len;
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        rc = ok ? 0 : 2;
    } else {
        rc = r->rc == RES_RULES_FAIL || r->rc == RES_REPORT_FAIL ? 2 : 1;
    }
    result_free(r);
    return rc;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE hp, PWSTR cmdline, int show)
{
    (void)hp;
    (void)cmdline;
    g_inst = hi;
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const wchar_t *render = NULL, *selftest = NULL, *target_w = NULL;
    int check_loader = 0;
    for (int i = 1; argv && i < argc; i++) {
        const wchar_t *a = argv[i];
        if (!wcscmp(a, L"--render-to") && i + 1 < argc) render = argv[++i];
        else if (!wcscmp(a, L"--settings") && i + 1 < argc) swprintf(g_settings_arg_w, MAX_PATH, L"%ls", argv[++i]);
        else if (!wcscmp(a, L"--crashes") && i + 1 < argc) swprintf(g_crashes_arg_w, MAX_PATH, L"%ls", argv[++i]);
        else if (!wcscmp(a, L"--no-events")) g_no_events = 1;
        else if (!wcscmp(a, L"--no-user-crashes")) g_no_user_crashes = 1;
        else if (!wcscmp(a, L"--selftest-crashes")) g_st_crashes = 1;
        else if (!wcscmp(a, L"--selftest-help")) g_st_help = 1;
        else if (!wcscmp(a, L"--check-loader")) check_loader = 1;
        else if (!wcscmp(a, L"--selftest") && i + 1 < argc) selftest = argv[++i];
        else if (!wcscmp(a, L"--selftest-export")) g_st_export = 1;
        else if (!wcscmp(a, L"--selftest-settings")) g_st_settings = 1;
        else if (!wcscmp(a, L"--shot") && i + 1 < argc) swprintf(g_shot, MAX_PATH, L"%ls", argv[++i]);
        else if (!wcscmp(a, L"--udf") && i + 1 < argc) swprintf(g_udf_arg, MAX_PATH, L"%ls", argv[++i]);
        else if (!wcscmp(a, L"--loader") && i + 1 < argc) swprintf(g_loader_arg, MAX_PATH, L"%ls", argv[++i]);
        else if (a[0] == L'-' && a[1] == L'-') {
            if (!render)
                MessageBoxW(NULL, L"用法：BlueScreenSavior.exe [資料夾] [--settings <檔案>] [--crashes <檔案>] [--no-events] [--no-user-crashes]", APP_TITLE, MB_OK);
            return 2;
        } else target_w = a;
    }
    if (g_settings_arg_w[0]) {
        char *s = u8_from_wide(g_settings_arg_w);
        if (!s) return 2;
        snprintf(g_settings_arg, sizeof g_settings_arg, "%s", s);
        free(s);
    }
    if (g_crashes_arg_w[0]) {
        char *s = u8_from_wide(g_crashes_arg_w);
        if (!s) return 2;
        snprintf(g_crashes_arg, sizeof g_crashes_arg, "%s", s);
        free(s);
    }
    if (g_st_crashes && !g_crashes_arg[0]) return 2;   /* 自動操作只能用在指定的副本 */
    if (target_w) {
        wchar_t full[MAX_PATH];
        if (!GetFullPathNameW(target_w, MAX_PATH, full, NULL)) return 2;
        g_target = u8_from_wide(full);
        if (!g_target) return 2;
        g_target_w = _wcsdup(full);
    }
    char dd[U8_PATH_MAX];
    data_dir(dd, sizeof dd);   /* 在背景執行緒開始之前決定資料位置 */
    ju_set_embedded(embedded_rule);
    if (check_loader) return load_embedded_loader() ? 0 : 1;
    if (render) return render_to(render);

    if (selftest) g_selftest = _wfopen(selftest, L"w");
    HANDLE tok;
    TOKEN_ELEVATION el;
    DWORD len = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        if (GetTokenInformation(tok, TokenElevation, &el, sizeof el, &len)) g_is_admin = el.TokenIsElevated != 0;
        CloseHandle(tok);
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    create_window();
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    if (g_selftest) {
        SetTimer(g_hwnd, TIMER_SELFTEST_TIMEOUT, 60000, NULL);
        stlog(L"啟動：DPI %u，視窗 %ls 權限", GetDpiForWindow(g_hwnd), g_is_admin ? L"系統管理員" : L"一般");
    }
    start_analysis(g_target, 0);
    init_webview();

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_selftest) fclose(g_selftest);
    CoUninitialize();
    return 0;
}
