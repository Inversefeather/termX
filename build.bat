@echo off
setlocal
set BUILD_DIR=%~dp0build
if not exist "%BUILD_DIR%" mkdir "%BUILD_DIR%"
cmake -S "%~dp0" -B "%BUILD_DIR%" -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%BUILD_DIR%" -j 4 || exit /b 1
for %%D in (libssh2-1.dll libcrypto-3-x64.dll libssl-3-x64.dll libjsoncpp-26.dll) do (
  if exist "C:\msys64\ucrt64\bin\%%D" copy /Y "C:\msys64\ucrt64\bin\%%D" "%~dp0bin\" >nul
)
echo.
echo Build OK: %~dp0bin\TermX.exe
endlocal
