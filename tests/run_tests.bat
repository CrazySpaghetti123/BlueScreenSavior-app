@echo off
rem BSOD Translator regression tests: rule cases + rule-file error handling
rem (ASCII only: cmd mis-parses UTF-8 batch files)
setlocal
chcp 65001 >nul
cd /d "%~dp0.."
rem Windows find.exe first: started from Git Bash, "find" would be the Unix one and scan the whole disk.
set PATH=%SystemRoot%\System32;%PATH%
set FAILED=0
rem Every "call :label" ends with "|| set FAILED=1": subroutines exit 0, so only a missing label trips it.

echo === 1. Rule test cases ===
.\diagnose.exe --test tests\cases
if errorlevel 1 set FAILED=1

echo.
echo === 2. Rule-file error handling ===
.\diagnose.exe --strict --check --rules-file tests\bad_rules\unknown_feature.json >nul 2>&1
if %errorlevel% equ 2 (echo PASS  strict mode + unknown feature: exit 2) else (echo FAIL  strict mode + unknown feature: expected exit 2, got %errorlevel% & set FAILED=1)

.\diagnose.exe --rules-file tests\bad_rules\unknown_feature.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 1 (echo PASS  normal mode skips bad rule and keeps running) else (echo FAIL  normal mode should skip bad rule: expected exit 1 [no dump], got %errorlevel% & set FAILED=1)

.\diagnose.exe --rules-file tests\bad_rules\syntax_error.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 2 (echo PASS  JSON syntax error: abort with exit 2) else (echo FAIL  JSON syntax error: expected exit 2, got %errorlevel% & set FAILED=1)

.\diagnose.exe --strict --check --rules-file tests\bad_rules\scope_mismatch.json >nul 2>&1
if %errorlevel% equ 2 (echo PASS  strict mode + feature scope mismatch: exit 2) else (echo FAIL  strict mode + feature scope mismatch: expected exit 2, got %errorlevel% & set FAILED=1)

.\diagnose.exe --check --rules-file tests\bad_rules\scope_mismatch.json 2>&1 | findstr /c:"bitflip" >nul
if %errorlevel% equ 0 (echo PASS  scope mismatch message names the feature) else (echo FAIL  scope mismatch message should name feature bitflip & set FAILED=1)

echo.
echo === 3. Settings-file error handling ===
.\diagnose.exe --strict --settings tests\bad_settings\unknown_field.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 2 (echo PASS  strict mode + bad settings file: exit 2) else (echo FAIL  strict mode + bad settings file: expected exit 2, got %errorlevel% & set FAILED=1)

.\diagnose.exe --settings tests\bad_settings\unknown_field.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 1 (echo PASS  normal mode ignores bad settings and keeps running) else (echo FAIL  normal mode should keep running: expected exit 1 [no dump], got %errorlevel% & set FAILED=1)

.\diagnose.exe --settings tests\bad_settings\unknown_field.json tests\no_such.dmp 2>&1 | findstr /c:"tCL" >nul
if %errorlevel% equ 0 (echo PASS  bad settings message names the field tCL) else (echo FAIL  bad settings message should name field tCL & set FAILED=1)

.\diagnose.exe settings add --settings tests\bad_settings\unknown_field.json <nul >nul 2>&1
if %errorlevel% equ 1 (echo PASS  settings add refuses to write over a bad file) else (echo FAIL  settings add on bad file: expected exit 1, got %errorlevel% & set FAILED=1)

.\diagnose.exe --test tests\bad_cases 2>&1 | findstr /c:"now" >nul
if %errorlevel% equ 0 (echo PASS  test case with settings but no now fails) else (echo FAIL  test case with settings but no now should fail & set FAILED=1)

echo.
echo === 4. Event-log option ===
.\diagnose.exe --no-events --bogus-option >nul 2>&1
if %errorlevel% equ 1 (echo PASS  unknown option still rejected next to --no-events) else (echo FAIL  unknown option: expected exit 1, got %errorlevel% & set FAILED=1)

if exist samples\sample.dmp (
  .\diagnose.exe --no-events --settings settings.example.json --timeline samples 2>&1 | findstr /c:"--no-events" >nul
  if errorlevel 1 (echo FAIL  --no-events should print the incomplete-data reminder & set FAILED=1) else (echo PASS  --no-events prints the incomplete-data reminder)
) else (
  echo SKIP  --no-events reminder check [no sample dumps]
)

echo.
echo === 5. Report export ===
.\diagnose.exe --help >nul 2>&1
if %errorlevel% equ 0 (echo PASS  --help exits 0) else (echo FAIL  --help: expected exit 0, got %errorlevel% & set FAILED=1)

.\diagnose.exe --help 2>nul | findstr /c:"report" >nul
if %errorlevel% equ 0 (echo PASS  --help prints usage with the report command) else (echo FAIL  --help should mention the report command & set FAILED=1)

if exist samples\sample.dmp (
  call :report_check || set FAILED=1
) else (
  echo SKIP  report export check [no sample dumps]
)

set TVER=
for /f "tokens=3" %%v in ('findstr /c:"#define TOOL_VERSION" src\version.h') do set TVER=%%~v
find "%TVER%" README.md >nul
if errorlevel 1 (echo FAIL  README.md does not mention version %TVER% & set FAILED=1) else (echo PASS  README.md shows the same version as src\version.h)

echo.
echo === 6. Settings fields, migrate and add flow ===
.\diagnose.exe --strict --settings tests\bad_settings\bad_enum.json tests\no_such.dmp 2>&1 | find "motherboard" >nul
if %errorlevel% equ 0 (echo PASS  bad enum value lists the allowed values) else (echo FAIL  bad enum value should list allowed values & set FAILED=1)

.\diagnose.exe --strict --settings tests\bad_settings\auto_not_allowed.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 2 (echo PASS  "auto" on a field without auto: exit 2) else (echo FAIL  "auto" on freq: expected exit 2, got %errorlevel% & set FAILED=1)

.\diagnose.exe --strict --settings tests\bad_settings\ratio_step.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 2 (echo PASS  ratio not a multiple of 0.25: exit 2) else (echo FAIL  ratio 47.3: expected exit 2, got %errorlevel% & set FAILED=1)

.\diagnose.exe settings list --settings tests\settings_files\warn_inconsistent.json >nul 2>&1
if %errorlevel% equ 0 (echo PASS  inconsistent combination still loads) else (echo FAIL  inconsistent combination should only warn & set FAILED=1)

.\diagnose.exe settings list --settings tests\settings_files\warn_inconsistent.json 2>&1 | find "boost_override" >nul
if %errorlevel% equ 0 (echo PASS  inconsistent combination warning names boost_override) else (echo FAIL  warning should name boost_override & set FAILED=1)

call :migrate_check || set FAILED=1
call :add_check same || set FAILED=1
call :add_check pbo_off || set FAILED=1
call :add_check gpu_off || set FAILED=1

echo.
echo === 6b. Per-core Curve Optimizer (cpu.co_per_core) ===
for %%b in (both empty 65 float string_item string low high null) do call :co_bad %%b || set FAILED=1
call :co_load warn_low 1 || set FAILED=1
call :co_load warn_high 1 || set FAILED=1
call :co_load warn_null 1 || set FAILED=1
call :co_load edge 0 || set FAILED=1
call :co_load edge_hard 1 || set FAILED=1
call :co_load one 0 || set FAILED=1
call :add_check co_list || set FAILED=1
call :add_check co_keep add_base_co || set FAILED=1
call :add_check co_all add_base_co || set FAILED=1
call :co_migrate_check || set FAILED=1
.\diagnose.exe settings list --settings tests\settings_files\example_legacy.json 2>&1 | find /c "CO 0" | find "2" >nul
if errorlevel 1 (echo FAIL  legacy file: extra.co_per_core must not replace co_all_core & set FAILED=1) else (echo PASS  legacy file: extra.co_per_core text is not parsed)
if exist samples\sample.dmp (call :co_verbose_check || set FAILED=1) else (echo SKIP  per-core verbose timeline check [no sample dumps])

echo.
echo === 6c. Snapshot context (date_precision, event) ===
call :ctx_bad day18 applied_at || set FAILED=1
call :ctx_bad time applied_at || set FAILED=1
call :ctx_bad precision month || set FAILED=1
call :ctx_bad precision_type date_precision || set FAILED=1
call :ctx_bad event bios_update_reset || set FAILED=1
call :ctx_bad event_type event || set FAILED=1
call :ctx_bad at_month applied_at || set FAILED=1
call :cap_check ctx_variant_feature latest_evnt || set FAILED=1
call :cap_check ctx_variant_scope bitflip || set FAILED=1
call :cap_check ctx_variant_text zh-TW || set FAILED=1
call :cap_check ctx_event_in_when latest_event || set FAILED=1
call :add_check ctx_month add_base 2026-11 || set FAILED=1
call :add_check ctx_day add_base_ctx 2026-11-01 || set FAILED=1
call :ctx_list_check || set FAILED=1
call :ctx_migrate_check || set FAILED=1
if exist samples\sample.dmp (call :ctx_single_check || set FAILED=1) else (echo SKIP  single diagnosis inside an uncertain month [no sample dumps])

echo.
echo === 7. Cap groups (crash-period settings rules) ===
call :cap_check cap_unknown_group no-such-group || set FAILED=1
call :cap_check cap_over_weak_max too-strong-rule || set FAILED=1
call :cap_check cap_negative negative-rule || set FAILED=1

echo.
echo === 8. Window app: --render-to matches the CLI report ===
if not exist BlueScreenSavior.exe (
  echo FAIL  BlueScreenSavior.exe is not built [run build.bat]
  set FAILED=1
) else (
  call :render_check || set FAILED=1
)

echo.
echo === 9. Settings save (validate, backup, write) ===
if not exist tests\settings_edit_test.exe (
  echo FAIL  tests\settings_edit_test.exe is not built [run build.bat]
  set FAILED=1
) else (
  call :edit_check || set FAILED=1
)

echo.
echo === 10. User-reported blue screens (crashes add, list, remove) ===
if not exist tests\crashes_test.exe (
  echo FAIL  tests\crashes_test.exe is not built [run build.bat]
  set FAILED=1
) else (
  call :crashes_check || set FAILED=1
)

echo.
echo === 11. Single exe, data folders and paths ===
if not exist tests\dist_test.exe (
  echo FAIL  tests\dist_test.exe is not built [run build.bat]
  set FAILED=1
) else (
  call :dist_check || set FAILED=1
)

echo.
if %FAILED% equ 0 (echo ALL PASSED) else (echo SOME TESTS FAILED)
exit /b %FAILED%

:render_check
rem GUI-subsystem exe: "start /wait" makes cmd wait and returns its exit code.
set GDIR=%TEMP%\bsod-render-test-%RANDOM%
mkdir "%GDIR%"
mkdir "%GDIR%\empty"
start "" /wait .\BlueScreenSavior.exe --render-to "%GDIR%\none.html" "%GDIR%\empty" --settings settings.example.json --no-events
if %errorlevel% equ 1 (echo PASS  --render-to with no dumps: exit 1) else (echo FAIL  --render-to with no dumps: expected exit 1, got %errorlevel% & set FAILED=1)
if not exist samples\sample.dmp (
  echo SKIP  --render-to vs report comparison [no sample dumps]
  goto render_done
)
set GTRY=0
:render_again
start "" /wait .\BlueScreenSavior.exe --render-to "%GDIR%\gui.html" samples --settings settings.example.json --no-events
if not %errorlevel% equ 0 (echo FAIL  --render-to samples: expected exit 0, got %errorlevel% & set FAILED=1 & goto render_done)
.\diagnose.exe report samples --settings settings.example.json --no-events --no-open --out "%GDIR%\cli.html" >nul 2>&1
rem The two outputs carry the current minute (generated time, observation end): retry once across a minute boundary.
fc /b "%GDIR%\gui.html" "%GDIR%\cli.html" >nul
if not errorlevel 1 (echo PASS  window content [--render-to] equals the diagnose.exe report HTML & goto render_done)
if "%GTRY%"=="0" (set GTRY=1 & goto render_again)
echo FAIL  window content [--render-to] differs from the diagnose.exe report HTML
set FAILED=1
:render_done
if exist "%GDIR%" rd /s /q "%GDIR%"
exit /b 0

:report_check
set RDIR=%TEMP%\bsod-report-test-%RANDOM%
.\diagnose.exe report samples --no-open --out "%RDIR%" >nul 2>&1
if %errorlevel% equ 0 (echo PASS  report samples: exit 0) else (echo FAIL  report samples: expected exit 0, got %errorlevel% & set FAILED=1)
set RHTML=
set RTXT=
for %%f in ("%RDIR%\BSOD-report-*.html") do set RHTML=%%f
for %%f in ("%RDIR%\BSOD-report-*.txt") do set RTXT=%%f
if defined RHTML (echo PASS  report wrote the HTML file) else (echo FAIL  report did not write the HTML file & set FAILED=1)
if defined RTXT (echo PASS  report wrote the text file) else (echo FAIL  report did not write the text file & set FAILED=1)
if defined RHTML (
  findstr /b /c:"<!DOCTYPE html>" "%RHTML%" >nul
  if errorlevel 1 (echo FAIL  HTML should start with the doctype & set FAILED=1) else (echo PASS  HTML starts with the doctype)
)
if defined RTXT (
  findstr /c:"0x50" "%RTXT%" >nul
  if errorlevel 1 (echo FAIL  text report should list 0x50 & set FAILED=1) else (echo PASS  text report lists 0x50)
)
if exist "%RDIR%" rd /s /q "%RDIR%"
exit /b 0

:migrate_check
rem Works on a copy in a temp folder; the fixture itself is never modified.
set MDIR=%TEMP%\bsod-migrate-test-%RANDOM%
mkdir "%MDIR%"
set MSRC=tests\settings_files\migrate_src.json
copy /y "%MSRC%" "%MDIR%\s.json" >nul
.\diagnose.exe settings migrate --dry-run --settings "%MDIR%\s.json" >nul 2>&1
fc /b "%MSRC%" "%MDIR%\s.json" >nul
if errorlevel 1 (echo FAIL  migrate --dry-run changed the file & set FAILED=1) else (echo PASS  migrate --dry-run leaves the file unchanged)
if exist "%MDIR%\s.json.bak-*" (echo FAIL  migrate --dry-run made a backup & set FAILED=1) else (echo PASS  migrate --dry-run makes no backup)

echo y| .\diagnose.exe settings migrate --settings "%MDIR%\s.json" >nul 2>&1
if %errorlevel% equ 0 (echo PASS  migrate: exit 0) else (echo FAIL  migrate: expected exit 0, got %errorlevel% & set FAILED=1)
set MBAK=
for %%f in ("%MDIR%\s.json.bak-*") do set MBAK=%%f
if defined MBAK (
  fc /b "%MSRC%" "%MBAK%" >nul
  if errorlevel 1 (echo FAIL  migrate backup differs from the original & set FAILED=1) else (echo PASS  migrate backup is the original file)
) else (
  echo FAIL  migrate made no backup & set FAILED=1
)
set MCNT=0
for /f %%c in ('.\diagnose.exe settings list --settings "%MDIR%\s.json" 2^>nul ^| find /c "Limits motherboard"') do set MCNT=%%c
if "%MCNT%"=="1" (echo PASS  migrate moved structured extra only [free text in #1 not parsed]) else (echo FAIL  expected 1 snapshot with Limits motherboard, got %MCNT% & set FAILED=1)
.\diagnose.exe settings list --settings "%MDIR%\s.json" 2>nul | findstr /c:"Boost 50" >nul
if errorlevel 1 (echo FAIL  migrate overwrote an existing boost_override & set FAILED=1) else (echo PASS  migrate keeps an existing value on conflict)
set MKEEP=0
findstr /c:"KEEP-NOTE-1 free text mentions PBO Limits=Motherboard" "%MDIR%\s.json" >nul && set /a MKEEP+=1
findstr /c:"Boost +100 (free text, must not be parsed)" "%MDIR%\s.json" >nul && set /a MKEEP+=1
findstr /c:"KEEP-EXTRA-2" "%MDIR%\s.json" >nul && set /a MKEEP+=1
findstr /c:"KEEP-NOTE-4" "%MDIR%\s.json" >nul && set /a MKEEP+=1
if "%MKEEP%"=="4" (echo PASS  migrate keeps note and extra text verbatim) else (echo FAIL  migrate lost note or extra text & set FAILED=1)

rem Nothing left to move: no write and no new backup
echo y| .\diagnose.exe settings migrate --settings "%MDIR%\s.json" >nul 2>&1
set MNB=0
for %%f in ("%MDIR%\s.json.bak-*") do set /a MNB+=1
if "%MNB%"=="1" (echo PASS  migrate with nothing to move makes no backup) else (echo FAIL  expected 1 backup, found %MNB% & set FAILED=1)

rem Migrating a fresh copy again must add a second backup, never overwrite the first
copy /y "%MSRC%" "%MDIR%\s.json" >nul
echo y| .\diagnose.exe settings migrate --settings "%MDIR%\s.json" >nul 2>&1
set MNB=0
for %%f in ("%MDIR%\s.json.bak-*") do set /a MNB+=1
if "%MNB%"=="2" (echo PASS  migrate never overwrites an existing backup) else (echo FAIL  expected 2 backups, found %MNB% & set FAILED=1)
if exist "%MDIR%" rd /s /q "%MDIR%"
exit /b 0

:cap_check
rem %1 = bad rules file in tests\bad_rules, %2 = text the error message must name
.\diagnose.exe --strict --check --rules-file tests\bad_rules\%1.json >nul 2>&1
if %errorlevel% equ 2 (echo PASS  strict mode + %1: exit 2) else (echo FAIL  strict mode + %1: expected exit 2, got %errorlevel% & set FAILED=1)
.\diagnose.exe --check --rules-file tests\bad_rules\%1.json 2>&1 | find "%2" >nul
if %errorlevel% equ 0 (echo PASS  %1 message names %2) else (echo FAIL  %1 message should name %2 & set FAILED=1)
exit /b 0

:ctx_bad
rem %1 = tests\bad_settings\ctx_%1.json, %2 = text the error message must contain
.\diagnose.exe --strict --settings tests\bad_settings\ctx_%1.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 2 (echo PASS  context %1: exit 2) else (echo FAIL  context %1: expected exit 2, got %errorlevel% & set FAILED=1)
.\diagnose.exe --strict --settings tests\bad_settings\ctx_%1.json tests\no_such.dmp 2>&1 | find "%2" >nul
if %errorlevel% equ 0 (echo PASS  context %1: message shows %2) else (echo FAIL  context %1: message should show %2 & set FAILED=1)
exit /b 0

:ctx_list_check
rem month date shown without a fake day, event listed, same-month warning names both snapshots
set XOUT=%TEMP%\bsod-ctx-test-%RANDOM%.txt
.\diagnose.exe settings list --settings tests\settings_files\ctx_round.json >"%XOUT%" 2>&1
if errorlevel 1 (echo FAIL  month and event: should load & set FAILED=1) else (echo PASS  month and event: loads, same-month snapshot only warns)
find "#1  2026-09" "%XOUT%" | find "reset" >nul
if errorlevel 1 (echo FAIL  settings list should show 2026-09 & set FAILED=1) else (echo PASS  settings list shows the month)
find "2026-09-01" "%XOUT%" >nul
if errorlevel 1 (echo PASS  settings list does not show a made-up day) else (echo FAIL  settings list shows 2026-09-01 & set FAILED=1)
find /c "BIOS" "%XOUT%" | find ": 1" >nul
if errorlevel 1 (echo FAIL  settings list should show the event once & set FAILED=1) else (echo PASS  settings list shows the event)
find "ctx_round.json" "%XOUT%" | find " 2 " >nul
if errorlevel 1 (echo FAIL  same-month warning should name snapshot 2 & set FAILED=1) else (echo PASS  same-month warning names the other snapshot)
if exist "%XOUT%" del /q "%XOUT%"
exit /b 0

:ctx_migrate_check
rem migrate moves the extra value but never guesses date_precision or event
set XDIR=%TEMP%\bsod-ctxmig-test-%RANDOM%
mkdir "%XDIR%"
copy /y tests\settings_files\ctx_migrate.json "%XDIR%\m.json" >nul
echo y| .\diagnose.exe settings migrate --settings "%XDIR%\m.json" >nul 2>&1
find "motherboard" "%XDIR%\m.json" >nul
if errorlevel 1 (echo FAIL  context migrate should still move extra.pbo_limits & set FAILED=1) else (echo PASS  context migrate still moves extra.pbo_limits)
findstr /c:"date_precision" /c:"\"event\"" "%XDIR%\m.json" >nul
if errorlevel 1 (echo PASS  migrate does not guess date_precision or event) else (echo FAIL  migrate must not add date_precision or event & set FAILED=1)
if exist "%XDIR%" rd /s /q "%XDIR%"
exit /b 0

:ctx_single_check
rem 2026-10 is month-only and the dump is from October: no single snapshot may be named as the setting
.\diagnose.exe --settings tests\settings_files\ctx_single.json samples\sample.dmp 2>&1 | find "#1" | find "#2" | find "2026-10" >nul
if errorlevel 1 (echo FAIL  dump inside an uncertain month should list both snapshots & set FAILED=1) else (echo PASS  dump inside an uncertain month lists the possible snapshots)
exit /b 0

:co_bad
rem %1 = tests\bad_settings\co_%1.json: rejected, and the message names the field
.\diagnose.exe --strict --settings tests\bad_settings\co_%1.json tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 2 (echo PASS  co_per_core %1: exit 2) else (echo FAIL  co_per_core %1: expected exit 2, got %errorlevel% & set FAILED=1)
.\diagnose.exe --strict --settings tests\bad_settings\co_%1.json tests\no_such.dmp 2>&1 | find "cpu.co_per_core" >nul
if %errorlevel% equ 0 (echo PASS  co_per_core %1: message names the field) else (echo FAIL  co_per_core %1: message should name the field & set FAILED=1)
exit /b 0

:co_load
rem %1 = tests\settings_files\co_%1.json: loads; %2 = 1 when a warning is expected, 0 when not
.\diagnose.exe settings list --settings tests\settings_files\co_%1.json >nul 2>&1
if %errorlevel% equ 0 (echo PASS  co_per_core %1: loads) else (echo FAIL  co_per_core %1: should load & set FAILED=1)
set COW=0
.\diagnose.exe settings list --settings tests\settings_files\co_%1.json 2>&1 | find "cpu.co_per_core" >nul && set COW=1
if "%COW%"=="%2" (echo PASS  co_per_core %1: warning=%2) else (echo FAIL  co_per_core %1: expected warning=%2, got %COW% & set FAILED=1)
exit /b 0

:co_migrate_check
rem Works on a copy in a temp folder. Expected: rows 1 and 7 move; conflicts and unclear text stay.
set CDIR=%TEMP%\bsod-comig-test-%RANDOM%
mkdir "%CDIR%"
copy /y tests\settings_files\migrate_co.json "%CDIR%\m.json" >nul
.\diagnose.exe settings migrate --dry-run --settings "%CDIR%\m.json" >nul 2>&1
fc /b tests\settings_files\migrate_co.json "%CDIR%\m.json" >nul
if errorlevel 1 (echo FAIL  co migrate --dry-run changed the file & set FAILED=1) else (echo PASS  co migrate --dry-run leaves the file unchanged)
echo y| .\diagnose.exe settings migrate --settings "%CDIR%\m.json" >nul 2>&1
fc /b "%CDIR%\m.json" tests\settings_files\migrate_co_expected.json >nul
if errorlevel 1 (echo FAIL  co migrate: written file differs from expected & set FAILED=1) else (echo PASS  co migrate moves exact lists only, keeps conflicts and extra)
set CBAK=
for %%f in ("%CDIR%\m.json.bak-*") do set CBAK=%%f
if defined CBAK (
  fc /b tests\settings_files\migrate_co.json "%CBAK%" >nul
  if errorlevel 1 (echo FAIL  co migrate backup differs from the original & set FAILED=1) else (echo PASS  co migrate backup is the original file)
) else (
  echo FAIL  co migrate made no backup & set FAILED=1
)
if exist "%CDIR%" rd /s /q "%CDIR%"
exit /b 0

:co_verbose_check
rem Full arrays appear only with --verbose; a covered rule is listed as not added.
set VOUT=%TEMP%\bsod-cov-test-%RANDOM%.txt
.\diagnose.exe --no-events --timeline --settings tests\settings_files\co_timeline.json samples >"%VOUT%" 2>&1
find "-30,-30,-20" "%VOUT%" >nul
if errorlevel 1 (echo PASS  timeline shows the per-core summary only) else (echo FAIL  timeline should not list the full arrays & set FAILED=1)
.\diagnose.exe --no-events --timeline --verbose --settings tests\settings_files\co_timeline.json samples >"%VOUT%" 2>&1
find "-30,-30,-20" "%VOUT%" | find "-15,-15,-20" >nul
if errorlevel 1 (echo FAIL  --timeline --verbose should list both full arrays & set FAILED=1) else (echo PASS  --timeline --verbose lists both full arrays)
if exist "%VOUT%" del /q "%VOUT%"
exit /b 0

:add_check
rem %1 = case name; scripted answers in tests\settings_files\add_%1.txt; %2 = base file [default add_base]; %3 = --at
set ABASE=%2
if not defined ABASE set ABASE=add_base
set AAT=%3
if not defined AAT set AAT=2026-11-01T10:00
set ADIR=%TEMP%\bsod-add-test-%RANDOM%
mkdir "%ADIR%"
copy /y tests\settings_files\%ABASE%.json "%ADIR%\a.json" >nul
.\diagnose.exe settings add --at %AAT% --settings "%ADIR%\a.json" < tests\settings_files\add_%1.txt >nul 2>&1
if errorlevel 1 (echo FAIL  settings add [%1]: non-zero exit & set FAILED=1)
fc /b "%ADIR%\a.json" tests\settings_files\add_%1_expected.json >nul
if errorlevel 1 (echo FAIL  settings add [%1]: written file differs from expected & set FAILED=1) else (echo PASS  settings add [%1] writes the expected snapshot)
if exist "%ADIR%" rd /s /q "%ADIR%"
exit /b 0

:edit_check
rem Works only on copies inside a fresh temp folder; never touches settings.json.
set EDIR=%TEMP%\bsod-edit-test-%RANDOM%
tests\settings_edit_test.exe "%EDIR%" tests\settings_files\edit_base.json tests\bad_settings\unknown_field.json
if errorlevel 1 set FAILED=1
if exist "%EDIR%" rd /s /q "%EDIR%"
exit /b 0

:crashes_check
rem Works only in a fresh temp folder; never touches crashes.json next to the program.
set UDIR=%TEMP%\bsod-user-test-%RANDOM%
tests\crashes_test.exe "%UDIR%"
if errorlevel 1 set FAILED=1
set UF=%UDIR%\cli.json
.\diagnose.exe crashes add --crashes "%UF%" < tests\settings_files\crashes_add_no.txt >nul 2>&1
if exist "%UF%" (echo FAIL  crashes add without confirmation wrote a file & set FAILED=1) else (echo PASS  crashes add without confirmation writes nothing)
.\diagnose.exe crashes add --crashes "%UF%" < tests\settings_files\crashes_add_eof.txt >nul 2>&1
if exist "%UF%" (echo FAIL  crashes add with input cut off wrote a file & set FAILED=1) else (echo PASS  crashes add with input cut off writes nothing)
.\diagnose.exe crashes add --crashes "%UF%" < tests\settings_files\crashes_add_yes.txt >nul 2>&1
fc /b "%UF%" tests\settings_files\crashes_add_expected.json >nul
if errorlevel 1 (echo FAIL  crashes add: written file differs from expected & set FAILED=1) else (echo PASS  crashes add writes the expected entry)
.\diagnose.exe crashes list --crashes "%UF%" 2>&1 | find "0x124 WHEA_UNCORRECTABLE_ERROR" >nul
if errorlevel 1 (echo FAIL  crashes list should show the entry & set FAILED=1) else (echo PASS  crashes list shows code and name)
echo n| .\diagnose.exe crashes remove 1 --crashes "%UF%" >nul 2>&1
fc /b "%UF%" tests\settings_files\crashes_add_expected.json >nul
if errorlevel 1 (echo FAIL  crashes remove without confirmation changed the file & set FAILED=1) else (echo PASS  crashes remove without confirmation changes nothing)
if exist "%UF%.bak-*" (echo FAIL  cancelled commands made a backup & set FAILED=1) else (echo PASS  cancelled commands make no backup)
echo y| .\diagnose.exe crashes remove 1 --crashes "%UF%" >nul 2>&1
find "0x124" "%UF%" >nul
if errorlevel 1 (echo PASS  crashes remove deletes the entry) else (echo FAIL  crashes remove left the entry & set FAILED=1)
if exist "%UF%.bak-*" (echo PASS  crashes remove makes a backup) else (echo FAIL  crashes remove made no backup & set FAILED=1)
echo broken> "%UDIR%\bad.json"
.\diagnose.exe --strict --crashes "%UDIR%\bad.json" tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 2 (echo PASS  strict mode + bad crashes file: exit 2) else (echo FAIL  strict mode + bad crashes file: expected exit 2, got %errorlevel% & set FAILED=1)
.\diagnose.exe --crashes "%UDIR%\bad.json" tests\no_such.dmp >nul 2>&1
if %errorlevel% equ 1 (echo PASS  normal mode ignores a bad crashes file and keeps running) else (echo FAIL  normal mode should keep running: expected exit 1 [no dump], got %errorlevel% & set FAILED=1)
for %%g in (crashes.json crashes.json.tmp crashes.json.bak-20260101-0000) do call :ignore_check %%g || set FAILED=1
if exist samples\sample.dmp (call :user_render_check || set FAILED=1) else (echo SKIP  window vs CLI report with a user entry [no sample dumps])
if exist "%UDIR%" rd /s /q "%UDIR%"
exit /b 0

:ignore_check
git check-ignore -q %1 >nul 2>&1
if errorlevel 2 (echo SKIP  .gitignore check [no git, or not a git checkout]) else if errorlevel 1 (echo FAIL  %1 must be ignored by git & set FAILED=1) else (echo PASS  %1 is ignored by git)
exit /b 0

:user_render_check
set UTRY=0
:user_render_again
start "" /wait .\BlueScreenSavior.exe --render-to "%UDIR%\gui.html" samples --settings settings.example.json --no-events --crashes tests\settings_files\crashes_add_expected.json
.\diagnose.exe report samples --settings settings.example.json --no-events --crashes tests\settings_files\crashes_add_expected.json --no-open --out "%UDIR%\cli.html" >nul 2>&1
find "example.sys" "%UDIR%\cli.html" >nul
if errorlevel 1 (echo FAIL  CLI report should show the user entry & set FAILED=1 & exit /b 0)
fc /b "%UDIR%\gui.html" "%UDIR%\cli.html" >nul
if not errorlevel 1 (echo PASS  window content equals the CLI report with a user entry & exit /b 0)
if "%UTRY%"=="0" (set UTRY=1 & goto user_render_again)
echo FAIL  window content differs from the CLI report with a user entry
set FAILED=1
exit /b 0

:dist_check
rem Runs copies of the exes inside a fresh temp folder. BSS_TEST_HOME redirects LOCALAPPDATA and Documents there.
set DDIR=%TEMP%\bsod-dist-test-%RANDOM%
tests\dist_test.exe "%DDIR%" "%CD%"
if errorlevel 1 set FAILED=1
if exist "%DDIR%" rd /s /q "%DDIR%"
exit /b 0
