# build.ps1 - Dreamcast build of the port (sh-elf-gcc called directly, ninja for the graph).
#   powershell -File dc\build.ps1 [-Sweep] [-Clean]
# -Sweep compiles every object and keeps going past errors (ninja -k 0), without linking.
# All paths in build.ninja are relative to the repo root, so the space in "DC Projects" never
# reaches the compiler.
# -Prof builds in the sampling profiler (src/platform/dreamcast/prof.cpp).
# -Release leaves the debug trace out: printing to the serial port costs time on a console.
# Use it for any disc that will be burned.
param([switch]$Sweep, [switch]$Clean, [switch]$Prof, [switch]$Release, [switch]$SlowDrive, [switch]$CdLog, [switch]$AlignCheck)
$port = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$tc = 'C:/DreamSDK/opt/toolchains/dc'
$ninja = 'C:\DreamSDK\mingw64\bin\ninja.exe'
$out = 'build/dc'

# Shared translation units: the first set(RE1_SOURCES ...) block of CMakeLists.txt.
$cm = Get-Content "$port\CMakeLists.txt" -Raw
$block = [regex]::Match($cm, 'set\(RE1_SOURCES(.*?)\n\)', 'Singleline').Groups[1].Value
$srcs = @($block -split "`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '^src/.*\.cpp$' })
# The PC's own features - HD textures, .webp backgrounds, TrueType fonts, the PC OPTIONS menu -
# stay out; src/platform/dreamcast/pc_only.cpp answers their calls with "not here".
$pcOnly = @('src/system/HdTextures.cpp', 'src/system/WebpImage.cpp', 'src/game/HdText.cpp',
    'src/game/TitleMenuFont.cpp', 'src/game/GameOptions.cpp', 'src/game/RoomBackgroundWebp.cpp')
$srcs = @($srcs | Where-Object { $pcOnly -notcontains $_ })
$srcs += @(Get-ChildItem "$port\src\platform\dreamcast" -Include *.cpp, *.c, *.S -Recurse -File |
    ForEach-Object { 'src/platform/dreamcast/' + $_.Name })
$srcs += @('src/marni/MarniDX_PVR.cpp')

$arch = '-m4-single -ml -mfsrra -mfsca -matomic-model=soft-gusa -ftls-model=local-exec'
$common = "$arch -O2 -g -w -fno-PIC -fomit-frame-pointer -ffunction-sections -fdata-sections " +
    "-D__DREAMCAST__ -D_arch_dreamcast -D_arch_sub_pristine -DRE1_DREAMCAST -DRE1_DC_TRACE -Isrc " +
    "-isystem $tc/kos/include -isystem $tc/kos/kernel/arch/dreamcast/include " +
    "-isystem $tc/kos/addons/include -isystem $tc/kos-ports/include"

# The profiler prints long sample lines; the trace text of a normal build lands in the middle
# of them and breaks them, so a -Prof build is otherwise silent.
if ($Prof) { $common = $common.Replace(' -DRE1_DC_TRACE', '') + ' -DRE1_DC_PROF' }
if ($Release) { $common = $common.Replace(' -DRE1_DC_TRACE', '') }
# -SlowDrive makes the disc driver wait like a real drive (the emulator's answers at once).
if ($SlowDrive) { $common += ' -DRE1_DC_SLOWDRIVE' }
# -AlignCheck: every 16- and 32-bit access through a pointer is tested for a misaligned address
# (the compiler's alignment sanitizer, recover mode; src/platform/dreamcast/aligncheck.c is the
# handler and prints ALIGN lines). A real SH4 stops with an address error on such an access and
# Flycast - dynarec or interpreter - does not, so this is the only way to see them before a
# burn. The binary is much bigger: run it with run_dc.ps1 -Ram32 (go.ps1 -AlignCheck does).
if ($AlignCheck) { $common += ' -fsanitize=alignment -fsanitize-recover=alignment -DRE1_DC_ALIGNCHECK' }
# -CdLog prints every file open (an OPEN line), for dc\disc_order.py.
if ($CdLog) { $common += ' -DRE1_DC_CDLOG' }

# The per-frame hot spots (profiler) and the movie decoder are built at -O3.
$hot = @('src/game/TmdRenderer.cpp', 'src/game/SpriteRenderer.cpp', 'src/game/Rendering.cpp', 'src/marni/MarniDX_PVR.cpp',
    'src/platform/dreamcast/plm_impl.c', 'src/platform/dreamcast/audio.cpp', 'src/platform/dreamcast/video.cpp')

$n = @()
$n += "cxx =$tc/sh-elf/bin/sh-elf-g++.exe"
$n += "cc = $tc/sh-elf/bin/sh-elf-gcc.exe"
$n += "cflags = $common"
# The link script is KOS's own with SUBALIGN(4) on .rodata, .data and .bss: with -fdata-sections every
# global object is its own input section, so this starts each of them on a 4-byte boundary. The
# game's structures are #pragma pack(1) (the PC layout), which lets the linker put a global of such
# a type at an odd address; code that then takes a member's address as an ordinary pointer faults
# on a real SH4 (address error) and nowhere else. Disc 1 froze in the main hall on exactly that.
$n += "ldflags = $arch -Wl,--gc-sections -Wl,--wrap=fopen -Wl,--wrap=fclose -Wl,-Map=$out/re1.map -Tdc/shlelf_align4.xc -nostdlib -L$tc/kos/lib/dreamcast -L$tc/kos/addons/lib/dreamcast -L$tc/kos-ports/lib"
$n += 'rule cxx'
$n += '  command = $cxx $cflags -std=gnu++17 -fno-rtti -MMD -MF $out.d -c $in -o $out'
$n += '  depfile = $out.d'
$n += '  deps = gcc'
$n += '  description = CXX $in'
$n += 'rule cc'
$n += '  command = $cc $cflags -MMD -MF $out.d -c $in -o $out'
$n += '  depfile = $out.d'
$n += '  deps = gcc'
$n += '  description = CC $in'
$n += 'rule link'
$n += '  command = $cxx $cflags $ldflags $in -o $out -Wl,--start-group -lkallisti -lz -lc -lgcc -lm -lstdc++ -Wl,--end-group'
$n += '  description = LINK $out'
$objs = @()
foreach ($s in $srcs) {
    $o = "$out/obj/" + ($s -replace '^src/', '' -replace '\.(cpp|c|S)$', '.o')
    $rule = if ($s -match '\.cpp$') { 'cxx' } else { 'cc' }
    $n += "build ${o}: $rule $s"
    if ($hot -contains $s) { $n += "  cflags = $common -O3" }
    $objs += $o
}
$n += "build objs: phony $($objs -join ' ')"
$n += "build $out/re1.elf: link $($objs -join ' ')"
$n += 'default ' + $(if ($Sweep) { 'objs' } else { "$out/re1.elf" })

if ($Clean) { Remove-Item "$port\build\dc" -Recurse -Force -ErrorAction SilentlyContinue }
New-Item -ItemType Directory -Force "$port\build\dc" | Out-Null
Set-Content "$port\build\dc\build.ninja" $n -Encoding ascii

$log = "$port\build\dc\build.log"
$ninjaArgs = @('-f', "$out/build.ninja")
if ($Sweep) { $ninjaArgs += @('-k', '0') }
$p = Start-Process -FilePath $ninja -ArgumentList $ninjaArgs -WorkingDirectory $port -NoNewWindow -PassThru `
    -RedirectStandardOutput $log -RedirectStandardError "$log.err"
$null = $p.Handle
$p.WaitForExit()
$text = Get-Content $log
$failed = @($text | Where-Object { $_ -match '^FAILED: ' })
$errs = @($text | Where-Object { $_ -match ': (fatal )?error:' -or $_ -match 'undefined reference' })
"exit $($p.ExitCode)  sources $($srcs.Count)  failed objects $($failed.Count)  error lines $($errs.Count)  log: $log"
exit $p.ExitCode
