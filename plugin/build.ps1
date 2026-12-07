# Builds the Gamepad Background Input OBS plugin and its release zip into
# plugin\dist. Needs an llvm-mingw clang: Windhawk ships one, or use any
# llvm-mingw release (pass its clang++.exe with -Clang).
param(
    [string]$Clang = 'C:\Program Files\Windhawk\Compiler\bin\clang++.exe'
)
$ErrorActionPreference = 'Stop'
$name    = 'gamepad-background-input'
$version = '1.0.0'
$root    = $PSScriptRoot
$dist    = Join-Path $root 'dist'
$stage   = Join-Path $dist 'stage'
$plugin  = Join-Path $stage $name

if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }
New-Item -ItemType Directory -Force $plugin | Out-Null
Copy-Item (Join-Path $root 'data') $plugin -Recurse

& $Clang -std=c++23 -O2 -shared -static -s '-Wl,--no-insert-timestamp' -target x86_64-w64-mingw32 -Wall -Wextra `
    -DUNICODE -D_UNICODE -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 `
    (Join-Path $root "src\$name.cpp") -lruntimeobject -o (Join-Path $plugin "$name.dll")
if ($LASTEXITCODE -ne 0) { throw 'Compile failed.' }

foreach ($f in 'install.cmd', 'uninstall.cmd', 'README.txt') {
    Copy-Item (Join-Path $root $f) $stage
}
$zip = Join-Path $dist "$name-$version-windows-x64.zip"
# Not Compress-Archive: PowerShell 5.1 writes backslashes into entry names.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    Get-ChildItem $stage -Recurse -File | Sort-Object FullName | ForEach-Object {
        $entry = $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $_.FullName, $entry, 'Optimal')
    }
} finally {
    $archive.Dispose()
}
Write-Host "Built $zip"
