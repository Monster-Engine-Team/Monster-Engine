# Configures and builds targets of the engine on Windows. The full output goes to configure.log
# and build.log in the build folder.
#   scripts\build.ps1                                     third_person_game, RelWithDebInfo
#   scripts\build.ps1 -Target monster_editor -Config Debug
#   scripts\build.ps1 -Target all
#   scripts\build.ps1 -Shared -Target monster_hub,monster_editor
#requires -Version 7.0
param(
    # One target, or several with commas between them.
    [string]$Target = 'third_person_game',
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel')]
    [string]$Config = 'RelWithDebInfo',
    # The engine as a DLL: the editor needs it to load a game's code.
    [switch]$Shared,
    # Relative to the repository. Empty: build, or build\dll with -Shared.
    [string]$BuildDir = ''
)

[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = $Shared ? 'build\dll' : 'build' }
$build = [IO.Path]::GetFullPath($BuildDir, $root)
$names = @($Target -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ } | ForEach-Object { $_ -eq 'all' ? 'ALL_BUILD' : $_ })
$esc = [char]27
$dim = "$esc[90m"; $red = "$esc[31m"; $green = "$esc[32m"; $cyan = "$esc[36m"; $bold = "$esc[1m"; $reset = "$esc[0m"
$live = -not [Console]::IsOutputRedirected
$barCells = 28
$ruleCells = 68
$frameMs = 33
$maxErrors = 20
# Lines a first configure prints; later ones are measured against the log of the one before.
$firstConfigureLines = 160

# --- Output

# The targets one per line, and the configuration in a second column beside the first of them.
function Write-Header([string]$version, [string[]]$targets, [string]$config) {
    $width = $live ? [Console]::WindowWidth - 1 : [int]::MaxValue
    $longest = ($targets | Measure-Object -Property Length -Maximum).Maximum
    $column = [math]::Max(25, $longest + 4)
    $beside = 14 + $column + 12 + $config.Length -le $width
    [Console]::WriteLine("`n  ${bold}Monster Engine$reset $dim$version$reset")
    [Console]::WriteLine("  $dim$('─' * [math]::Min($ruleCells, [math]::Max($width - 2, 0)))$reset")
    for ($i = 0; $i -lt $targets.Count; $i++) {
        $label = $i ? '' : 'target'
        $right = $beside -and -not $i ? "$(' ' * ($column - $targets[$i].Length))$dim$('config'.PadRight(12))$reset$config" : ''
        [Console]::WriteLine("  $dim$($label.PadRight(12))$reset$cyan$($targets[$i])$reset$right")
    }
    if (-not $beside) { [Console]::WriteLine("  $dim$('config'.PadRight(12))$reset$config") }
    [Console]::WriteLine('')
}

function Format-Time([double]$s) { '{0}:{1:00}' -f [math]::Floor($s / 60), [math]::Floor($s % 60) }

# Two steps per cell: a half cell at the tip makes the bar move twice as often.
function Format-Bar([double]$part) {
    $halves = [math]::Floor([math]::Clamp($part, 0.0, 1.0) * $barCells * 2)
    $full = [math]::Floor($halves / 2)
    $tip = if ($halves % 2) { '╸' } else { '' }
    ('━' * $full) + $tip + $dim + ('─' * ($barCells - $full - $tip.Length)) + $reset
}

function Write-Live([string]$step, [double]$part, [double]$elapsed, [string]$detail) {
    $head = '  {0,-10}  ' -f $step
    $tail = '  {0,3}%  {1}' -f [math]::Floor($part * 100), (Format-Time $elapsed)
    $room = [Console]::WindowWidth - 1 - $head.Length - $barCells - $tail.Length - 3
    if ($room -lt 0) {
        # No space for the bar: the numbers alone.
        [Console]::Write("`r$head$($tail.Trim())$esc[K")
        return
    }
    if ($detail.Length -gt $room) { $detail = $detail.Substring(0, $room) }
    [Console]::Write("`r$head$(Format-Bar $part)$tail   $dim$detail$reset$esc[K")
}

function Write-Done([string]$step, [bool]$ok, [double]$elapsed, [string]$detail) {
    $word = if ($ok) { "${green}ok    $reset" } else { "${red}failed$reset" }
    $start = if ($live) { "`r" } else { '' }
    $end = if ($live) { "$esc[K" } else { '' }
    [Console]::WriteLine(('{0}  {1,-10}  {2}  {3}   {4}{5}{6}{7}' -f $start, $step, $word, (Format-Time $elapsed), $dim, $detail, $reset, $end))
}

function Format-Path([string]$path) {
    $path = $path.Replace('/', '\')
    if ($path.StartsWith("$root\", [StringComparison]::OrdinalIgnoreCase)) { $path.Substring($root.Length + 1) } else { $path }
}

function Format-Count([int]$count, [string]$noun) { "$count $noun$(if ($count -ne 1) { 's' })" }

function Write-Errors($errors, [string[]]$lines, [string]$log) {
    foreach ($e in $errors | Select-Object -First $maxErrors) {
        [Console]::WriteLine("`n  $(Format-Path $e.Where)")
        [Console]::WriteLine("    $red$($e.Code)$reset  $($e.Text)")
    }
    if (-not $errors) {
        # It failed without an error line this script knows: the end of the log says more than nothing.
        [Console]::WriteLine('')
        $lines | Select-Object -Last 15 | ForEach-Object { [Console]::WriteLine("  $_") }
    }
    $count = if ($errors) { "$(Format-Count $errors.Count 'error')   " } else { '' }
    [Console]::WriteLine("`n  $count${dim}full log: $(Format-Path $log)$reset`n")
}

# --- Running cmake

# Runs cmake and draws the bar until it ends. $onLine gets each line and the step's state, and keeps
# Part (0 to 1) and Detail in it.
function Invoke-Step([string]$step, [string[]]$arguments, [string]$log, [scriptblock]$onLine) {
    $start = [System.Diagnostics.ProcessStartInfo]::new($cmake)
    $arguments | ForEach-Object { $start.ArgumentList.Add($_) }
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = $start.StandardErrorEncoding = [System.Text.UTF8Encoding]::new($false)
    # A compiler node kept for the next build would hold the output open after cmake ends.
    $start.Environment['MSBUILDDISABLENODEREUSE'] = '1'

    $state = @{ Part = 0.0; Detail = ''; Count = 0 }
    $lines = [System.Collections.Generic.List[string]]::new()
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    $process = [System.Diagnostics.Process]::Start($start)
    try {
        $readers = @($process.StandardOutput, $process.StandardError)
        $reads = @($readers | ForEach-Object { $_.ReadLineAsync() })
        do {
            $open = $false
            for ($i = 0; $i -lt $readers.Count; $i++) {
                while ($reads[$i].IsCompleted -and $null -ne $reads[$i].Result) {
                    $lines.Add($reads[$i].Result)
                    & $onLine $reads[$i].Result $state
                    $reads[$i] = $readers[$i].ReadLineAsync()
                }
                if (-not $reads[$i].IsCompleted) { $open = $true }
            }
            if ($live) { Write-Live $step ([math]::Min($state.Part, 0.99)) $clock.Elapsed.TotalSeconds $state.Detail }
            if ($open) { Start-Sleep -Milliseconds $frameMs }
        } while ($open)
        $process.WaitForExit()
    } finally {
        # Ctrl+C: do not leave the compiler running behind the prompt.
        if (-not $process.HasExited) { $process.Kill($true) }
        [IO.File]::WriteAllLines($log, $lines)
    }
    @{ Code = $process.ExitCode; Seconds = $clock.Elapsed.TotalSeconds; Lines = $lines }
}

# --- Tools

# The folder of Visual Studio 2022, or of its Build Tools, with the C++ compiler.
function Get-VisualStudio {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { return }
    & $vswhere -products * -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath
}

# CMake from PATH, or the one that comes with Visual Studio.
function Get-CMake([string]$vs) {
    $found = Get-Command cmake -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { return $found.Source }
    $bundled = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
    if ($vs -and (Test-Path $bundled)) { $bundled }
}

function Stop-Missing([string]$what, [string]$install) {
    [Console]::WriteLine("`n  $red$what was not found.$reset`n`n  Install it with:`n  $install`n")
    exit 1
}

# --- Configure

# The Vulkan SDK's glslang needs the STL of MSVC 14.44 or later, and CMake may pick an older toolset.
function Get-Toolset {
    $newest = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory -ErrorAction SilentlyContinue | ForEach-Object { [version]$_.Name } |
        Where-Object { $_ -ge [version]'14.44' } | Sort-Object | Select-Object -Last 1
    if ($newest) { "v143,version=$($newest.Major).$($newest.Minor)" } else { '' }
}

function Get-ConfigureArguments {
    $toolset = Get-Toolset
    $arguments = @('-S', $root, '-B', $build, '-G', 'Visual Studio 17 2022', '-A', 'x64')
    if ($Shared) { $arguments += '-DSE_ENGINE_SHARED=ON' }
    if (-not $toolset) { return $arguments }
    $arguments += '-T', $toolset
    # CMake refuses to change the toolset of a folder it already configured.
    $cache = "$build\CMakeCache.txt"
    if ((Test-Path $cache) -and -not (Select-String -Path $cache -Pattern "CMAKE_GENERATOR_TOOLSET:INTERNAL=$toolset" -SimpleMatch -Quiet)) { $arguments += '--fresh' }
    $arguments
}

function Get-CMakeErrors([string[]]$lines) {
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -notmatch '^CMake Error(?: at (?<where>.+?:\d+))?[^:]*:\s*(?<text>.*)$') { continue }
        $where = $Matches.where ?? 'CMake'
        $text = $Matches.text
        # The message is the indented block that follows.
        for ($j = $i + 1; $j -lt $lines.Count -and $lines[$j] -match '^\s+\S'; $j++) { $text += " $($lines[$j].Trim())" }
        @{ Where = $where; Code = 'CMake'; Text = $text.Trim() }
    }
}

# --- Build

# The targets' projects and all they need, each with how many times a source file name is compiled in it.
function Get-Projects {
    $projects = [ordered]@{}
    $queue = [System.Collections.Generic.Queue[string]]::new()
    foreach ($name in $names) {
        $found = Get-ChildItem $build -Recurse -Filter "$name.vcxproj" | Sort-Object { $_.FullName.Length } | Select-Object -First 1
        if ($found) { $queue.Enqueue($found.FullName) }
    }
    while ($queue.Count) {
        $path = $queue.Dequeue()
        $key = [IO.Path]::GetFileNameWithoutExtension($path)
        if ($projects.Contains($key) -or -not (Test-Path $path)) { continue }
        $xml = [xml][IO.File]::ReadAllText($path)
        $files = @{}
        foreach ($node in $xml.GetElementsByTagName('ClCompile')) {
            $source = $node.GetAttribute('Include')
            if ($source) { $files[[IO.Path]::GetFileName($source)]++ }
        }
        $projects[$key] = @{ Files = $files; Count = ($files.Values | Measure-Object -Sum).Sum; Seen = 0; Done = $false }
        $xml.GetElementsByTagName('ProjectReference') | ForEach-Object { $queue.Enqueue($_.GetAttribute('Include')) }
    }
    $projects
}

# MSBuild names a file when it compiles it and a project when it ends, up to date or not.
function Update-BuildProgress([string]$line, $state, $projects, [int]$total) {
    if ($line -match '^\s*(?<name>\S+)\.vcxproj -> ' -and $projects.Contains($Matches.name)) {
        $name = $Matches.name
        $state.Count += $projects[$name].Count - $projects[$name].Seen
        $projects[$name].Done = $true
    } elseif ($line -match '^\s+(?<file>[^\\/:]+\.(c|cc|cpp|cxx))$') {
        $file = $Matches.file
        $name = $projects.Keys | Where-Object { -not $projects[$_].Done -and $projects[$_].Files[$file] -gt 0 } | Select-Object -First 1
        if (-not $name) { return }
        $projects[$name].Files[$file]--
        $projects[$name].Seen++
        $state.Count++
    } else { return }
    $state.Detail = $name
    if ($total) { $state.Part = $state.Count / $total }
}

# The compiler's and the linker's messages of one kind, each once.
function Get-Messages([string[]]$lines, [string]$kind) {
    $seen = [System.Collections.Generic.HashSet[string]]::new()
    foreach ($line in $lines) {
        if ($line -notmatch "^\s*(?<where>.+?)\s*: (?:fatal |Command line )?$kind (?<code>[A-Z]+\d+)\s*: (?<text>.*?)(?:\s*\[[^\]]+\.vcxproj\])?$") { continue }
        $message = @{ Where = $Matches.where -replace '\((\d+)(,\d+)*\)$', ':$1'; Code = $Matches.code; Text = $Matches.text }
        if ($seen.Add("$($message.Where) $($message.Code) $($message.Text)")) { $message }
    }
}

function Get-OutputPath([string[]]$lines, [string]$name) {
    $lines | Where-Object { $_ -match "^\s*$([regex]::Escape($name))\.vcxproj -> (?<path>.+)$" } | ForEach-Object { $Matches.path } | Select-Object -Last 1
}

# --- Steps

function Invoke-Configure {
    $log = "$build\configure.log"
    $expected = if (Test-Path $log) { [math]::Max([IO.File]::ReadAllLines($log).Count, 1) } else { $firstConfigureLines }
    $result = Invoke-Step 'configure' (Get-ConfigureArguments) $log {
        param($line, $state)
        $state.Count++
        $state.Part = $state.Count / $expected
    }
    Write-Done 'configure' ($result.Code -eq 0) $result.Seconds ''
    if ($result.Code) { Write-Errors @(Get-CMakeErrors $result.Lines) $result.Lines $log }
    $result.Code
}

function Invoke-Build {
    $log = "$build\build.log"
    $projects = Get-Projects
    $total = ($projects.Values | ForEach-Object { $_.Count } | Measure-Object -Sum).Sum
    $result = Invoke-Step 'build' (@('--build', $build, '--config', $Config, '--parallel', '--target') + $names) $log {
        param($line, $state)
        Update-BuildProgress $line $state $projects $total
    }
    if ($result.Code) {
        Write-Done 'build' $false $result.Seconds ''
        Write-Errors @(Get-Messages $result.Lines 'error') $result.Lines $log
        return $result.Code
    }
    # LNK4099: the Vulkan SDK ships its libraries without debug files.
    $warnings = @(Get-Messages $result.Lines 'warning' | Where-Object { $_.Code -ne 'LNK4099' })
    Write-Done 'build' $true $result.Seconds "$(Format-Count $total 'file'), $(Format-Count $warnings.Count 'warning')"
    [Console]::WriteLine('')
    $outputs = @($names | ForEach-Object { Get-OutputPath $result.Lines $_ })
    $outputs | ForEach-Object { [Console]::WriteLine("  $(Format-Path $_)") }
    if ($outputs) { [Console]::WriteLine('') }
    0
}

$vs = Get-VisualStudio
if (-not $vs) {
    Stop-Missing 'Visual Studio 2022 with C++' ('winget install Microsoft.VisualStudio.2022.Community --override ' +
        '"--passive --wait --add Microsoft.VisualStudio.Workload.NativeDesktop --includeRecommended"')
}
$cmake = Get-CMake $vs
if (-not $cmake) { Stop-Missing 'CMake' 'winget install Kitware.CMake' }
New-Item -ItemType Directory -Force $build | Out-Null
$version = [IO.File]::ReadAllText("$root\ENGINE_VERSION").Trim()
$code = 1
try {
    if ($live) { [Console]::Write("$esc[?25l") }
    Write-Header $version ($names -replace '^ALL_BUILD$', 'all') $Config
    $code = Invoke-Configure
    if (-not $code) { $code = Invoke-Build }
} finally {
    # Ctrl+C lands here too: the cursor always comes back.
    if ($live) { [Console]::Write("$reset$esc[?25h") }
}
exit $code
