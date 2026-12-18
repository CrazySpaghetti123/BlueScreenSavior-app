/*
 * analysis.h — 共用分析核心：讀 dump、合併事件紀錄、整體診斷、組報告、寫報告檔。
 * diagnose.exe（命令列）與 BlueScreenSavior.exe（視窗）共用；程式碼由 diagnose.c 原樣搬出。
 */
#ifndef ANALYSIS_H
#define ANALYSIS_H

#include <windows.h>
#include <stdint.h>

#include "crashes.h"
#include "dump.h"
#include "eventlog.h"
#include "features.h"
#include "jsonutil.h"
#include "report.h"
#include "rules.h"
#include "settings.h"

/* 一次執行的分析環境（原本是 diagnose.c 的全域變數）。
 * settings_status 的初值須為 SETTINGS_MISSING。 */
typedef struct {
    FeatureTables  tab;
    RuleSet        rs;
    Settings       settings;           /* 設定紀錄（Analysis 以指標引用） */
    SettingsStatus settings_status;
    int            have_settings;      /* 設定紀錄有效且至少 1 筆快照 */
    uint64_t       now;
    int            no_events;
    EventLog       events;             /* 本機事件紀錄（Analysis 以指標引用） */
    UserCrashes    crashes;            /* 使用者補登的藍屏（Analysis 以指標引用） */
    CrashesStatus  crashes_status;     /* 初值須為 CRASHES_MISSING */
    int            no_user_crashes;    /* --no-user-crashes */
} AnalysisCtx;

/* 當機來源。只有事件紀錄的當機：facts 只有 code、params、system_time（事件時間，約略）與
 * path（當時的 dump 檔名），fs.event_only = 1。清單不假設一定有 dump 內容。 */
typedef enum { SRC_DUMP, SRC_EVENT, SRC_BOTH } CrashSource;

typedef struct {
    DumpFacts   facts;
    FeatureSet  fs;
    CrashSource src;
    int         kp41;       /* SRC_EVENT：來自 Kernel-Power 41 附帶的代碼（沒有 Event 1001） */
    int         has_whea;   /* 10 分鐘內有處理器硬體錯誤 */
    int         report;     /* SRC_EVENT：只有錯誤報告（System 紀錄與 dump 都沒有） */
    int         no_params;  /* report：來源缺參數；user：一定為 1 */
    int         user;       /* SRC_EVENT：使用者補登（dump、事件紀錄、錯誤報告都沒有） */
    int         user_memory;       /* 1 = 憑記憶，0 = 看照片 */
    int         user_no_record;    /* 事件紀錄涵蓋那段時間，卻沒有這次藍屏 */
    int         user_shutdown;     /* 那段時間有不正常關機紀錄 */
    char        user_module[UC_MODULE_MAX];
} Entry;

/* 補登資料的使用狀態 */
typedef enum {
    US_NONE,              /* 沒有補登：所有輸出和沒有這個功能時相同 */
    US_USED,
    US_DISABLED,          /* --no-user-crashes */
    US_SINGLE,            /* 只分析單一 dump 檔 */
    US_MISMATCH,          /* dump 和本機事件紀錄對不上（可能來自別台電腦） */
    US_INVALID,           /* 檔案有錯誤 */
} UserState;

/* 事件紀錄的狀態 */
typedef enum {
    EV_DISABLED,          /* --no-events，或不是資料夾診斷 */
    EV_UNAVAILABLE,       /* 讀不到 */
    EV_MISMATCH,          /* 讀得到，但和這批 dump 對不上（可能來自別台電腦） */
    EV_OK,                /* 屬於這批資料：已合併，涵蓋範圍已知 */
} EvState;

/* 觀察終點的依據（見 decide_observation_end） */
typedef enum {
    END_EVENTLOG,         /* 事件紀錄屬於這批資料，而且讀到現在 */
    END_LIVE,             /* 輸入就是系統 Minidump 資料夾 */
    END_SYS_CHECKED,      /* 系統資料夾有這批資料中最新的 dump，且沒有更新的 dump */
    END_SYS_NEWER,        /* 系統資料夾有更新的 dump：這批資料不完整 */
    END_SYS_MISMATCH,     /* 系統資料夾找不到這批資料中最新的 dump（可能來自其他電腦或已被清理） */
    END_SYS_UNAVAILABLE,  /* 列不出系統資料夾 */
} EndBasis;

#define SKIP_REPORTS 1
#define SKIP_USERS   2

/* 一次分析的所有狀態：診斷、時間軸、報告與測試執行器共用 */
typedef struct {
    Entry         **es;                 /* 依時間排序的當機清單（含只有事件紀錄的當機） */
    int             n;
    int             folder;
    const Settings *st;                 /* have_settings 時有效 */
    int             have_settings;
    SettingsStatus  st_status;
    uint64_t        now;
    int             end_known;          /* 最後一個設定期間能否算到 now */
    EndBasis        end_basis;
    int             end_newer;          /* END_SYS_NEWER 時，更新的 dump 數 */
    char            end_latest[DUMP_NAME_MAX];   /* 這批資料中最新的 dump 檔名 */
    EvState         ev_state;
    const EventLog *ev;                 /* 可為 NULL */
    uint64_t        cov_from;           /* EV_OK 時的涵蓋起點；0 = 全部涵蓋 */
    int             event_only_mode;    /* 所有當機都只有事件紀錄（純事件紀錄報告） */
    int             dumps_unreadable;   /* 讀不到的 dump 數 */
    int             is_admin;
    int             skip;               /* 計算「不含某種來源」的結果（SKIP_*）：es 已排除，硬體錯誤也照未排除前計算 */
    UserState       user_state;
    const UserCrashes *uc;              /* US_NONE 以外時有效（US_INVALID 時為空） */
    UserMatch      *um;                 /* US_USED：每筆補登的去重結果 */
    char            source[160];        /* 分析來源（不含完整路徑） */
} Analysis;

/* ---- 由 diagnose.c 搬出的函式 ---- */
int is_dir(const char *path);
int file_exists(const char *path);
int system_minidump_dir(char *out, size_t outsz);
int is_system_minidump_dir(const char *path);
char **list_files(const char *dir, const char *pattern, int *count);
void free_list(char **list, int n);
int count_event_only(Entry **es, int n);    /* 沒有 dump 內容的當機（含僅錯誤報告與使用者補登） */
int count_report_only(Entry **es, int n);
int count_user(Entry **es, int n);
int merge_events(const AnalysisCtx *c, EventLog *el, Entry ***pes, int *pn, int live);
/* 補登要不要使用；nuser 為檔案中的筆數 */
UserState decide_user_state(CrashesStatus st, int nuser, int disabled, int folder, EvState ev);
/* 去重後把計入的補登併入當機清單。el：事件紀錄屬於這批資料時提供，否則 NULL。um 至少 u->n 個。 */
void attach_user_crashes(const AnalysisCtx *c, const UserCrashes *u, EventLog *el, Entry ***pes, int *pn, UserMatch *um);
void apply_hardware_features(const AnalysisCtx *c, const EventLog *el, uint64_t first_crash, int skip, FeatureSet *hist);
uint64_t first_known_crash(Entry **es, int n);   /* 硬體錯誤範圍的起算點：第一次有 dump 或 System 紀錄的當機 */
uint64_t last_hw_reset(const EventLog *el, int skip);
int cmp_entry_time(const void *a, const void *b);
void collect_diagnosis(const AnalysisCtx *c, const Diagnosis *d, int with_advice, RepDiagnosis *out);
void build_report(const AnalysisCtx *c, Report *r, const Analysis *a, const Diagnosis *d);
void analyze_overall(const AnalysisCtx *c, const Analysis *a, FeatureSet *hist, FeatureSet *sfs, Diagnosis *d);
void free_analysis(Analysis *a);
int load_analysis(AnalysisCtx *c, Analysis *a, const char *target, int report_mode);
int write_reports_to(const WCHAR *dir, const SBuf *hb, const SBuf *tb, WCHAR *html, WCHAR *txt, size_t sz, const WCHAR *explicit_base);
void default_rules_dir(char *out, size_t outsz);
/* 報告的第 k 個預設資料夾（依序嘗試）。使用者資料在程式旁時：0 = 程式旁 reports\，1 =「文件」下的 BSOD-Reports\；
 * 否則只有 0 =「文件」下的 BSOD-Reports\。沒有時傳回 0。 */
int default_reports_dir(int k, WCHAR *out, size_t outsz);

/* ---- 給視窗程式的高階介面 ---- */

/* 載入規則與設定紀錄（rules_dir、settings_path 為 NULL 時用預設位置，見 paths.h）。
 * 傳回 0 成功；2 規則資料無法載入。*rule_errors 為規則的錯誤數（可為 NULL）。
 * crashes_path 同樣可為 NULL。設定紀錄有錯誤時不使用設定紀錄（settings_status = SETTINGS_INVALID），與命令列相同。 */
int  analysis_ctx_init(AnalysisCtx *c, const char *rules_dir, const char *settings_path, const char *crashes_path,
                       int no_events, int *rule_errors);
void analysis_ctx_free(AnalysisCtx *ctx);

typedef enum {
    RUN_OK = 0,
    RUN_NO_DATA_SYSTEM,   /* 系統 Minidump 資料夾：dump 讀不到或沒有，事件紀錄也沒有藍屏紀錄 */
    RUN_NO_DATA,          /* 其他來源：沒有可分析的 dump */
    RUN_NO_MINIDUMP_DIR,  /* 找不到系統的 Minidump 資料夾 */
} RunResult;

/* 與 diagnose.exe report 相同的流程：target 為 NULL 時分析系統 Minidump 資料夾。
 * 成功時 *out 為報告（呼叫端以 report_free 釋放）。 */
RunResult analysis_run(AnalysisCtx *ctx, const char *target, Report *out);

/* 寫到預設位置（default_reports_dir），寫不進去時改用下一個。成功傳回 0。 */
int  save_reports_default(const SBuf *hb, const SBuf *tb, WCHAR *html, WCHAR *txt, size_t sz);

#endif
