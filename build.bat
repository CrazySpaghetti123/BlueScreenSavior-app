@echo off
rem BSOD Translator build script (MinGW gcc). ASCII only: cmd mis-parses UTF-8 batch files.
setlocal
cd /d "%~dp0"
set CFLAGS=-std=c11 -Wall -Wextra -O2 -Ithird_party/cjson
set COMMON=src/analysis.c src/dump.c src/jsonutil.c src/features.c src/rules.c src/settings.c src/settings_edit.c src/timeline.c src/eventlog.c src/crashes.c src/stopcodes.c src/paths.c third_party/cjson/cJSON.c

windres --codepage=65001 src/diagnose.rc -O coff -o diagnose_res.o || exit /b 1
gcc %CFLAGS% -municode -o diagnose.exe src/diagnose.c src/settings_cli.c src/crashes_cli.c src/report.c src/report_html.c src/report_text.c %COMMON% diagnose_res.o -lwevtapi -lshell32 || exit /b 1
gcc %CFLAGS% -municode -o dumpinfo.exe src/dumpinfo.c src/dump.c src/paths.c || exit /b 1
gcc %CFLAGS% -Isrc -o tests\settings_edit_test.exe tests/settings_edit_test.c src/settings.c src/settings_edit.c src/jsonutil.c src/paths.c third_party/cjson/cJSON.c || exit /b 1
gcc %CFLAGS% -Isrc -o tests\crashes_test.exe tests/crashes_test.c src/crashes.c src/stopcodes.c src/settings.c src/settings_edit.c src/jsonutil.c src/paths.c third_party/cjson/cJSON.c || exit /b 1

rem Window app: Win32 + WebView2. One file: gui.rc embeds the rules, the loader DLL and the licenses.
rem -s drops the symbol table (about half of the file size).
windres --codepage=65001 src/gui.rc -O coff -o gui_res.o || exit /b 1
gcc %CFLAGS% -s -Wno-unknown-pragmas -Ithird_party/webview2/include -municode -mwindows -o BlueScreenSavior.exe src/gui.c src/report.c src/report_html.c src/report_text.c %COMMON% gui_res.o -lwevtapi -lshell32 -lole32 -luuid -lshlwapi -lgdi32 || exit /b 1
gcc %CFLAGS% -Isrc -municode -o tests\dist_test.exe tests/dist_test.c -lversion || exit /b 1
echo Build OK: diagnose.exe, dumpinfo.exe, BlueScreenSavior.exe
