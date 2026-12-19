# Build the Windows port with clang-cl + lld-link + Ninja.
#
#   powershell -ExecutionPolicy Bypass -File tools\build.ps1
#
# The compiled game, its DLLs and the game data live in build\.
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'source'
$build = Join-Path $root 'build'
$obj = Join-Path $root '.build'
$llvm = 'C:\Program Files\LLVM\bin'

# ---------------------------------------------------------------------------
# The MSVC environment (INCLUDE/LIB for the STL and the CRT, ml64 for the
# stack-switch trampoline).
# ---------------------------------------------------------------------------
$vcvars = $null
$candidates = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat'
)
foreach ($candidate in $candidates) {
    if (Test-Path $candidate) { $vcvars = $candidate; break }
}
if (-not $vcvars) {
    $vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $found = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($found) {
            $vcvars = Join-Path $found 'VC\Auxiliary\Build\vcvars64.bat'
        }
    }
}
if (-not $vcvars -or -not (Test-Path $vcvars)) {
    throw 'Cannot find vcvars64.bat. Install the Visual Studio 2022 C++ build tools.'
}

Write-Host "Using $vcvars"
$envLines = & cmd.exe /c "`"$vcvars`" >nul 2>&1 && set"
foreach ($line in $envLines) {
    $eq = $line.IndexOf('=')
    if ($eq -gt 0) {
        $name = $line.Substring(0, $eq)
        $value = $line.Substring($eq + 1)
        [Environment]::SetEnvironmentVariable($name, $value, 'Process')
    }
}

New-Item -ItemType Directory -Force -Path $build | Out-Null
New-Item -ItemType Directory -Force -Path $obj | Out-Null

# ---------------------------------------------------------------------------
# Configure and build
# ---------------------------------------------------------------------------
& cmake -S $source -B $obj -G Ninja `
    "-DCMAKE_C_COMPILER=$llvm\clang-cl.exe" `
    "-DCMAKE_CXX_COMPILER=$llvm\clang-cl.exe" `
    "-DCMAKE_LINKER=$llvm\lld-link.exe" `
    "-DCMAKE_AR=$llvm\llvm-lib.exe" `
    -DCMAKE_BUILD_TYPE=Release `
    -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded `
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }

& cmake --build $obj --parallel
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }

# ---------------------------------------------------------------------------
# Runtime files next to the executable
# ---------------------------------------------------------------------------
Copy-Item (Join-Path $root 'source\third_party\sdl2\bin\SDL2.dll') $build -Force
Copy-Item (Join-Path $root 'source\third_party\angle\bin\x64\libEGL.dll') $build -Force
Copy-Item (Join-Path $root 'source\third_party\angle\bin\x64\libGLESv2.dll') $build -Force
Copy-Item (Join-Path $root 'source\third_party\angle\bin\x64\d3dcompiler_47.dll') $build -Force

# ---------------------------------------------------------------------------
# First-run data installer.  The port ships no Nintendo data: DolphinTool
# extracts the player's own disc image and the bundled Python + cook scripts
# convert it into build\game\ on first launch.  All of this is tooling, never
# game files.
# ---------------------------------------------------------------------------
$tools = Join-Path $root 'tools'
$buildTools = Join-Path $build 'tools'
$dolphinTool = Join-Path $tools 'dolphin\DolphinTool.exe'
if (Test-Path $dolphinTool) {
    New-Item -ItemType Directory -Force -Path (Join-Path $buildTools 'dolphin') | Out-Null
    Copy-Item $dolphinTool (Join-Path $buildTools 'dolphin') -Force
    $dolphinLicense = Join-Path $tools 'dolphin\COPYING'
    if (Test-Path $dolphinLicense) {
        Copy-Item $dolphinLicense (Join-Path $buildTools 'dolphin') -Force
    }
}
$embeddedPython = Join-Path $tools 'python-embed\pythonw.exe'
if (Test-Path $embeddedPython) {
    New-Item -ItemType Directory -Force -Path (Join-Path $buildTools 'python') | Out-Null
    Copy-Item (Join-Path $tools 'python-embed\*') (Join-Path $buildTools 'python') -Recurse -Force
}
New-Item -ItemType Directory -Force -Path (Join-Path $buildTools 'cook\native') | Out-Null
Copy-Item (Join-Path $tools 'cook\*.py') (Join-Path $buildTools 'cook') -Force
Copy-Item (Join-Path $tools 'rarc.py') $buildTools -Force
if (Test-Path (Join-Path $tools 'cook\native\yaz0.dll')) {
    Copy-Item (Join-Path $tools 'cook\native\yaz0.dll') (Join-Path $buildTools 'cook\native') -Force
}

Write-Host "Built $(Join-Path $build 'LumaGalaxy.exe')"
