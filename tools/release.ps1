# release.ps1 - packs the programs for those who only want to run them: a zip for Windows, a tar.gz for Linux, and the hashes of both.
# Nothing is published: the files stay in the folder.
param(
	[Parameter(Mandatory)][string]$Windows,
	[string]$Linux = '',
	# The repository of documents, https://github.com/laspezia/DOC
	[string]$Docs = "$PSScriptRoot\..\..\Soldo-DOC",
	[Parameter(Mandatory)][string]$Out
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..").Path
$version = [regex]::Match((Get-Content "$root\src\version.h.in" -Raw), 'PROJECT_VERSION_BUILD_NO "(\d+)"').Groups[1].Value
$programs = 'sldd', 'sldw', 'sldm'
$texts = @('README.md', 'ReleaseNotes.txt', 'COPYING' | ForEach-Object { "$root\$_" }) + @('SLD-Start-EN.md', 'SLD-Start-RU.md', 'settings-sldd-EN.md', 'settings-sldd-RU.md', 'payments-quick-start-EN.md', 'payments-quick-start-RU.md' | ForEach-Object { (Resolve-Path "$Docs\$_").Path })
$licenses = 'argon2', 'leveldb', 'miniupnpc'
$Out = (New-Item -ItemType Directory -Force $Out).FullName
$made = @()

$name = "soldo-$version-windows-x64"
$folder = Join-Path $Out $name
if (Test-Path $folder) { Remove-Item $folder -Recurse }
[void](New-Item -ItemType Directory $folder)
foreach ($program in $programs + 'slddsvc') { Copy-Item (Join-Path $Windows "$program.exe") $folder }
foreach ($text in $texts) { Copy-Item $text $folder }
[void](New-Item -ItemType Directory "$folder\licenses")
foreach ($license in $licenses) { Copy-Item "$root\external\$license\LICENSE" "$folder\licenses\$license.txt" }
Compress-Archive $folder "$folder.zip" -Force
Remove-Item $folder -Recurse
$made += "$name.zip"

if ($Linux) {
	# Windows knows nothing of the permission to run a file, the list tells it to tar
	$name = "soldo-$version-linux-x64"
	$list = [Collections.Generic.List[string]]@('#mtree', "$name type=dir mode=0755 uid=0 gid=0")
	foreach ($program in $programs) { $list.Add("$name/$program type=file mode=0755 uid=0 gid=0 contents=" + (Resolve-Path (Join-Path $Linux $program)).Path.Replace('\', '/')) }
	foreach ($text in $texts) { $list.Add("$name/$(Split-Path $text -Leaf) type=file mode=0644 uid=0 gid=0 contents=" + $text.Replace('\', '/')) }
	$list.Add("$name/licenses type=dir mode=0755 uid=0 gid=0")
	foreach ($license in $licenses) { $list.Add("$name/licenses/$license.txt type=file mode=0644 uid=0 gid=0 contents=" + "$root\external\$license\LICENSE".Replace('\', '/')) }
	$spec = Join-Path $Out 'list.mtree'
	[IO.File]::WriteAllText($spec, ($list -join "`n") + "`n")
	& "$env:SystemRoot\System32\tar.exe" -czf (Join-Path $Out "$name.tar.gz") "@$spec"
	if ($LASTEXITCODE) { throw 'tar has failed' }
	Remove-Item $spec
	$made += "$name.tar.gz"
}

$hashes = $made | ForEach-Object { (Get-FileHash (Join-Path $Out $_) -Algorithm SHA256).Hash.ToLower() + "  $_" }
[IO.File]::WriteAllText((Join-Path $Out 'SHA256SUMS.txt'), ($hashes -join "`n") + "`n")
$hashes
