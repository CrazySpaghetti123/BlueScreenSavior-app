/*
 * report.h — 報告模型與輸出器
 *
 * 診斷結果先組成一份 Report（diagnose.c 的 build_report），再交給三種輸出器：
 *   - 終端機（report_console_*）：重現原本的終端機輸出
 *   - 自包含 HTML（report_write_html）：完整報告
 *   - 純文字（report_write_text）：論壇貼文版，一律去識別化
 * 同一份資料產生所有輸出，結論、證據、提醒不會各說各話。
 *
 * 隱私：Report 只存放檔名，不存完整路徑、電腦名稱或使用者名稱。快照的 label、note、extra、
 * bios_version 是自由文字，輸出器在去識別化時一律不輸出（白名單）。
 */
#ifndef REPORT_H
#define REPORT_H

#include <stddef.h>
#include <stdint.h>

/* ---------------- 字串緩衝區 ---------------- */

typedef struct {
    char  *p;
    size_t len, cap;
    int    oom;      /* 1 = 配置失敗過，內容不完整 */
} SBuf;

void sb_init(SBuf *b);
void sb_free(SBuf *b);
void sb_putn(SBuf *b, const char *s, size_t n);
void sb_puts(SBuf *b, const char *s);
void sb_printf(SBuf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *sb_strdup_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));  /* malloc */

/* ---------------- 模型 ---------------- */

#define REP_MAX_CAUSES 3

typedef struct {
    int         positive;    /* 1 = 支持（✓），0 = 反證（✗） */
    char       *text;        /* 證據文字 */
    const char *rule_id;
    int         score;       /* 實際貢獻 */
    int         capped;      /* 1 = 上限群組規則，實際貢獻小於原始分數 */
} RepEvidence;

/* 上限群組規則命中、但實際貢獻為 0（只在 --verbose 顯示） */
typedef struct {
    char       *text;        /* 證據文字 */
    const char *rule_id;
    int         raw;         /* 原始分數 */
    char       *reason;      /* 例如「已由 settings-cpu-fixed 計分」、「已達上限」 */
} RepUncounted;

typedef struct {
    const char  *name;       /* 原因名稱（白話） */
    const char  *level;      /* 信心等級（白話） */
    int          score;
    RepEvidence *ev;
    int          nev;
} RepCause;

typedef struct {
    const char *cause_name;
    const char *text;        /* 多行建議 */
} RepAdvice;

typedef struct {
    int         ncause;      /* 0 = 無法判斷 */
    RepCause    cause[REP_MAX_CAUSES];
    int         nadvice;
    RepAdvice   advice[REP_MAX_CAUSES];
    int         nhit;
    const char **hit;        /* 命中的規則編號 */
    int         nunc;
    RepUncounted *unc;       /* 未另加分的規則 */
} RepDiagnosis;

typedef enum {
    NOTE_OBS_END,            /* 觀察終點與依據（第一行） */
    NOTE_OBS_LIMIT,          /* 觀察終點的限制（第二行，含前置空白以便終端機對齊） */
    NOTE_GROUP,              /* 設定群組合併 */
    NOTE_DATA,               /* 分析資料可能不完整等提醒（以 ※ 開頭） */
    NOTE_MODE,               /* 只有報告：純事件紀錄、設定紀錄錯誤等醒目提醒 */
} NoteKind;

typedef struct {
    NoteKind kind;
    char    *text;
} RepNote;

typedef enum {
    TI_UNMATCHED,            /* 「以下 N 次當機早於第一筆設定紀錄」 */
    TI_SNAPSHOT,
    TI_EVENT,                /* 快照的事件，例如「事件：BIOS 更新重置」 */
    TI_CHANGE,               /* 和上一筆的改動 */
    TI_CRASH,
    TI_SHUTDOWN,             /* 不正常關機脈絡 */
    TI_PERIOD,               /* 期間統計 */
    TI_GROUP,                /* 設定群組合計 */
} TlKind;

typedef struct {
    TlKind kind;
    char   when[48];         /* 時間欄（快照、當機、不正常關機）；其他為空字串 */
    int    snap;             /* TI_SNAPSHOT：快照編號（1 起） */
    int    date_only;        /* TI_SNAPSHOT */
    int    event_only;       /* TI_CRASH：只有事件紀錄 */
    char  *label;            /* TI_SNAPSHOT：使用者標籤（自由文字，可為 NULL） */
    char  *text;             /* 主要內容（不含時間欄與圖示） */
    char  *detail;           /* TI_CHANGE：每核心 CO 前後的完整內容（只在 --verbose 顯示；可為 NULL） */
} TlItem;

typedef struct {
    char        when[32];
    uint32_t    code;
    const char *name;        /* bug check 名稱，可為 "" */
    char        fault[320];  /* 出錯位置 */
    char        bitflip[320];
    int         event_only;
    int         kp41;        /* event_only：來自 Kernel-Power 41，沒有 dump 檔名 */
    int         report_only; /* event_only：只有錯誤報告 */
    int         date_only;   /* 只知道日期 */
    int         user;        /* event_only：使用者補登，file 為空字串 */
    int         user_memory; /* 1 = 憑記憶，0 = 看照片 */
    char        user_module[128];   /* 畫面上「失敗的項目」：只顯示、不計分；去識別化時不輸出 */
    char        file[64];    /* dump 檔名（不含路徑） */

    /* 藍屏重建預覽用：直接取自當機紀錄與單次特徵，不重新判斷 */
    int         has_params;  /* 0 = 沒有參數紀錄（和參數值為 0 不同） */
    uint64_t    params[4];
    int         known_code;  /* 0 = 參數說明表沒有這個代碼 */
    const char *param_label[4];   /* 參數說明；沒有特定意義時為 NULL */
    int         has_fault;   /* 有 dump，而且這個代碼有出錯位址 */
    uint64_t    fault_addr;
    char        fault_module[260];   /* 空字串 = 不在已載入的模組內 */
    uint64_t    fault_base;  /* fault_module 的基底位址 */
} RepCrash;

typedef struct {
    int   idx;               /* 1 起 */
    char  when[48];
    const char *event;       /* 事件的顯示名稱（固定文字）；沒有為 NULL */
    int   date_only;
    char *values;            /* 設定數值（例如「RAM：freq 3466、tcl 18…」），非自由文字 */
    char *values_anon;       /* 去識別化用：每核心 CO 只留摘要；NULL = 和 values 相同 */
    char *label, *note, *bios, *extra;   /* 自由文字，去識別化時不輸出；可為 NULL */
} RepSnapshot;

/* 一筆使用者補登的處理結果（依檔案中的順序），供視窗程式的補登頁顯示 */
typedef struct {
    const char *status;      /* "counted"、"duplicate"、"conflict"、"duplicate_user"、"unused" */
    char        text[320];   /* 白話說明 */
} RepUser;

/* 列出的原因（名次與信心），供含與不含某種來源的對照 */
typedef struct {
    int         n;
    const char *name[REP_MAX_CAUSES];
    const char *level[REP_MAX_CAUSES];
} RepRanks;

typedef enum {
    CMP_SAME,                /* 沒有這種來源的當機，或結論不受影響：不顯示 */
    CMP_DIFFERENT,           /* 名次或信心不同：並列兩者 */
    CMP_NONE_LEFT,           /* 所有當機都是這種來源，無法比較 */
} RepCompare;

typedef struct {
    /* 附錄 */
    char        generated[32];
    const char *tool_version;
    const char *rules_version;
    char        source[320];         /* 分析來源（不含完整路徑） */
    char        access[320];         /* 權限與資料狀態 */
    int         event_only_mode;     /* 純事件紀錄報告 */

    /* 整體 */
    int          ncrash, nevent_only;   /* nevent_only 不含僅錯誤報告與使用者補登 */
    int          nreport_only;          /* 僅錯誤報告 */
    int          nuser;                 /* 使用者補登（有計入的） */
    RepCompare   compare, user_compare; /* 不含錯誤報告、不含使用者補登 */
    RepRanks     rank_with, rank_without, rank_without_user;
    char         first[16], last[16];   /* 第一次與最後一次當機的日期 */
    int          have_settings;
    RepDiagnosis diag;
    RepNote     *notes;
    int          nnote;

    /* 時間軸 */
    TlItem      *tl;
    int          ntl;

    /* 當機摘要與設定明細 */
    RepCrash    *crashes;
    int          ncrashes;
    RepSnapshot *snaps;
    int          nsnap;
    RepUser     *users;
    int          nusers;
} Report;

void report_init(Report *r);
void report_free(Report *r);
void report_add_note(Report *r, NoteKind k, char *text);          /* 取得 text 所有權 */
TlItem *report_add_tl(Report *r, TlKind k, const char *when, char *text);   /* 取得 text 所有權 */
void rep_diagnosis_free(RepDiagnosis *d);

/* 「其中 N 次只有事件紀錄、M 次僅錯誤報告、K 次使用者補登」；都是 0 時為空字串 */
void report_source_counts(const Report *r, char *out, size_t outsz);
/* 「1. 名稱（信心）；2. …」；沒有原因時為「無法判斷」 */
void report_ranks_text(const RepRanks *k, SBuf *b);
#define USER_CMP_TITLE "含與不含使用者補登的對照"
#define USER_CMP_INTRO "使用者補登的藍屏會影響名次或信心，下面並列兩種結果："
#define USER_CMP_NONE_LEFT_TEXT "所有藍屏都來自使用者補登，無法和不含補登的結果對照。"
#define CMP_TITLE "含與不含錯誤報告的對照"
#define CMP_INTRO "僅錯誤報告的藍屏會影響名次或信心，下面並列兩種結果："
#define CMP_NONE_LEFT_TEXT "所有藍屏都只有錯誤報告，無法和不含錯誤報告的結果對照。"

/* ---------------- 終端機輸出（重現原本的格式） ---------------- */

void report_console_diagnosis(SBuf *b, const RepDiagnosis *d, int verbose);
void report_console_overall(SBuf *b, const Report *r, int verbose);
void report_console_timeline(SBuf *b, const Report *r, int verbose);

/* ---------------- 檔案輸出 ---------------- */

void report_write_html(SBuf *b, const Report *r, int anonymize);
void report_write_text(SBuf *b, const Report *r);     /* 一律去識別化 */

#define TEXT_MAX_WIDTH 78

/* 檢查輸出格式。通過傳回 0；失敗時把原因寫入 err。 */
int report_check_html(const char *html, size_t len, char *err, size_t errsz);
int report_check_text(const char *txt, size_t len, char *err, size_t errsz);

/* 工具：UTF-8 字串的顯示寬度（U+1100 以上一律算 2，保守估計） */
int utf8_width(const char *s, size_t n);
/* 工具：解碼一個 UTF-8 字元，傳回位元組數；不合法時傳回 0 */
int utf8_decode(const char *s, size_t n, unsigned *cp);

#endif
