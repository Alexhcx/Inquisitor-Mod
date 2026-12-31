@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvarsamd64_x86.bat"
if errorlevel 1 exit /b 1

if not exist "%~dp0build" mkdir "%~dp0build"
pushd "%~dp0build"

echo [1/9] Compiling 32-bit d3d8.dll proxy mod...
cl /nologo /O2 /MT /W4 /EHsc /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:d3d8.dll ^
   ..\src\dllmain.cpp ^
   ..\src\config.cpp ^
   ..\src\logger.cpp ^
   ..\src\iat_hook.cpp ^
   ..\src\engine_patches.cpp ^
   ..\src\skill_fixes.cpp ^
   ..\src\spell_fixes.cpp ^
   ..\src\enemy_fixes.cpp ^
   ..\src\quest_fixes.cpp ^
   ..\src\ui_scaling.cpp ^
   ..\src\companion_qol.cpp ^
   ..\src\stamina_qol.cpp ^
   ..\src\magic_lore.cpp ^
   ..\src\quest_item_guard.cpp ^
   ..\src\relic_class_loot.cpp ^
   ..\src\shop_overhaul.cpp ^
   ..\src\floating_damage.cpp ^
   ..\src\durability_qol.cpp ^
   ..\src\stackable_items.cpp ^
   ..\src\potion_hotkeys.cpp ^
   ..\src\graphics_enhancements.cpp ^
   ..\src\memory_guard.cpp ^
   ..\src\save_guard.cpp ^
   ..\src\hud_overlay.cpp ^
   ..\src\camera_zoom.cpp ^
   ..\src\d3d8_hooks.cpp ^
   /LD /link /DEF:..\src\d3d8.def user32.lib kernel32.lib /OPT:REF /OPT:ICF
if errorlevel 1 (
    popd
    exit /b 1
)

copy /Y "..\config\InquisitorMod.ini" "InquisitorMod.ini" >nul

echo [2/9] Compiling 32-bit integration test harness...
cl /nologo /O2 /MT /W4 /EHsc /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_d3d8_mod.exe ^
   ..\tests\test_d3d8_mod.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

echo [3/9] Compiling 32-bit spell fixes unit tests...
cl /nologo /O2 /MT /W4 /EHsc /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_spell_fixes.exe ^
   ..\tests\test_spell_fixes.cpp ^
   ..\src\spell_fixes.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

echo [4/9] Compiling 32-bit enemy fixes unit tests...
cl /nologo /O2 /MT /W4 /EHsc /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_enemy_fixes.exe ^
   ..\tests\test_enemy_fixes.cpp ^
   ..\src\enemy_fixes.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

echo [5/9] Compiling 32-bit durability QoL unit tests...
cl /nologo /O2 /MT /W4 /EHsc /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_durability_qol.exe ^
   ..\tests\test_durability_qol.cpp ^
   ..\src\durability_qol.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

echo [6/9] Compiling 32-bit quest fixes unit tests...
cl /nologo /O2 /MT /W4 /EHsc /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_quest_fixes.exe ^
   ..\tests\test_quest_fixes.cpp ^
   ..\src\quest_fixes.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

echo [7/9] Compiling 32-bit stackable items unit tests...
cl /nologo /O2 /MT /W4 /EHsc /DSTACKABLE_ITEMS_UNIT_TEST /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_stackable_items.exe ^
   ..\tests\test_stackable_items.cpp ^
   ..\src\stackable_items.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

echo [8/9] Compiling 32-bit potion hotkeys unit tests...
cl /nologo /O2 /MT /W4 /EHsc /DPOTION_HOTKEYS_UNIT_TEST /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_potion_hotkeys.exe ^
   ..\tests\test_potion_hotkeys.cpp ^
   ..\src\potion_hotkeys.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

echo [9/9] Compiling 32-bit graphics enhancements unit and GPU shader tests...
cl /nologo /O2 /MT /W4 /EHsc /DGRAPHICS_UNIT_TEST /D_CRT_SECURE_NO_WARNINGS ^
   /Fe:test_graphics.exe ^
   ..\tests\test_graphics.cpp ^
   ..\src\graphics_enhancements.cpp ^
   /link user32.lib kernel32.lib
if errorlevel 1 (
    popd
    exit /b 1
)

popd
echo Build succeeded! Output in %~dp0build\
exit /b 0
