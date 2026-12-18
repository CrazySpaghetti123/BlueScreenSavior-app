/*
 * settings_cli.h — diagnose.exe settings add／list／migrate 與 crashes add／list／remove
 */
#ifndef SETTINGS_CLI_H
#define SETTINGS_CLI_H

#include <stddef.h>

/* argv[0] 為 "settings"。default_path 為預設的 settings.json 路徑。傳回結束碼。 */
int settings_cli_main(int argc, char **argv, const char *default_path);

/* argv[0] 為 "crashes"（crashes_cli.c） */
int crashes_cli_main(int argc, char **argv, const char *default_path);

/* 共用的主控台輸入：讀一行並去掉頭尾空白，EOF 傳回 0 */
int cli_read_line(const char *prompt, char *buf, size_t sz);
/* 1 = 是、0 = 否、-1 = EOF；直接按 Enter 為 def */
int cli_ask_yes_no(const char *prompt, int def);

#endif
