# Makes build\installer\MonsterEngine-<version>-Setup.exe: the hub, the editor and what game code
# needs of the engine, for a computer without this repository. Beside it goes its SHA-256: a release
# needs both files, or the hubs do not offer it (docs\Editor.md, "Publish a version").
#   powershell -ExecutionPolicy Bypass -File scripts\make_installer.ps1          the engine is built
#   powershell -ExecutionPolicy Bypass -File scripts\make_installer.ps1 -Build   builds it first
# Needs Inno Setup 6.5 or newer (https://jrsoftware.org/isdl.php).
param([switch]$Build)
$ErrorActionPreference = 'Stop'
$root   = Split-Path -Parent $PSScriptRoot
$dll    = Join-Path $root 'build\dll'
$tools  = Join-Path $dll 'tools\editor'
$config = 'RelWithDebInfo'
$out    = Join-Path $root 'build\installer'
$stage  = Join-Path $out 'files'

$iscc = @("$env:LOCALAPPDATA\Programs", $env:ProgramFiles, ${env:ProgramFiles(x86)}) |
    ForEach-Object { Get-ChildItem -Path $_ -Directory -Filter 'Inno Setup *' -ErrorAction SilentlyContinue } |
    ForEach-Object { Join-Path $_.FullName 'ISCC.exe' } | Where-Object { Test-Path -LiteralPath $_ } |
    Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup was not found. Install it from https://jrsoftware.org/isdl.php' }

# A hub only updates to a higher number, so a version that is out is never made again.
$version = [IO.File]::ReadAllText("$root\ENGINE_VERSION").Trim()
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $released = @(Invoke-RestMethod -TimeoutSec 15 -Uri 'https://api.github.com/repos/Monster-Engine-Team/Monster-Engine/releases?per_page=100' | ForEach-Object { $_.tag_name })
} catch {
    $released = @()
    Write-Warning "Cannot tell if $version was already released: $($_.Exception.Message)"
}
if ($released -contains "v$version" -or $released -contains $version) { throw "Version $version was already released. Write a higher one in ENGINE_VERSION." }

if ($Build) {
    cmake -S $root -B $dll -G 'Visual Studio 17 2022' -A x64 -T 'v143,version=14.44' -DSE_ENGINE_SHARED=ON
    if ($LASTEXITCODE -ne 0) { throw 'CMake could not configure the engine: see above.' }
    cmake --build $dll --config $config --target monster_hub monster_editor -- /m:4 /v:m /nologo
    if ($LASTEXITCODE -ne 0) { throw 'The engine did not build: see above.' }
}
$programs = Join-Path $tools $config
foreach ($name in 'monster_hub.exe', 'monster_editor.exe', 'monster_mcp.exe', 'monster_player.exe', 'runtime') {
    if (-not (Test-Path -LiteralPath (Join-Path $programs $name))) { throw "There is no $name in $programs. Run this script with -Build." }
}

if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

function Copy-Into([string]$file, [string]$to) {
    $folder = Split-Path -Parent $to
    if (-not (Test-Path -LiteralPath $folder)) { New-Item -ItemType Directory -Force $folder | Out-Null }
    Copy-Item -LiteralPath $file -Destination $to -Force
}

# The programs and their DLLs (not the .pdb, nor files renamed aside in a build). The C++ runtime
# beside them too: this computer may have none yet.
foreach ($name in 'monster_hub.exe', 'monster_editor.exe', 'monster_mcp.exe', 'monster_player.exe') {
    Copy-Into (Join-Path $programs $name) (Join-Path $stage $name)
}
Get-ChildItem $programs -Filter '*.dll' | Where-Object Name -NotMatch '\.old' | ForEach-Object { Copy-Into $_.FullName (Join-Path $stage $_.Name) }
Get-ChildItem (Join-Path $programs 'runtime') -Filter '*.dll' | ForEach-Object {
    Copy-Into $_.FullName (Join-Path $stage $_.Name)
    Copy-Into $_.FullName (Join-Path $stage "runtime\$($_.Name)")
}

# From the repository, not from the build: that folder also has what the programs wrote in it.
foreach ($name in 'shaders', 'fonts', 'config', 'models\bodykun') {
    New-Item -ItemType Directory -Force (Split-Path -Parent "$stage\assets\$name") | Out-Null
    Copy-Item -LiteralPath "$root\assets\$name" -Destination "$stage\assets\$name" -Recurse
}
foreach ($name in 'templates', 'guide') { Copy-Item -LiteralPath "$root\tools\editor\$name" -Destination "$stage\$name" -Recurse }
Copy-Into "$root\tools\editor\logo.png" "$stage\logo.png"
Copy-Into "$root\tools\editor\monster.ico" "$stage\monster.ico"
Copy-Item -LiteralPath "$root\docs" -Destination "$stage\docs" -Recurse
foreach ($name in 'planning', 'notes', 'adr') {
    if (Test-Path "$stage\docs\$name") { Remove-Item -LiteralPath "$stage\docs\$name" -Recurse -Force }
}

# The engine's headers and libraries, and the list of them with paths from sdk/ (@SDK@). Headers
# keep their folder of the repository; what CMake generated goes in sdk\generated.
$list  = [IO.File]::ReadAllText("$dll\sdk\MonsterEngine-$config.cmake")
$types = '.h', '.hh', '.hpp', '.inl', '.ipp', '.inc'
$slash = { param($path) [IO.Path]::GetFullPath($path).Replace('\', '/').TrimEnd('/') }
$from  = & $slash $root
$made  = & $slash $dll
function Convert-List([string]$name, [scriptblock]$each) {
    $match = [regex]::Match($script:list, "set\(MONSTER_${name}_$config \[==\[(.*?)\]==\]\)", 'Singleline')
    if (-not $match.Success) { throw "MonsterEngine-$config.cmake has no $name" }
    $items = $match.Groups[1].Value.Split(';') | Where-Object { $_ } | ForEach-Object { & $each (& $slash $_) } | Select-Object -Unique
    $script:list = $script:list.Replace($match.Value, "set(MONSTER_${name}_$config [==[$($items -join ';')]==])")
}
Convert-List 'INCLUDES' {
    param($folder)
    if ("$folder/".StartsWith("$made/", 'OrdinalIgnoreCase')) { $to = 'sdk/generated' + $folder.Substring($made.Length); $name = "@SDK@/generated" + $folder.Substring($made.Length) }
    elseif ("$folder/".StartsWith("$from/", 'OrdinalIgnoreCase')) { $to = $folder.Substring($from.Length + 1); $name = "@SDK@/../$to" }
    else { throw "A header folder outside of the engine: $folder" }
    Get-ChildItem -LiteralPath $folder -Recurse -File | Where-Object { $types -contains $_.Extension } | ForEach-Object {
        Copy-Into $_.FullName (Join-Path $stage ($to + $_.FullName.Substring($folder.Length)))
    }
    $name
}
Convert-List 'LIBRARIES' {
    param($file)
    Copy-Into $file "$stage\sdk\lib\$(Split-Path -Leaf $file)"
    "@SDK@/lib/$(Split-Path -Leaf $file)"
}
if ($list -match [regex]::Escape($from)) { throw 'The list of the sdk still names this repository' }
[IO.File]::WriteAllText("$stage\sdk\MonsterEngine-$config.cmake", $list)
Copy-Into "$dll\sdk\MonsterEngine.cmake" "$stage\sdk\MonsterEngine.cmake"

# The licences of what the engine is made with.
foreach ($folder in @(Get-ChildItem "$root\engine\third_party" -Directory) + @(Get-Item "$root\libs\mmath\third_party\glm")) {
    Get-ChildItem $folder.FullName -File | Where-Object Name -Match '^(LICENSE|COPYING)' | ForEach-Object {
        $name = $_.Name
        if (-not $_.Extension) { $name += '.txt' }
        Copy-Into $_.FullName "$stage\licenses\$($folder.Name)\$name"
    }
}

& $iscc /Qp "/DVersion=$version" "/DFiles=$stage" "/DOut=$out" "$PSScriptRoot\installer\MonsterEngine.iss"
if ($LASTEXITCODE -ne 0) { throw 'Inno Setup could not make the installer: see above.' }
$setup = Get-Item "$out\MonsterEngine-$version-Setup.exe"
$hash  = (Get-FileHash -LiteralPath $setup.FullName -Algorithm SHA256).Hash.ToLower()
[IO.File]::WriteAllText("$($setup.FullName).sha256", "$hash  $($setup.Name)`n")
Write-Host ("Installer: {0} ({1:N0} MB)" -f $setup.FullName, ($setup.Length / 1MB))
