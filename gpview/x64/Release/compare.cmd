@echo off
chcp 65001 >nul
set "gpview=E:\galaxy_group\Projects\Sources\Design\cossacks-1.52-platform\gpview\x64\Release\gpview.exe"
set "src1=E:\galaxy_group\Projects\Sources\Design\cossacks-1.52-platform\web\data\ru\interface\multi_opt.gp"
set "dst1=E:\galaxy_group\Projects\Sources\Design\cossacks-1.52-platform\gpview\x64\Release\out\ru"

set "src2=E:\galaxy_group\Projects\Sources\Design\cossacks-1.52-platform\web\data\en\interface\multi_opt.gp"
set "dst2=E:\galaxy_group\Projects\Sources\Design\cossacks-1.52-platform\gpview\x64\Release\out\en"

echo [1/2] Распаковываю русскую версию...
"%gpview%" "%src1%" "%dst1%"
if errorlevel 1 (
    echo ОШИБКА при распаковке RU. Проверьте пути и наличие папки "2" с палитрами рядом с gpview.exe.
    pause
    exit /b 1
)

echo [2/2] Распаковываю английскую версию...
"%gpview%" "%src2%" "%dst2%"
if errorlevel 1 (
    echo ОШИБКА при распаковке EN.
    pause
    exit /b 1
)

echo Готово! Проверьте папки out\ru и out\en.
pause
