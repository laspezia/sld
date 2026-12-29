# offline.ps1 - the daemon on its own: an empty chain in a temporary folder, a few blocks, a clean exit, a second start.
# It never touches the real network: --testnet (another network id, no seeds), 127.0.0.1 only, no UPnP on loopback.
param(
	[string]$Exe = "$(if ($env:SOLDO_BUILD) { $env:SOLDO_BUILD } elseif (Test-Path 'T:\BC\soldo-build\main') { 'T:\BC\soldo-build\main' } else { "$PSScriptRoot\..\~build" })\src\Release\sldd.exe",
	[int]$Blocks = 5, # the difficulty of a new chain may grow twenty times with every block, the sixth took minutes
	[int]$Port = 43711,
	[int]$TimeoutSec = 300
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
$dir = Join-Path ([IO.Path]::GetTempPath()) ('soldo-offline-' + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory $dir)
$rpc = "http://127.0.0.1:$($Port + 1)"
$config = Get-Content "$PSScriptRoot\..\src\CryptoNoteConfig.h" -Encoding UTF8 -Raw
$address = [regex]::Match($config, 'GENESIS_WALLET_Z\[\]\s*=\s*"(\w+)"').Groups[1].Value
$script:failed = 0

function Test-That([bool]$Ok, [string]$What) {
	if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" }
}
function Start-Node([string]$Log) {
	$list = '--testnet', '--no-console', "--data-dir=`"$dir`"", "--log-file=`"$dir\$Log`"", '--p2p-bind-ip=127.0.0.1', "--p2p-bind-port=$Port", "--rpc-bind-port=$($Port + 1)"
	Start-Process $Exe -ArgumentList $list -PassThru -WindowStyle Hidden -RedirectStandardOutput "$dir\$Log.out" -RedirectStandardError "$dir\$Log.err"
}
function Invoke-Node([string]$Path, [hashtable]$Body = @{}) {
	Invoke-RestMethod "$rpc/$Path" -Method Post -Body ($Body | ConvertTo-Json) -TimeoutSec 10
}
function Wait-Until([scriptblock]$Ready, [int]$Seconds) {
	$end = (Get-Date).AddSeconds($Seconds)
	while ((Get-Date) -lt $end) { try { if (& $Ready) { return $true } } catch { }; Start-Sleep -Milliseconds 300 }
	$false
}
function Get-Tip { (Invoke-Node 'json_rpc' @{ jsonrpc = '2.0'; id = 1; method = 'getlastblockheader'; params = @{ } }).result.block_header }
function Stop-Node($Process) { [void](Invoke-Node 'stop_daemon'); $Process.WaitForExit(20000) }

$node = $null
try {
	$node = Start-Node 'first.log'
	[void]$node.Handle
	Test-That (Wait-Until { (Invoke-Node 'getheight').height -eq 1 } 20) 'starts on an empty chain'
	$answer = Invoke-Node 'start_mining' @{ miner_address = $address; threads_count = 1 }
	Test-That ($answer.status -eq 'OK') "mining starts: $($answer.status)"
	Test-That (Wait-Until { (Invoke-Node 'getheight').height -gt $Blocks } $TimeoutSec) "mines $Blocks blocks"
	[void](Invoke-Node 'stop_mining')
	$tip = Get-Tip
	"      height $($tip.height), difficulty $($tip.difficulty), reward $($tip.reward), $($tip.hash)"
	Test-That (Stop-Node $node) 'stops by itself'
	Test-That ($node.ExitCode -eq 0) "exit code $($node.ExitCode)"

	$node = Start-Node 'second.log'
	[void]$node.Handle
	Test-That (Wait-Until { (Invoke-Node 'getheight').height -gt 1 } 20) 'starts again'
	$again = Get-Tip
	Test-That ($again.hash -eq $tip.hash -and $again.height -eq $tip.height) 'the chain is the same after restart'
	Test-That (-not (Select-String -Path "$dir\second.log" -Pattern 'rebuilding' -Quiet)) 'the cache is read, not rebuilt'
	Test-That (Stop-Node $node) 'stops again'

	$bad = @(Select-String -Path "$dir\*.log" -Pattern ' ERROR ', 'INEXACT REWARD')
	Test-That ($bad.Count -eq 0) "no errors in the logs ($($bad.Count))"
	$bad | Select-Object -First 5 | ForEach-Object { '      ' + $_.Line }
}
finally {
	if ($node -and -not $node.HasExited) { $node.Kill(); $node.WaitForExit() }
	if ($script:failed) { "logs are kept: $dir" } else { Remove-Item $dir -Recurse -Force }
}
exit $script:failed
