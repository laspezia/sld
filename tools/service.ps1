# service.ps1 - puts the node and the wallet into Windows as services on a test chain, looks at them, stops them, takes them out. Run it as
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
if (Get-Service slddsvc, sldwsvc -ErrorAction SilentlyContinue) { throw 'the service is installed already, nothing has been touched' }

$dir = Join-Path $env:ProgramData ('soldo-service-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
[void](New-Item -ItemType Directory "$dir\the program", "$dir\the chain", "$dir\the wallet")
Copy-Item $source.FullName, $walletSource.FullName "$dir\the program"
$exe = "$dir\the program\slddsvc.exe"
$sldw = "$dir\the program\sldw.exe"
$wallet = "$dir\the wallet\shop.wallet"
$options = '--testnet', '--data-dir', "$dir\the chain", '--p2p-bind-ip=127.0.0.1', "--p2p-bind-port=$Port", "--rpc-bind-port=$($Port + 1)", '--no-upnp'
$script:failed = 0

function Test-That([bool]$Ok, [string]$What) { if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" } }
function Get-Height { try { (Invoke-RestMethod "http://127.0.0.1:$($Port + 1)/getheight" -Method Post -Body '{}' -TimeoutSec 3).height } catch { 0 } }
function Invoke-Program { $ErrorActionPreference = 'Continue'; & $exe @args | ForEach-Object { "      $_" }; if ($LASTEXITCODE) { "      code $LASTEXITCODE" } }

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
	Invoke-Program status

	Invoke-Program stop
	Test-That ((Get-Service slddsvc).Status -eq 'Stopped') 'stops'
	Test-That ([bool](Select-String -Path "$dir\the chain\slddsvc.log" -Pattern 'Node stopped' -Quiet)) 'has closed the chain before that'
	Invoke-Program start
	Test-That ((Get-Service slddsvc).Status -eq 'Running' -and (Get-Height) -ge 1) 'starts again'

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
	Invoke-Program uninstall
	Start-Sleep 1
	Test-That (-not (Get-Service slddsvc -ErrorAction SilentlyContinue)) 'taken out'
	Test-That (-not ((Get-Acl "$dir\the chain").Access | Where-Object { "$($_.IdentityReference)" -match 'slddsvc|S-1-5-80' })) 'no rights are left behind'
	if ($script:failed) { "The folder is kept: $dir" } else { Remove-Item $dir -Recurse -Force }
}
if ($script:failed) { "$($script:failed) failures"; exit 1 }
'everything is all right'