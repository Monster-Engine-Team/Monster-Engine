# Builds gi_lab and runs its bench once for each set of arguments, 90 s at most each.
#   apps\gi_lab\bench.ps1 -Out C:\somewhere -Runs @{ base = ""; flat = "--parallax 0" } [-Rows "Cascades|Patches"]
param([string]$Out = "$env:TEMP\gi_lab", [hashtable]$Runs = @{ lab = "" }, [string]$Rows = ".", [string]$Build = "C:\dev\_build\me-samples")
New-Item -ItemType Directory -Force $Out | Out-Null
cmake --build $Build --config RelWithDebInfo --target gi_lab --parallel *> "$Build\build.log"
if ($LASTEXITCODE -ne 0) { Select-String -Path "$Build\build.log" -Pattern ' error |fatal error' | Select-Object -First 20 | ForEach-Object { $_.Line.Trim() }; "BUILD FAILED"; exit 1 }
Push-Location "$Build\apps\gi_lab"
foreach ($name in ($Runs.Keys | Sort-Object)) {
    $list = @("--bench", "$Out\$name") + ($Runs[$name] -split ' ' | Where-Object { $_ })
    $p = Start-Process .\RelWithDebInfo\gi_lab.exe -ArgumentList $list -RedirectStandardOutput "$Out\$name.log" -RedirectStandardError "$Out\$name.err" -PassThru -NoNewWindow
    if (-not $p.WaitForExit(90000)) { $p.Kill(); "TIMEOUT $name" }
    "== $name ($($Runs[$name])) exit $($p.ExitCode)"
    Select-String -Path "$Out\$name.log" -Pattern 'FAILED|^## %' | ForEach-Object Line
    Select-String -Path "$Out\$name.log" -Pattern '^[A-Z][a-z ()+,]+ +-?\d' | Where-Object { $_.Line -match $Rows } | ForEach-Object Line
}
Pop-Location
