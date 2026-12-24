@echo off
if exist "%~dp0subpkg\subpkg.sb" (
    "%~dp0subi.exe" "%~dp0subpkg\subpkg.sb" %*
) else if exist "%~dp0..\lib\sub\subpkg\subpkg.sb" (
    "%~dp0subi.exe" "%~dp0..\lib\sub\subpkg\subpkg.sb" %*
) else (
    echo subpkg: could not locate subpkg.sb 1>&2
    exit /b 1
)
