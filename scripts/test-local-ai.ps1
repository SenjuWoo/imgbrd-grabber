param([Parameter(Mandatory=$true)][string]$Root, [Parameter(Mandatory=$true)][string]$TestDirectory, [string]$ModelFile)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$Root = [IO.Path]::GetFullPath($Root)
$TestDirectory = [IO.Path]::GetFullPath($TestDirectory)
if (Test-Path -LiteralPath $TestDirectory) { throw 'Use a new private AI test directory; existing files will not be replaced.' }
New-Item -ItemType Directory -Path $TestDirectory | Out-Null
$portable = Join-Path $TestDirectory 'portable'
New-Item -ItemType Directory -Path $portable | Out-Null
$manifest = Get-Content -Raw -LiteralPath (Join-Path $Root 'package-manifest.json') | ConvertFrom-Json
foreach ($entry in $manifest.files) {
    $source = [IO.Path]::GetFullPath((Join-Path $Root $entry.path))
    $destination = [IO.Path]::GetFullPath((Join-Path $portable $entry.path))
    if (!$source.StartsWith($Root.TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase) -or !$destination.StartsWith($portable+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid manifest path.' }
    if ((Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant() -ne $entry.sha256) { throw "Runtime integrity mismatch: $($entry.path)" }
    New-Item -ItemType Directory -Force -Path (Split-Path $destination -Parent) | Out-Null
    Copy-Item -LiteralPath $source -Destination $destination
}
[IO.File]::WriteAllText((Join-Path $portable 'settings.ini'),'')
$expectedHash = '5f2b401c1a4fc095702a5d45348e17ad46c4f87064085365b43c6e8eaa5c0070'
$expectedSize = 94553333
if (!$ModelFile) {
    $ModelFile = Join-Path $TestDirectory 'siglip2.onnx'
    Invoke-WebRequest -UseBasicParsing -Uri 'https://huggingface.co/onnx-community/siglip2-base-patch16-224-ONNX/resolve/dedd1e35000301332db9d8d769b3c0f9d5af72ad/onnx/vision_model_uint8.onnx' -OutFile $ModelFile
}
if ((Get-Item -LiteralPath $ModelFile).Length -ne $expectedSize -or (Get-FileHash -LiteralPath $ModelFile -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expectedHash) { throw 'Model integrity mismatch.' }
New-Item -ItemType Directory -Path (Join-Path $portable 'models') | Out-Null
$installedModel = Join-Path $portable 'models\siglip2-base-patch16-224-uint8.onnx'
Copy-Item -LiteralPath $ModelFile -Destination $installedModel
$fixtures = Join-Path $TestDirectory 'pictures'
New-Item -ItemType Directory -Path $fixtures | Out-Null
Add-Type -AssemblyName System.Drawing
foreach ($variant in 0..2) {
    $bitmap = [Drawing.Bitmap]::new(320,240)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    try {
        $graphics.Clear(@([Drawing.Color]::DarkSeaGreen,[Drawing.Color]::MidnightBlue,[Drawing.Color]::Coral)[$variant])
        $brush = [Drawing.SolidBrush]::new(@([Drawing.Color]::ForestGreen,[Drawing.Color]::Gold,[Drawing.Color]::Ivory)[$variant])
        try { $graphics.FillEllipse($brush,40+20*$variant,20,180,180) } finally { $brush.Dispose() }
        $bitmap.Save((Join-Path $fixtures "$variant.png"),[Drawing.Imaging.ImageFormat]::Png)
    } finally { $graphics.Dispose(); $bitmap.Dispose() }
}
$cli = Join-Path $portable 'Grabber-cli.exe'
$previousPath = $env:PATH
$previousPlugin = $env:QT_PLUGIN_PATH
$previousQpa = $env:QT_QPA_PLATFORM
try {
    $env:PATH = $portable+';'+(Join-Path $env:SystemRoot 'System32')
    $env:QT_PLUGIN_PATH = $portable
    $env:QT_QPA_PLATFORM = 'offscreen'
    $import = & $cli --import-library $fixtures | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0 -or $import.total -ne 3) { throw 'Portable fixture import failed.' }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $first = & $cli --index-library | ConvertFrom-Json
    $firstExit = $LASTEXITCODE
    $timer.Stop()
    if ($firstExit -ne 0 -or $first.indexed -ne 3 -or $first.failed -ne 0 -or $first.skipped -ne 0) { throw "Actual AI indexing failed: $($first | ConvertTo-Json -Compress)" }
    $cache = Join-Path $portable 'recommendations\index.bin'
    if (!(Test-Path -LiteralPath $cache)) { throw 'Missing binary recommendation index.' }
    $bytes = [IO.File]::ReadAllBytes($cache)
    if ($bytes.Length -lt 64 -or [Text.Encoding]::ASCII.GetString($bytes, 0, 4) -ne 'GRBI') { throw 'Invalid binary index magic.' }
    $dim = [BitConverter]::ToUInt32($bytes, 8)
    if ($dim -ne 768) { throw "Wrong embedding size: $dim" }
    $before = (Get-FileHash -LiteralPath $cache -Algorithm SHA256).Hash
    $second = & $cli --index-library | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0 -or $second.reused -ne 3 -or $second.indexed -ne 0) { throw 'Index cache reuse failed.' }
    if ((Get-FileHash -LiteralPath $cache -Algorithm SHA256).Hash -ne $before) { throw 'Unchanged index was not deterministic.' }
    $stream = [IO.File]::Open($installedModel,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
    try { $stream.WriteByte(0) } finally { $stream.Dispose() }
    $corrupt = & $cli --index-library | ConvertFrom-Json
    if ($LASTEXITCODE -eq 0 -or $corrupt.error -notmatch 'checksum') { throw 'Same-size corrupt model was accepted.' }
    if ((Get-FileHash -LiteralPath $cache -Algorithm SHA256).Hash -ne $before) { throw 'Model failure changed a completed index.' }
    $evidence = @{commit=$manifest.commit; model_sha256=$expectedHash; first=$first; elapsed_seconds=$timer.Elapsed.TotalSeconds; reuse=$second; corrupt_model=$corrupt; runtime_path=$portable}
    $evidence | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $TestDirectory 'evidence.json') -Encoding utf8
    $evidence | ConvertTo-Json -Depth 6
} finally {
    $env:PATH = $previousPath
    $env:QT_PLUGIN_PATH = $previousPlugin
    $env:QT_QPA_PLATFORM = $previousQpa
}
# The expected corrupt-model failure must not become the script's exit status.
exit 0
