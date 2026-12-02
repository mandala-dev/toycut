@echo off
setlocal
cd /d "%~dp0" || exit /b 1
set "currentBranch="
for /f "delims=" %%B in ('git branch --show-current') do set "currentBranch=%%B"
if not "%currentBranch%"=="main" (
    echo Run this script on main. 1>&2
    exit /b 1
)
set "files=bitgui assets AGENTS.md README.md src/main.cpp src/media.cpp src/media.hpp src/render.cpp tests/export.py update-git.bat"
git add -A -- %files% || exit /b 1
git diff --cached --check -- %files% || exit /b 1
git diff --cached --quiet -- %files%
if errorlevel 2 exit /b 1
if errorlevel 1 (
    git commit --only -m "Support frame-accurate clip placement and adopt the .shader effect extension" -- %files% || exit /b 1
)
git push -u origin main || exit /b 1
