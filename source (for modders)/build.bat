@echo off
rem Builds build\Release\MatchingOutfits.asi with Visual Studio 2022. Copies nothing to the game.
setlocal
cd /d "%~dp0"
set "CMAKE=cmake"
where cmake >nul 2>nul && goto build
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
for /f "usebackq delims=" %%V in (`vswhere.exe -version "[17,18)" -property installationPath`) do set "CMAKE=%%V\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
popd
:build
"%CMAKE%" -S . -B build -G "Visual Studio 17 2022" -A x64 || goto failed
"%CMAKE%" --build build --config Release || goto failed
echo.
echo Built: build\Release\MatchingOutfits.asi
pause
exit /b 0
:failed
echo.
echo The build failed. See the messages above.
pause
exit /b 1
