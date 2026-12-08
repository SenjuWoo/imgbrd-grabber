# Updates an existing portable Grabber install from a release ZIP or an unpacked package,
# without ever touching personal data.
#
# Why this exists: a release package contains `defaults/settings.ini`, and an update done with a plain
# recursive copy can replace the live `settings.ini`. This script copies the package over the install
# while protecting the files that hold the user's library, settings and history, proves they are
# unchanged afterwards, and keeps a timestamped copy of them before it starts.
#
# The copy goes beside the install ("<install> Backups\update-<time>"), never inside it: a backup inside
# the program folder grew it by its own size on every update. Only the newest few are kept, and the
# folders an update never writes and the program can rebuild (cache, logs, the downloaded AI model) are
# not copied at all. The AI key (story-key.dat) is never copied: the update does not write it, and a
# plain-text copy of a secret in every backup is a leak waiting to happen.
#
# Shipped files a user may edit (themes, webservice icons, words.txt, each source's sites.txt) are updated
# only when the installed copy is still the one the previous package shipped, which the previous
# package-manifest.json proves by hash. An edited copy is kept; an edited sites.txt is merged, so the
# user's added hosts stay and new shipped hosts appear. Themes the user added are never touched.
#
# Usage:
#   pwsh -File scripts/update-install.ps1 -Package <release ZIP or unpacked package> -Install <install folder>

[CmdletBinding()]
param(
	[Parameter(Mandatory = $true)][string]$Package,
	[Parameter(Mandatory = $true)][string]$Install,
	[string]$BackupRoot,
	[ValidateRange(1, 50)][int]$KeepBackups = 3
)

$ErrorActionPreference = 'Stop'

# Everything in here belongs to the person using the program, never to a package.
$personalFiles = @(
	'settings.ini', 'tabs.json', 'history.json', 'favorites.json', 'discover.json', 'stories.json',
	'library.sqlite', 'md5s.sqlite', 'story-key.dat', 'restore.igl',
	'blacklist.txt', 'ignore.txt', 'filenamehistory.txt', 'viewitlater.txt', 'wordsc.txt',
	'position'
)
# Personal files that are hash-checked but never copied into a backup.
$secretFiles = @('story-key.dat')
# Directories that are personal or rebuilt by the program. An update never writes into any of them.
$personalDirs = @('logs', 'cache', 'recommendations', 'models')
# Of those, the ones the program rebuilds or downloads again: large, and pointless to copy aside.
$rebuiltDirs = @('logs', 'cache', 'models')

if (!(Test-Path -LiteralPath $Install -PathType Container)) { throw "Install folder not found: $Install" }
if (!(Test-Path -LiteralPath $Package)) { throw "Package not found: $Package" }
# Relative paths are resolved once: every later path is cut from these by length.
$Package = (Resolve-Path -LiteralPath $Package).Path.TrimEnd('\', '/')
$Install = (Resolve-Path -LiteralPath $Install).Path.TrimEnd('\', '/')
if (!$BackupRoot) { $BackupRoot = $Install + ' Backups' }

# 0. Refuse to touch binaries that are in use: a running Grabber holds its DLLs and would leave a
#    half-replaced install behind.
if (@(Get-Process -Name 'Grabber', 'Grabber-cli' -ErrorAction SilentlyContinue).Count -gt 0) {
	throw "Grabber is running. Close it before updating: a half-replaced install is worse than an old one."
}

# Shipped files a user may have edited: updated only when unchanged since the last package.
function Test-SharedFile([string]$Relative) {
	$normal = $Relative.Replace('\', '/').ToLowerInvariant()
	return $normal -eq 'words.txt' -or $normal.StartsWith('themes/') -or $normal.StartsWith('webservices/') -or
		($normal -match '^sites/[^/]+/sites\.txt$')
}

# Hosts of both lists, the user's first and in their order; a line is one host, compared without case.
function Merge-SourceList([string]$Installed, [string]$Shipped, [string]$Target) {
	$lines = New-Object System.Collections.Generic.List[string]
	$seen = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
	foreach ($path in @($Installed, $Shipped)) {
		foreach ($line in [IO.File]::ReadAllLines($path)) {
			$name = $line.Trim()
			if ($name -ne '' -and $seen.Add($name)) { $lines.Add($name) }
		}
	}
	[IO.File]::WriteAllText($Target, (($lines -join "`r`n") + "`r`n"))
}

# Puts the install back the way it was. Wildcards are never passed to -LiteralPath: every entry in the
# backup folder is enumerated and copied by its own full path, and a failed restore throws. Folders in
# the backup are the user's own copy and are never written by an update, so only files are put back:
# copying a folder onto an existing one would nest it inside itself.
function Restore-Install {
	param([string]$Backup)

	foreach ($entry in @(Get-ChildItem -LiteralPath $Backup -Force -File)) {
		Copy-Item -LiteralPath $entry.FullName -Destination (Join-Path $Install $entry.Name) -Force
	}
	$appBackup = Join-Path $Backup 'app'
	if (Test-Path -LiteralPath $appBackup) {
		Get-ChildItem -LiteralPath $appBackup -Recurse -File | ForEach-Object {
			$relative = $_.FullName.Substring($appBackup.Length).TrimStart('\', '/')
			$target = Join-Path $Install $relative
			$parent = Split-Path -Parent $target
			if (!(Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
			Copy-Item -LiteralPath $_.FullName -Destination $target -Force
		}
	}
	foreach ($relative in $script:addedPaths) {
		$path = Join-Path $Install $relative
		if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path -Force }
	}
}

# 1. Unpack the package into a temporary folder when we were given an archive.
$root = Join-Path ([IO.Path]::GetTempPath()) ('grabber-update-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root | Out-Null
$work = $root
try {
	$source = $Package
	if (Test-Path -LiteralPath $Package -PathType Leaf) {
		Expand-Archive -LiteralPath $Package -DestinationPath $work -Force
		# A CI artifact is a ZIP inside a ZIP; keep unwrapping until a Grabber.exe shows up. The level
		# moves into a subfolder of $root, which the cleanup below removes as a whole.
		for ($i = 0; $i -lt 3 -and !(Test-Path -LiteralPath (Join-Path $work 'Grabber.exe')); $i++) {
			$inner = @(Get-ChildItem -LiteralPath $work -Recurse -File -Filter '*.zip' | Select-Object -First 1)
			if ($inner.Count -eq 0) { break }
			$next = Join-Path $root ('unpack-' + $i)
			Expand-Archive -LiteralPath $inner[0].FullName -DestinationPath $next -Force
			$work = $next
		}
		# An archive that wrapped a folder produces `<level>/<folder>/Grabber.exe`; accept that too.
		if (!(Test-Path -LiteralPath (Join-Path $work 'Grabber.exe'))) {
			$nested = @(Get-ChildItem -LiteralPath $work -Recurse -File -Filter 'Grabber.exe' | Select-Object -First 1)
			if ($nested.Count -gt 0) { $work = Split-Path -Parent $nested[0].FullName }
		}
		$source = $work
	}
	if (!(Test-Path -LiteralPath (Join-Path $source 'Grabber.exe'))) { throw "No Grabber.exe in the package: $source" }

	# 2. A package must never carry a root settings.ini: that is exactly how personal settings get lost.
	if (Test-Path -LiteralPath (Join-Path $source 'settings.ini')) {
		throw "Package contains a root settings.ini. Refusing to install it over personal data."
	}

	# 3. Copy personal files aside before touching anything.
	$stamp = Get-Date -Format 'yyyy-MM-dd-HHmmss'
	$backup = Join-Path $BackupRoot ("update-" + $stamp)
	New-Item -ItemType Directory -Path $backup -Force | Out-Null
	$before = @{}
	foreach ($name in $personalFiles + $secretFiles) {
		$path = Join-Path $Install $name
		if (Test-Path -LiteralPath $path) {
			if ($secretFiles -notcontains $name) { Copy-Item -LiteralPath $path -Destination (Join-Path $backup $name) -Force }
			$before[$name] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
		}
	}
	foreach ($dir in $personalDirs) {
		if ($rebuiltDirs -contains $dir) { continue }
		$path = Join-Path $Install $dir
		if (Test-Path -LiteralPath $path) { Copy-Item -LiteralPath $path -Destination (Join-Path $backup $dir) -Recurse -Force }
	}
	# The user's themes, icons, words and source lists are kept too, whether or not the update replaces them.
	$sharedBackup = Join-Path $backup 'shared'
	Get-ChildItem -LiteralPath $Install -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object {
		$relative = $_.FullName.Substring($Install.Length).TrimStart('\', '/')
		if (Test-SharedFile $relative) {
			$keep = Join-Path $sharedBackup $relative
			$keepParent = Split-Path -Parent $keep
			if (!(Test-Path -LiteralPath $keepParent)) { New-Item -ItemType Directory -Path $keepParent -Force | Out-Null }
			Copy-Item -LiteralPath $_.FullName -Destination $keep -Force
		}
	}

	# What the previous package shipped, by hash: a shared file still matching it was never edited.
	$shipped = @{}
	$oldManifest = Join-Path $Install 'package-manifest.json'
	if (Test-Path -LiteralPath $oldManifest) {
		try {
			foreach ($file in (Get-Content -Raw -LiteralPath $oldManifest | ConvertFrom-Json).files) {
				$shipped[$file.path.Replace('\', '/').ToLowerInvariant()] = $file.sha256.ToLowerInvariant()
			}
		} catch {
			Write-Warning "The previous package manifest could not be read; edited shipped files are all kept. $($_.Exception.Message)"
		}
	}

	# 4. Copy the package over the install, skipping every personal name and folder. Application files
	#    that are about to be replaced are kept first, so a failure can be undone.
	$skipFiles = @{}
	foreach ($name in $personalFiles) { $skipFiles[$name.ToLowerInvariant()] = $true }
	$skipDirs = @{}
	foreach ($dir in $personalDirs) { $skipDirs[$dir.ToLowerInvariant()] = $true }

	$appBackup = Join-Path $backup 'app'
	New-Item -ItemType Directory -Path $appBackup | Out-Null
	$script:addedPaths = @()
	$planned = @()
	$merges = @{}
	$kept = @()
	Get-ChildItem -LiteralPath $source -Recurse -File | ForEach-Object {
		$relative = $_.FullName.Substring($source.Length).TrimStart('\', '/')
		$top = ($relative -split '[\\/]')[0].ToLowerInvariant()
		if ($skipFiles.ContainsKey($relative.ToLowerInvariant()) -or $skipDirs.ContainsKey($top)) { return }
		$existing = Join-Path $Install $relative
		if ((Test-SharedFile $relative) -and (Test-Path -LiteralPath $existing -PathType Leaf)) {
			$installedHash = (Get-FileHash -LiteralPath $existing -Algorithm SHA256).Hash.ToLowerInvariant()
			$newHash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
			if ($installedHash -eq $newHash) { return } # Already the shipped version.
			$previous = $shipped[$relative.Replace('\', '/').ToLowerInvariant()]
			if ($installedHash -ne $previous) {
				# Edited by the user: a source list gains the new shipped hosts, anything else is left alone.
				if ($relative -match '[\\/]sites\.txt$') { $merges[$relative] = $true } else { $kept += $relative; return }
			}
		}
		$planned += $relative
		if (Test-Path -LiteralPath $existing -PathType Leaf) {
			$keep = Join-Path $appBackup $relative
			$keepParent = Split-Path -Parent $keep
			if (!(Test-Path -LiteralPath $keepParent)) { New-Item -ItemType Directory -Path $keepParent -Force | Out-Null }
			Copy-Item -LiteralPath $existing -Destination $keep -Force
		} else {
			$script:addedPaths += $relative
		}
	}

	$copied = 0
	try {
		foreach ($relative in $planned) {
			$target = Join-Path $Install $relative
			$parent = Split-Path -Parent $target
			if (!(Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
			if ($merges.ContainsKey($relative)) {
				Merge-SourceList -Installed (Join-Path $appBackup $relative) -Shipped (Join-Path $source $relative) -Target $target
			} else {
				Copy-Item -LiteralPath (Join-Path $source $relative) -Destination $target -Force
			}
			$copied++
		}
	} catch {
		# A half-copied install is worse than an old one: put every replaced file back and say so.
		$reason = $_.Exception.Message
		Restore-Install -Backup $backup
		throw ("Copy step failed: " + $reason + ". The install was rolled back from " + $backup + ".")
	}

	# Portable marker: an update must keep the install portable.
	[IO.File]::WriteAllText((Join-Path $Install 'portable'), '')

	# 5. Ask the new binary its version before the hash check: starting the program can rewrite
	#    settings.ini, so the personal-file verification has to come after every operation.
	try {
		$version = (& (Join-Path $Install 'Grabber-cli.exe') -v | Out-String).Trim()
		if ($version -notmatch 'Grabber') { throw "unexpected version output: '$version'" }
	} catch {
		Restore-Install -Backup $backup
		throw "The new binaries did not report a version ($($_.Exception.Message)). The install was rolled back from $backup."
	}

	# 6. Prove nothing personal changed.
	$changed = @()
	foreach ($name in $before.Keys) {
		$path = Join-Path $Install $name
		if (!(Test-Path -LiteralPath $path)) { $changed += "$name (missing)"; continue }
		$after = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
		if ($after -ne $before[$name]) { $changed += $name }
	}
	if ($changed.Count -gt 0) {
		Restore-Install -Backup $backup
		throw ("Personal files changed during the update: " + ($changed -join ', ') + ". The install was rolled back from $backup.")
	}

	# The replaced program files were kept only to undo a failed update; the personal copy stays.
	Remove-Item -LiteralPath $appBackup -Recurse -Force
	$stale = @(Get-ChildItem -LiteralPath $BackupRoot -Directory -Filter 'update-*' | Sort-Object Name -Descending | Select-Object -Skip $KeepBackups)
	foreach ($entry in $stale) { Remove-Item -LiteralPath $entry.FullName -Recurse -Force }

	Write-Output "Updated $copied file(s). Personal data verified unchanged. Backup: $backup"
	if ($merges.Count -gt 0) { Write-Output "Merged your added hosts into $($merges.Count) source list(s)." }
	if ($kept.Count -gt 0) { Write-Output "Kept $($kept.Count) shipped file(s) you edited: $(($kept | Select-Object -First 5) -join ', ')$(if ($kept.Count -gt 5) { ', ...' })" }
	Write-Output $version
} finally {
	if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
}
