# Builds Atavachron as a VST3 plug-in for this PC, checks it, and puts it where hosts look for plug-ins.
#
#   powershell -ExecutionPolicy Bypass -File build.ps1              builds build\Atavachron.vst3 - the folder a host wants
#   powershell -ExecutionPolicy Bypass -File build.ps1 -Check       ... and checks it: vst3_check loads it the way a host does,
#                                                                   plays sound through it, compares that with ud_host, opens
#                                                                   the window and clicks in it; pictures: build\check
#   powershell -ExecutionPolicy Bypass -File build.ps1 -Validate    ... and has two programs of others test it:
#                                                                   Steinberg's own validator, built here from the sources of
#                                                                   the VST3 SDK (fetched with git the first time, 33 MB), and
#                                                                   pluginval of Tracktion (fetched from GitHub, 2.4 MB)
#       -Strictness 10                                              how hard pluginval tries, 1..10 (5: what hosts need)
#   powershell -ExecutionPolicy Bypass -File build.ps1 -Install     ... and copies it to %LOCALAPPDATA%\Programs\Common\VST3, the
#                                                                   user's own VST3 folder: no administrator needed, and Cubase
#                                                                   (11 and later) looks there. Close the host first.
#   powershell -ExecutionPolicy Bypass -File build.ps1 -Uninstall   takes it away from there again
#   powershell -ExecutionPolicy Bypass -File build.ps1 -Linux       ... and builds it for Linux too (x86-64, glibc 2.29 and later):
#                                                                   build\linux\Atavachron.vst3, the same zig from here. With
#                                                                   -Check and -Validate its checks run in WSL (-Distribution,
#                                                                   Ubuntu 24.04 with Xvfb, Cairo and fonts): vst3_check built
#                                                                   for Linux - its window driven on Xvfb too -, Steinberg's
#                                                                   validator built for Linux, and pluginval for Linux
#
# Nothing of this shows a window: the plug-in's own is opened where it cannot be seen - by vst3_check in a window
# that lets everything through, by pluginval on a desktop of its own (vst3_check unseen).
#
# Needs the zig toolchain (https://ziglang.org/download/, x86_64-windows) unpacked in toolchain\ at the top of the
# repository, and Steinberg's C header of the VST3 interfaces, reference\vst3_c_api\vst3_c_api.h - fetched with git
# when it is not there.
param(
    [switch]$Check,
    [switch]$Validate,
    [ValidateRange(1, 10)]
    [int]$Strictness = 10,
    [switch]$Install,
    [switch]$Uninstall,
    [switch]$Linux,
    [string]$Distribution = 'Ubuntu-24.04'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$firmware = Split-Path -Parent $here
$name = 'Atavachron'
$sdk_version = 'v3.8.1_build_84'                   # the tag of Steinberg's repositories the plug-in was written against
$user_folder = Join-Path $env:LOCALAPPDATA 'Programs\Common\VST3'
$installed = Join-Path $user_folder "$name.vst3"

if ($Uninstall) {
    if (Test-Path $installed) {
        try {
            Remove-Item $installed -Recurse -Force
            Write-Output "removed: $installed"
        } catch {
            Write-Output "cannot remove $installed - is a host still using it?"
            exit 1
        }
    } else {
        Write-Output "not installed: $installed"
    }
    exit 0
}

$zig = Get-ChildItem (Join-Path $firmware 'toolchain') -Filter zig.exe -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $zig) {
    Write-Output 'no zig.exe under toolchain\: unpack https://ziglang.org/download/ (x86_64-windows) there'
    exit 1
}
# zig keeps what it has compiled before; inside the project, not in the user's profile.
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $firmware 'toolchain\zig-cache'
$env:ZIG_LOCAL_CACHE_DIR = $env:ZIG_GLOBAL_CACHE_DIR

# Fetches one of Steinberg's repositories, at the version above, unless it is there already.
function Get-Sources([string]$repository, [string]$folder) {
    if (Test-Path $folder) { return }
    $git = Get-Command git -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
    if (-not $git -and (Test-Path 'C:\Git\cmd\git.exe')) { $git = 'C:\Git\cmd\git.exe' }
    if (-not $git) {
        Write-Output "no $folder and no git to fetch it: https://github.com/steinbergmedia/$repository"
        exit 1
    }
    & $git -c advice.detachedHead=false clone --quiet --depth 1 --branch $sdk_version "https://github.com/steinbergmedia/$repository.git" $folder
    if ($LASTEXITCODE -ne 0) { Write-Output "could not fetch $repository"; exit 1 }
}

# Steinberg's header: one file, the VST3 interfaces as C structures.
Get-Sources 'vst3_c_api' (Join-Path $firmware 'reference\vst3_c_api')

$build = Join-Path $here 'build'
$objects = Join-Path $build 'obj'
$bundle = Join-Path $build "$name.vst3"
$inside = Join-Path $bundle 'Contents\x86_64-win'
New-Item -ItemType Directory -Force -Path $objects, $inside | Out-Null

# The plug-in. -ffp-contract=off: computed exactly as in the firmware and in ud_host. -mcpu=baseline: for any 64-bit
# processor, not only the one of this PC. The file with the symbols for a debugger stays in build\obj.
$library = Join-Path $objects "$name.vst3"
& $zig.FullName c++ -std=c++17 -O2 -ffp-contract=off -Wall -Wextra -shared -target x86_64-windows-gnu -mcpu=baseline `
    (Join-Path $here 'multitap_vst3.cpp') -o $library -lgdi32 -luser32 -ld2d1 -ldwrite
if ($LASTEXITCODE -ne 0) { Write-Output 'the build failed'; exit 1 }
$plugin = Join-Path $inside "$name.vst3"
try {
    Copy-Item $library $plugin -Force
} catch {
    Write-Output "cannot write $plugin - is a host using it?"
    exit 1
}
Write-Output ("built: {0}  ({1:N0} bytes)" -f $bundle, (Get-Item $plugin).Length)

# Linux: the same source, the same zig; glibc 2.29 at least (Ubuntu 20.04, Debian 11), libc++ inside the file, and only
# the four functions a host and the checks call are exported.
$linux_build = Join-Path $build 'linux'
$linux_bundle = Join-Path $linux_build "$name.vst3"
$linux_plugin = Join-Path $linux_bundle "Contents\x86_64-linux\$name.so"
if ($Linux) {
    New-Item -ItemType Directory -Force -Path (Split-Path $linux_plugin) | Out-Null
    & $zig.FullName c++ -std=c++17 -O2 -ffp-contract=off -Wall -Wextra -shared -fPIC -fvisibility=hidden -target x86_64-linux-gnu.2.31 `
        -mcpu=baseline -s (Join-Path $here 'multitap_vst3.cpp') -o $linux_plugin
    if ($LASTEXITCODE -ne 0) { Write-Output 'the Linux build failed'; exit 1 }
    Write-Output ("built: {0}  ({1:N0} bytes)" -f $linux_bundle, (Get-Item $linux_plugin).Length)
}

# A path of this PC as WSL sees it: C:\a\b -> /mnt/c/a/b
function ConvertTo-WslPath([string]$path) {
    $full = [IO.Path]::GetFullPath($path)
    return '/mnt/' + $full.Substring(0, 1).ToLower() + ($full.Substring(2) -replace '\\', '/')
}

# Runs a bash script in the Linux distribution, as root, and returns its exit code; what it prints is shown.
function Invoke-Linux([string]$script_name, [string]$script) {
    $file = Join-Path $linux_build $script_name
    [IO.File]::WriteAllText($file, ($script -replace "`r`n", "`n"), (New-Object Text.UTF8Encoding($false)))
    $env:WSL_UTF8 = '1'
    & wsl.exe -d $Distribution -u root -- bash (ConvertTo-WslPath $file)
    return $LASTEXITCODE
}

$failures = 0
$checker = Join-Path $objects 'vst3_check.exe'
if ($Check -or $Validate) {
    & $zig.FullName c++ -std=c++17 -O2 -ffp-contract=off -Wall -Wextra '-Wl,--stack,16777216' (Join-Path $here 'vst3_check.cpp') -o $checker -lgdi32 -luser32
    if ($LASTEXITCODE -ne 0) { Write-Output 'vst3_check: the build failed'; exit 1 }
}

if ($Check) {
    # ud_host, for the files the plug-in's sound is compared with - where its source is there (the pedal's firmware
    # tree); without it vst3_check still compares the plug-in with the pedal played directly.
    $compare = @()
    $host_source = Join-Path $firmware 'host\ud_host.cpp'
    if (Test-Path $host_source) {
        $host_folder = Join-Path $firmware 'host\build'
        New-Item -ItemType Directory -Force -Path $host_folder | Out-Null
        $host_program = Join-Path $host_folder 'ud_host.exe'
        & $zig.FullName c++ -std=c++17 -O2 -ffp-contract=off -Wall -Wextra '-Wl,--stack,16777216' $host_source -o $host_program
        if ($LASTEXITCODE -ne 0) { Write-Output 'ud_host: the build failed'; exit 1 }
        $compare = @('--ud-host', $host_program)
    }
    & $checker $plugin (Join-Path $build 'check') @compare
    if ($LASTEXITCODE -ne 0) { $failures += 1 }

    if ($Linux) {
        # vst3_check for Linux: the sound, the state and the patterns, compared with the pedal played directly; it
        # works in a folder of the Linux file system, where the plug-in is copied - not through the drive of this PC.
        $linux_checker = Join-Path $linux_build 'vst3_check'
        & $zig.FullName c++ -std=c++17 -O2 -ffp-contract=off -Wall -Wextra -target x86_64-linux-gnu.2.31 -mcpu=baseline `
            (Join-Path $here 'vst3_check.cpp') -o $linux_checker -ldl
        if ($LASTEXITCODE -ne 0) { Write-Output 'vst3_check for Linux: the build failed'; exit 1 }
        $report = Join-Path $linux_build 'check.txt'
        $code = Invoke-Linux 'check.sh' @"
set -u
work=/root/atavachron-check
rm -rf `$work && mkdir -p `$work/vst3 `$work/check
cp -r '$(ConvertTo-WslPath $linux_bundle)' `$work/vst3/
cp '$(ConvertTo-WslPath $linux_checker)' `$work/vst3_check && chmod +x `$work/vst3_check
xvfb-run -a -s '-screen 0 2560x1600x24' `$work/vst3_check `$work/vst3/$name.vst3/Contents/x86_64-linux/$name.so `$work/check > '$(ConvertTo-WslPath $report)' 2>&1
code=`$?
rm -rf '$(ConvertTo-WslPath (Join-Path $build 'check_linux'))' && cp -r `$work/check '$(ConvertTo-WslPath (Join-Path $build 'check_linux'))'
exit `$code
"@
        Get-Content $report | Where-Object { $_ -match '^FAIL' } | ForEach-Object { Write-Output ("Linux: " + $_) }
        $summary = Get-Content $report | Select-Object -Last 1
        Write-Output ("Linux ({0}): {1}" -f $Distribution, $summary)
        if ($code -ne 0) { $failures += 1 }
    }
}

if ($Validate) {
    # Steinberg's validator: the program their SDK builds to test a plug-in, from the SDK's sources. Which ones, the
    # SDK's own list for it says (CMake); added are those of the libraries it is linked with there.
    $sdk = Join-Path $firmware 'reference\vst3sdk'
    Get-Sources 'vst3_base' (Join-Path $sdk 'base')
    Get-Sources 'vst3_pluginterfaces' (Join-Path $sdk 'pluginterfaces')
    Get-Sources 'vst3_public_sdk' (Join-Path $sdk 'public.sdk')
    $validator = Join-Path $objects 'validator.exe'
    if (-not (Test-Path $validator)) {
        $sample = Join-Path $sdk 'public.sdk\samples\vst-hosting\validator'
        $sources = @(Select-String -Path (Join-Path $sample 'CMakeLists.txt') -Pattern '\$\{SDK_ROOT\}/(\S+\.cpp)' -AllMatches |
            ForEach-Object { $_.Matches } | ForEach-Object { $_.Groups[1].Value } |
            Where-Object { $_ -notmatch 'module_linux' } | ForEach-Object { Join-Path $sdk $_ })
        $sources += 'main.cpp', 'usediids.cpp', 'validator.cpp' | ForEach-Object { Join-Path $sample "source\$_" }
        $sources += 'connectionproxy.cpp', 'eventlist.cpp', 'hostclasses.cpp', 'module.cpp', 'module_win32.cpp', 'parameterchanges.cpp',
            'pluginterfacesupport.cpp', 'processdata.cpp' | ForEach-Object { Join-Path $sdk "public.sdk\source\vst\hosting\$_" }
        $sources += 'commoniids.cpp', 'commonstringconvert.cpp', 'openurl.cpp', 'readfile.cpp', 'threadchecker_win32.cpp' |
            ForEach-Object { Join-Path $sdk "public.sdk\source\common\$_" }
        $sources += 'utility\stringconvert.cpp', 'vstinitiids.cpp', 'vstpresetfile.cpp' | ForEach-Object { Join-Path $sdk "public.sdk\source\vst\$_" }
        $sources += Get-ChildItem (Join-Path $sdk 'base\source'), (Join-Path $sdk 'base\thread\source'), (Join-Path $sdk 'pluginterfaces\base') -Filter *.cpp |
            ForEach-Object { $_.FullName }
        $sources = @($sources | Select-Object -Unique)
        # -w: the SDK is written for Microsoft's compiler and this one has a lot to say about it. -municode: it starts at wmain.
        & $zig.FullName c++ -std=c++17 -O1 -w -DNDEBUG -DRELEASE=1 -DUNICODE -D_UNICODE -municode -I $sdk @sources -o $validator `
            -lole32 -lshell32 -luuid -lshlwapi
        if ($LASTEXITCODE -ne 0) { Write-Output "Steinberg's validator: the build failed"; exit 1 }
    }
    $steinberg_report = Join-Path $build 'steinberg_validator.txt'
    $run = Start-Process -FilePath $validator -ArgumentList @('-e', ('"{0}"' -f $bundle)) -Wait -PassThru -NoNewWindow `
        -RedirectStandardOutput $steinberg_report -RedirectStandardError (Join-Path $build 'steinberg_validator_errors.txt')
    $result = Select-String -Path $steinberg_report -Pattern 'Result: (\d+) tests passed, (\d+) tests failed' | Select-Object -Last 1
    if ($run.ExitCode -eq 0 -and $result -and $result.Matches[0].Groups[2].Value -eq '0') {
        Write-Output ("Steinberg's validator ({0}, all its tests): {1} passed, 0 failed  ({2})" -f $sdk_version, $result.Matches[0].Groups[1].Value, $steinberg_report)
        Select-String -Path $steinberg_report -Pattern 'Warning' | ForEach-Object { Write-Output ("    it remarks: {0}" -f ($_.Line -replace '^Info:\s*', '').Trim()) }
    } else {
        Write-Output ("Steinberg's validator: FAILED (exit code {0}) - see {1}" -f $run.ExitCode, $steinberg_report)
        Select-String -Path $steinberg_report -Pattern 'XXXXXXX Failed' -Context 6, 0 | Select-Object -First 5 | ForEach-Object { Write-Output $_.ToString() }
        $failures += 1
    }

    # pluginval: every test, also those that open the plug-in's window - on a desktop of its own, unseen.
    $pluginval_folder = Join-Path $firmware 'toolchain\pluginval'
    $pluginval = Join-Path $pluginval_folder 'pluginval.exe'
    if (-not (Test-Path $pluginval)) {
        New-Item -ItemType Directory -Force -Path $pluginval_folder | Out-Null
        $archive = Join-Path $pluginval_folder 'pluginval_Windows.zip'
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        $ProgressPreference = 'SilentlyContinue'
        Invoke-WebRequest -UseBasicParsing -Uri 'https://github.com/Tracktion/pluginval/releases/latest/download/pluginval_Windows.zip' -OutFile $archive
        Expand-Archive -Path $archive -DestinationPath $pluginval_folder -Force
        Remove-Item $archive
    }
    $report = Join-Path $build 'pluginval.txt'
    & $checker unseen $report $pluginval --strictness-level $Strictness --timeout-ms 120000 --vst3validator $validator --validate $bundle
    $code = $LASTEXITCODE
    $lines = @(Get-Content $report)
    $tests = @($lines | Where-Object { $_ -match '^Starting tests in: ' }).Count
    if ($code -eq 0 -and ($lines -contains 'SUCCESS')) {
        Write-Output ("pluginval {0}, strictness {1}, with its tests of the window: {2} groups of tests, all passed  ({3})" -f `
            (Get-Item $pluginval).VersionInfo.ProductVersion, $Strictness, $tests, $report)
    } else {
        Write-Output ("pluginval: FAILED (exit code {0}) - see {1}" -f $code, $report)
        $lines | Where-Object { $_ -match '!!!|FAILED|failed' } | Select-Object -First 20 | ForEach-Object { Write-Output ("    " + $_) }
        $failures += 1
    }

    if ($Linux) {
        # Steinberg's validator for Linux: the same sources with the SDK's Linux module loader, built by the same zig.
        $linux_validator = Join-Path $linux_build 'validator'
        if (-not (Test-Path $linux_validator)) {
            $sample = Join-Path $sdk 'public.sdk\samples\vst-hosting\validator'
            $sources = @(Select-String -Path (Join-Path $sample 'CMakeLists.txt') -Pattern '\$\{SDK_ROOT\}/(\S+\.cpp)' -AllMatches |
                ForEach-Object { $_.Matches } | ForEach-Object { $_.Groups[1].Value } |
                Where-Object { $_ -notmatch 'module_win32|module_mac' } | ForEach-Object { Join-Path $sdk $_ })
            $sources += 'main.cpp', 'usediids.cpp', 'validator.cpp' | ForEach-Object { Join-Path $sample "source\$_" }
            $sources += 'connectionproxy.cpp', 'eventlist.cpp', 'hostclasses.cpp', 'module.cpp', 'module_linux.cpp', 'parameterchanges.cpp',
                'pluginterfacesupport.cpp', 'processdata.cpp' | ForEach-Object { Join-Path $sdk "public.sdk\source\vst\hosting\$_" }
            $sources += 'commoniids.cpp', 'commonstringconvert.cpp', 'openurl.cpp', 'readfile.cpp', 'threadchecker_linux.cpp' |
                ForEach-Object { Join-Path $sdk "public.sdk\source\common\$_" }
            $sources += 'utility\stringconvert.cpp', 'vstinitiids.cpp', 'vstpresetfile.cpp' | ForEach-Object { Join-Path $sdk "public.sdk\source\vst\$_" }
            $sources += Get-ChildItem (Join-Path $sdk 'base\source'), (Join-Path $sdk 'base\thread\source'), (Join-Path $sdk 'pluginterfaces\base') -Filter *.cpp |
                ForEach-Object { $_.FullName }
            $sources = @($sources | Select-Object -Unique)
            & $zig.FullName c++ -std=c++17 -O1 -w -DNDEBUG -DRELEASE=1 -target x86_64-linux-gnu.2.31 -mcpu=baseline -I $sdk @sources `
                -o $linux_validator -ldl -lpthread
            if ($LASTEXITCODE -ne 0) { Write-Output "Steinberg's validator for Linux: the build failed"; exit 1 }
        }
        $report = Join-Path $linux_build 'steinberg_validator.txt'
        $code = Invoke-Linux 'validator.sh' @"
set -u
work=/root/atavachron-validator
rm -rf `$work && mkdir -p `$work && cp -r '$(ConvertTo-WslPath $linux_bundle)' `$work/
cp '$(ConvertTo-WslPath $linux_validator)' `$work/validator && chmod +x `$work/validator
`$work/validator -e `$work/$name.vst3 > '$(ConvertTo-WslPath $report)' 2>&1
"@
        $result = Select-String -Path $report -Pattern 'Result: (\d+) tests passed, (\d+) tests failed' | Select-Object -Last 1
        if ($code -eq 0 -and $result -and $result.Matches[0].Groups[2].Value -eq '0') {
            Write-Output ("Steinberg's validator for Linux ({0}): {1} passed, 0 failed  ({2})" -f $Distribution, $result.Matches[0].Groups[1].Value, $report)
        } else {
            Write-Output ("Steinberg's validator for Linux: FAILED (exit code {0}) - see {1}" -f $code, $report)
            $failures += 1
        }

        # pluginval for Linux, fetched into the distribution the first time; under a display of its own (Xvfb).
        $report = Join-Path $linux_build 'pluginval.txt'
        $code = Invoke-Linux 'pluginval.sh' @"
set -u
if [ ! -x /opt/pluginval/pluginval ]; then
    mkdir -p /opt/pluginval && cd /opt/pluginval
    wget -q https://github.com/Tracktion/pluginval/releases/latest/download/pluginval_Linux.zip -O p.zip && unzip -o -q p.zip && rm p.zip
fi
work=/root/atavachron-pluginval
rm -rf `$work && mkdir -p `$work && cp -r '$(ConvertTo-WslPath $linux_bundle)' `$work/
xvfb-run -a -s '-screen 0 1920x1200x24' /opt/pluginval/pluginval --strictness-level $Strictness --timeout-ms 120000 --validate `$work/$name.vst3 > '$(ConvertTo-WslPath $report)' 2>&1
"@
        $lines = @(Get-Content $report)
        $tests = @($lines | Where-Object { $_ -match '^Starting tests in: ' }).Count
        if ($code -eq 0 -and ($lines -contains 'SUCCESS')) {
            Write-Output ("pluginval for Linux ({0}), strictness {1}: {2} groups of tests, all passed  ({3})" -f $Distribution, $Strictness, $tests, $report)
        } else {
            Write-Output ("pluginval for Linux: FAILED (exit code {0}) - see {1}" -f $code, $report)
            $lines | Where-Object { $_ -match '!!!|FAILED|failed' } | Select-Object -First 20 | ForEach-Object { Write-Output ("    " + $_) }
            $failures += 1
        }
    }
}

if ($Install) {
    # Both names resolve to the same VST3 class. Never silently remove an older installation.
    $legacyBundle = Join-Path $user_folder 'MultiTap Delay.vst3'
    if (Test-Path $legacyBundle) {
        Write-Output "not installed: move the older $legacyBundle out of the plug-in folder first (same VST3 class)"
        exit 1
    }
    if ($failures -gt 0) {
        Write-Output 'not installed: a check failed'
        exit 1
    }
    try {
        New-Item -ItemType Directory -Force -Path $user_folder | Out-Null
        if (Test-Path $installed) { Remove-Item $installed -Recurse -Force }
        Copy-Item $bundle $user_folder -Recurse -Force
        Write-Output "installed: $installed"
    } catch {
        Write-Output "cannot write $installed - is a host using it? Close it and run this again."
        exit 1
    }
}

if ($failures -gt 0) { exit 1 }
