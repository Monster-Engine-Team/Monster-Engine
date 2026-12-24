# Puts a "Monster Engine" shortcut to the hub on the desktop. Run it again after moving the repository.
#   powershell -ExecutionPolicy Bypass -File scripts\create_shortcut.ps1          the hub is built
#   powershell -ExecutionPolicy Bypass -File scripts\create_shortcut.ps1 -Build   builds it first
param([switch]$Build)
$ErrorActionPreference = 'Stop'
$root  = Split-Path -Parent $PSScriptRoot
$dll   = Join-Path $root 'build\dll'
$tools = Join-Path $dll 'tools\editor'

if ($Build) {
    cmake -S $root -B $dll -G 'Visual Studio 17 2022' -A x64 -T 'v143,version=14.44' -DSE_ENGINE_SHARED=ON
    if ($LASTEXITCODE -ne 0) { throw 'CMake could not configure the engine: see above.' }
    cmake --build $dll --config RelWithDebInfo --target monster_hub monster_editor -- /m:4 /v:m /nologo
    if ($LASTEXITCODE -ne 0) { throw 'The engine did not build: see above.' }
}

$hub = 'RelWithDebInfo', 'Release', 'Debug' | ForEach-Object { Join-Path $tools "$_\monster_hub.exe" } |
    Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $hub) { throw "There is no monster_hub.exe in $tools. Run this script with -Build." }

$link                      = Join-Path ([Environment]::GetFolderPath('Desktop')) 'Monster Engine.lnk'
$shortcut                  = (New-Object -ComObject WScript.Shell).CreateShortcut($link)
$shortcut.TargetPath       = $hub
$shortcut.WorkingDirectory = Split-Path -Parent $hub
$shortcut.IconLocation     = Join-Path $root 'tools\editor\hub\monster_hub.ico'
$shortcut.Description      = 'Monster Engine: projects and editor'
$shortcut.WindowStyle      = 7  # minimized: only the console, until the hub lets it go
$shortcut.Save()
Write-Host "Shortcut: $link -> $hub"
