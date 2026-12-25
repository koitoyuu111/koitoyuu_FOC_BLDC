# Windows x64. This script deliberately packages a fresh directory, never the user's working copy.
[CmdletBinding()]
param([switch]$Offline)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Push-Location $root
try {
    $version = (Get-Content 'src-tauri/tauri.conf.json' -Encoding UTF8 -Raw | ConvertFrom-Json).version
    $name = "Koitoyuu-Scope-$version-windows-x64"
    $cargoArgs = @('build','--release','--locked','--features','custom-protocol','--manifest-path','src-tauri/Cargo.toml','--bin','FluxScope')
    if ($Offline) { $cargoArgs += '--offline' }
    & cargo @cargoArgs
    if ($LASTEXITCODE) { throw 'Cargo build failed' }
    $info = & cargo metadata --manifest-path src-tauri/Cargo.toml --locked --no-deps --format-version 1
    if ($LASTEXITCODE) { throw 'Cargo metadata failed' }
    $bin = Join-Path (($info | ConvertFrom-Json).target_directory) 'release'
    $parent = Join-Path $root ('dist/stage-' + [guid]::NewGuid().ToString('N'))
    $stage = Join-Path $parent 'Koitoyuu Scope'
    New-Item -ItemType Directory -Path (Join-Path $stage 'portable_data') -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $bin 'FluxScope.exe') -Destination (Join-Path $stage 'Koitoyuu Scope.exe')
    $dll = Join-Path $bin 'WebView2Loader.dll'
    if (Test-Path -LiteralPath $dll) { Copy-Item -LiteralPath $dll -Destination $stage }
    foreach ($item in @('LICENSE','NOTICE.md','THIRD_PARTY_NOTICES.txt','README.md','CHANGELOG.md','CONTRIBUTING.md','使用指南.md','固件指令速查.md')) {
        Copy-Item -LiteralPath $item -Destination $stage
    }
    foreach ($item in @('examples/模拟速度环.csv','docs/使用手册.md','docs/工程文档.md','docs/正式版工作台.png','docs/工程导入预览.png','docs/工作台方案.png','docs/界面原型.html')) {
        $dest = Join-Path $stage $item
        New-Item -ItemType Directory -Path (Split-Path -Parent $dest) -Force | Out-Null
        Copy-Item -LiteralPath $item -Destination $dest
    }
    Copy-Item -LiteralPath 'docs/使用手册.html' -Destination $stage
    Set-Content -LiteralPath (Join-Path $stage 'portable_data/README.txt') -Value 'Keep this folder next to the executable for local settings and recordings. Do not publish its contents.' -Encoding UTF8
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = Join-Path $root "dist/$name.zip"
    $tempZip = Join-Path $parent "$name.zip"
    [IO.Compression.ZipFile]::CreateFromDirectory($stage,$tempZip,[IO.Compression.CompressionLevel]::Optimal,$true,[Text.Encoding]::UTF8)
    Copy-Item -LiteralPath $tempZip -Destination $zip -Force
    (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant() + "  $name.zip" | Set-Content -LiteralPath "$zip.sha256" -Encoding ASCII
    Write-Output $stage
    Write-Output $zip
} finally {
    Pop-Location
}
