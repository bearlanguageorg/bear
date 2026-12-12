@echo off
rem rivr - build with Microsoft's compiler: build\rivr.exe
rem (from a Visual Studio "x64" or "x86 Native Tools" prompt, which has cl on the PATH)
rem Copyright (C) 2026 Rene Rebe <rene@exactco.de>
rem SPDX-License-Identifier: GPL-2.0-only
setlocal enabledelayedexpansion
cd /d "%~dp0"
set FLAGS=/nologo /c /MP /O2 /std:c++17 /EHs-c- /GR- /W2 /wd4146 /wd4319 /wd4804 /wd4805 /wd4806 /bigobj /D_CRT_SECURE_NO_WARNINGS /D_CRT_NONSTDC_NO_WARNINGS /I. /Icomp /Icomp\msvc
rem sources of one name (emit.cc, isel.cc) are in many directories: objects by directory
set DIRS=comp front codegen
for /d %%d in (codegen\*) do set DIRS=!DIRS! %%d
for %%d in (%DIRS%) do (
  set O=build\msvc\%%d
  if not exist "!O!" mkdir "!O!"
  cl %FLAGS% /Fo"!O!\\" %%d\*.cc || exit /b 1
)
dir /s /b build\msvc\*.obj > build\msvc\objs.rsp
rem the stack of a Linux process: the recursive passes need more than Windows' 1 MiB
link /nologo /OUT:build\rivr.exe /STACK:8388608 @build\msvc\objs.rsp
