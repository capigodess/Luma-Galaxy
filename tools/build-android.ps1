# Build Luma Galaxy for Android (arm64) and package the APK.
#
#   powershell -ExecutionPolicy Bypass -File tools\build-android.ps1
#
# The Android toolchain (JDK 17, SDK, NDK) lives outside the repository, at
# C:\Users\Personal\Android by default; override with -Android or the
# LUMA_ANDROID_DIR environment variable.
#
# Output: android\build\LumaGalaxy-android.apk
#
# The APK carries no game data. The app installs it itself: on first run it
# opens its installer, reads the player's own ISO on the phone and converts it
# into /storage/emulated/0/LumaGalaxy (see android/README.md). The cooked
# Windows data can also be pushed by hand:
#
#   adb push build\game  /sdcard/LumaGalaxy/game
#   adb push build\saves /sdcard/LumaGalaxy/saves
#
# then start the app and grant the all-files permission.
param(
    [string]$Toolchain = $(if ($env:LUMA_ANDROID_DIR) { $env:LUMA_ANDROID_DIR } else { 'C:\Users\Personal\Android' }),
    [switch]$SkipBuild
)
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$androidDir = Join-Path $root 'android'
$obj = Join-Path $androidDir 'build'
$assets = Join-Path $androidDir 'assets'

$jdk = Join-Path $Toolchain 'jdk17'
$sdk = Join-Path $Toolchain 'sdk'
$ndk = Join-Path $sdk 'ndk\27.2.12479018'
$buildTools = Join-Path $sdk 'build-tools\34.0.0'
$androidJar = Join-Path $sdk 'platforms\android-34\android.jar'

foreach ($p in @($jdk, $sdk, $ndk, $buildTools, $androidJar)) {
    if (-not (Test-Path $p)) { throw "Missing $p (see the Android toolchain under $Toolchain)" }
}

$env:JAVA_HOME = $jdk
$env:ANDROID_HOME = $sdk
$env:ANDROID_SDK_ROOT = $sdk
$env:ANDROID_NDK_HOME = $ndk
$env:PATH = "$jdk\bin;$buildTools;$sdk\platform-tools;$env:PATH"

# ---------------------------------------------------------------------------
# The touch art: the player's PNGs, scaled (keeping their own aspect ratio),
# premultiplied and packed as assets/touch/*.rgba ("LGT1", width, height,
# RGBA rows). `size` is the longest side of the result.
# ---------------------------------------------------------------------------
Add-Type -AssemblyName System.Drawing

function Convert-Art([string]$source, [string]$destination, [int]$size) {
    $img = [System.Drawing.Image]::FromFile($source)
    $iw = $img.Width
    $ih = $img.Height
    if ($iw -le 0 -or $ih -le 0) { $img.Dispose(); throw "Empty art $source" }
    $scale = [double]$size / [double][Math]::Max($iw, $ih)
    $ow = [Math]::Max(1, [int][Math]::Round($iw * $scale))
    $oh = [Math]::Max(1, [int][Math]::Round($ih * $scale))
    $bmp = [System.Drawing.Bitmap]::new($ow, $oh, [System.Drawing.Imaging.PixelFormat]::Format32bppPArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    # SourceCopy into a premultiplied surface: alpha is scaled correctly and
    # no transparent pixels' colour bleeds into the edges.
    $g.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
    $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $g.DrawImage($img, [System.Drawing.Rectangle]::new(0, 0, $ow, $oh))
    $g.Dispose()
    $img.Dispose()

    $rect = [System.Drawing.Rectangle]::new(0, 0, $ow, $oh)
    $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppPArgb)
    $stride = $data.Stride
    $src = New-Object byte[] ($stride * $oh)
    [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $src, 0, $src.Length)
    $bmp.UnlockBits($data)
    $bmp.Dispose()

    $out = New-Object byte[] (12 + $ow * $oh * 4)
    [System.Text.Encoding]::ASCII.GetBytes('LGT1').CopyTo($out, 0)
    [BitConverter]::GetBytes([uint32]$ow).CopyTo($out, 4)
    [BitConverter]::GetBytes([uint32]$oh).CopyTo($out, 8)
    $at = 12
    for ($y = 0; $y -lt $oh; $y++) {
        $row = $y * $stride
        for ($x = 0; $x -lt $ow; $x++) {
            $i = $row + $x * 4
            $b = $src[$i]; $gg = $src[$i + 1]; $r = $src[$i + 2]; $a = $src[$i + 3]
            if ($r -gt $a) { $r = $a }
            if ($gg -gt $a) { $gg = $a }
            if ($b -gt $a) { $b = $a }
            $out[$at] = $r; $out[$at + 1] = $gg; $out[$at + 2] = $b; $out[$at + 3] = $a
            $at += 4
        }
    }
    [System.IO.File]::WriteAllBytes($destination, $out)
    Write-Host "art: $(Split-Path -Leaf $destination)  ${ow}x${oh}"
}

New-Item -ItemType Directory -Force -Path (Join-Path $assets 'touch') | Out-Null
$art = @(
    @('a.png', 'a.rgba', 256),
    @('b.png', 'b.rgba', 256),
    @('c.png', 'c.rgba', 256),
    @('z.png', 'z.rgba', 256),
    @('spin jump.png', 'spin.rgba', 256),
    @('start.png', 'start.rgba', 256),
    @('dpad.png', 'dpad.rgba', 320),
    @('joystick bg.png', 'joybase.rgba', 512),
    @('joystick stick.png', 'stick.rgba', 256)
)
foreach ($item in $art) {
    $src = Join-Path $root $item[0]
    if (-not (Test-Path $src)) { throw "Missing touch art $src" }
    $dst = Join-Path $assets ('touch\' + $item[1])
    Convert-Art $src $dst ([int]$item[2])
}

# ---------------------------------------------------------------------------
# The launcher icon: icon.png at the repository root, one PNG per density.
# ---------------------------------------------------------------------------
$iconSource = Join-Path $root 'icon.png'
if (-not (Test-Path $iconSource)) { throw "Missing app icon $iconSource" }
$resDir = Join-Path $androidDir 'res'
$densities = @(@('mdpi', 48), @('hdpi', 72), @('xhdpi', 96), @('xxhdpi', 144), @('xxxhdpi', 192))
foreach ($density in $densities) {
    $size = [int]$density[1]
    $dir = Join-Path $resDir ('mipmap-' + $density[0])
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $img = [System.Drawing.Image]::FromFile($iconSource)
    $bmp = [System.Drawing.Bitmap]::new($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
    $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $g.DrawImage($img, [System.Drawing.Rectangle]::new(0, 0, $size, $size))
    $g.Dispose()
    $img.Dispose()
    $bmp.Save((Join-Path $dir 'ic_launcher.png'), [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Host "icon: mipmap-$($density[0])  $size x $size"
}

# ---------------------------------------------------------------------------
# The cooker (tools/cook) and the embedded Python standard library.
#
# The phone has no Python and no PC is assumed, so the APK carries the official
# Android CPython build (libpython3.14.so) plus its standard library, and the
# port's own cook scripts. Python's dll modules are .so files, so the standard
# library has to be unpacked to disk by the activity before running.
# ---------------------------------------------------------------------------
$cookAssets = Join-Path $assets 'cook'
New-Item -ItemType Directory -Force -Path $cookAssets | Out-Null
Get-ChildItem (Join-Path $root 'tools\cook') -Filter '*.py' | Copy-Item -Destination $cookAssets -Force
Copy-Item (Join-Path $root 'tools\rarc.py') $cookAssets -Force

$pyRoot = Join-Path $androidDir 'third_party\python'
$pyStdlib = Join-Path $pyRoot 'stdlib'
$pyZip = Join-Path $obj 'python314.zip'
$pyStamp = Join-Path $obj 'python314.stamp'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
if (-not (Test-Path $pyStdlib)) { throw "Missing the Python standard library at $pyStdlib" }

$newest = (Get-ChildItem $pyStdlib -Recurse -File | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1).LastWriteTimeUtc
$rebuild = $true
if ((Test-Path $pyZip) -and (Test-Path $pyStamp)) {
    $rebuild = (Get-Item $pyZip).LastWriteTimeUtc -lt $newest
}
if ($rebuild) {
    Write-Host "python: packing the standard library (this takes a minute)"
    $skipDirs = @('test', 'idlelib', 'tkinter', 'ensurepip', 'turtledemo', 'lib2to3',
                  'pydoc_data', 'curses', 'dbm', 'venv', 'site-packages')
    if (Test-Path $pyZip) { Remove-Item $pyZip -Force }
    $archive = [System.IO.Compression.ZipFile]::Open($pyZip, 'Create')
    try {
        Get-ChildItem $pyStdlib -Recurse -File | ForEach-Object {
            $rel = $_.FullName.Substring($pyStdlib.Length + 1) -replace '\\', '/'
            if ($rel -match '(^|/)__pycache__(/|$)') { return }
            $top = $rel.Split('/')[0]
            if ($skipDirs -contains $top) { return }
            $entry = $archive.CreateEntry("lib/python3.14/$rel", [System.IO.Compression.CompressionLevel]::Optimal)
            $stream = $entry.Open()
            $file = [System.IO.File]::OpenRead($_.FullName)
            $file.CopyTo($stream)
            $file.Dispose()
            $stream.Dispose()
        }
    } finally {
        $archive.Dispose()
    }
    Set-Content -Path $pyStamp -Value (Get-Date -Format o)
    $zipMb = [math]::Round((Get-Item $pyZip).Length / 1MB, 1)
    Write-Host "python: python314.zip  $zipMb MiB"
}

# ---------------------------------------------------------------------------
# The activity's Java (file picker, all-files permission, Python unpacking).
# ---------------------------------------------------------------------------
$javaSrc = Join-Path $androidDir 'java'
$classesDir = Join-Path $obj 'classes'
$dexDir = Join-Path $obj 'dex'
$classesJar = Join-Path $obj 'classes.jar'
Remove-Item $classesDir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $classesDir, $dexDir | Out-Null
$javaFiles = @(Get-ChildItem $javaSrc -Recurse -Filter '*.java' | ForEach-Object { $_.FullName })
& (Join-Path $jdk 'bin\javac.exe') -encoding UTF-8 -source 17 -target 17 -classpath $androidJar -d $classesDir $javaFiles
if ($LASTEXITCODE -ne 0) { throw "javac failed ($LASTEXITCODE)" }
& (Join-Path $jdk 'bin\jar.exe') cf $classesJar -C $classesDir .
if ($LASTEXITCODE -ne 0) { throw "jar failed ($LASTEXITCODE)" }
& (Join-Path $buildTools 'd8.bat') --min-api 26 --lib $androidJar --output $dexDir $classesJar
if ($LASTEXITCODE -ne 0) { throw "d8 failed ($LASTEXITCODE)" }
if (-not (Test-Path (Join-Path $dexDir 'classes.dex'))) { throw "d8 produced no classes.dex" }

# ---------------------------------------------------------------------------
# libgame.so, libmain.so, libreserve.so
# ---------------------------------------------------------------------------
if (-not $SkipBuild) {
    New-Item -ItemType Directory -Force -Path $obj | Out-Null
    & cmake -S $androidDir -B $obj -G Ninja `
        "-DCMAKE_TOOLCHAIN_FILE=$ndk\build\cmake\android.toolchain.cmake" `
        -DANDROID_ABI=arm64-v8a `
        -DANDROID_PLATFORM=android-26 `
        -DANDROID_STL=c++_static `
        -DANDROID_ARM_MODE=arm `
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON `
        -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }

    & cmake --build $obj --parallel
    if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
}

$libs = @('libgame.so', 'libmain.so', 'libreserve.so', 'libyaz0.so')
foreach ($lib in $libs) {
    if (-not (Test-Path (Join-Path $obj $lib))) { throw "Missing $lib in $obj" }
}

# ---------------------------------------------------------------------------
# The APK: aapt2 link (manifest + assets), then the native libraries and
# wrap.sh, aligned and signed with the debug key.
# ---------------------------------------------------------------------------
$apk = Join-Path $obj 'apk'
New-Item -ItemType Directory -Force -Path $apk | Out-Null
$base = Join-Path $apk 'base.apk'
$unsigned = Join-Path $apk 'unsigned.apk'
$aligned = Join-Path $apk 'aligned.apk'
$final = Join-Path $obj 'LumaGalaxy-android.apk'

# The launcher icon's resources (res/mipmap-*/ic_launcher.png) are compiled
# into the flat table aapt2 links.
$compiledRes = Join-Path $apk 'res.zip'
& (Join-Path $buildTools 'aapt2.exe') compile --dir $resDir -o $compiledRes
if ($LASTEXITCODE -ne 0) { throw "aapt2 compile failed ($LASTEXITCODE)" }

& (Join-Path $buildTools 'aapt2.exe') link `
    -o $base `
    --manifest (Join-Path $androidDir 'AndroidManifest.xml') `
    -I $androidJar `
    -R $compiledRes `
    --min-sdk-version 26 `
    --target-sdk-version 34
if ($LASTEXITCODE -ne 0) { throw "aapt2 link failed ($LASTEXITCODE)" }

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

Copy-Item $base $unsigned -Force
$zip = [System.IO.Compression.ZipFile]::Open($unsigned, 'Update')
function Add-ZipFile($zip, [string]$path, [string]$entry, [int]$mode) {
    $e = $zip.CreateEntry(($entry -replace '\\', '/'), [System.IO.Compression.CompressionLevel]::Optimal)
    $e.ExternalAttributes = $mode
    $s = $e.Open()
    $fs = [System.IO.File]::OpenRead($path)
    $fs.CopyTo($s)
    $fs.Dispose()
    $s.Dispose()
}
foreach ($lib in $libs) {
    Add-ZipFile $zip (Join-Path $obj $lib) "lib/arm64-v8a/$lib" 0x81A40000
}
# The embedded interpreter (see the Python section above).
Add-ZipFile $zip (Join-Path $pyRoot 'lib\libpython3.14.so') 'lib/arm64-v8a/libpython3.14.so' 0x81A40000
# The activity's Java.
Add-ZipFile $zip (Join-Path $dexDir 'classes.dex') 'classes.dex' 0x81A40000
# The cooker scripts and the Python standard library (unpacked on first run).
Get-ChildItem $cookAssets -File | ForEach-Object {
    Add-ZipFile $zip $_.FullName ("assets/cook/" + $_.Name) 0x81A40000
}
Add-ZipFile $zip $pyZip 'assets/python314.zip' 0x81A40000
# wrap.sh: LF endings, executable.
$wrapSource = Join-Path $root 'source\platform\android\wrap.sh'
$wrapTemp = Join-Path $apk 'wrap.sh'
$wrapText = [System.IO.File]::ReadAllText($wrapSource) -replace "`r`n", "`n"
[System.IO.File]::WriteAllText($wrapTemp, $wrapText, (New-Object System.Text.UTF8Encoding($false)))
Add-ZipFile $zip $wrapTemp 'lib/arm64-v8a/wrap.sh' 0x81ED0000
# The touch art goes in by hand: AAssetManager always asks for "touch/…",
# and aapt2's -A keeps the host's backslashes in asset entry names.
Get-ChildItem (Join-Path $assets 'touch') -File | ForEach-Object {
    Add-ZipFile $zip $_.FullName ("assets/touch/" + $_.Name) 0x81A40000
}
$zip.Dispose()

& (Join-Path $buildTools 'zipalign.exe') -f -p 4 $unsigned $aligned
if ($LASTEXITCODE -ne 0) { throw "zipalign failed ($LASTEXITCODE)" }

$keystore = Join-Path $Toolchain 'debug.keystore'
if (-not (Test-Path $keystore)) {
    & (Join-Path $jdk 'bin\keytool.exe') -genkeypair -keystore $keystore -storepass android -keypass android `
        -alias androiddebugkey -dname "CN=Android Debug,O=Android,C=US" -keyalg RSA -keysize 2048 -validity 10000
    if ($LASTEXITCODE -ne 0) { throw "keytool failed ($LASTEXITCODE)" }
}

& (Join-Path $buildTools 'apksigner.bat') sign --ks $keystore --ks-pass pass:android --key-pass pass:android `
    --out $final $aligned
if ($LASTEXITCODE -ne 0) { throw "apksigner failed ($LASTEXITCODE)" }

$sizeMb = [math]::Round((Get-Item $final).Length / 1MB, 1)
Write-Host "Built $final ($sizeMb MiB)"
