@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0" || exit /b 1
set "PYTHONPATH="
set "PYTHONHOME="
set "PYTHONNOUSERSITE=1"
set "FF6_PACK=%LOCALAPPDATA%\FF6AdvanceBuild\tools-1.0.14"
if exist "%FF6_PACK%\python\python.exe" goto run
echo Preparing the portable Windows compiler and Python. First download is about 200 MB.
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; $p=$env:FF6_PACK; $stage=$p+'.'+[guid]::NewGuid().ToString('N'); New-Item -Type Directory -Force $stage | Out-Null; $z=$stage+'.zip'; try { curl.exe -fSL --retry 3 -o $z 'https://github.com/RetroPortingToolKit/RetroPorting-Toolchains/releases/download/v1.0.14/cmake-clang-v1-windows-x64.zip'; if ($LASTEXITCODE -ne 0 -or (Get-FileHash -LiteralPath $z -Algorithm SHA256).Hash -ne '28da9742385e7ff875b3d9311e8ed89dbdc84f27b6ecba2bc0d0acc11f6d2b4d') {throw 'Toolchain download failed verification'}; tar.exe -xf $z -C $stage; if ($LASTEXITCODE -ne 0) {throw 'Cannot extract the Windows toolchain'}; $root=$stage; if (!(Test-Path -LiteralPath ($root+'\bin\cmake.exe'))) {$root=(Get-ChildItem -LiteralPath $stage -Directory | Select-Object -First 1).FullName}; if (!(Test-Path -LiteralPath ($root+'\python\python.exe'))) {throw 'Unexpected toolchain layout'}; [IO.Directory]::Move($root,$p) } finally { Remove-Item -LiteralPath $z -Force -ErrorAction SilentlyContinue }"
if errorlevel 1 goto failed
:run
"%FF6_PACK%\python\python.exe" -u -X utf8 "%~dp0windows\build.py" %*
if errorlevel 1 goto failed
popd
exit /b 0
:failed
echo.
echo Setup stopped. See the message above and windows-build.log when available.
if not defined CI pause
popd
exit /b 1
