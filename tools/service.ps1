# service.ps1 - puts two nodes and the wallet into Windows as services on a test chain, looks at them, stops them, takes them out. Run it as
# administrator. It touches neither the real chain nor the real network. If one of the services is installed already, the script refuses to work.
param(
	[string]$Bin = "$PSScriptRoot\..",
	[int]$Port = 45811
)
$ErrorActionPreference = 'Stop'
$source = Get-ChildItem $Bin -Filter slddsvc.exe | Select-Object -First 1
$walletSource = Get-ChildItem $Bin -Filter sldw.exe | Select-Object -First 1
if (-not $source -or -not $walletSource) { throw "there is no slddsvc.exe or sldw.exe in $Bin, name the folder: -Bin <folder>" }
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'run it as administrator' }
if (Get-Service slddsvc, slddsvc-two, sldwsvc -ErrorAction SilentlyContinue) { throw 'the service is installed already, nothing has been touched' }

$dir = Join-Path $env:ProgramData ('soldo-service-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
[void](New-Item -ItemType Directory "$dir\the program", "$dir\the chain", "$dir\the wallet")
Copy-Item $source.FullName, $walletSource.FullName "$dir\the program"
$exe = "$dir\the program\slddsvc.exe"
$sldw = "$dir\the program\sldw.exe"
$wallet = "$dir\the wallet\shop.wallet"
$options = '--testnet', '--data-dir', "$dir\the chain", "--p2p-bind-port=$Port", "--rpc-bind-port=$($Port + 1)", '--no-upnp'
$script:failed = 0

function Test-That([bool]$Ok, [string]$What) { if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" } }
function Get-Height([int]$Rpc = $Port + 1) { try { (Invoke-RestMethod "http://127.0.0.1:$Rpc/getheight" -Method Post -Body '{}' -TimeoutSec 3).height } catch { 0 } }
# Each as "name|ports|action", of the programs in our folder only
function Get-FirewallRules([string]$Folder = '*') { "$((New-Object -ComObject HNetCfg.FwPolicy2).Rules | Where-Object { $_.ApplicationName -like "$dir\$Folder\*" } | ForEach-Object { "$($_.Name)|$($_.LocalPorts)|$($_.Action)" })" }
function Invoke-Program { $ErrorActionPreference = 'Continue'; & $exe @args 2>&1 | ForEach-Object { "      $_" }; if ($LASTEXITCODE) { "      code $LASTEXITCODE" } }

function Invoke-Sldw { $ErrorActionPreference = 'Continue'; '' | & $sldw @args 2>&1 | ForEach-Object { "      $_" }; if ($LASTEXITCODE) { "      code $LASTEXITCODE" } }
function Invoke-Shop([string]$Method) {
	$headers = @{ Authorization = 'Basic ' + [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes(':for programs')) }
	(Invoke-RestMethod "http://127.0.0.1:$($Port + 3)/json_rpc" -Method Post -Headers $headers -Body (@{ method = $Method } | ConvertTo-Json) -TimeoutSec 5).result
}

try {
	Invoke-Program install @options
	$service = Get-CimInstance Win32_Service -Filter "Name='slddsvc'"
	Test-That ($null -ne $service -and $service.State -eq 'Running') "installed and running: $($service.State)"
	Test-That ($service.StartName -eq 'NT SERVICE\slddsvc') "works as $($service.StartName), not as the system"
	Test-That ($service.StartMode -eq 'Auto') 'starts together with Windows'
	Test-That ((Get-Height) -ge 1) 'answers wallets'
	Test-That (Test-Path "$dir\the chain\slddsvc.log") 'the log is with the chain'
	Test-That ((Get-FirewallRules) -eq "Soldo slddsvc, port $Port, $dir\the program|$Port|1") 'the Windows firewall lets others in to its port'
	Test-That (-not (Select-String -Path "$dir\the chain\slddsvc.log" -Pattern 'Windows firewall' -Quiet)) 'the service sees that and has nothing to complain about'
	Invoke-Program status

	Invoke-Program stop
	Test-That ((Get-Service slddsvc).Status -eq 'Stopped') 'stops'
	Test-That ([bool](Select-String -Path "$dir\the chain\slddsvc.log" -Pattern 'Node stopped' -Quiet)) 'has closed the chain before that'
	Invoke-Program start
	Test-That ((Get-Service slddsvc).Status -eq 'Running' -and (Get-Height) -ge 1) 'starts again'

	# One more node in a folder of its own. At first its owner has forgotten to give the service a name
	[void](New-Item -ItemType Directory "$dir\the second program")
	Copy-Item $source.FullName "$dir\the second program"
	$two = "$dir\the second program\sldd.conf"
	$settings = @('testnet = true', "data-dir = $dir\the second chain", 'no-firewall-rule = true', "p2p-bind-port = $($Port + 10)", "rpc-bind-port = $($Port + 11)", 'no-upnp = true')
	[IO.File]::WriteAllLines($two, $settings)
	$first = $exe
	$exe = "$dir\the second program\slddsvc.exe"
	$said = "$(Invoke-Program install)"
	Test-That ($said -match 'is installed already and works' -and $said -match 'the program\\slddsvc\.exe' -and $said -match 'service-name') 'a second node with the same name is refused, it is told whose the name is and what to change'
	Test-That ("$(Invoke-Program stop)$(Invoke-Program uninstall)$(Invoke-Program start)$(Invoke-Program status)" -match '(belongs to another program.*){4}' -and (Get-Height) -ge 1) 'and it cannot stop or take out the first one'

	# The settings lie where the account of a service sees nothing until it is given the right
	[IO.File]::WriteAllLines($two, $settings + 'service-name = slddsvc-two')
	$acl = Get-Acl $two
	$acl.SetAccessRuleProtection($true, $false)
	foreach ($who in 'S-1-5-32-544', 'S-1-5-18') { $acl.AddAccessRule((New-Object Security.AccessControl.FileSystemAccessRule((New-Object Security.Principal.SecurityIdentifier $who), 'FullControl', 'Allow'))) }
	Set-Acl $two $acl
	Invoke-Program install
	$second = Get-CimInstance Win32_Service -Filter "Name='slddsvc-two'"
	Test-That ($null -ne $second -and $second.State -eq 'Running' -and $second.StartName -eq 'NT SERVICE\slddsvc-two') "with a name of its own it works as $($second.StartName)"
	Test-That ((Get-Height ($Port + 11)) -ge 1 -and (Get-Height) -ge 1) 'both answer wallets'
	Test-That (-not (Get-FirewallRules 'the second program')) 'the firewall is left alone if the settings say so'
	Test-That ("$(Invoke-Program status)" -match 'slddsvc-two.*the second chain') 'its status tells of its own name and chain'
	Test-That ("$(Invoke-Program start)" -match 'started already' -and @(Get-Process slddsvc).Count -eq 2) 'what works already is not started once more'
	Invoke-Program stop
	Test-That ((Get-Service slddsvc-two).Status -eq 'Stopped' -and (Get-Service slddsvc).Status -eq 'Running') 'one is stopped, the other one works'
	$exe = $first
	Test-That ("$(Invoke-Program status --config-file $two)" -match 'belongs to another program' -and "$(Invoke-Program status --service-name slddsvc)" -match 'the chain') 'the service can be named in the command line too'
	$exe = "$dir\the second program\slddsvc.exe"
	Invoke-Program uninstall
	$exe = $first
	Test-That (-not (Get-Service slddsvc-two -ErrorAction SilentlyContinue) -and (Get-Service slddsvc).Status -eq 'Running') 'one is taken out, the other one is left'
	Test-That (-not ((Get-Acl $two).Access | Where-Object { "$($_.IdentityReference)" -match 'slddsvc|S-1-5-80' })) 'its right to the settings is taken back'

	$node = '--testnet', "--daemon-address=127.0.0.1:$($Port + 1)"
	Invoke-Sldw @node "--generate-new-wallet=$wallet" '--password=my secret' | Out-Null
	Invoke-Sldw service install @node "--wallet-file=$wallet" '--password=my secret' "--rpc-bind-port=$($Port + 3)" '--rpc-password=for programs'
	$service = Get-CimInstance Win32_Service -Filter "Name='sldwsvc'"
	Test-That ($null -ne $service -and $service.State -eq 'Running' -and $service.StartName -eq 'NT SERVICE\sldwsvc') "the wallet works as $($service.StartName)"
	Test-That ($service.PathName -and $service.PathName -notmatch 'secret|for programs') 'the passwords are not in its command line'
	$seen = (Get-Acl "$wallet.service").Access | ForEach-Object { "$($_.IdentityReference)" }
	Test-That (-not ($seen -match 'Users|Everyone|Authenticated') -and ($seen -match 'sldwsvc')) "their file is seen only by: $($seen -join ', ')"
	Test-That (-not ([IO.File]::ReadAllText("$wallet.service") -match 'secret|for programs')) 'and they cannot be read in it'
	$address = (Invoke-Shop createAddress).address
	Test-That ($address.Length -gt 90) 'programs get an address'
	Test-That ([bool]((Invoke-Sldw @node "--wallet-file=$wallet" '--password=my secret') -match 'open in another program')) 'another program does not open the wallet meanwhile'
	Invoke-Sldw service stop
	Invoke-Sldw service start
	Test-That (@((Invoke-Shop getAddresses).addresses)[1] -eq $address) 'the address is there after a new start'
	Invoke-Sldw service status
	Invoke-Sldw service uninstall
	Test-That (-not (Get-Service sldwsvc -ErrorAction SilentlyContinue) -and -not (Test-Path "$wallet.service") -and (Test-Path $wallet)) 'the wallet is taken out, its passwords are gone, its file is left'
	Test-That (-not ((Get-Acl "$dir\the wallet").Access | Where-Object { "$($_.IdentityReference)" -match 'sldwsvc|S-1-5-80' })) 'no rights of the wallet are left behind'
	Test-That ([bool]((Invoke-Sldw @node "--wallet-file=$wallet" '--password=my secret' address) -match $address)) 'a person opens it again'

	# As if it had fallen: Windows has to raise it in a minute
	Stop-Process -Id (Get-CimInstance Win32_Service -Filter "Name='slddsvc'").ProcessId -Force
	$end = (Get-Date).AddSeconds(100)
	while ((Get-Date) -lt $end -and -not ((Get-Service slddsvc).Status -eq 'Running' -and (Get-Height) -ge 1)) { Start-Sleep 2 }
	Test-That ((Get-Service slddsvc).Status -eq 'Running') 'has been raised after a fall'
} finally {
	if (Get-Service sldwsvc -ErrorAction SilentlyContinue) { Invoke-Sldw service uninstall }
	if ($first) { $exe = $first }
	if (Get-Service slddsvc-two -ErrorAction SilentlyContinue) { & "$dir\the second program\slddsvc.exe" uninstall }
	Invoke-Program uninstall
	Start-Sleep 1
	Test-That (-not (Get-Service slddsvc -ErrorAction SilentlyContinue)) 'taken out'
	Test-That (-not (Get-FirewallRules)) 'its port is closed again'
	Test-That (-not ((Get-Acl "$dir\the chain").Access | Where-Object { "$($_.IdentityReference)" -match 'slddsvc|S-1-5-80' })) 'no rights are left behind'
	if ($script:failed) { "The folder is kept: $dir" } else { Remove-Item $dir -Recurse -Force }
}
if ($script:failed) { "$($script:failed) failures"; exit 1 }
'everything is all right'