param([string]$CompilerPath='g++',
    [string]$PubSubClientSource=(Join-Path $env:USERPROFILE 'OneDrive/Documents/Arduino/libraries/PubSubClient/src'))
$ErrorActionPreference='Stop'
$mqttTestNode=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$mqttTestBuild=Join-Path ([IO.Path]::GetTempPath()) ('wiot-mqtt-priority-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $mqttTestBuild | Out-Null
$mqttTestCompiler=(Get-Command $CompilerPath).Source
# Builds that include the installed PubSubClient library are not under -Werror.
# Windows PowerShell 5.1 turns any compiler warning on stderr into a terminating
# error under 'Stop', so run them with 'Continue' and judge by $LASTEXITCODE.
function Invoke-LibraryCompile([string[]]$Arguments) {
    $previous=$ErrorActionPreference
    $ErrorActionPreference='Continue'
    try { & $mqttTestCompiler @Arguments 2>&1 | ForEach-Object { Write-Host "$_" } }
    finally { $ErrorActionPreference=$previous }
}
$mqttTestOldPath=$env:PATH
try {
    $env:PATH=(Split-Path -Parent $mqttTestCompiler)+';'+$env:PATH
    $mqttTestFakes=Join-Path $PSScriptRoot 'fakes'
    $mqttTestExe=Join-Path $mqttTestBuild 'mqtt_priority_test.exe'
    & $mqttTestCompiler '-std=c++14' '-Wall' '-Wextra' '-Werror' '-pedantic' `
        '-I' $mqttTestFakes '-include' (Join-Path $mqttTestFakes 'TestAppConfig.h') `
        (Join-Path $mqttTestNode 'src/comm/MQTT.cpp') `
        (Join-Path $PSScriptRoot 'mqtt_priority_test.cpp') '-o' $mqttTestExe
    if($LASTEXITCODE -ne 0) { throw 'MQTT host build failed' }
    foreach($scenario in @('success','zero_write','partial_write','command_priority',
        'receive_during_pending_send','ack_retry','queue_backpressure','foreign_node','subscribe_failure','idle_empty',
        'modem_recovery','controller_recovery','gprs_recovery','broker_only','legacy_valve_reply')) {
        & $mqttTestExe $scenario
        if($LASTEXITCODE -ne 0) { throw "MQTT test failed: $scenario" }
    }
    $mqttGatewayExe=Join-Path $mqttTestBuild 'mqtt_gateway_test.exe'
    & $mqttTestCompiler '-std=c++14' '-Wall' '-Wextra' '-Werror' '-pedantic' '-DAPP_ROLE=2' `
        '-I' $mqttTestFakes '-include' (Join-Path $mqttTestFakes 'TestAppConfig.h') `
        (Join-Path $mqttTestNode 'src/comm/MQTT.cpp') `
        (Join-Path $PSScriptRoot 'mqtt_priority_test.cpp') '-o' $mqttGatewayExe
    if($LASTEXITCODE -ne 0) { throw 'MQTT gateway host build failed' }
    foreach($scenario in @('gateway_broadcast','gateway_broadcast_subscribe_failure')) {
        & $mqttGatewayExe $scenario
        if($LASTEXITCODE -ne 0) { throw "MQTT gateway test failed: $scenario" }
    }
    $mqttWifiExe=Join-Path $mqttTestBuild 'mqtt_priority_wifi_test.exe'
    & $mqttTestCompiler '-std=c++14' '-Wall' '-Wextra' '-Werror' '-pedantic' '-DTEST_ESP8266' `
        '-I' $mqttTestFakes '-include' (Join-Path $mqttTestFakes 'TestAppConfig.h') `
        (Join-Path $mqttTestNode 'src/comm/MQTT.cpp') `
        (Join-Path $PSScriptRoot 'mqtt_priority_test.cpp') '-o' $mqttWifiExe
    if($LASTEXITCODE -ne 0) { throw 'ESP8266 MQTT host build failed' }
    foreach($scenario in @('command_priority','ack_retry','modem_recovery','controller_recovery')) {
        & $mqttWifiExe $scenario
        if($LASTEXITCODE -ne 0) { throw "ESP8266 MQTT test failed: $scenario" }
    }
    $modbusExe=Join-Path $mqttTestBuild 'modbus_wait_test.exe'
    foreach ($ackOffModem in @('SIM','WIFI')) {
        $ackOffExe=Join-Path $mqttTestBuild ("ack_off_$ackOffModem.exe")
        $ackOffDefines=@('-DAPP_ENABLE_COMMAND_ACK_REPLIES=false')
        if ($ackOffModem -eq 'WIFI') { $ackOffDefines += '-DTEST_ESP8266' }
        & $mqttTestCompiler '-std=c++14' '-Wall' '-Wextra' '-Werror' '-pedantic' @ackOffDefines `
            '-I' $mqttTestFakes '-include' (Join-Path $mqttTestFakes 'TestAppConfig.h') `
            (Join-Path $mqttTestNode 'src/comm/MQTT.cpp') `
            (Join-Path $PSScriptRoot 'mqtt_priority_test.cpp') '-o' $ackOffExe
        if($LASTEXITCODE -ne 0) { throw "ACK-disabled $ackOffModem host build failed" }
        & $ackOffExe 'acks_disabled'
        if($LASTEXITCODE -ne 0) { throw "ACK-disabled $ackOffModem policy failed" }
    }
    & $mqttTestCompiler '-std=c++14' '-Wall' '-Wextra' '-I' $mqttTestFakes `
        (Join-Path $mqttTestNode 'src/third_party/ModbusMaster/ModbusMaster.cpp') `
        (Join-Path $PSScriptRoot 'modbus_command_wait_test.cpp') '-o' $modbusExe
    if($LASTEXITCODE -ne 0) { throw 'Actual Modbus host build failed' }
    foreach($scenario in @('response_after_command','offline','bad_crc','exception','truncated','wrong_unit')) {
        & $modbusExe $scenario
        if($LASTEXITCODE -ne 0) { throw "Modbus command wait failed: $scenario" }
    }
    $supmeaPollExe=Join-Path $mqttTestBuild 'supmea_poll_test.exe'
    & $mqttTestCompiler '-std=c++14' '-Wall' '-Wextra' '-I' $mqttTestFakes `
        '-include' (Join-Path $mqttTestFakes 'TestAppConfig.h') `
        (Join-Path $mqttTestNode 'src/third_party/ModbusMaster/ModbusMaster.cpp') `
        (Join-Path $mqttTestNode 'src/devices/SupmeaSensor.cpp') `
        (Join-Path $PSScriptRoot 'supmea_poll_test.cpp') '-o' $supmeaPollExe
    if($LASTEXITCODE -ne 0) { throw 'Supmea polling host build failed' }
    & $supmeaPollExe
    if($LASTEXITCODE -ne 0) { throw 'Supmea polling failed' }
    $tlsProfiles = @(
        @{Name='sim'; Defines=@('-DAPP_MQTT_TLS_DEDICATED_CA_PROVISIONED=1')},
        @{Name='sim_unprovisioned'; Defines=@('-DAPP_MQTT_TLS_DEDICATED_CA_PROVISIONED=0')},
        @{Name='esp_legacy'; Defines=@('-DTEST_ESP8266','-DAPP_MQTT_TLS_ESP_LEGACY=1','-DAPP_MQTT_TLS_DEDICATED_CA_PROVISIONED=1')},
        @{Name='esp_modern'; Defines=@('-DTEST_ESP8266','-DAPP_MQTT_TLS_ESP_LEGACY=0')}
    )
    foreach ($profile in $tlsProfiles) {
        $tlsExe = Join-Path $mqttTestBuild ("gateway_tls_" + $profile.Name + '.exe')
        $tlsDefines = $profile.Defines
        & $mqttTestCompiler '-std=c++14' '-Wall' '-Wextra' '-Werror' @tlsDefines `
            '-I' $mqttTestFakes '-include' (Join-Path $mqttTestFakes 'TestAppConfig.h') `
            (Join-Path $PSScriptRoot 'gateway_tls_test.cpp') '-o' $tlsExe
        if ($LASTEXITCODE -ne 0) { throw "Gateway TLS host build failed: $($profile.Name)" }
        & $tlsExe
        if ($LASTEXITCODE -ne 0) { throw "Gateway TLS host test failed: $($profile.Name)" }
    }
    if(!(Test-Path -LiteralPath (Join-Path $PubSubClientSource 'PubSubClient.cpp'))) {
        throw 'Provide -PubSubClientSource to run the actual installed library test'
    }
    $realPubsubExe=Join-Path $mqttTestBuild 'real_pubsub_test.exe'
    Invoke-LibraryCompile @('-std=c++14','-Wall','-Wextra',
        '-I',$PubSubClientSource,'-I',$mqttTestFakes,
        '-include',(Join-Path $mqttTestFakes 'TestAppConfig.h'),
        (Join-Path $mqttTestNode 'src/comm/MQTT.cpp'),
        (Join-Path $PubSubClientSource 'PubSubClient.cpp'),
        (Join-Path $PSScriptRoot 'real_pubsub_test.cpp'),'-o',$realPubsubExe)
    if($LASTEXITCODE -ne 0) { throw 'Actual PubSubClient host build failed' }
    & $realPubsubExe
    if($LASTEXITCODE -ne 0) { throw 'Actual PubSubClient protocol test failed' }
    $realGatewayExe=Join-Path $mqttTestBuild 'gateway_wifi_receive_test.exe'
    $realGatewayArgs=@('-std=c++14','-Wall','-Wextra','-DAPP_ROLE=2','-DTEST_ESP8266',
        '-I',$PubSubClientSource,'-I',$mqttTestFakes,'-include',(Join-Path $mqttTestFakes 'TestAppConfig.h'),
        (Join-Path $mqttTestNode 'src/comm/MQTT.cpp'), (Join-Path $mqttTestNode 'src/comm/GatewayWifiLink.cpp'),
        (Join-Path $PubSubClientSource 'PubSubClient.cpp'),
        (Join-Path $PSScriptRoot 'gateway_wifi_receive_test.cpp'),'-o',$realGatewayExe)
    Invoke-LibraryCompile $realGatewayArgs
    if($LASTEXITCODE -ne 0) { throw 'Wi-Fi gateway MQTT protocol build failed' }
    & $realGatewayExe
    if($LASTEXITCODE -ne 0) { throw 'Wi-Fi gateway MQTT protocol test failed' }
} finally { $env:PATH=$mqttTestOldPath }
