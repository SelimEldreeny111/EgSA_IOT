param([string]$Compiler = 'g++')
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$output = Join-Path ([System.IO.Path]::GetTempPath()) ('wiot-config-test-' + [guid]::NewGuid().ToString('N') + '.exe')
$compilerPath = (Get-Command $Compiler -ErrorAction Stop).Source
$originalPath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $compilerPath) + ';' + $env:PATH
    # Roles and the SPI flash are explicit, so the profiles do not depend on the AppConfig.h bench defaults.
    # The legacy console test uses WOR and REMOTE_WAKE: the single-hop link (APP_LORA_ROUTING=0).
    foreach ($profile in @('loraNode','directWifi','directSim','gatewayWifi','routedNode','routedGateway')) {
        $flags = @()
        $test = 'serial_config_test.cpp'
        if ($profile -eq 'gatewayWifi') {
            $flags = @('-DAPP_ROLE=2','-DAPP_LORA_ROUTING=0','-DAPP_CONTROLLER_POWER_MODE=0','-DAPP_LORA_POWER_MODE=0')
        } elseif ($profile -eq 'directWifi') {
            $flags = @('-DAPP_ROLE=1','-DAPP_UPLINK=1','-DAPP_ENABLE_SPI_FLASH=true','-DAPP_CONTROLLER_POWER_MODE=0','-DAPP_LORA_POWER_MODE=0')
        } elseif ($profile -eq 'directSim') {
            $flags = @('-DUSE_SIM800','-DAPP_ROLE=1','-DAPP_UPLINK=1','-DAPP_ENABLE_SPI_FLASH=true','-DAPP_CONTROLLER_POWER_MODE=0','-DAPP_LORA_POWER_MODE=0')
        } elseif ($profile -eq 'routedNode') {
            $flags = @('-DAPP_ROLE=1','-DAPP_UPLINK=2','-DAPP_LORA_ROUTING=1','-DAPP_CONTROLLER_POWER_MODE=0','-DAPP_LORA_POWER_MODE=0')
            $test = 'routing_config_test.cpp'
        } elseif ($profile -eq 'routedGateway') {
            $flags = @('-DAPP_ROLE=2','-DAPP_LORA_ROUTING=1','-DAPP_CONTROLLER_POWER_MODE=0','-DAPP_LORA_POWER_MODE=0')
            $test = 'routing_config_test.cpp'
        } else {
            $flags = @('-DAPP_ROLE=1','-DAPP_UPLINK=2','-DAPP_LORA_ROUTING=0','-DAPP_LORA_GATEWAY_WOR_TX=0','-DAPP_ENABLE_SPI_FLASH=true','-DAPP_CONTROLLER_POWER_MODE=3','-DAPP_LORA_POWER_MODE=2')
        }
        & $compilerPath '-std=c++14' '-Wall' '-Wextra' '-Werror' @flags '-I' (Join-Path $PSScriptRoot 'fakes') `
            (Join-Path $root 'src/config/RuntimeConfig.cpp') (Join-Path $root 'src/config/SerialConfig.cpp') `
            (Join-Path $PSScriptRoot $test) '-o' $output
        if ($LASTEXITCODE) { throw "Compilation failed for $profile" }
        & $output
        if ($LASTEXITCODE) { throw "Tests failed for $profile" }
    }
} finally {
    $env:PATH = $originalPath
    if (Test-Path -LiteralPath $output) { Remove-Item -LiteralPath $output }
}
