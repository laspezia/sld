# service.ps1 - puts the node into Windows as a service on a test chain, looks at it, stops it, takes it out. Run it as administrator.
# It touches neither the real chain nor the real network. A service that is installed already is left alone, the script refuses to work then.
param(
	[string]$Bin = "$PSScriptRoot\..",
	[int]$Port = 45811
)
$ErrorActionPreference = 'Stop'
$source = Get-ChildItem $Bin -Filter slddsvc.exe | Select-Object -First 1
if (-not $source) { throw "there is no slddsvc.exe in $Bin, name the folder: -Bin <folder>" }
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'run it as administrator' }
if (Get-Service slddsvc -ErrorAction SilentlyContinue) { throw 'the service is installed already, nothing has been touched' }

$dir = Join-Path $env:ProgramData ('soldo-service-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
[void](New-Item -ItemType Directory "$dir\the program", "$dir\the chain")
Copy-Item $source.FullName "$dir\the program"
$exe = "$dir\the program\slddsvc.exe"
$options = '--testnet', '--data-dir', "$dir\the chain", '--p2p-bind-ip=127.0.0.1', "--p2p-bind-port=$Port", "--rpc-bind-port=$($Port + 1)", '--no-upnp'
$script:failed = 0

function Test-That([bool]$Ok, [string]$What) { if ($Ok) { "ok    $What" } else { $script:failed++; "FAIL  $What" } }
function Get-Height { try { (Invoke-RestMethod "http://127.0.0.1:$($Port + 1)/getheight" -Method Post -Body '{}' -TimeoutSec 3).height } catch { 0 } }
function Invoke-Program { $ErrorActionPreference = 'Continue'; & $exe @args | ForEach-Object { "      $_" }; if ($LASTEXITCODE) { "      code $LASTEXITCODE" } }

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

	# As if it had fallen: Windows has to raise it in a minute
	Stop-Process -Id (Get-CimInstance Win32_Service -Filter "Name='slddsvc'").ProcessId -Force
	$end = (Get-Date).AddSeconds(100)
	while ((Get-Date) -lt $end -and -not ((Get-Service slddsvc).Status -eq 'Running' -and (Get-Height) -ge 1)) { Start-Sleep 2 }
	Test-That ((Get-Service slddsvc).Status -eq 'Running') 'has been raised after a fall'
} finally {
	Invoke-Program uninstall
	Start-Sleep 1
	Test-That (-not (Get-Service slddsvc -ErrorAction SilentlyContinue)) 'taken out'
	Test-That (-not ((Get-Acl "$dir\the chain").Access | Where-Object { "$($_.IdentityReference)" -match 'slddsvc|S-1-5-80' })) 'no rights are left behind'
	if ($script:failed) { "The folder is kept: $dir" } else { Remove-Item $dir -Recurse -Force }
}
if ($script:failed) { "$($script:failed) failures"; exit 1 }
'everything is all right'