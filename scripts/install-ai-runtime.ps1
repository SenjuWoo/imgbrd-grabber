param([Parameter(Mandatory=$true)][string]$Target, [string]$CacheDirectory)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$repo = Split-Path $PSScriptRoot -Parent
if (!$CacheDirectory) { $CacheDirectory = Join-Path $repo 'build\downloads' }
New-Item -ItemType Directory -Force -Path $CacheDirectory | Out-Null
New-Item -ItemType Directory -Force -Path $Target | Out-Null

# Pinned official Microsoft NuGet packages for hardware-accelerated DirectML + CPU fallback ONNX Runtime.
$packages = @(
    @{
        id = 'onnxruntime'
        nuget = 'Microsoft.ML.OnnxRuntime.DirectML'
        version = '1.24.4'
        url = 'https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.directml/1.24.4/microsoft.ml.onnxruntime.directml.1.24.4.nupkg'
        size = 12458649
        sha256 = '57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681'
        nativeSubdir = 'runtimes\win-x64\native'
        dlls = @{
            'onnxruntime.dll' = 'e7eedec6a6f26dc39dc948276a75ef6d2bee3fff944d874ceed0bbd3b97bff40'
            'onnxruntime_providers_shared.dll' = '265c8daf29637cb259cac8be9f08f2cd45f3883f0f0e4949cbfddd5b4cbec3b6'
        }
        licenses = @('LICENSE', 'ThirdPartyNotices.txt', 'Privacy.md')
        requiredLicense = 'LICENSE'
    },
    @{
        id = 'directml'
        nuget = 'Microsoft.AI.DirectML'
        version = '1.15.4'
        url = 'https://api.nuget.org/v3-flatcontainer/microsoft.ai.directml/1.15.4/microsoft.ai.directml.1.15.4.nupkg'
        size = 202292617
        sha256 = '4e7cb7ddce8cf837a7a75dc029209b520ca0101470fcdf275c1f49736a3615b9'
        nativeSubdir = 'bin\x64-win'
        dlls = @{
            'DirectML.dll' = '9c9e6d822561c6c41b90e6994b3e8857cf1d66dbfb1e0c4c799c7c89b4e92da1'
        }
        licenses = @('LICENSE.txt', 'LICENSE-CODE.txt', 'ThirdPartyNotices.txt')
        requiredLicense = 'LICENSE.txt'
    }
)

$cacheRoot = [IO.Path]::GetFullPath($CacheDirectory).TrimEnd('\') + '\'
foreach ($pkg in $packages) {
    $archive = Join-Path $CacheDirectory "$($pkg.id).$($pkg.version).nupkg"
    if (!(Test-Path -LiteralPath $archive) -or (Get-Item -LiteralPath $archive).Length -ne $pkg.size -or (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $pkg.sha256) {
        $temporaryDownload = Join-Path $CacheDirectory ($pkg.id + '-' + [Guid]::NewGuid().ToString('N') + '.download')
        try {
            Invoke-WebRequest -Uri $pkg.url -OutFile $temporaryDownload -UseBasicParsing
            if ((Get-Item -LiteralPath $temporaryDownload).Length -ne $pkg.size -or (Get-FileHash -LiteralPath $temporaryDownload -Algorithm SHA256).Hash.ToLowerInvariant() -ne $pkg.sha256) {
                throw "$($pkg.nuget) $($pkg.version) package failed publisher size/SHA-256 verification."
            }
            Move-Item -LiteralPath $temporaryDownload -Destination $archive -Force
        } finally {
            if (Test-Path -LiteralPath $temporaryDownload) { Remove-Item -LiteralPath $temporaryDownload -Force }
        }
    }

    $extract = Join-Path $CacheDirectory ($pkg.id + '-extract-' + [Guid]::NewGuid().ToString('N'))
    if (![IO.Path]::GetFullPath($extract).StartsWith($cacheRoot, [StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid extraction path.' }
    try {
        $zip = Join-Path $CacheDirectory ($pkg.id + '-' + [Guid]::NewGuid().ToString('N') + '.zip')
        Copy-Item -LiteralPath $archive -Destination $zip
        try { Expand-Archive -LiteralPath $zip -DestinationPath $extract } finally { Remove-Item -LiteralPath $zip -Force }

        $native = Join-Path $extract $pkg.nativeSubdir
        $deployed = @()
        foreach ($dllName in $pkg.dlls.Keys) {
            $dllPath = Join-Path $native $dllName
            if (!(Test-Path -LiteralPath $dllPath)) { throw "Missing expected native runtime file $dllName in $($pkg.nuget)." }
            $actualHash = (Get-FileHash -LiteralPath $dllPath -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actualHash -ne $pkg.dlls[$dllName]) { throw "Checksum mismatch for $($pkg.nuget) file $dllName." }
            Copy-Item -LiteralPath $dllPath -Destination $Target -Force
            $deployed += @{ path = $dllName; sha256 = $actualHash }
        }

        $licenseDir = Join-Path $Target ("licenses\$($pkg.id)")
        New-Item -ItemType Directory -Force -Path $licenseDir | Out-Null
        foreach ($name in $pkg.licenses) {
            $file = Join-Path $extract $name
            if (Test-Path -LiteralPath $file) { Copy-Item -LiteralPath $file -Destination $licenseDir -Force }
        }
        if (!(Test-Path -LiteralPath (Join-Path $licenseDir $pkg.requiredLicense))) { throw "Missing license file for $($pkg.nuget)." }
        Set-Content -LiteralPath (Join-Path $licenseDir 'VERSION_NUMBER') -Value $pkg.version -Encoding ascii
        $provenance = @{
            version = $pkg.version
            url = "https://www.nuget.org/packages/$($pkg.nuget)/$($pkg.version)"
            archive_sha256 = $pkg.sha256
            files = $deployed
        }
        $provenance | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $licenseDir 'provenance.json') -Encoding utf8
    } finally {
        if ((Test-Path -LiteralPath $extract) -and !((Get-Item -LiteralPath $extract).Attributes.HasFlag([IO.FileAttributes]::ReparsePoint))) {
            Remove-Item -LiteralPath $extract -Recurse -Force
        }
    }
}
Write-Output "Verified ONNX Runtime DirectML 1.24.4 + DirectML 1.15.4 deployed to $Target"
