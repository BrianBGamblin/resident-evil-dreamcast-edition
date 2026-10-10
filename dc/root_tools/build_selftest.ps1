# Builds the asset migrator's headless driver (re1am_selftest.exe) without Qt or cmake.
$root = 'A:\DC Projects\RE1-GODA'
$am = "$root\ref\resident-evil-pc-decomp\tools\asset_migrator"
$out = "$root\tools\bin"
$obj = "$root\tools\obj"
New-Item -ItemType Directory -Force $out, $obj | Out-Null
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$srcs = (Get-ChildItem "$am\src\core\*.cpp" | ForEach-Object { '"' + $_.FullName + '"' }) -join ' '
$cmd = "`"$vcvars`" >nul && cl /nologo /std:c++17 /O2 /EHsc /utf-8 /W3 /MP /I`"$am\src`" /Fo`"$obj\\`" /Fe`"$out\re1am_selftest.exe`" `"$am\tests\selftest.cpp`" $srcs"
$bat = "$obj\build.bat"
Set-Content $bat "@echo off`r`n$cmd" -Encoding ascii
cmd /c $bat
