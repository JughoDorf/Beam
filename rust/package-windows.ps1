param(
    [Parameter(Mandatory)] [string] $ClientBuild,
    [Parameter(Mandatory)] [string] $ServerBuild,
    [Parameter(Mandatory)] [string] $OutputDirectory,
    [Parameter(Mandatory)] [string] $RuntimeDirectory,
    [string] $Strip = 'strip.exe',
    [switch] $ClassicClient
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$clientName = if ($ClassicClient) { 'Beam.exe' } else { 'beam-rust-client.exe' }
$server = Join-Path (Resolve-Path -LiteralPath $ServerBuild) 'beam-server.exe'
$service = Join-Path (Resolve-Path -LiteralPath $ServerBuild) 'tools/beam-service.exe'
$assets = Join-Path (Resolve-Path -LiteralPath $ServerBuild) 'assets'
$runtime = Resolve-Path -LiteralPath $RuntimeDirectory
$output = Resolve-Path -LiteralPath $OutputDirectory
$libraries = Join-Path $root 'client/libs/windows/lib/x64'

$stage = New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) "beam-package-$([guid]::NewGuid())")
try {
    $clientStage = New-Item -ItemType Directory -Path (Join-Path $stage.FullName 'Client')
    $serverStage = New-Item -ItemType Directory -Path (Join-Path $stage.FullName 'Server')
    $toolsStage = New-Item -ItemType Directory -Path (Join-Path $serverStage.FullName 'tools')
    $configStage = New-Item -ItemType Directory -Path (Join-Path $serverStage.FullName 'config')
    Copy-Item -LiteralPath $service -Destination $toolsStage.FullName
    if ($ClassicClient) {
        $client = Join-Path (Resolve-Path -LiteralPath $ClientBuild) $clientName
        Copy-Item -LiteralPath $client -Destination $clientStage.FullName
        foreach ($name in @('avcodec-63.dll', 'avutil-61.dll', 'dav1d.dll', 'libcrypto-3-x64.dll',
                            'libssl-3-x64.dll', 'opus.dll', 'SDL2.dll', 'SDL2_ttf.dll', 'swscale-10.dll',
                            'libplacebo-372.dll', 'discord-rpc.dll', 'AntiHooking.dll')) {
            Copy-Item -LiteralPath (Join-Path $libraries $name) -Destination $clientStage.FullName
        }
        foreach ($name in @('vcruntime140.dll', 'vcruntime140_1.dll')) {
            Copy-Item -LiteralPath (Join-Path $runtime $name) -Destination $clientStage.FullName
        }
        Copy-Item -LiteralPath (Join-Path $root 'client/app/res/fonts/Onest-OFL.txt') -Destination $clientStage.FullName
        $version = (Get-Content -LiteralPath (Join-Path $root 'client/app/version.txt') -Raw).Trim()
        if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid stable Beam client version' }
    } else {
        $version = & (Join-Path $PSScriptRoot 'stage-client-windows.ps1') -ClientBuild $ClientBuild `
            -RuntimeDirectory $RuntimeDirectory -Destination $clientStage.FullName
    }
    $serverExe = Join-Path $serverStage.FullName 'beam-server.exe'
    & $Strip --strip-all -o $serverExe $server
    if ($LASTEXITCODE -ne 0) { throw 'Could not strip Beam Server' }
    $serverStrings = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($serverExe))
    if (!$serverStrings.Contains($version + [char]0) -or !$serverStrings.Contains('Beam Rust host runtime active')) {
        throw "Expected the Rust-enabled server build $version"
    }
    if (!(Test-Path -LiteralPath (Join-Path $assets 'web/index.html'))) {
        throw 'The server build has no web assets'
    }
    Copy-Item -LiteralPath $assets -Destination $serverStage.FullName -Recurse

    $config = @'
sunshine_name = Beam Preview
port = 49300
moonlight_compatibility_port = 49400
install_steam_audio_drivers = disabled
dd_configuration_option = disabled
enable_discovery = disabled
system_tray = disabled
upnp = disabled
origin_web_ui_allowed = pc
'@
    Set-Content -LiteralPath (Join-Path $configStage.FullName 'sunshine.conf') -Value $config -Encoding ascii

    $notes = @"
Beam $version · Windows x64

Распакуйте архив. Запустите Server\beam-server.exe и откройте
https://localhost:49301. Создайте администратора веб-панели
и пользователя Beam. Запустите Client\$clientName.
В «Добавить» укажите 127.0.0.1:49300 для подключения на этом же ПК
или локальный IP сервера с портом 49300 для подключения с другого ПК.
Можно открыть существующий Beam.ini или файл .beamprofile.
Чтобы подключиться через интернет, нажмите «Добавить» и укажите Beam ID
или вставьте ссылку из раздела «Интернет» на сервере. Для подключения
нужен установленный компонент Beam Connect 0.1.6. Windows запросит
подтверждение при запуске виртуальной сети.

Кнопка «Обновления…» проверяет стабильные выпуски Project Beam.
В настройках можно управлять фоновой проверкой и запуском общего
установщика, если на этом ПК установлены клиент и сервер.

Ctrl+Alt+Shift+B открывает оверлей, Ctrl+Alt+Shift+S показывает
статистику, Ctrl+Alt+Shift+Q завершает сеанс.
Кнопка BeamPiP доступна на главном экране и в оверлее.

Захват и аппаратное кодирование используют движок Beam.
Перед публичной публикацией необходимо завершить стендовые проверки установки,
обновления, сопряжения и медиасеанса.
"@
    Set-Content -LiteralPath (Join-Path $stage.FullName 'README.txt') -Value $notes -Encoding utf8
    $name = if ($ClassicClient) { "Beam-$version-win-x64.zip" } else { "Beam-$version-Rust-Preview-win-x64.zip" }
    $archive = Join-Path $output $name
    if (Test-Path -LiteralPath $archive) { throw "Archive already exists: $archive" }
    $temporary = Join-Path $output ".$([guid]::NewGuid()).zip"
    try {
        [IO.Compression.ZipFile]::CreateFromDirectory($stage.FullName, $temporary)
        Move-Item -LiteralPath $temporary -Destination $archive -ErrorAction Stop
    } finally {
        if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
    }
    Get-Item -LiteralPath $archive
} finally {
    $resolved = (Resolve-Path -LiteralPath $stage.FullName).Path
    if ($resolved -eq $stage.FullName -and
        (Split-Path -Leaf $resolved) -like 'beam-package-*' -and
        (Split-Path -Parent $resolved) -eq (Resolve-Path -LiteralPath ([IO.Path]::GetTempPath())).Path.TrimEnd('\')) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
