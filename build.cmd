@echo off
rem Compila AltairHoodShadow.asi (x86) com o MSVC do Visual Studio 2026.
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist bin mkdir bin
if not exist build mkdir build
cl /nologo /O2 /Oy- /W4 /WX /MT /GS /TC /c src\hoodshadow.c /Fobuild\hoodshadow.obj || exit /b 1
link /nologo /DLL /OUT:bin\AltairHoodShadow.asi /PDB:build\AltairHoodShadow.pdb /PDBALTPATH:AltairHoodShadow.pdb /DEBUG build\hoodshadow.obj || exit /b 1
echo OK: bin\AltairHoodShadow.asi
