/*
 * dumpinfo.c — 開發用工具：印出 dump 的原始事實（不做診斷）
 *
 * 用法：dumpinfo.exe [-a] <minidump.dmp>
 *   -a  列出全部驅動程式（預設只列前 10 筆）
 */
#include "dump.h"
#include "paths.h"

#include <stdio.h>
#include <string.h>

static void print_addr(const DumpFacts *f, const char *label, uint64_t addr)
{
    const DumpDriver *m = dump_find_module(f, addr);
    printf("  %-22s 0x%016llx", label, (unsigned long long)addr);
    if (m) printf("  -> %s + 0x%llx", m->name[0] ? m->name : "<未知>",
                  (unsigned long long)(addr - m->base));
    printf("\n");
}

int wmain(int argc, wchar_t **wargv)
{
    char **argv = u8_args(argc, wargv);
    if (!argv) return 1;
    int all = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-a") == 0) all = 1;
        else path = argv[i];
    }
    if (!path) {
        fprintf(stderr, "用法：%s [-a] <minidump.dmp>\n", argv[0]);
        return 1;
    }

    DumpFacts f;
    char err[256];
    if (dump_parse(path, &f, err, sizeof err)) {
        fprintf(stderr, "%s：%s\n", path, err);
        return 1;
    }

    char when[64];
    dump_format_time(f.system_time, when, sizeof when);
    printf("檔案：%s\n", f.path);
    printf("格式：PAGEDU64  版本 %u.%u  CPU 架構 0x%x  處理器數 %u  DumpType %u\n",
           f.major, f.build, f.machine, f.num_processors, f.dump_type);
    printf("當機時間：%s（本地時間）\n", when);

    printf("\nBug Check：0x%08X\n", f.code);
    for (int i = 0; i < 4; i++)
        printf("  參數 %d：0x%016llx\n", i + 1, (unsigned long long)f.params[i]);

    printf("\n位址對應模組：\n");
    for (int i = 0; i < 4; i++) {
        char label[16];
        snprintf(label, sizeof label, "參數 %d", i + 1);
        print_addr(&f, label, f.params[i]);
    }

    if (f.bad_names) printf("\n⚠ %d 筆驅動程式名稱讀取失敗\n", f.bad_names);
    int n = all ? f.driver_count : (f.driver_count < 10 ? f.driver_count : 10);
    printf("\n已載入驅動程式（%s / 共 %d）：\n", all ? "全部" : "前 10 筆", f.driver_count);
    for (int i = 0; i < n; i++)
        printf("  %-24s base 0x%016llx  size 0x%08x\n",
               f.drivers[i].name[0] ? f.drivers[i].name : "<未知>",
               (unsigned long long)f.drivers[i].base, f.drivers[i].size);

    dump_free(&f);
    return 0;
}
