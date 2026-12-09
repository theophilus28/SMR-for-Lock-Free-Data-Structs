$schemes = @("leaky", "ebr", "hp", "harris", "scot")
$threads = @(1, 2, 4, 8)
$workloads = @("read-heavy", "balanced", "write-heavy")

$ops = 1000000
$keyRange = 1024
$trials = 5

$exe = ".\build\Release\benchmark.exe"
$output = "benchmark_results.csv"

$header = "trial,scheme,workload,threads,ops_per_thread,total_ops,key_range,seed,elapsed_seconds,throughput,retired,reclaimed,unreclaimed,peak_unreclaimed,peak_bytes"

$header | Set-Content $output

foreach ($scheme in $schemes) {
    foreach ($n in $threads) {
        foreach ($workload in $workloads) {
            for ($trial = 1; $trial -le $trials; $trial++) {

                $seed = 42 + $trial

                Write-Host "Running $scheme | $n threads | $workload | Trial $trial"

                $result = & $exe $scheme $n $ops $workload $keyRange $seed

                if ($LASTEXITCODE -ne 0) {
                    throw "Benchmark failed: $scheme $n $workload"
                }

                $csv = $result | Where-Object {
                    $_ -match "^CSV,"
                }

                if ($csv) {
                    $line = $csv -replace "^CSV,", ""
                    "$trial,$line" | Add-Content $output
                }
                else {
                    throw "Missing CSV output"
                }
            }
        }
    }
}

Write-Host "Results saved to $output"