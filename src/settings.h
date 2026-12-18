/*
 * settings.h — 設定紀錄：讀寫 settings.json、驗證、快照差異與改動方向、時間字串轉換
 *
 * 時間一律以 FILETIME（UTC，100ns）保存，和 dump 的 SystemTime 直接比較；
 * 檔案中的 applied_at 是本地時間字串。
 */
#ifndef SETTINGS_H
#define SETTINGS_H

#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

#define SETTINGS_VERSION 1
#define FILETIME_PER_MINUTE 600000000ULL
#define FILETIME_DAY        864000000000ULL

typedef enum { G_RAM, G_CPU, G_GPU, G_COUNT } SetGroup;

typedef enum {
    SF_FREQ, SF_FCLK, SF_TCL, SF_TRCD, SF_TRP, SF_TRAS, SF_TRFC, SF_VDIMM,
    SF_PBO, SF_CO, SF_VSOC,
    SF_GPU_CORE, SF_GPU_MEM, SF_GPU_PL,
    /* 以下為後來新增的欄位：一律接在最後，舊欄位的差異文字順序才不會改變 */
    SF_RAM_PROFILE, SF_RATIO, SF_VCORE, SF_PBO_LIMITS, SF_PPT, SF_TDC, SF_EDC, SF_BOOST,
    SF_GPU_OC, SF_GPU_UV,
    SF_CO_CORES,              /* 每核心 Curve Optimizer：唯一的清單欄位，值放在 Snapshot.co[] */
    SF_COUNT
} SetField;

/* SK_VOLT：檔案寫伏特，內部存毫伏。SK_ENUM：檔案寫小寫名稱，內部存索引。
 * SK_RATIO：倍頻，內部存 ×100 的整數，可為 "auto"。SK_VOLT_AUTO：電壓，可為 "auto"。
 * SK_INT_LIST：整數或 null（這一核不知道）的陣列。 */
typedef enum { SK_INT, SK_BOOL, SK_VOLT, SK_ENUM, SK_RATIO, SK_VOLT_AUTO, SK_INT_LIST } SetKind;

/* "auto"（明確的「沒有手動設定」，和「不知道」不同）的內部值 */
#define SET_AUTO (-0x7fffffffffffffffLL)

/* 每核心 CO：最多核數、允許範圍（超出是格式錯誤）。常見範圍在 SET_FIELDS 的 lo／hi（超出只警告）。 */
#define CO_CORES_MAX  64
#define CO_HARD_MIN   (-50)
#define CO_HARD_MAX   50
#define CO_UNKNOWN    (-1000)   /* Snapshot.co[]：這一核不知道（JSON 的 null） */
#define CO_TEXT_MAX   320       /* 64 核完整文字「-25,-20,?」的緩衝區大小 */

/* 列舉值的激進等級：無等級（無法和其他值比較） */
#define ENUM_NO_RANK (-1)

typedef struct {
    const char *key;        /* JSON 欄位名稱 */
    SetGroup    group;
    SetKind     kind;
    int         tier;       /* 判定方向的優先層級：只看「有改動的最高層」（例如 RAM 頻率 2 > 時序 1 > 電壓 0） */
    int         aggr_sign;  /* +1：數值上升算激進；-1：下降算激進 */
    long long   lo, hi;     /* 合理範圍（內部單位），超出只警告 */
    const char *prompt;     /* settings add 的題目 */
    const char *const *enum_names;  /* SK_ENUM：值清單（小寫），以 NULL 結尾 */
    const int  *enum_rank;          /* SK_ENUM：各值的激進等級，ENUM_NO_RANK 表示無法比較 */
} SetFieldDef;

extern const SetFieldDef SET_FIELDS[SF_COUNT];
extern const char *const SET_GROUP_KEY[G_COUNT];    /* "ram"、"cpu"、"gpu" */
extern const char *const SET_GROUP_LABEL[G_COUNT];  /* "RAM"、"CPU"、"GPU" */

typedef struct {
    uint64_t  time;             /* FILETIME（UTC） */
    int       date_only;        /* applied_at 只寫到日期 */
    int       month;            /* 1 = date_precision 為 month：只知道月份，time 為該月 1 日 00:00 */
    int       precision_set;    /* 檔案有寫 date_precision（寫回時保留；省略和 day 的行為相同） */
    int       event;            /* 事件：SET_EVENTS 的索引 + 1；0 = 沒有 */
    int       src_index;        /* 在檔案中的順序（1 起算），用於錯誤訊息 */
    char     *label;            /* 以下字串皆為 malloc，可為 NULL */
    char     *note;
    char     *bios_version;
    cJSON    *extra;            /* 自有副本，可為 NULL */
    int       has[SF_COUNT];
    long long val[SF_COUNT];    /* SF_CO_CORES 不使用 val */
    int       nco;              /* has[SF_CO_CORES] 時的核心數 */
    int       co[CO_CORES_MAX]; /* 索引 = 核心編號；CO_UNKNOWN = 不知道 */
} Snapshot;

typedef struct {
    cJSON    *doc;              /* 原始文件（保留頂層的 _note 等欄位以便寫回），可為 NULL */
    Snapshot *s;                /* 依時間排序 */
    int       n;
} Settings;

typedef enum { SETTINGS_OK = 0, SETTINGS_MISSING = 1, SETTINGS_INVALID = 2 } SettingsStatus;

/* 從檔案載入。錯誤以 ju_report 印出並累加 *errors；超出合理範圍只印警告。 */
SettingsStatus settings_load(const char *path, Settings *out, int *errors);

/* 從已解析的 JSON 載入（測試案例內嵌用）；file 只用於錯誤訊息。成功傳回 0。 */
int settings_from_json(const cJSON *root, const char *file, Settings *out, int *errors);

/* 先寫入 <path>.tmp 再取代原檔。成功傳回 0。 */
int settings_save(const Settings *st, const char *path, char *err, size_t errsz);

void settings_free(Settings *st);
void snapshot_free(Snapshot *s);

/* 依時間插入一筆快照（取得 s 內字串與 extra 的所有權）；時間重複時傳回非 0 */
int settings_insert(Settings *st, const Snapshot *s);

/* 傳回時間 t 所在期間的快照索引（最後一筆 time <= t），沒有則傳回 -1 */
int settings_period_of(const Settings *st, uint64_t t);

/* 把 JSON 以 2 格縮排寫入 path：先寫暫存檔再取代。成功傳回 0。（crashes.json 也使用） */
int settings_write_json(const cJSON *doc, const char *path, char *err, size_t errsz);

/* ---- 時間 ---- */

/* 解析本地時間字串 YYYY-MM-DD、YYYY-MM-DDTHH:MM、YYYY-MM-DD HH:MM。成功傳回 1。 */
int settings_parse_time(const char *s, uint64_t *ft, int *date_only);
/* 格式化為本地時間：date_only 時 "YYYY-MM-DD"，否則 "YYYY-MM-DDTHH:MM"（sep 為 'T' 或 ' '） */
void settings_format_time(uint64_t ft, int date_only, char sep, char *out, size_t outsz);
/* 目前時間（FILETIME）；to_minute 時捨去秒數 */
uint64_t settings_now(int to_minute);

/* ---- 差異與方向 ---- */

/* DIR_UNKNOWN：有改動，但都無法判斷方向（例如 vcore auto→1.30、profile xmp→manual） */
typedef enum { DIR_NONE, DIR_AGGRESSIVE, DIR_CONSERVATIVE, DIR_MIXED, DIR_UNKNOWN } Direction;

const char *direction_name(Direction d);   /* "none"、"aggressive"、"conservative"、"mixed"、"unknown" */
const char *direction_label(Direction d);  /* 白話：激進、保守、混合、方向不明 */

typedef struct {
    int       changed[G_COUNT];
    Direction dir[G_COUNT];
    int       nchanged;         /* 有改動的組數 */
    char      text[512];        /* 例如 "freq 3200→3466、tcl 16→18" */
} SnapDiff;

/* 比較 a（前）→ b（後）：兩邊都有值且不同才算改動 */
void settings_diff(const Snapshot *a, const Snapshot *b, SnapDiff *out);

/* ---- 每核心 CO ---- */

typedef struct {
    int n, known, min;          /* 核心數、已知核心數、最負的已知值（known > 0 時有意義） */
} CoStats;

/* 統計；沒有 co_per_core 時傳回 0 */
int settings_co_stats(const Snapshot *s, CoStats *out);

/* 使用者輸入的「-25,-20,?,-15」轉成 JSON 陣列：只做字面轉換，? 與中間的空白項目為 null；
 * 開頭、結尾的空白項目與不是整數的項目保留成字串，交給 settings_co_from_json 回報。 */
cJSON *settings_co_text_to_json(const char *text);

/* 驗證並寫入 s（成功時 has[SF_CO_CORES] = 1）。失敗傳回 0 並把原因寫入 err；
 * 成功但值得提醒時 warn 不是空字串。 */
int settings_co_from_json(const cJSON *arr, Snapshot *s, char *err, size_t errsz, char *warn, size_t warnsz);

/* 分布摘要，例如「共 6 核：-25×2、-20×2、-15×1、未知×1」 */
void settings_co_dist(const Snapshot *s, char *out, size_t outsz);

/* a → b 的 CO 有改動且任一邊是每核心時，寫出前後完整內容並傳回 1 */
int settings_co_detail(const Snapshot *a, const Snapshot *b, char *out, size_t outsz);

/* 快照中某欄位的完整文字（含清單欄位）；呼叫端先確認 has[f] */
void settings_format_field(const Snapshot *s, SetField f, char *out, size_t outsz);

/* 複製一個欄位（含「不知道」） */
void settings_copy_field(Snapshot *dst, const Snapshot *src, SetField f);

/* ---- 快照脈絡：日期精度與事件 ---- */

typedef struct {
    const char *value;          /* JSON 的值（小寫） */
    const char *label;          /* 顯示名稱 */
} SetEventDef;

extern const SetEventDef SET_EVENTS[];      /* 事件清單：新增事件只要改這張表 */
extern const int SET_EVENT_COUNT;

/* 事件的索引 + 1（不分大小寫）；找不到傳回 0 */
int settings_event_index(const char *value);

/* 只給月份的輸入「YYYY-MM」展開成「YYYY-MM-01」（--at 與設定頁共用）；不是這個格式時傳回 0 */
int settings_expand_month(const char *text, char *out, size_t outsz);

/* 快照日期不確定時，窗口的結束（次月 1 日 00:00，不含）；確切日期傳回 0 */
uint64_t settings_window_end(const Snapshot *s);

/* 時間 t 落在哪一筆 month 快照的窗口內；沒有傳回 -1 */
int settings_window_of(const Settings *st, uint64_t t);

/* 「2026-09」 */
void settings_format_month(uint64_t ft, char *out, size_t outsz);

/* 快照日期的顯示文字：month 為「2026-09（確切日期不確定）」，否則同 settings_format_time */
void settings_format_date(const Snapshot *s, int date_only, char sep, char *out, size_t outsz);
#define SNAP_DATE_MAX 48        /* settings_format_date 的緩衝區大小 */

/* 數值轉文字：電壓 "1.40"、PBO "on/off"、列舉名稱、倍頻 "47.50"、"auto"、其他整數 */
void settings_format_value(SetField f, long long v, char *out, size_t outsz);

/* 解析使用者輸入的數值（settings add 用）；成功傳回 1 */
int settings_parse_value(SetField f, const char *text, long long *out);

/* 數值是否在合理範圍內（auto 與列舉一律算在範圍內） */
int settings_in_range(SetField f, long long v);

/* GPU 只記了「有超頻」、沒有任何 offset 或功耗數值 */
int settings_gpu_oc_only(const Snapshot *s);

/* 列舉值的索引（不分大小寫）；找不到傳回 -1 */
int settings_enum_index(SetField f, const char *name);
/* 列舉值清單，例如 "disabled、auto、manual、motherboard" */
void settings_enum_list(SetField f, char *out, size_t outsz);

#endif
