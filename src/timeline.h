/*
 * timeline.h — 把當機對應到設定期間與設定群組，並計算設定特徵（scope = settings）
 */
#ifndef TIMELINE_H
#define TIMELINE_H

#include <stdint.h>
#include "features.h"
#include "settings.h"

/* 觀察條件：最後一期算到哪裡、當機次數能信到什麼程度 */
typedef struct {
    uint64_t now;         /* 觀察終點（end_known 時有意義） */
    int      end_known;   /* 0 = 最後一期不計天數（例如分析複製出來的資料夾） */
    int      cov_known;   /* 1 = 事件紀錄可用且屬於這批資料，cov_from 有意義 */
    uint64_t cov_from;    /* 涵蓋起點（事件紀錄最舊一筆）；0 = 全部涵蓋 */
    uint64_t hw_last;     /* 最近一次硬體錯誤重開機；0 = 沒有 */
} Observation;

/* 次數狀態 */
typedef enum {
    COUNT_UNVERIFIED,     /* 沒有事件紀錄可以核對：照 dump 計算，但要提醒可能不完整 */
    COUNT_EXACT,          /* 事件紀錄涵蓋整段期間 */
    COUNT_PARTIAL,        /* 事件紀錄只涵蓋期間的後段：次數是「至少 N 次」 */
} CountState;

typedef struct {
    uint64_t   start, end;   /* FILETIME；最後一期的 end 為觀察終點（不確定時為 0） */
    int        days_known;   /* 0 = 最後一期且觀察終點不確定，days 無意義 */
    int        days;         /* 日曆天數（捨去小數） */
    int        days_min;     /* 1 = 起點或終點的日期不確定：days 是「至少」 */
    uint64_t   sure_from;    /* 從這時起才確定屬於這一期（起點落在不確定窗口內時為窗口結束） */
    int        crashes;      /* 已計入的當機 */
    int        uncounted;    /* 窗口內、沒有計入任何期間的當機（month 快照，或只知道日期的當機） */
    int        uncounted_day;   /* 其中時間不精確、誤差範圍內有快照生效的當機 */
    int        uncounted_near;  /* uncounted_day 之中，時間寫到分鐘的使用者補登（其餘只知道日期） */
    CountState count;
    int        group;        /* 所屬的設定群組 */
} Period;

/* 設定群組：連續、記錄的欄位沒有任何可比較改動的快照 */
typedef struct {
    int        first, last;  /* 快照索引 */
    uint64_t   start, end;
    int        days_known, days, days_min;
    uint64_t   sure_from;    /* 同 Period（群組的第一筆） */
    uint64_t   quiet_from;   /* 之後的當機都有計入的起點：sure_from 與群組內最晚的窗口結束 */
    int        crashes, uncounted;
    CountState count;        /* 群組內任一期 PARTIAL 即為 PARTIAL */
} Group;

typedef struct {
    int     nper;            /* = 快照數 */
    Period *per;
    int     ngroup;
    Group  *grp;
    int    *period_of;       /* 每次當機所在的期間索引，-1 = 早於第一筆快照（未對應）或未計入 */
    int    *window_of;       /* 每次當機落在哪一筆快照的不確定窗口（未計入），-1 = 不在窗口內 */
    int     ncrash;
    int     unmatched;
    int     uncounted;
} Timeline;

/* 記憶體或 CPU 自己最後一次改動之後的觀察期間。
 * 只改顯示卡的群組不會結束期間；另一邊（CPU 或記憶體）有改動時，期間到那裡為止。 */
typedef struct {
    int      group;          /* 起點群組（>= 1） */
    int      last;           /* 期間內的最後一個群組 */
    uint64_t end;            /* 終點；0 = 不確定 */
    int      crashes;        /* 期間內的當機（含期間內較晚的 month 窗口） */
    int      crashes_after;  /* 期間結束後的當機 */
} PartSpan;

/* 時間不精確的當機 d（只知道日期，或有誤差範圍）：範圍內有快照生效時傳回其中第一筆的索引，否則 -1 */
int  timeline_day_of(const Settings *st, const FeatureSet *d);

/* dumps 不必排序。成功傳回 0。 */
int  timeline_build(const Settings *st, const FeatureSet *const *dumps, int n, const Observation *obs,
                    Timeline *tl);
void timeline_free(Timeline *tl);

/* part 為 G_RAM 或 G_CPU。從來沒有改動時傳回 0。 */
int  timeline_part_span(const Settings *st, const Timeline *tl, int part, PartSpan *sp);

/* 計算設定特徵。st 至少要有 1 筆快照。
 * - 觀察終點不確定，或最後一次改動後仍有硬體錯誤重開機時，latest_days 沒有值（fixed 類規則因此不會命中）。
 * - 落在 month 快照當月的當機不計入；其中有早於第一次計入的當機時，onset 系列沒有值。
 * - 次數「已知不完整」時，onset 系列與（沒有當機的）latest_crash_count 沒有值。 */
void features_settings(const Settings *st, const FeatureSet *const *dumps, int n, const Observation *obs,
                       FeatureSet *out);

#endif
