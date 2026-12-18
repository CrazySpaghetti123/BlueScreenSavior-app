/*
 * eventlog.h — 讀取 Windows 事件紀錄中的藍屏與不正常關機紀錄（一般權限即可）
 *
 * - Event 1001（Microsoft-Windows-WER-SystemErrorReporting）：重開機後記錄的藍屏，
 *   含錯誤代碼、4 個參數與當時存的 dump 路徑。dump 被清理後，這是唯一的線索。
 * - Event 41（Microsoft-Windows-Kernel-Power）與 6008（EventLog）：不正常關機，
 *   只當作時間軸的脈絡，不算成當機。例外：41 附帶錯誤代碼，而且沒有其他紀錄時，算成當機。
 * - Event 18（Microsoft-Windows-WHEA-Logger）：處理器核心的嚴重硬體錯誤。附近有藍屏時附註在
 *   那次藍屏；否則和 41／6008 合併成「硬體錯誤重開機」，不算成當機。
 * - nvlddmkm 153／13 與 Display 4101：顯示卡驅動逾時或錯誤，只顯示、不計分。
 * - Application log 的 Windows Error Reporting 1001（BlueScreen）：System 紀錄已經沒有的較早藍屏。
 *   同一份報告會重複寫入上百次，事件時間只是寫入時間，不是當機時間。
 *
 * 只解析 EventData，不解析會隨語系翻譯的訊息文字。
 */
#ifndef EVENTLOG_H
#define EVENTLOG_H

#include <stdint.h>

#define EV_NAME_MAX 64

typedef struct {
    uint64_t time;               /* UTC FILETIME：事件寫入時間（重開機之後），不是當機那一刻 */
    uint32_t code;
    uint64_t params[4];
    char     dump[EV_NAME_MAX];  /* 當時存的 dump 檔名（不含路徑），可能是空字串 */
    int      has_whea;           /* 10 分鐘內有處理器硬體錯誤 */
} EvBugcheck;

typedef enum { EV_KP41, EV_6008, EV_WHEA18 } EvShutdownKind;

typedef struct {
    uint64_t time;               /* UTC FILETIME */
    int      has41, has6008;
    uint32_t bugcheck41;         /* Event 41 的 BugcheckCode；0 = 沒有 */
    uint64_t params41[4];
    int      has_whea;           /* 有 WHEA-Logger 18：硬體錯誤重開機 */
    int      in_crash;           /* 非 0 = 屬於某次當機（merge_events 設定），不再單獨列出 */
#define IN_CRASH_REPORT 2        /* 屬於「僅錯誤報告」的當機：計算不含錯誤報告的結果時不算 */
#define IN_CRASH_USER   3        /* 屬於使用者補登的當機：計算不含補登的結果時不算 */
} EvShutdown;

/* 錯誤報告中的一次藍屏（同一個 dump 檔名只留一筆） */
typedef struct {
    uint64_t time;               /* UTC FILETIME：報告資料夾建立時間；date_only 時為當天 00:00（本地） */
    int      date_only;          /* 1 = 只知道日期（取自 dump 檔名） */
    uint32_t code;
    uint64_t params[4];
    int      has_params;         /* 0 = 來源缺參數或格式不符 */
    char     dump[EV_NAME_MAX];
} EvReport;

/* 一筆錯誤報告的原始欄位（未驗證） */
typedef struct {
    char code[32];
    char params[4][32];
    char dump[EV_NAME_MAX];      /* 找不到符合格式的檔名時為空字串 */
    char store[520];             /* 報告資料夾；只用來查建立時間，不顯示、不寫入報告 */
    char id[64];                 /* 只用來避免重複計算格式不符的筆數，不顯示 */
} EvRawReport;

/* 一波顯示卡驅動逾時或錯誤（相隔 10 分鐘內的事件合併） */
typedef struct {
    uint64_t first, last;        /* UTC FILETIME */
} EvGpuWave;

typedef struct {
    int         available;       /* 0 = 讀不到（API 失敗等），其餘欄位無意義 */
    uint64_t    oldest;          /* System log 最舊一筆事件的時間（涵蓋起點）；0 = 不限 */
    EvBugcheck *bc;              /* 依時間排序 */
    int         nbc;
    EvShutdown *sd;              /* 依時間排序；已排除藍屏造成的重開機，41 與 6008 已合併 */
    int         nsd;
    EvGpuWave  *gpu;             /* 依時間排序 */
    int         ngpu;
    EvReport   *wer;             /* 依時間排序 */
    int         nwer;
    int         wer_bad;         /* 格式不符、未採計的錯誤報告（重複寫入只算一次） */
    char      (*wer_bad_id)[64];
    int         wer_failed;      /* 1 = 讀不到錯誤報告（其他資料仍可用） */
    int         extra_failed;    /* 1 = 硬體錯誤或顯示卡事件查詢失敗（其他資料仍可用） */
    char        err[128];
} EventLog;

/* 讀取本機 System log。失敗時 el->available = 0，並在 el->err 說明；不會中止程式。 */
void eventlog_read(EventLog *el);

/* 加入一筆藍屏紀錄（測試用，以及 eventlog_read 內部使用）。成功傳回 0。 */
int  eventlog_add_bugcheck(EventLog *el, const EvBugcheck *b);
int  eventlog_add_shutdown(EventLog *el, uint64_t time, EvShutdownKind kind, uint32_t bugcheck41, const uint64_t params41[4]);
int  eventlog_add_gpu(EventLog *el, uint64_t time);

/* 加入一筆錯誤報告。folder_time 為報告資料夾的建立時間，0 = 查不到。重複的檔名略過。 */
void eventlog_add_report(EventLog *el, const EvRawReport *raw, uint64_t folder_time);

/* 解析錯誤報告的事件 XML；不是 BlueScreen 報告時傳回 0 */
int  eventlog_parse_report(const char *xml, EvRawReport *out);

/* 報告資料夾是否位於本機的 <program_data>\Microsoft\Windows\WER\ 之下；其他路徑一律不存取 */
int  eventlog_report_path_ok(const char *store, const char *program_data);

/* 排序，並把不正常關機中屬於藍屏重開機的部分去掉、相近的 41／6008／WHEA 18 與顯示卡事件合併。 */
void eventlog_finish(EventLog *el);

/* a、b 是否相差 10 分鐘以內 */
int  eventlog_near(uint64_t a, uint64_t b);

void eventlog_free(EventLog *el);

/* 解析 Event 1001 的 param1，例如 "0x00000050 (0xfffff9..., 0x0000000000000010, ...)"。成功傳回 1。 */
int  eventlog_parse_bugcheck(const char *s, uint32_t *code, uint64_t params[4]);

#endif
