@echo off
setlocal
cd /d "%~dp0" || exit /b 1
set "currentBranch="
for /f "delims=" %%B in ('git branch --show-current') do set "currentBranch=%%B"
if not "%currentBranch%"=="main" (
    echo Run this script on main. 1>&2
    exit /b 1
)
set "files=bitgui LICENSE README.md update-git.bat"
git add -A -- %files% || exit /b 1
git diff --cached --check -- %files% || exit /b 1
git diff --cached --quiet -- %files%
if errorlevel 2 exit /b 1
if errorlevel 1 (
    git commit --only -m "License ToyCut under GPL-2.0-or-later and sync licensed BitGUI with ToyFix" -- %files% || exit /b 1
)
git push -u origin main || exit /b 1
