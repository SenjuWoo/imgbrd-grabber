# Proves update-install.ps1 on a throwaway install: personal files survive byte for byte, the backup
# lands beside the install and stays small, old backups are pruned, and a broken package is rolled back.
#
# Usage:
#   pwsh -File scripts/test-update-install.ps1 -Package <release ZIP or unpacked package>

[CmdletBinding()]
param([Parameter(Mandatory = $true)][string]$Package)

$ErrorActionPreference = 'Stop'
$updater = Join-Path $PSScriptRoot 'update-install.ps1'
$root = Join-Path ([IO.Path]::GetTempPath()) ('grabber-update-test-' + [Guid]::NewGuid().ToString('N'))
$install = Join-Path $root 'App'
$backups = $install + ' Backups'

function Assert($condition, [string]$message) {
	if (!$condition) { throw "FAILED: $message" }
	Write-Output "ok   $message"
}

function Get-TextHash([string]$Text) {
	$sha = [Security.Cryptography.SHA256]::Create()
	try { return ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))) -replace '-', '').ToLowerInvariant() }
	finally { $sha.Dispose() }
}

function Write-Text([string]$Path, [string]$Text) {
	$parent = Split-Path -Parent $Path
	if (!(Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
	[IO.File]::WriteAllBytes($Path, [Text.Encoding]::UTF8.GetBytes($Text))
}

try {
	# An "old version" install: personal files, a rebuilt folder with bulk in it, and a stale program file.
	New-Item -ItemType Directory -Path $install, (Join-Path $install 'cache'), (Join-Path $install 'models'), (Join-Path $install 'themes\Mine') -Force | Out-Null
	$personal = @{ 'settings.ini' = "[General]`nlanguage=fr`n"; 'tabs.json' = '{"tabs":[]}'; 'discover.json' = '{"version":3}'; 'themes\Mine\style.qss' = 'QWidget{}' }
	foreach ($name in $personal.Keys) { [IO.File]::WriteAllText((Join-Path $install $name), $personal[$name]) }
	[IO.File]::WriteAllBytes((Join-Path $install 'cache\thumb.bin'), (New-Object byte[] (2MB)))
	[IO.File]::WriteAllBytes((Join-Path $install 'models\model.onnx'), (New-Object byte[] (3MB)))
	[IO.File]::WriteAllText((Join-Path $install 'Grabber.exe'), 'old program file')
	New-Item -ItemType Directory -Path (Join-Path $install 'recommendations') -Force | Out-Null
	$personal['recommendations\state.json'] = '{"seen":[]}'
	$personal['story-key.dat'] = 'sk-test-secret'
	foreach ($name in $personal.Keys) { [IO.File]::WriteAllText((Join-Path $install $name), $personal[$name]) }
	$before = @{}
	foreach ($name in $personal.Keys) { $before[$name] = (Get-FileHash -LiteralPath (Join-Path $install $name) -Algorithm SHA256).Hash }

	# Shipped files a user may edit, as the previous package left them: its manifest says what it shipped.
	$peek = Join-Path $root 'peek'
	$packageRoot = (Resolve-Path -LiteralPath $Package).Path
	if (Test-Path -LiteralPath $packageRoot -PathType Leaf) {
		Expand-Archive -LiteralPath $packageRoot -DestinationPath $peek -Force
		for ($i = 0; $i -lt 3 -and @(Get-ChildItem -LiteralPath $peek -Recurse -File -Filter 'package-manifest.json').Count -eq 0; $i++) {
			$inner = @(Get-ChildItem -LiteralPath $peek -Recurse -File -Filter '*.zip' | Select-Object -First 1)
			if ($inner.Count -eq 0) { break }
			Expand-Archive -LiteralPath $inner[0].FullName -DestinationPath (Join-Path $peek "inner$i") -Force
		}
		$packageRoot = Split-Path -Parent @(Get-ChildItem -LiteralPath $peek -Recurse -File -Filter 'package-manifest.json')[0].FullName
	}
	$shippedFiles = @((Get-Content -Raw -LiteralPath (Join-Path $packageRoot 'package-manifest.json') | ConvertFrom-Json).files | ForEach-Object { $_.path })
	$themes = @($shippedFiles | Where-Object { $_ -like 'themes/*' } | Select-Object -First 2)
	$sourceList = @($shippedFiles | Where-Object { $_ -match '^sites/[^/]+/sites\.txt$' } | Select-Object -First 1)[0]
	Assert ($themes.Count -eq 2 -and $sourceList) 'the package ships themes and source lists to update'
	$unchangedTheme = $themes[0]; $editedTheme = $themes[1]
	Write-Text (Join-Path $install $unchangedTheme) 'theme as the old package shipped it'
	Write-Text (Join-Path $install $editedTheme) 'theme the user edited'
	Write-Text (Join-Path $install 'words.txt') 'words as the old package shipped them'
	Write-Text (Join-Path $install $sourceList) "my.custom.host`r`n"
	$oldManifest = @{ commit = 'old'; files = @(
		@{ path = $unchangedTheme; sha256 = (Get-TextHash 'theme as the old package shipped it') },
		@{ path = $editedTheme; sha256 = (Get-TextHash 'theme before the user edited it') },
		@{ path = 'words.txt'; sha256 = (Get-TextHash 'words as the old package shipped them') },
		@{ path = $sourceList; sha256 = (Get-TextHash "old.shipped.host`r`n") }
	) }
	$oldManifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $install 'package-manifest.json') -Encoding utf8

	# 1. A good package installs, and nothing personal changes. The package is given by a relative path.
	Push-Location -LiteralPath (Split-Path -Parent (Resolve-Path -LiteralPath $Package).Path)
	try { $output = & $updater -Package (Join-Path '.' (Split-Path -Leaf $Package)) -Install $install -KeepBackups 2 }
	finally { Pop-Location }
	Assert ($output -match 'Personal data verified unchanged') 'the update reports verified personal data'
	foreach ($name in $personal.Keys) {
		Assert ((Get-FileHash -LiteralPath (Join-Path $install $name) -Algorithm SHA256).Hash -eq $before[$name]) "personal file unchanged: $name"
	}
	Assert ((Get-Item -LiteralPath (Join-Path $install 'Grabber.exe')).Length -gt 100000) 'the program file was replaced by the package'
	Assert (Test-Path -LiteralPath (Join-Path $install 'portable')) 'the install stays portable'
	Assert (@(Get-ChildItem -LiteralPath $install -Directory | Where-Object { $_.Name -match '^(Users|tmp|Temp)$' }).Count -eq 0) 'a relative package path installs into the install itself'
	$shippedHash = { param($relative) (Get-FileHash -LiteralPath (Join-Path $packageRoot $relative) -Algorithm SHA256).Hash }
	Assert ((Get-FileHash -LiteralPath (Join-Path $install $unchangedTheme) -Algorithm SHA256).Hash -eq (& $shippedHash $unchangedTheme)) 'a theme nobody edited is updated'
	Assert ([IO.File]::ReadAllText((Join-Path $install $editedTheme)) -eq 'theme the user edited') 'an edited theme is kept'
	Assert ((Get-FileHash -LiteralPath (Join-Path $install 'words.txt') -Algorithm SHA256).Hash -eq (& $shippedHash 'words.txt')) 'words.txt is updated when unedited'
	$hosts = @([IO.File]::ReadAllLines((Join-Path $install $sourceList)) | Where-Object { $_.Trim() -ne '' })
	$shippedHosts = @([IO.File]::ReadAllLines((Join-Path $packageRoot $sourceList)) | Where-Object { $_.Trim() -ne '' })
	Assert ($hosts -contains 'my.custom.host') 'a host the user added stays in the source list'
	Assert (@($shippedHosts | Where-Object { $hosts -notcontains $_.Trim() }).Count -eq 0) 'the shipped hosts are merged into the source list'
	Assert ($output -match 'Kept 1 shipped file') 'the update says which edited files it kept'

	# 2. The backup is beside the install, holds the personal files, and none of the bulk.
	Assert (@(Get-ChildItem -LiteralPath $install -Directory -Filter 'backup-*').Count -eq 0) 'no backup folder inside the install'
	$made = @(Get-ChildItem -LiteralPath $backups -Directory -Filter 'update-*')
	Assert ($made.Count -eq 1) 'one backup beside the install'
	Assert (Test-Path -LiteralPath (Join-Path $made[0].FullName 'settings.ini')) 'the backup holds settings.ini'
	Assert (Test-Path -LiteralPath (Join-Path $made[0].FullName 'shared\themes\Mine\style.qss')) 'the backup holds custom themes'
	Assert (Test-Path -LiteralPath (Join-Path $made[0].FullName ('shared\' + $sourceList))) 'the backup holds the source lists'
	Assert (!(Test-Path -LiteralPath (Join-Path $made[0].FullName 'story-key.dat'))) 'the AI key is not copied into the backup'
	Assert (!(Test-Path -LiteralPath (Join-Path $made[0].FullName 'cache'))) 'the cache is not copied'
	Assert (!(Test-Path -LiteralPath (Join-Path $made[0].FullName 'models'))) 'the AI model is not copied'
	Assert (!(Test-Path -LiteralPath (Join-Path $made[0].FullName 'app'))) 'replaced program files are dropped after success'
	$size = (Get-ChildItem -LiteralPath $made[0].FullName -Recurse -File | Measure-Object Length -Sum).Sum
	Assert ($size -lt 1MB) "the backup is small ($size bytes)"

	# 3. Only the newest backups are kept.
	foreach ($i in 1..3) { Start-Sleep -Milliseconds 1100; & $updater -Package $Package -Install $install -KeepBackups 2 | Out-Null }
	Assert (@(Get-ChildItem -LiteralPath $backups -Directory -Filter 'update-*').Count -eq 2) 'older backups are pruned to the number kept'

	# An unpacked package given by a relative path updates the install, not a folder named after the path.
	if ($packageRoot.StartsWith($root)) {
		[IO.File]::WriteAllText((Join-Path $install 'Grabber.exe'), 'old program file')
		Push-Location -LiteralPath $root
		try { & $updater -Package (Join-Path '.' $packageRoot.Substring($root.Length).TrimStart('')) -Install $install -KeepBackups 2 | Out-Null }
		finally { Pop-Location }
		Assert ((Get-FileHash -LiteralPath (Join-Path $install 'Grabber.exe')).Hash -eq (Get-FileHash -LiteralPath (Join-Path $packageRoot 'Grabber.exe')).Hash) 'a relative unpacked package replaces the program file'
		Assert (@(Get-ChildItem -LiteralPath $install -Directory | Where-Object { $_.Name -eq 'peek' }).Count -eq 0) 'a relative unpacked package writes nothing under its own path'
	}

	# 4. A package whose program cannot start is rolled back.
	$broken = Join-Path $root 'broken'
	New-Item -ItemType Directory -Path $broken | Out-Null
	[IO.File]::WriteAllText((Join-Path $broken 'Grabber.exe'), 'not a program')
	[IO.File]::WriteAllText((Join-Path $broken 'Grabber-cli.exe'), 'not a program')
	$good = (Get-FileHash -LiteralPath (Join-Path $install 'Grabber-cli.exe') -Algorithm SHA256).Hash
	$failed = $false
	try { & $updater -Package $broken -Install $install -KeepBackups 2 | Out-Null } catch { $failed = $_.Exception.Message -match 'rolled back' }
	Assert $failed 'a broken package is refused with a rollback'
	Assert ((Get-FileHash -LiteralPath (Join-Path $install 'Grabber-cli.exe') -Algorithm SHA256).Hash -eq $good) 'the working program file is back after the rollback'
	foreach ($name in $personal.Keys) {
		Assert ((Get-FileHash -LiteralPath (Join-Path $install $name) -Algorithm SHA256).Hash -eq $before[$name]) "personal file unchanged after rollback: $name"
	}
	Assert (!(Test-Path -LiteralPath (Join-Path $install 'recommendations\recommendations'))) 'a rollback does not nest folders inside themselves'
	Assert (!(Test-Path -LiteralPath (Join-Path $install 'themes\themes'))) 'a rollback does not nest themes'
	Assert ($hosts -contains 'my.custom.host' -and @([IO.File]::ReadAllLines((Join-Path $install $sourceList))) -contains 'my.custom.host') 'the user hosts survive the rollback'

	Write-Output 'All update-install checks passed.'
} finally {
	if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
