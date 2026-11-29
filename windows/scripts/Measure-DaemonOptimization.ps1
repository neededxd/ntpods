[CmdletBinding()]
param([switch]$BuildOnly, [switch]$RunOnly)
$ErrorActionPreference = 'Stop'
if ($BuildOnly -and $RunOnly) { throw 'Choose BuildOnly or RunOnly, not both.' }
$project = Split-Path -Parent $PSScriptRoot
$output = Join-Path $project 'build-rust-optimization'
$manifest = Join-Path $project 'daemon\Cargo.toml'
$cargo = Join-Path $project 'tools\cargo\bin\cargo.exe'
$saved = @{}
foreach ($name in @('CARGO_HOME', 'RUSTUP_HOME', 'RUSTFLAGS', 'CFLAGS_x86_64_pc_windows_msvc', 'CARGO_PROFILE_RELEASE_OPT_LEVEL', 'PATH')) {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
try {
    $env:CARGO_HOME = Join-Path $project 'tools\cargo'
    $env:RUSTUP_HOME = Join-Path $project 'tools\rustup'
    $env:RUSTFLAGS = '-C target-feature=+crt-static -C link-arg=/LTCG'
    $env:CFLAGS_x86_64_pc_windows_msvc = '/GL'
    $env:PATH = (Join-Path $project 'daemon\vendor\ffmpeg\bin') + ';' + $env:PATH
    New-Item -ItemType Directory -Path $output -Force | Out-Null
    if (-not $RunOnly) {
        [pscustomobject]@{
            DateUtc = [DateTime]::UtcNow.ToString('o')
            Rustc = (& (Join-Path $project 'tools\cargo\bin\rustc.exe') -Vv) -join "`n"
            Cpu = (Get-ItemProperty 'HKLM:\HARDWARE\DESCRIPTION\System\CentralProcessor\0').ProcessorNameString.Trim()
            RustFlags = $env:RUSTFLAGS
            NativeCFlags = $env:CFLAGS_x86_64_pc_windows_msvc
            TrialOrder = @('s', '3', '3', 's', 's', '3', '3', 's')
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'environment.json')
        foreach ($level in @('s', '3')) {
            $env:CARGO_PROFILE_RELEASE_OPT_LEVEL = $level
            $messages = Join-Path $output "build-$level-test.jsonl"
            & $cargo test --offline --locked --release --no-run --manifest-path $manifest --message-format=json 1> $messages
            if ($LASTEXITCODE -ne 0) {
                Get-Content -LiteralPath $messages | ForEach-Object { $_ | ConvertFrom-Json } |
                    Where-Object { $_.reason -eq 'compiler-message' } | ForEach-Object { Write-Host $_.message.rendered }
                throw "Benchmark build failed: opt-level=$level"
            }
            $artifact = Get-Content -LiteralPath $messages | ForEach-Object { $_ | ConvertFrom-Json } |
                Where-Object { $_.reason -eq 'compiler-artifact' -and $_.profile.test -and $_.executable }
            if (@($artifact).Count -ne 1) { throw 'Expected one daemon test executable.' }
            Copy-Item -LiteralPath $artifact.executable -Destination (Join-Path $output "bench-$level.exe")
            & $cargo build --offline --locked --release --manifest-path $manifest
            if ($LASTEXITCODE -ne 0) { throw "Production build failed: opt-level=$level" }
            Copy-Item -LiteralPath (Join-Path $project 'daemon\target\release\ntpodsd.exe') -Destination (Join-Path $output "ntpodsd-$level.exe")
        }
        Get-ChildItem -LiteralPath $output -Filter 'ntpodsd-*.exe' | Select-Object Name, Length |
            Export-Csv -NoTypeInformation -LiteralPath (Join-Path $output 'production-sizes.csv')
    }
    if (-not $BuildOnly) {
        # Equal numbers in both orders limit thermal/background-load bias.
        # The ignored test times only warmed production functions, not startup.
        $rows = @()
        $trial = 0
        foreach ($level in @('s', '3', '3', 's', 's', '3', '3', 's')) {
            $trial++
            $exe = Join-Path $output "bench-$level.exe"
            if (-not (Test-Path -LiteralPath $exe)) { throw "Missing $exe; run without RunOnly first." }
            # The daemon test binary retains the Windows GUI subsystem. Wait
            # explicitly; a direct PowerShell invocation can close its pipe early.
            $runOutput = Join-Path $output "run-$trial-$level.txt"
            $runErrors = Join-Path $output "run-$trial-$level.stderr.txt"
            $process = Start-Process -FilePath $exe -ArgumentList @('--ignored', '--exact', 'optimization_bench::protocol_cpu', '--nocapture', '--test-threads=1') -Wait -PassThru -WindowStyle Hidden -RedirectStandardOutput $runOutput -RedirectStandardError $runErrors
            if ($process.ExitCode -ne 0) {
                Get-Content -LiteralPath $runOutput, $runErrors | Write-Host
                throw "Benchmark failed: opt-level=$level trial=$trial"
            }
            $lines = Get-Content -LiteralPath $runOutput
            foreach ($line in $lines) {
                if ($line -match '\bBENCH,([^,]+),(\d+),(\d+),(\d+)$') {
                    $rows += [pscustomobject]@{
                        OptLevel = $level; Trial = $trial; Workload = $Matches[1]
                        Sample = [int]$Matches[2]; Iterations = [int]$Matches[3]
                        NanosecondsPerIteration = [double]$Matches[4] / [int]$Matches[3]
                    }
                }
            }
            Write-Host "Finished trial $trial (opt-level=$level)."
        }
        if ($rows.Count -ne 264) { throw "Expected 264 total samples; got $($rows.Count)." }
        $rows | Export-Csv -NoTypeInformation -LiteralPath (Join-Path $output 'samples.csv')
        $summary = foreach ($group in ($rows | Group-Object OptLevel, Workload)) {
            $times = @($group.Group.NanosecondsPerIteration | Sort-Object)
            if ($times.Count -ne 44) { throw "Expected 44 samples for $($group.Name); got $($times.Count)." }
            [pscustomobject]@{
                OptLevel = $group.Group[0].OptLevel; Workload = $group.Group[0].Workload
                Samples = $times.Count
                MedianNs = ($times[[int][Math]::Floor(($times.Count - 1) / 2)] + $times[[int][Math]::Floor($times.Count / 2)]) / 2
                MinNs = $times[0]; MaxNs = $times[-1]
            }
        }
        $summary | Export-Csv -NoTypeInformation -LiteralPath (Join-Path $output 'summary.csv')
        $summary | Format-Table -AutoSize
    }
} finally {
    foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
}
