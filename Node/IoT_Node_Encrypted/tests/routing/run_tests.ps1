<#
.SYNOPSIS
  Routing core host tests: frame codec and golden vectors, the ten flow
  scenarios over many random seeds, and (optionally) the scale report.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tests\routing\run_tests.ps1
  powershell -ExecutionPolicy Bypass -File tests\routing\run_tests.ps1 -Seeds 300 -Scale
#>
param(
    [string]$CompilerPath = 'g++',
    [int]$Seeds = 50,
    [switch]$Scale,
    [switch]$QuickScale
)
$ErrorActionPreference = 'Stop'
$node = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$out = Join-Path ([IO.Path]::GetTempPath()) ('wiot-routing-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $out | Out-Null
$core = @((Join-Path $node 'src/routing/RoutingEngine.cpp'), (Join-Path $node 'src/routing/RoutingFrame.cpp'))
$flags = @('-std=c++14', '-O2', '-Wall', '-Wextra', '-Werror', '-static')

function Build([string]$name, [string[]]$sources) {
    $exe = Join-Path $out "$name.exe"
    & $CompilerPath @flags @sources '-o' $exe
    if ($LASTEXITCODE -ne 0) { throw "Compile failed: $name" }
    return $exe
}

Push-Location $node
try {
    $frame = Build 'frame_test' @((Join-Path $PSScriptRoot 'frame_test.cpp'), (Join-Path $node 'src/routing/RoutingFrame.cpp'))
    & $frame
    if ($LASTEXITCODE -ne 0) { throw 'Frame codec tests failed' }

    $topics = Build 'topic_test' @((Join-Path $PSScriptRoot 'topic_test.cpp'))
    & $topics
    if ($LASTEXITCODE -ne 0) { throw 'Gateway command topic tests failed' }

    # Bench neighbour filter (APP_ROUTING_BENCH_TOOLS): commands, saved record, simulated one-table bench.
    $benchFilter = Build 'bench_filter_test' (@((Join-Path $PSScriptRoot 'bench_filter_test.cpp')) + $core)
    & $benchFilter
    if ($LASTEXITCODE -ne 0) { throw 'Bench filter tests failed' }

    # Gateway routing reports (topology pages, traffic batches, STATUS block) with the real schema.
    $fakes = Join-Path $PSScriptRoot '../gateway_heartbeat/fakes'
    $nanopb = Join-Path $node 'src/third_party/nanopb'
    $report = Build 'report_test' (@('-I', $fakes, '-include', (Join-Path $fakes 'TestAppConfig.h'),
        '-DAPP_LORA_ROUTING=1', '-DAPP_HAS_LORA=1', (Join-Path $PSScriptRoot 'report_test.cpp'),
        (Join-Path $node 'src/comm/RoutingReport.cpp')) + $core + @('-x', 'c++',
        (Join-Path $node 'src/generated/sensor.pb.c'), (Join-Path $nanopb 'pb_encode.c'),
        (Join-Path $nanopb 'pb_decode.c'), (Join-Path $nanopb 'pb_common.c')))
    & $report
    if ($LASTEXITCODE -ne 0) { throw 'Routing report tests failed' }

    # The production gateway loop in routing mode (commands, outbox, reports).
    $gateway = Build 'gateway_routing_test' (@('-I', $fakes, '-include', (Join-Path $fakes 'TestAppConfig.h'),
        '-DAPP_LORA_ROUTING=1', '-DAPP_HAS_LORA=1', '-DAPP_ROUTING_COMMAND_LIFETIME_SECONDS=600UL',
        '-DAPP_ROUTING_TOPOLOGY_SECONDS=300UL', (Join-Path $PSScriptRoot 'gateway_routing_test.cpp'),
        (Join-Path $node 'src/app/GatewayApp.cpp'), (Join-Path $node 'src/comm/RoutingReport.cpp')) + $core +
        @('-x', 'c++', (Join-Path $node 'src/generated/sensor.pb.c'), (Join-Path $nanopb 'pb_encode.c'),
        (Join-Path $nanopb 'pb_decode.c'), (Join-Path $nanopb 'pb_common.c')))
    & $gateway
    if ($LASTEXITCODE -ne 0) { throw 'Gateway routing tests failed' }

    $scenario = Build 'scenario_test' (@((Join-Path $PSScriptRoot 'scenario_test.cpp')) + $core)
    $failedSeeds = @()
    for ($seed = 0; $seed -lt $Seeds; $seed++) {
        $result = & $scenario "--seed=$seed"
        if ($LASTEXITCODE -ne 0) { $failedSeeds += $seed; $result | Where-Object { $_ -match '^FAIL' } | ForEach-Object { Write-Host "seed $seed $_" } }
    }
    if ($failedSeeds.Count) { throw "Scenario tests failed for seeds: $($failedSeeds -join ', ')" }
    Write-Host "PASS ten flow scenarios, downlink and sleeping-node scenarios (64 checks) under $Seeds random seeds"

    if ($Scale -or $QuickScale) {
        $scaleExe = Build 'scale_report' (@((Join-Path $PSScriptRoot 'scale_report.cpp')) + $core)
        $arguments = @('--markdown')
        if ($QuickScale) { $arguments += '--quick' }
        & $scaleExe @arguments
        if ($LASTEXITCODE -ne 0) { Write-Host 'NOTE some scale profiles are below their delivery target (see the table)' }
    }
} finally {
    Pop-Location
    Remove-Item -LiteralPath $out -Recurse -Force -ErrorAction SilentlyContinue
}
