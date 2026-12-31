# several.ps1 - two nodes on one computer: one program, two settings files. Each has a chain, ports and a log of its own, the second one takes the
# chain from the first. Then what people do wrong: the same port, the same chain, a file that is not there. Nothing goes to the real network.
param(
	[string]$Exe = "$(if ($env:SOLDO_BUILD) { $env:SOLDO_BUILD } elseif (Test-Path 'T:\BC\soldo-build\main') { 'T:\BC\soldo-build\main' } else { "$PSScriptRoot\..\~build" })\src\Release\sldd.exe",
	[string]$Tests = "$(Split-Path $Exe)\..\..\tests\Release",
	[int]$Port = 43911
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path $Exe).Path
$make = (Resolve-Path "$Tests\make_chain.exe").Path
$dir = Join-Path ([IO.Path]::GetTempPath()) ('soldo-several-' + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory $dir, "$dir\program", "$dir\settings of nodes")
Copy-Item $source "$dir\program"
$Exe = "$dir\program\sldd.exe"
$script:failed = 0
$started = [Collections.Generic.List[object]]::new()

function Test-That([bool]$Ok, [string]$What) { if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" } }
function Start-Node([string]$Name) {
	$process = Start-Process $Exe -ArgumentList '--no-console', '--config-file', "`"$dir\settings of nodes\$Name.conf`"" -PassThru -WindowStyle Hidden -WorkingDirectory $dir -RedirectStandardOutput "$dir\$Name.out" -RedirectStandardError "$dir\$Name.err"
	[void]$process.Handle
	$started.Add($process)
	$process
}
function Set-Node([string]$Name, [string]$Chain, [int]$P2p, [int]$Rpc, [string[]]$More = @()) {
	$lines = @("# the node $Name", 'testnet = true', "data-dir = $dir\$Chain", "p2p-bind-port = $P2p", "rpc-bind-port = $Rpc", 'p2p-bind-ip = 127.0.0.1', 'no-upnp = true') + $More
	[IO.File]::WriteAllLines("$dir\settings of nodes\$Name.conf", $lines)
}
function Get-Info([int]$Rpc) { try { Invoke-RestMethod "http://127.0.0.1:$Rpc/getinfo" -Method Post -Body '{}' -TimeoutSec 5 } catch { $null } }
function Wait-Until([scriptblock]$Ready, [int]$Seconds = 25) {
	$end = (Get-Date).AddSeconds($Seconds)
	while ((Get-Date) -lt $end) { if (& $Ready) { return $true }; Start-Sleep -Milliseconds 300 }
	$false
}
# What a node that does not start says
function Get-Refusal([string]$Name) {
	$process = Start-Node $Name
	if (-not $process.WaitForExit(15000)) { $process.Kill(); return 'it works' }
	"code $($process.ExitCode) " + ((Get-Content "$dir\$Name.out", "$dir\$Name.err") -join ' ')
}

try {
	$made = (& $make "several-$PID" 40 'LaFwtcPWr5KhN5q1t5BYjxG6HqYph1x7B49AVdeWUewC1dMrFzXMuuJBo5YHQQRqQy7wRWQnctEcDY1eRQn76APPQycHeuj') -split ' ', 2
	Move-Item $made[1] "$dir\one"
	Set-Node one one $Port ($Port + 1)
	Set-Node two two ($Port + 10) ($Port + 11) @("add-priority-node = 127.0.0.1:$Port", 'service-name = slddsvc-two')
	$one = Start-Node one
	Test-That (Wait-Until { $null -ne (Get-Info ($Port + 1)) }) 'the first node works'
	$height = (Get-Info ($Port + 1)).height
	Test-That ($height -eq $made[0]) "and has $height blocks"
	$two = Start-Node two
	Test-That (Wait-Until { (Get-Info ($Port + 11)).height -eq $height }) 'the second one works next to it and has taken its chain'
	Test-That ((Get-Info ($Port + 1)).incoming_connections_count -eq 1 -and (Get-Info ($Port + 11)).outgoing_connections_count -eq 1) 'they are neighbours'
	Test-That ((Test-Path "$dir\settings of nodes\one.log") -and (Test-Path "$dir\settings of nodes\two.log") -and -not (Test-Path "$dir\program\sldd.log")) 'each has a log next to its settings'

	Set-Node three three $Port ($Port + 21)
	$said = Get-Refusal three
	Test-That ($said -match "port $Port\b.*p2p-bind-port") 'a third one with the port of the first is refused and told what to change'
	Set-Node three three ($Port + 20) ($Port + 1)
	$said = Get-Refusal three
	Test-That ($said -match "port $($Port + 1)\b.*rpc-bind-port") 'the same with the port for wallets'
	Set-Node three one ($Port + 20) ($Port + 21)
	$said = Get-Refusal three
	Test-That ($said -match 'another daemon already works with this chain') 'and with its chain'
	$said = Get-Refusal four
	Test-That ($said -match 'It has been made now' -and (Test-Path "$dir\settings of nodes\four.conf")) 'a settings file that is not there is made'
	$names = (& $Exe --help | Out-String) -split 'settings options:' | Select-Object -Last 1 | Select-String '(?m)^  --([a-z0-9-]+)' -AllMatches | ForEach-Object { $_.Matches } | ForEach-Object { $_.Groups[1].Value }
	$inFile = Get-Content "$dir\settings of nodes\four.conf" | Select-String '^#([a-z0-9-]+) = ' | ForEach-Object { $_.Matches[0].Groups[1].Value } | Sort-Object -Unique
	$missing = @(Compare-Object $names $inFile | ForEach-Object { $_.InputObject })
	Test-That ($names.Count -gt 20 -and $missing.Count -eq 0) "all the $($names.Count) settings are in it $missing"
	Test-That (@(Get-Info ($Port + 1)).Count -eq 1 -and @(Get-Info ($Port + 11)).Count -eq 1 -and -not $one.HasExited -and -not $two.HasExited) 'the first two have noticed nothing'

	foreach ($rpc in ($Port + 1), ($Port + 11)) { [void](Invoke-RestMethod "http://127.0.0.1:$rpc/stop_daemon" -Method Post -Body '{}' -TimeoutSec 10) }
	Test-That ($one.WaitForExit(20000) -and $two.WaitForExit(20000) -and $one.ExitCode -eq 0 -and $two.ExitCode -eq 0) 'both stop by themselves'
	$again = Start-Node one
	Test-That (Wait-Until { (Get-Info ($Port + 1)).height -eq $height }) 'and start again at once at the same port'
	[void](Invoke-RestMethod "http://127.0.0.1:$($Port + 1)/stop_daemon" -Method Post -Body '{}' -TimeoutSec 10)
	[void]$again.WaitForExit(20000)
} finally {
	foreach ($process in $started) { if (-not $process.HasExited) { $process.Kill(); [void]$process.WaitForExit(5000) } }
	if ($script:failed) { "the files are in $dir" } else { Remove-Item $dir -Recurse -Force }
}
exit [int]($script:failed -ne 0)
