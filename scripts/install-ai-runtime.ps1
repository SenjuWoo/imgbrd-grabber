param([Parameter(Mandatory=$true)][string]$Target, [string]$CacheDirectory)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
if (!$CacheDirectory) { $CacheDirectory = Join-Path $repo 'build\downloads' }
# ONNX Runtime comes from Microsoft's official NuGet package. The GitHub release archive used before
# (microsoft/onnxruntime) stopped being downloadable in December 2026; the native DLLs in the NuGet
# package are byte-identical to the ones that archive shipped (same SHA-256 below).
$version = '1.30.0'
$sha = '30df119bd9164eaa187666d93147448fdd4a9a1a3caf83f1505daf7af2d1c5d2'
$size = 157230753
$dllHashes = @{
    'onnxruntime.dll' = '7e39e2bdbba836d98071ef28620735ba36a47c554cf794585269aecc50fab0da'
    'onnxruntime_providers_shared.dll' = 'b9b7ab9e2a8b08ee7ae4a7ac1c8bfd44a741f17ad8d0f764953140a57de0b796'
}
$url = "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/$version/microsoft.ml.onnxruntime.$version.nupkg"
$archive = Join-Path $CacheDirectory "microsoft.ml.onnxruntime.$version.nupkg"
New-Item -ItemType Directory -Force -Path $CacheDirectory | Out-Null
if (!(Test-Path -LiteralPath $archive) -or (Get-Item -LiteralPath $archive).Length -ne $size -or (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $sha) {
    $temporaryDownload = Join-Path $CacheDirectory ('ort-' + [Guid]::NewGuid().ToString('N') + '.download')
    try {
        Invoke-WebRequest -Uri $url -OutFile $temporaryDownload -UseBasicParsing
        if ((Get-Item -LiteralPath $temporaryDownload).Length -ne $size -or (Get-FileHash -LiteralPath $temporaryDownload -Algorithm SHA256).Hash.ToLowerInvariant() -ne $sha) { throw 'ONNX Runtime package failed publisher size/SHA-256 verification.' }
        Move-Item -LiteralPath $temporaryDownload -Destination $archive -Force
    } finally {
        if (Test-Path -LiteralPath $temporaryDownload) { Remove-Item -LiteralPath $temporaryDownload -Force }
    }
}
$cacheRoot = [IO.Path]::GetFullPath($CacheDirectory).TrimEnd('\') + '\'
$extract = Join-Path $CacheDirectory ('ort-extract-' + [Guid]::NewGuid().ToString('N'))
if (![IO.Path]::GetFullPath($extract).StartsWith($cacheRoot,[StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid extraction path.' }
try {
    # A .nupkg is a ZIP; Expand-Archive only accepts the .zip extension.
    $zip = Join-Path $CacheDirectory ('ort-' + [Guid]::NewGuid().ToString('N') + '.zip')
    Copy-Item -LiteralPath $archive -Destination $zip
    try { Expand-Archive -LiteralPath $zip -DestinationPath $extract } finally { Remove-Item -LiteralPath $zip -Force }
    $native = Join-Path $extract 'runtimes\win-x64\native'
    $dlls = @(Get-ChildItem -LiteralPath $native -File -Filter '*.dll')
    if ($dlls.Count -ne $dllHashes.Count) { throw "Expected $($dllHashes.Count) native ONNX Runtime DLLs, found $($dlls.Count)." }
    foreach ($dll in $dlls) {
        if (!$dllHashes.ContainsKey($dll.Name) -or (Get-FileHash -LiteralPath $dll.FullName -Algorithm SHA256).Hash.ToLowerInvariant() -ne $dllHashes[$dll.Name]) { throw "Unexpected ONNX Runtime file $($dll.Name)." }
    }
    New-Item -ItemType Directory -Force -Path $Target | Out-Null
    $dlls | Copy-Item -Destination $Target
    $licenses = Join-Path $Target 'licenses\onnxruntime'
    New-Item -ItemType Directory -Force -Path $licenses | Out-Null
    foreach ($name in @('LICENSE','ThirdPartyNotices.txt','Privacy.md')) {
        $file = Join-Path $extract $name
        if (Test-Path -LiteralPath $file) { Copy-Item -LiteralPath $file -Destination $licenses }
    }
    if (!(Test-Path -LiteralPath (Join-Path $licenses 'LICENSE'))) { throw 'Missing ONNX Runtime license.' }
    Set-Content -LiteralPath (Join-Path $licenses 'VERSION_NUMBER') -Value $version -Encoding ascii
    $provenance = @{version=$version; url="https://www.nuget.org/packages/Microsoft.ML.OnnxRuntime/$version"; archive_sha256=$sha; files=@($dlls | ForEach-Object { @{path=$_.Name; sha256=$dllHashes[$_.Name]} })}
    $provenance | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $licenses 'provenance.json') -Encoding utf8
} finally {
    if ((Test-Path -LiteralPath $extract) -and !((Get-Item -LiteralPath $extract).Attributes.HasFlag([IO.FileAttributes]::ReparsePoint))) { Remove-Item -LiteralPath $extract -Recurse -Force }
}
Write-Output "Verified ONNX Runtime $version deployed to $Target"
