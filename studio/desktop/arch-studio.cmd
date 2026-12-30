@echo off
setlocal DisableDelayedExpansion
set "runtime=%~dp0..\node_modules\electron\dist\electron.exe"
if not exist "%runtime%" (
  echo Native Electron runtime missing. Build arch-studio-runtime first. 1>&2
  exit /b 1
)
set "assets_dir=%ARCH_STUDIO_ASSETS_DIR%"
if not defined assets_dir set "assets_dir=%~dp0..\dist"
if not exist "%assets_dir%\index.html" (
  echo Production assets missing. Run the Studio production build first. 1>&2
  exit /b 1
)
"%runtime%" "%~dp0main.cjs" %*
