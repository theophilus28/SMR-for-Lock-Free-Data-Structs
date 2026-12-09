$exe = ".\build\Release\benchmark_stalled.exe"

$output = "stalled_benchmark_results.csv"

$schemes = @("leaky", "ebr", "hp", "harris", "scot")

$threads = @(2, 4, 8)

$stallModes = @(0, 1)

$duration = 10
$sampleInterval = 100
$keyRange = 1024

$trials = 5
$baseSeed = 42

$totalRuns = $schemes.Count *
$threads.Count *
$stallModes.Count *
$trials

$currentRun = 0

if (-not (Test-Path $exe)) {
    throw "Benchmark executable not found: $exe"
}

$header = "trial,scheme,stalled,threads,active_workers,seed,phase,elapsed_seconds,total_ops,retired,reclaimed,unreclaimed,peak_unreclaimed,unreclaimed_bytes,peak_bytes"

Set-Content -Path $output -Value $header

foreach ($n in $threads) {

    foreach ($stallMode in $stallModes) {

        for ($trial = 1; $trial -le $trials; $trial++) {

            $seed = $baseSeed + $trial - 1

            foreach ($scheme in $schemes) {

                $currentRun++

                Write-Host "[$currentRun/$totalRuns]" `
                    "$scheme | threads=$n |" `
                    "stalled=$stallMode | trial=$trial"

                $result = & $exe `
                    $scheme `
                    $n `
                    $duration `
                    $sampleInterval `
                    $keyRange `
                    $seed `
                    $stallMode

                if ($LASTEXITCODE -ne 0) {
                    throw "Experiment failed: $scheme"
                }

                $csvLines = @(
                    $result |
                    Where-Object { $_ -match "^CSV," }
                )

                if ($csvLines.Count -eq 0) {
                    throw "No CSV output from $scheme"
                }

                $rows = foreach ($line in $csvLines) {

                    $cleanLine = $line -replace "^CSV,", ""

                    "$trial,$cleanLine"
                }

                Add-Content -Path $output -Value $rows
            }
        }
    }
}

Write-Host ""
Write-Host "All stalled-thread experiments completed."
Write-Host "Results saved to $output"