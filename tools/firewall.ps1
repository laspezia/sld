# firewall.ps1 - the node opens its ports in the Windows firewall by itself, so that Windows does not ask with a window. Run it as administrator: it
# looks at the real rules and makes some by hand, all of them are for programs in a temporary folder and are taken away at the end. The nodes are test
# ones, they have an empty chain and nobody to talk to.
param(
	[string]$Exe = "$(if ($env:SOLDO_BUILD) { $env:SOLDO_BUILD } elseif (Test-Path 'T:\BC\soldo-build\main') { 'T:\BC\soldo-build\main' } else { "$PSScriptRoot\..\~build" })\src\Release\sldd.exe",
	[int]$Port = 45911
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path $Exe).Path
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'run it as administrator' }
$dir = Join-Path ([IO.Path]::GetTempPath()) ('soldo-firewall-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
[void](New-Item -ItemType Directory "$dir\one", "$dir\two", "$dir\three")
'one', 'two', 'three' | ForEach-Object { Copy-Item $source "$dir\$_" }
$policy = New-Object -ComObject HNetCfg.FwPolicy2
$script:failed = 0
$byHand = "soldo-check-by-hand-$PID"

function Test-That([bool]$Ok, [string]$What) { if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" } }
function Get-Rules([string]$Folder) { $policy.Rules | Where-Object { $_.ApplicationName -like "$dir\$Folder\*" } | Sort-Object { $_.LocalPorts } }
function Show-Rules([string]$Folder) { (Get-Rules $Folder | ForEach-Object { "$($_.Name)|$($_.Grouping)|$($_.Protocol)|$($_.LocalPorts)|$($_.Action)|$($_.Enabled)" }) -join "`n" }
function New-Rule([string]$Program, [string]$Ports, [int]$Action) {
	$rule = New-Object -ComObject HNetCfg.FWRule
	$rule.Name = $byHand; $rule.Direction = 1; $rule.Action = $Action; $rule.Enabled = $true; $rule.Profiles = 0x7FFFFFFF; $rule.Protocol = 6
	if ($Program) { $rule.ApplicationName = $Program }
	if ($Ports) { $rule.LocalPorts = $Ports }
	$policy.Rules.Add($rule)
}
# Starts the node, waits till it answers, stops it. Returns what its log says about the firewall
function Use-Node([string]$Folder, [int]$P2p, [string[]]$More = @()) {
	Remove-Item "$dir\$Folder\sldd.log" -ErrorAction SilentlyContinue
	$list = @('--testnet', '--no-console', '--no-upnp', "--data-dir=`"$dir\$Folder\chain`"", "--p2p-bind-port=$P2p", "--rpc-bind-port=$($P2p + 1)") + $More
	$process = Start-Process "$dir\$Folder\sldd.exe" -ArgumentList $list -PassThru -WindowStyle Hidden -WorkingDirectory $dir
	[void]$process.Handle
	try {
		$end = (Get-Date).AddSeconds(20)
		$isReady = $false
		while (-not $isReady -and (Get-Date) -lt $end) { try { [void](Invoke-RestMethod "http://127.0.0.1:$($P2p + 1)/getinfo" -TimeoutSec 3); $isReady = $true } catch { Start-Sleep -Milliseconds 100 } }
		if (-not $isReady) { throw "the node in $Folder does not answer" }
		# If Windows asks, it writes a rule of its own at once
		Start-Sleep 1
		[void](Invoke-RestMethod "http://127.0.0.1:$($P2p + 1)/stop_daemon" -Method Post -Body '{}' -TimeoutSec 10)
		if (-not $process.WaitForExit(20000)) { throw "the node in $Folder does not stop" }
	} finally { if (-not $process.HasExited) { $process.Kill() } }
	(Get-Content "$dir\$Folder\sldd.log" | Select-String 'Windows firewall').Line -join "`n"
}

try {
	$name = { param($folder, $p) "Soldo sldd, port $p, $dir\$folder|Soldo|6|$p|1|True" }
	$said = Use-Node one $Port
	Test-That ((Show-Rules one) -eq (& $name one $Port)) 'a new program has let others in to its port, to nothing more, and Windows has had nothing to ask about'
	Test-That ($said -match "INFO.*Port $Port is open") 'and has said so'
	$said = Use-Node one $Port
	Test-That ((Show-Rules one) -eq (& $name one $Port) -and -not $said) 'the second start changes nothing'
	[void](Use-Node one ($Port + 10))
	Test-That ((Show-Rules one) -eq (& $name one $Port) + "`n" + (& $name one ($Port + 10))) 'one more node of the same program has a rule of its own'

	[void](Use-Node two $Port '--p2p-bind-ip=127.0.0.1')
	Test-That (-not (Show-Rules two)) 'a node that listens only to this computer needs no rule'
	[void](Use-Node two $Port '--rpc-bind-ip=0.0.0.0')
	Test-That ((Show-Rules two) -eq (& $name two $Port) + "`n" + (& $name two ($Port + 1))) 'the port for wallets is opened when it is given to other computers'

	$policy.Rules.Item("Soldo sldd, port $Port, $dir\two").Enabled = $false
	[void](Use-Node two $Port)
	Test-That ((Show-Rules two) -match "port $Port,.*\|True") 'a rule that was switched off works again'

	New-Rule "$dir\three\sldd.exe" '' 0
	$said = Use-Node three $Port
	Test-That ((Show-Rules three) -eq "$byHand||6|*|0|True" -and $said -match "WARNING.*`"$byHand`" forbids it") 'a rule that forbids is left alone, and the log names it'
	$policy.Rules.Remove($byHand)

	Remove-Item "$dir\one" -Recurse
	[void](Use-Node three $Port)
	Test-That (-not (Show-Rules one) -and (Show-Rules two) -and (Show-Rules three) -eq (& $name three $Port)) 'the rules of a program that was deleted are swept away, the others stay'
} finally {
	foreach ($rule in @($policy.Rules | Where-Object { $_.Name -eq $byHand -or $_.ApplicationName -like "$dir\*" })) { $policy.Rules.Remove($rule.Name) }
	Start-Sleep -Milliseconds 300
	Remove-Item $dir -Recurse -Force
}
Test-That (-not ($policy.Rules | Where-Object { $_.ApplicationName -like "$dir\*" -or $_.Name -eq $byHand })) 'nothing is left behind'
exit [int]($script:failed -ne 0)
