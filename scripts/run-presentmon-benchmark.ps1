param(
    [ValidateRange(1, 10000)]
    [int]$Frames = 600,
    [ValidateRange(1, 10)]
    [int]$Trials = 3,
    [string]$OutputDirectory = 'out\benchmarks'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$app = Join-Path $repo 'out\local\LuminanceLab.exe'
$summary = Join-Path $repo 'scripts\summarize_benchmark.py'
$presentMonDirectory = Join-Path $env:LOCALAPPDATA 'Programs\D3D12-Tools'
$presentMon = Join-Path $presentMonDirectory 'PresentMon-2.6.1-x64.exe'
$presentMonHash = '809c339627136cb618b1c702a330045614d90bed42a9a4c74f0d817d8142845a'
$download = Join-Path $env:TEMP 'PresentMon-2.6.1-x64.exe.download'

if (!(Test-Path -LiteralPath $app -PathType Leaf)) {
    throw "Build the benchmark first with .\build-local.cmd (missing $app)."
}
if (!(Test-Path -LiteralPath $presentMon -PathType Leaf)) {
    New-Item -ItemType Directory -Path $presentMonDirectory -Force | Out-Null
    try {
        Invoke-WebRequest -Uri 'https://github.com/GameTechDev/PresentMon/releases/download/v2.6.1/PresentMon-2.6.1-x64.exe' -OutFile $download
        $actualHash = (Get-FileHash -LiteralPath $download -Algorithm SHA256).Hash
        if ($actualHash -ne $presentMonHash) {
            throw 'PresentMon SHA-256 verification failed.'
        }
        Move-Item -LiteralPath $download -Destination $presentMon
    } finally {
        if (Test-Path -LiteralPath $download) {
            Remove-Item -LiteralPath $download
        }
    }
}
if ((Get-FileHash -LiteralPath $presentMon -Algorithm SHA256).Hash -ne $presentMonHash) {
    throw 'The cached PresentMon executable does not match the pinned official release.'
}

$outputPath = Join-Path $repo $OutputDirectory
New-Item -ItemType Directory -Path $outputPath -Force | Out-Null
$cpuFiles = [System.Collections.Generic.List[string]]::new()
$presentMonFiles = [System.Collections.Generic.List[string]]::new()
$python = (Get-Command python -ErrorAction Stop).Source

try {
    for ($trial = 1; $trial -le $Trials; $trial++) {
        $order = if ($trial % 2 -eq 1) { @('wait', 'ring') } else { @('ring', 'wait') }
        foreach ($mode in $order) {
            $stem = 'sync-trial-{0:D2}-{1}' -f $trial, $mode
            $cpuCsv = Join-Path $outputPath "$stem.csv"
            $presentCsv = Join-Path $outputPath "presentmon-trial-$('{0:D2}' -f $trial)-$mode.presentmon.csv"
            $arguments = @(
                '--process_name', 'LuminanceLab.exe',
                '--output_file', "`"$presentCsv`"",
                '--session_name', "LuminanceLab-$('{0:D2}' -f $trial)-$mode",
                '--timed', '120',
                '--terminate_after_timed',
                '--terminate_on_proc_exit',
                '--v1_metrics',
                '--no_console_stats'
            )
            $capture = Start-Process -FilePath $presentMon -ArgumentList $arguments -WindowStyle Hidden -PassThru
            Start-Sleep -Seconds 2
            if ($capture.HasExited) {
                if ($capture.ExitCode -eq 6) {
                    throw 'PresentMon was denied ETW access. Run from an elevated PowerShell session or obtain Performance Log Users membership; this script will not elevate or change account groups.'
                }
                throw "PresentMon exited before trial $trial ($mode), code $($capture.ExitCode)."
            }

            & $app --benchmark $Frames --repeats 1 --sync $mode --output $cpuCsv
            if ($LASTEXITCODE -ne 0) {
                throw "Luminance Lab failed in trial $trial ($mode), code $LASTEXITCODE."
            }
            if (!$capture.WaitForExit(30000)) {
                Stop-Process -Id $capture.Id
                throw "PresentMon did not stop after Luminance Lab exited in trial $trial ($mode)."
            }
            if ($capture.ExitCode -ne 0 -or !(Test-Path -LiteralPath $presentCsv -PathType Leaf)) {
                throw "PresentMon capture failed in trial $trial ($mode), code $($capture.ExitCode)."
            }
            Start-Sleep -Seconds 2
            $cpuFiles.Add($cpuCsv)
            $presentMonFiles.Add($presentCsv)
            Write-Output "Captured trial $trial ($mode): $presentCsv"
        }
    }

    Write-Output "`nPer-frame D3D12 benchmark:"
    & $python $summary @cpuFiles
    if ($LASTEXITCODE -ne 0) {
        throw "Benchmark summary failed, code $LASTEXITCODE."
    }
    Write-Output "`nPresentMon per-present capture:"
    $presentMonSummary = Join-Path $repo 'scripts\summarize_presentmon.py'
    & $python $presentMonSummary @presentMonFiles
    if ($LASTEXITCODE -ne 0) {
        throw "PresentMon summary failed, code $LASTEXITCODE."
    }
} finally {
    if ($capture -and !$capture.HasExited) {
        Stop-Process -Id $capture.Id
    }
}
