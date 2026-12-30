# wallet.ps1 - a wallet as a person sees it, on a daemon of its own: made, lost and brought back, money sent and received. Then the same
# program as a service for shops: it must not lose an address even if it is killed at once. Nothing goes to the real network, see offline.ps1.
# -Bin is the folder with the programs, -Tests with make_chain: a chain with money that can be spent is made in a second and not mined for hours.
param(
	[string]$Bin = "$(if ($env:SOLDO_BUILD) { $env:SOLDO_BUILD } elseif (Test-Path 'T:\BC\soldo-build\main') { 'T:\BC\soldo-build\main' } else { "$PSScriptRoot\..\~build" })\src\Release",
	[string]$Tests = "$Bin\..\..\tests\Release",
	[int]$Port = 44711
)
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path $Bin).Path
$Tests = (Resolve-Path $Tests).Path
$dir = Join-Path ([IO.Path]::GetTempPath()) ('soldo-wallet-' + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory $dir)
$node = "127.0.0.1:$($Port + 1)"
$chain = "$dir\soldo-check-coins-wallet"
$script:failed = 0
$started = [Collections.Generic.List[object]]::new()

function Test-That([bool]$Ok, [string]$What) { if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" } }
function Start-Quiet([string]$Exe, [string[]]$List, [string]$Log, [string]$Typed = '') {
	[IO.File]::WriteAllText("$dir\$Log.in", $Typed)
	$p = Start-Process (Join-Path $Bin $Exe) -ArgumentList $List -PassThru -WindowStyle Hidden -WorkingDirectory $dir -RedirectStandardInput "$dir\$Log.in" -RedirectStandardOutput "$dir\$Log.out" -RedirectStandardError "$dir\$Log.err"
	[void]$p.Handle
	$started.Add($p)
	$p
}
# What the wallet says from the beginning to the end, if this is typed into it line by line
function Use-Wallet([string]$Log, [string[]]$List, [string[]]$Typed, [int]$Seconds = 30) {
	$p = Start-Quiet 'sldw.exe' (@('--testnet', "--daemon-address=$node") + $List) $Log (($Typed -join "`r`n") + "`r`n")
	if (-not $p.WaitForExit($Seconds * 1000)) { $p.Kill(); $p.WaitForExit(); $script:hung = $Log; "HUNG" }
	[IO.File]::ReadAllText("$dir\$Log.out") + [IO.File]::ReadAllText("$dir\$Log.err")
}
function Invoke-Daemon([string]$Path, [hashtable]$Body = @{}) { Invoke-RestMethod "http://$node/$Path" -Method Post -Body ($Body | ConvertTo-Json) -TimeoutSec 10 }
function Wait-Until([scriptblock]$Ready, [int]$Seconds) {
	$end = (Get-Date).AddSeconds($Seconds)
	while ((Get-Date) -lt $end) { try { if (& $Ready) { return $true } } catch { }; Start-Sleep -Milliseconds 100 }
	$false
}
function Get-Height { (Invoke-Daemon 'getheight').height }
function Add-Blocks([string]$Address, [int]$Count) {
	$target = (Get-Height) + $Count
	[void](Invoke-Daemon 'start_mining' @{ miner_address = $Address; threads_count = 1 })
	$ok = Wait-Until { (Get-Height) -ge $target } 60
	[void](Invoke-Daemon 'stop_mining')
	$ok
}
function Start-Daemon([string]$Folder) {
	$p = Start-Quiet 'sldd.exe' @('--testnet', '--no-console', "--data-dir=`"$Folder`"", "--log-file=`"$dir\daemon.log`"", '--p2p-bind-ip=127.0.0.1', "--p2p-bind-port=$Port", "--rpc-bind-port=$($Port + 1)") 'daemon'
	if (-not (Wait-Until { (Get-Height) -ge 1 } 30)) { throw "the daemon does not start, see $dir\daemon.out" }
	$p
}
function Invoke-Shop([string]$Method, [hashtable]$Params = @{}, [string]$Password = 'word') {
	$headers = @{ Authorization = 'Basic ' + [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes("shop:$Password")) }
	$answer = Invoke-RestMethod "http://127.0.0.1:$($Port + 3)/json_rpc" -Method Post -Headers $headers -Body (@{ jsonrpc = '2.0'; id = 1; method = $Method; params = $Params } | ConvertTo-Json -Depth 6) -TimeoutSec 60
	if ($answer.error) { throw "$Method`: $($answer.error.message)" }
	$answer.result
}
function Start-Shop([string]$Log, [string]$File) {
	$p = Start-Quiet 'sldw.exe' @('--testnet', "--wallet-file=`"$File`"", '--password=p', "--daemon-address=$node", "--rpc-bind-port=$($Port + 3)", '--rpc-user=shop', '--rpc-password=word') $Log
	if (-not (Wait-Until { (Invoke-Shop 'getStatus').blockCount -ge (Get-Height) } 60)) { throw "the service does not answer or does not catch up, see $dir\$Log.out" }
	$p
}
function Find-Address([string]$Text) { [regex]::Match($Text, '\bL[1-9A-HJ-NP-Za-km-z]{90,}').Value }

try {
	$words = '([a-z]+( [a-z]+){24})\s'
	$daemon = Start-Daemon "$dir\empty"
	$said = Use-Wallet 'make' @("--generate-new-wallet=$dir\a") @('secret', 'seed', 'paper', 'exit')
	$address = Find-Address $said
	$seed = [regex]::Match($said, "25 WORDS:\s+$words").Groups[1].Value
	Test-That ($address -and $seed.Split(' ').Count -eq 25 -and (Test-Path "$dir\a.wallet")) 'a new wallet shows its 25 words'
	Test-That (-not (Test-Path "$dir\a.wallet.backup.txt")) 'and writes no file with the keys'
	Test-That ([regex]::Matches($said, [regex]::Escape($seed)).Count -eq 2) 'the seed is shown again'
	$paper = Find-Address (($said -split 'Paper wallet ADDRESS is')[1])
	$paperSeed = [regex]::Match(($said -split 'Paper wallet SEED is')[1], $words).Groups[1].Value
	Test-That (-not [IO.File]::ReadAllText("$Bin\sldw.log").Contains($seed)) 'the words are not in the log'

	$said = Use-Wallet 'paper' @("--generate-new-wallet=$dir\paper", '--password=p', '--restore-seed', "`"--seed=$paperSeed`"") @('address', 'exit')
	Test-That ($paper -and $paper -ne $address -and $said.Contains($paper)) 'the words on the paper open the address on the paper'
	$said = Use-Wallet 'back' @("--generate-new-wallet=$dir\b", '--restore-seed', '--save-keys-backup') @('secret', ('1. ' + $seed.ToUpper().Replace(' ', ',  ')), 'address', 'keys', 'exit')
	$viewKey = [regex]::Match($said, '([0-9a-f]{64}) - PRIVATE view key').Groups[1].Value
	Test-That ($said.Contains($address)) 'a wallet comes back by its seed, typed carelessly'
	Test-That ((Test-Path "$dir\b.wallet.backup.txt") -and [IO.File]::ReadAllText("$dir\b.wallet.backup.txt").Contains($seed)) 'with --save-keys-backup the file with the keys is there'
	$bad = $seed.Split(' '); $bad[3] = 'zzzz'
	$said = Use-Wallet 'bad' @("--generate-new-wallet=$dir\bad", '--password=p', '--restore-seed', "`"--seed=$($bad -join ' ')`"") @('exit')
	Test-That ($said.Contains('Word 4, "zzzz", is not in the list') -and -not (Test-Path "$dir\bad.wallet")) 'a wrong word is named'
	$old = 'burn bold knee friendship plain alas scatter touch collect mark describe daily desert cigarette self frustrate keep goose almost rant devil page make mind'
	$said = Use-Wallet 'old' @("--generate-new-wallet=$dir\old", '--password=p', '--restore-seed', "`"--seed=$old`"") @('keys', 'exit')
	Test-That ($said.Contains('d774cf535aaa3337184971a1a06e680eeae19bb9fa488db504597aa45f0d2d07') -and $said.Contains('nothing in it to notice a wrong word') -and $said.Contains('bawled veered enough')) 'a seed of 24 words is taken, the new one is told'
	$said = Use-Wallet 'second' @("--generate-new-wallet=$dir\second", '--password=p', '--restore-seed', '--wallet-number=1', "`"--seed=$old`"") @('keys', 'seed', 'exit')
	Test-That ($said.Contains('cbdf0b4abf7b19df1b33a21382d1917ef69cd626c004e63a9c23c92dbe403809') -and $said.Contains('wallet number 1 of another seed')) 'the same seed gives a second wallet'
	[void](Invoke-Daemon 'stop_daemon')
	Test-That ($daemon.WaitForExit(30000)) 'the daemon stops'

	$env:TEMP = $dir; $env:TMP = $dir
	& "$Tests\make_chain.exe" wallet 170 $address $paper | Out-Null
	$daemon = Start-Daemon $chain
	$said = Use-Wallet 'view' @("--generate-new-wallet=$dir\view", '--password=p', '--view-only', "--address=$address", "--view-key=$viewKey") @('balance', "transfer $paper 1", 'seed', 'address new', 'exit')
	$looked = [regex]::Matches($said, '\bL[1-9A-HJ-NP-Za-km-z]{90,}') | ForEach-Object Value | Where-Object { $_ -ne $address -and $_ -ne $paper } | Select-Object -First 1
	Test-That ($said -match 'It has come in all: [1-9]' -and $said.Contains('no key to spend') -and $said.Contains('does not know the seed')) 'a wallet for looking sees the money and cannot spend'
	$said = Use-Wallet 'wrongview' @("--generate-new-wallet=$dir\view2", '--password=p', '--view-only', "--address=$paper", "--view-key=$viewKey") @('exit')
	Test-That ($said.Contains('not the private view key of this address') -and -not (Test-Path "$dir\view2.wallet")) 'a key of another address is refused'

	$said = Use-Wallet 'send' @("--wallet-file=$dir\b.wallet") @('secret', 'address new "for Bob"', "contacts add Paper $paper", 'balance', 'transfer 0 Paper 2500 -m "hello, =1+1"', 'transfer 0 Paper 999999999', 'transfer 0 Nobody 1', 'exit')
	Test-That ($looked -and $said.Contains($looked)) 'it makes the same addresses as the wallet that spends'
	Test-That ([regex]::Matches($said, 'Money successfully sent, transaction [0-9a-f]{64}, fee 0\.').Count -eq 1 -and -not $said.Contains('(y/n)')) 'a script is not asked anything, the money goes'
	Test-That ($said.Contains('Not enough money') -and $said.Contains('neither an address nor a name')) 'too much money and an unknown name are refused'
	Test-That (Add-Blocks $paper 1) 'a block takes the payment'
	$said = Use-Wallet 'got' @("--wallet-file=$dir\paper.wallet", '--password=p') @('comments', 'optimize 0', "transfer $address 1", 'list 3', 'exit')
	Test-That ($said.Contains('hello, =1+1')) 'the comment has come'
	Test-That ($said -match 'There are \d+ coins in the wallet, [1-9]' -and $said -match '[1-9] payments to yourself') 'small coins are joined'
	$said = Use-Wallet 'history' @("--wallet-file=$dir\b.wallet") @('secret', 'list', 'outgoing', 'csv', 'contacts', 'address', 'reset', 'comments', 'pass', 'another', 'exit')
	Test-That ($said.Contains("to $paper 2500.000000") -and $said.Contains('for Bob') -and $said.Contains('Paper')) 'the history, names and contacts are kept'
	Test-That (($said -split 'Available balance')[1].Contains('hello, =1+1')) 'a comment of ours outlives looking through the chain again'
	Test-That ([IO.File]::ReadAllText("$dir\b.wallet.csv") -match "2500.*hello, =1\+1" ) 'the table is written'
	Test-That ($said.Contains('The password is changed') -and -not $said.Contains('another')) 'the password is changed and not shown'
	$said = Use-Wallet 'newpass' @("--wallet-file=$dir\b.wallet") @('another', 'balance', 'exit')
	Test-That ($said.Contains('Available balance')) 'the new password opens the wallet'
	$said = Use-Wallet 'oldpass' @("--wallet-file=$dir\b.wallet", '--password=secret') @('exit')
	Test-That ($said.Contains('not the password')) 'the old one does not'

	# As in a batch file: everything in one line, nothing to read from. The next line of the file begins when this program has ended
	$one = Start-Quiet 'sldw.exe' @('--testnet', "--daemon-address=$node", "--wallet-file=$dir\b.wallet", '--password=another', '--nocache', 'transfer', '0', $paper, '3') 'one-line'
	$two = Start-Quiet 'sldw.exe' @('--testnet', "--daemon-address=$node", "--wallet-file=$dir\b.wallet", '--password=another', 'transfer', '0', $paper, '4') 'two-line'
	$ended = $one.WaitForExit(30000) -and $two.WaitForExit(30000)
	$said = [IO.File]::ReadAllText("$dir\one-line.out") + [IO.File]::ReadAllText("$dir\two-line.out")
	Test-That ($ended -and [regex]::Matches($said, 'Money successfully sent').Count -eq 2) 'a payment in one line goes and the program ends, two at once wait for each other'

	# As people have it: a batch file, short names of options, commands in a file. The sums are of the times before build 782 first
	Remove-Item Env:NoDefaultCurrentDirectoryInExePath -ErrorAction SilentlyContinue
	[IO.File]::WriteAllText("$dir\send.cmd", "@cd /d `"$Bin`"`r`nsldw.exe --wallet `"$dir\b.wallet`" --pass another --testnet --daemon-a $node<`"$dir\send.txt`"`r`n@echo the script goes on`r`n")
	$batch = { param($lines) [IO.File]::WriteAllText("$dir\send.txt", $lines); $p = Start-Process cmd.exe -ArgumentList '/c', "`"$dir\send.cmd`"" -PassThru -WindowStyle Hidden -RedirectStandardOutput "$dir\send.out" -RedirectStandardError "$dir\send.err"; [void]$p.Handle; if (-not $p.WaitForExit(30000)) { $p.Kill(); 'HUNG' }; [IO.File]::ReadAllText("$dir\send.out") + [IO.File]::ReadAllText("$dir\send.err") }
	$said = & $batch "transfer 0 $paper 1 -f 0.00000001`r`nexit`r`n"
	Test-That ($said.Contains('1 coin of then is 100 now') -and -not $said.Contains('successfully sent') -and $said.Contains('the script goes on')) 'sums written for the old scale are not sent, and it is said why'
	$said = & $batch "transfer 0 $paper 1 -f 0.000001`r`nexit"
	Test-That ($said.Contains('Money successfully sent') -and $said.Contains('the script goes on')) 'a batch file with commands in a file pays and goes on'

	$free = Start-Quiet 'sldw.exe' @('--testnet', "--daemon-address=$node", "--wallet-file=$dir\b.wallet", '--password=another', "--rpc-bind-port=$($Port + 3)") 'free'
	$ask = { param($body) Invoke-RestMethod "http://127.0.0.1:$($Port + 3)/json_rpc" -Method Post -Body $body -TimeoutSec 30 }
	Test-That (Wait-Until { (& $ask '{"method":"get_height"}').result.height -gt 0 } 30) 'programs of this computer are served without a password, as they were'
	$sent = (& $ask "{`"method`":`"transfer`",`"params`":{`"destinations`":[{`"amount`":5000000,`"address`":`"$paper`"}],`"fee`":10000,`"mixin`":0,`"unlock_time`":0}}").result.tx_hash
	Test-That ($sent -match '^[0-9a-f]{64}$') 'and the old command "transfer" pays'
	$free.Kill(); $free.WaitForExit()
	$said = Use-Wallet 'open' @("--wallet-file=$dir\b.wallet", '--password=another', "--rpc-bind-port=$($Port + 3)", '--rpc-bind-ip=0.0.0.0') @()
	Test-That ($said.Contains('--rpc-password is needed')) 'other computers are not served without a password'

	$shop = Start-Shop 'shop-first' "$dir\paper.wallet"
	$refused = try { [void](Invoke-Shop 'getStatus' @{ } 'wrong'); $false } catch { $true }
	Test-That $refused 'nobody comes in with a wrong password'
	$customer = (Invoke-Shop 'createAddress').address
	$shop.Kill(); $shop.WaitForExit()
	$shop = Start-Shop 'shop-second' "$dir\paper.wallet"
	Test-That (@((Invoke-Shop 'getAddresses').addresses) -contains $customer) 'an address made right before a crash is there after it'
	Test-That (Add-Blocks $customer 1) 'a block is mined to it'
	Test-That (Wait-Until { (Invoke-Shop 'getBalance' @{ address = $customer }).lockedAmount -gt 0 } 30) 'its coins have come'
	$shop.Kill(); $shop.WaitForExit()
	[void](Invoke-Daemon 'stop_daemon')
	Test-That ($daemon.WaitForExit(60000)) 'the daemon stops'
}
finally {
	foreach ($p in $started) { if (-not $p.HasExited) { $p.Kill(); $p.WaitForExit() } }
	if ($script:failed) { "logs are kept: $dir" } else { Remove-Item $dir -Recurse -Force }
}
exit $script:failed
