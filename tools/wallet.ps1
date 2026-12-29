# wallet.ps1 - a wallet from beginning to end on a daemon of its own: create, receive mined coins, save, open again, send.
# Then the payment service for shops: it must not lose an address even if it is killed at once.
# With -OldWallet the first half is done by another sldw.exe: it shows that the files of the old program are understood.
# Nothing goes to the real network, see offline.ps1.
param(
	[string]$Bin = "$(if ($env:SOLDO_BUILD) { $env:SOLDO_BUILD } elseif (Test-Path 'T:\BC\soldo-build\main') { 'T:\BC\soldo-build\main' } else { "$PSScriptRoot\..\~build" })\src\Release",
	[string]$OldWallet = '',
	[int]$Port = 44711,
	[int]$TimeoutSec = 300
)
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path $Bin).Path
$new = Join-Path $Bin 'sldw.exe'
$old = if ($OldWallet) { (Resolve-Path $OldWallet).Path } else { $new }
$dir = Join-Path ([IO.Path]::GetTempPath()) ('soldo-wallet-' + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory $dir)
$daemonRpc = "http://127.0.0.1:$($Port + 1)"
$walletRpc = "http://127.0.0.1:$($Port + 2)/json_rpc"
$script:failed = 0
$started = [Collections.Generic.List[object]]::new()

function Test-That([bool]$Ok, [string]$What) {
	if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" }
}
function Start-Quiet([string]$Exe, [string[]]$List, [string]$Log, [string]$Typed = '') {
	Set-Content "$dir\$Log.in" $Typed -Encoding ASCII
	$p = Start-Process $Exe -ArgumentList $List -PassThru -WindowStyle Hidden -WorkingDirectory $dir -RedirectStandardInput "$dir\$Log.in" -RedirectStandardOutput "$dir\$Log.out" -RedirectStandardError "$dir\$Log.err"
	[void]$p.Handle
	$started.Add($p)
	$p
}
function Invoke-Daemon([string]$Path, [hashtable]$Body = @{}) { Invoke-RestMethod "$daemonRpc/$Path" -Method Post -Body ($Body | ConvertTo-Json) -TimeoutSec 10 }
function Invoke-Wallet([string]$Method, [hashtable]$Params = @{}) {
	$answer = Invoke-RestMethod $walletRpc -Method Post -Body (@{ jsonrpc = '2.0'; id = 1; method = $Method; params = $Params } | ConvertTo-Json -Depth 6) -TimeoutSec 60
	if ($answer.error) { throw "$Method`: $($answer.error.message)" }
	$answer.result
}
function Wait-Until([scriptblock]$Ready, [int]$Seconds) {
	$end = (Get-Date).AddSeconds($Seconds)
	while ((Get-Date) -lt $end) { try { if (& $Ready) { return $true } } catch { }; Start-Sleep -Milliseconds 300 }
	$false
}
function Get-Height { (Invoke-Daemon 'getheight').height }
function Add-Blocks([string]$Address, [int]$Count) {
	$target = (Get-Height) + $Count
	[void](Invoke-Daemon 'start_mining' @{ miner_address = $Address; threads_count = 1 })
	$ok = Wait-Until { (Get-Height) -ge $target } $TimeoutSec
	[void](Invoke-Daemon 'stop_mining')
	$ok
}
function Start-Wallet([string]$Exe, [string]$Log) {
	$p = Start-Quiet $Exe @('--testnet', "--wallet-file=`"$dir\w.wallet`"", '--password=p', "--daemon-address=127.0.0.1:$($Port + 1)", "--rpc-bind-port=$($Port + 2)") $Log
	if (-not (Wait-Until { (Invoke-Wallet 'get_height').height -ge (Get-Height) - 1 } 60)) { throw "the wallet does not answer or does not catch up, see $dir\$Log.out" }
	$p
}
function Stop-Wallet($Process) { [void](Invoke-Wallet 'store'); $Process.Kill(); $Process.WaitForExit() }
function Invoke-Shop([string]$Method, [hashtable]$Params = @{}, [string]$Password = 'word') {
	$headers = @{ Authorization = 'Basic ' + [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes("shop:$Password")) }
	$answer = Invoke-RestMethod "http://127.0.0.1:$($Port + 3)/json_rpc" -Method Post -Headers $headers -Body (@{ jsonrpc = '2.0'; id = 1; method = $Method; params = $Params } | ConvertTo-Json -Depth 6) -TimeoutSec 60
	if ($answer.error) { throw "$Method`: $($answer.error.message)" }
	$answer.result
}
function Start-Shop([string]$Log) {
	$p = Start-Quiet (Join-Path $Bin 'sldp.exe') ($container + '--daemon-address=127.0.0.1' + "--daemon-port=$($Port + 1)" + "--bind-port=$($Port + 3)" + '--rpc-user=shop' + '--rpc-password=word') $Log
	if (-not (Wait-Until { (Invoke-Shop 'getStatus').blockCount -ge (Get-Height) } 60)) { throw "the payment service does not answer or does not catch up, see $dir\$Log.out" }
	$p
}

try {
	$daemon = Start-Quiet (Join-Path $Bin 'sldd.exe') @('--testnet', '--no-console', "--data-dir=`"$dir`"", "--log-file=`"$dir\daemon.log`"", '--p2p-bind-ip=127.0.0.1', "--p2p-bind-port=$Port", "--rpc-bind-port=$($Port + 1)") 'daemon'
	Test-That (Wait-Until { (Get-Height) -eq 1 } 30) 'the daemon starts'

	$created = Start-Quiet $old @('--testnet', "--generate-new-wallet=`"$dir\w`"", '--password=p', "--daemon-address=127.0.0.1:$($Port + 1)") 'create' "exit`r`n"
	[void]$created.WaitForExit(60000)
	if (-not $created.HasExited) { $created.Kill() }
	Test-That (Test-Path "$dir\w.wallet") 'the wallet is created'
	$address = [regex]::Match(((Get-ChildItem $dir -Filter '*.out') + (Get-ChildItem $dir -Filter 'w*') | Where-Object Length -lt 100KB | Get-Content -Raw) -join ' ', '\bL[1-9A-HJ-NP-Za-km-z]{90,}').Value
	Test-That ($address.Length -gt 90) "its address $address"

	Test-That (Add-Blocks $address 3) 'three blocks are mined to it'
	# The miner may find one more before it is stopped
	$mined = (Get-Height) - 1
	$wallet = Start-Wallet $old 'first'
	Test-That (Wait-Until { (Invoke-Wallet 'getbalance').locked_amount -gt 0 } 60) 'the coins have come'
	$before = Invoke-Wallet 'getbalance'
	"      available $($before.available_balance), locked $($before.locked_amount)"
	Stop-Wallet $wallet

	$wallet = Start-Wallet $new 'second'
	$after = Invoke-Wallet 'getbalance'
	Test-That ($after.available_balance -eq $before.available_balance -and $after.locked_amount -eq $before.locked_amount) 'the balance is the same after opening again'
	$list = @((Invoke-Wallet 'get_transfers').transfers)
	Test-That ($list.Count -eq $mined) "$mined operations in the history ($($list.Count))"
	Stop-Wallet $wallet
	Test-That ((Get-Item "$dir\w.wallet").Length -lt 100KB) "the file is $((Get-Item "$dir\w.wallet").Length) bytes"

	Test-That (Add-Blocks $address 1) 'one more block'
	$wallet = Start-Wallet $new 'third'
	Test-That (Wait-Until { (Invoke-Wallet 'getbalance').locked_amount -gt $before.locked_amount } 60) 'and its coins are seen'
	Stop-Wallet $wallet

	$container = @('--testnet', "--container-file=`"$dir\shop`"", '--container-password=p', "--log-file=`"$dir\shop.log`"")
	$made = Start-Quiet (Join-Path $Bin 'sldp.exe') ($container + '--generate-container') 'shop-create'
	Test-That ($made.WaitForExit(60000) -and (Test-Path "$dir\shop")) 'the payment service makes a container'
	$service = Start-Shop 'shop-first'
	$refused = try { [void](Invoke-Shop 'getStatus' @{ } 'wrong'); $false } catch { $true }
	Test-That $refused 'nobody comes in with a wrong password'
	$customer = (Invoke-Shop 'createAddress').address
	$service.Kill(); $service.WaitForExit()
	$service = Start-Shop 'shop-second'
	Test-That (@((Invoke-Shop 'getAddresses').addresses) -contains $customer) 'an address made right before a crash is there after it'
	Test-That (Add-Blocks $customer 1) 'a block is mined to it'
	Test-That (Wait-Until { (Invoke-Shop 'getBalance' @{ address = $customer }).lockedAmount -gt 0 } 60) 'its coins have come'
	$service.Kill(); $service.WaitForExit()

	[void](Invoke-Daemon 'stop_daemon')
	Test-That ($daemon.WaitForExit(60000)) 'the daemon stops'
}
finally {
	foreach ($p in $started) { if (-not $p.HasExited) { $p.Kill(); $p.WaitForExit() } }
	if ($script:failed) { "logs are kept: $dir" } else { Remove-Item $dir -Recurse -Force }
}
exit $script:failed
