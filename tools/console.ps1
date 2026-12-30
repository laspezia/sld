# console.ps1 - the wallet in a real console, not with files instead of the keyboard: a password that is not shown, Ctrl+C in the middle of a
# question, a window that is closed. The window is hidden, the keys are put into it. The node is either silent or a test one of its own, see offline.ps1.
param(
	[string]$Bin = "$(if ($env:SOLDO_BUILD) { $env:SOLDO_BUILD } elseif (Test-Path 'T:\BC\soldo-build\main') { 'T:\BC\soldo-build\main' } else { "$PSScriptRoot\..\~build" })\src\Release",
	[string]$Tests = "$Bin\..\..\tests\Release",
	[int]$Port = 44761
)
$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path "$Bin\sldw.exe").Path
$make = (Resolve-Path "$Tests\make_chain.exe").Path
$daemon = (Resolve-Path "$Bin\sldd.exe").Path
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class Screen {
	[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct StartupInfo { public int cb; public string a, b, c; public int x, y, w, h, cw, ch, f, flags; public short show, r; public IntPtr r2, i, o, e; }
	[StructLayout(LayoutKind.Sequential)] struct ProcessInfo { public IntPtr process, thread; public int pid, tid; }
	[StructLayout(LayoutKind.Explicit, CharSet = CharSet.Unicode, Size = 20)] struct Input { [FieldOffset(0)] public short type; [FieldOffset(4)] public int down; [FieldOffset(8)] public short repeat; [FieldOffset(10)] public short key; [FieldOffset(12)] public short scan; [FieldOffset(14)] public char letter; [FieldOffset(16)] public int state; }
	[StructLayout(LayoutKind.Sequential)] struct Info { public short w, h, cx, cy; public short attr; public short l, t, r, b, mw, mh; }
	[DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateProcessW(string app, StringBuilder line, IntPtr a, IntPtr b, bool inherit, int flags, IntPtr env, string dir, ref StartupInfo si, out ProcessInfo pi);
	[DllImport("kernel32", SetLastError = true)] static extern bool FreeConsole();
	[DllImport("kernel32", SetLastError = true)] static extern bool AttachConsole(int pid);
	[DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr CreateFileW(string name, uint access, int share, IntPtr sec, int how, int flags, IntPtr t);
	[DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool WriteConsoleInputW(IntPtr h, Input[] input, int count, out int done);
	[DllImport("kernel32", SetLastError = true)] static extern bool GetConsoleScreenBufferInfo(IntPtr h, out Info info);
	[DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool ReadConsoleOutputCharacterW(IntPtr h, StringBuilder text, int count, int at, out int done);
	[DllImport("kernel32")] static extern IntPtr GetConsoleWindow();
	[DllImport("user32")] static extern bool PostMessageW(IntPtr w, int m, IntPtr a, IntPtr b);
	[DllImport("kernel32")] static extern bool CloseHandle(IntPtr h);
	[DllImport("kernel32")] static extern bool SetConsoleCtrlHandler(IntPtr h, bool add);
	[DllImport("kernel32")] static extern bool GenerateConsoleCtrlEvent(int e, int group);
	[DllImport("kernel32", SetLastError = true)] static extern bool ReadConsoleOutputAttribute(IntPtr h, [Out] short[] colours, int count, int at, out int done);
	static IntPtr input = (IntPtr)(-1), output = (IntPtr)(-1);
	public static int Start(string line, string dir) {
		StartupInfo si = new StartupInfo(); si.cb = Marshal.SizeOf(si); si.flags = 1; si.show = 0;
		// That it is ignored here would be passed on to the program
		SetConsoleCtrlHandler(IntPtr.Zero, false);
		ProcessInfo pi;
		if (!CreateProcessW(null, new StringBuilder(line), IntPtr.Zero, IntPtr.Zero, false, 0x10, IntPtr.Zero, dir, ref si, out pi)) throw new Exception("start " + Marshal.GetLastWin32Error());
		CloseHandle(pi.thread); CloseHandle(pi.process);
		FreeConsole();
		for (int i = 0; i < 100 && !AttachConsole(pi.pid); ++i) System.Threading.Thread.Sleep(50);
		SetConsoleCtrlHandler(IntPtr.Zero, true);
		input = CreateFileW("CONIN$", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
		output = CreateFileW("CONOUT$", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
		return pi.pid;
	}
	public static void Leave() { CloseHandle(input); CloseHandle(output); FreeConsole(); }
	public static void Type(string text) {
		Input[] keys = new Input[text.Length * 2];
		for (int i = 0; i < text.Length; ++i) {
			keys[2 * i].type = 1; keys[2 * i].down = 1; keys[2 * i].repeat = 1; keys[2 * i].letter = text[i]; keys[2 * i].key = (short)(text[i] == '\r' ? 13 : text[i] == '\b' ? 8 : 0);
			keys[2 * i + 1] = keys[2 * i]; keys[2 * i + 1].down = 0;
		}
		int done; if (!WriteConsoleInputW(input, keys, keys.Length, out done)) throw new Exception("type " + Marshal.GetLastWin32Error());
	}
	public static void Break() { GenerateConsoleCtrlEvent(0, 0); }
	// Everybody in the console is told to die then, so we leave it first
	public static void Close() { IntPtr window = GetConsoleWindow(); Leave(); PostMessageW(window, 0x10, IntPtr.Zero, IntPtr.Zero); }
	public static string Read() {
		Info info; if (!GetConsoleScreenBufferInfo(output, out info)) return "";
		int size = info.w * (info.cy + 1), done; StringBuilder text = new StringBuilder(size + 1);
		ReadConsoleOutputCharacterW(output, text, size, 0, out done);
		return text.ToString(0, Math.Min(done, text.Length));
	}
	// The colour of a letter of what Read() has returned: 2 is green, 10 is bright green
	public static int Colour(int at) {
		Info info; short[] one = new short[1]; int done;
		return GetConsoleScreenBufferInfo(output, out info) && ReadConsoleOutputAttribute(output, one, 1, (at / info.w) << 16 | at % info.w, out done) && done == 1 ? one[0] & 15 : -1;
	}
}
'@
$dir = Join-Path ([IO.Path]::GetTempPath()) ('soldo-console-' + [Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory $dir)
$script:failed = 0
$out = [Console]::Out
function Test-That([bool]$Ok, [string]$What) { if ($Ok) { $out.WriteLine("ok    $What") } else { $script:failed++; $out.WriteLine("FAIL  $What`r`n" + [Screen]::Read().TrimEnd()) } }
function Wait-For([string]$Text, [int]$Seconds = 15) {
	$end = (Get-Date).AddSeconds($Seconds)
	while ((Get-Date) -lt $end) { if ([Screen]::Read().Contains($Text)) { return $true }; Start-Sleep -Milliseconds 50 }
	$false
}
$script:node = '127.0.0.1:9'
function Start-Wallet { $script:id = [Screen]::Start("`"$exe`" --testnet --daemon-address=$script:node --log-file=`"$dir\log`" $args", $dir); $script:p = Get-Process -Id $script:id; [void]$script:p.Handle }
function Stop-Wallet { $ok = $script:p.WaitForExit(15000); if (-not $ok) { $script:p.Kill() }; [Screen]::Leave(); $ok }

try {
	Start-Wallet
	Test-That (Wait-For 'ead-only wallet') 'asks what to do'
	[Screen]::Type("g`rmoney`r")
	Test-That (Wait-For 'Make up a password') 'asks for the name and the password'
	[Screen]::Type("secrex`bt`rsecret`r")
	Test-That (Wait-For '25 WORDS') 'the seed is shown'
	Test-That (-not [Screen]::Read().Contains('secre')) 'the password is not'
	Test-That (Wait-For '>> ') 'takes commands'
	[Screen]::Type("balance`r")
	Test-That (Wait-For 'Available balance') 'answers'
	[Screen]::Type("exit`r")
	Test-That (Stop-Wallet) 'leaves'

	Start-Wallet '--wallet-file=money'
	[void](Wait-For 'Password'); [Screen]::Type("wrong`r")
	Test-That (Wait-For 'this is not the password') 'a wrong password may be typed again'
	[Screen]::Type("secret`r")
	Test-That (Wait-For '>> ') 'the right one opens'
	[Screen]::Type("contacts add Bob x`r"); [void](Wait-For 'not a Soldo address')
	[Screen]::Break()
	Test-That (Stop-Wallet) 'Ctrl+C stops it while it waits for a command'

	Start-Wallet '--wallet-file=money --password=secret'
	[void](Wait-For '>> '); [Screen]::Type("hardware_key on`r")
	if (Wait-For '(y/n)' 5) { [Screen]::Type("n`r"); [void](Wait-For 'Do it first') }
	[Screen]::Type("pass`r"); [void](Wait-For 'New password')
	[Screen]::Break()
	Test-That (Stop-Wallet) 'Ctrl+C stops it in the middle of a question'

	Start-Wallet '--wallet-file=money --password=secret'
	[void](Wait-For '>> '); [Screen]::Type("address new closing`r")
	$closed = Get-Date
	[Screen]::Close()
	Test-That (Stop-Wallet) 'stops when its window is closed'
	# Windows kills it in five seconds, whatever it is doing
	$took = ((Get-Item "$dir\money.wallet").LastWriteTime - $closed).TotalSeconds
	Test-That ($took -gt 0 -and $took -lt 2) "is saved at once, though the node is silent"
	Test-That (-not (Test-Path "$dir\money.wallet.new") -and -not (Test-Path "$dir\money.wallet.lock")) 'leaves nothing half written'
	Start-Wallet '--wallet-file=money --password=secret'
	[void](Wait-For '>> '); [Screen]::Type("address`r")
	Test-That (Wait-For 'closing') 'and everything is there afterwards'
	[Screen]::Type("seed`r"); [void](Wait-For 'shows them again')
	$seen = [Screen]::Read()
	$mine = [regex]::Match($seen, '\bL[1-9A-HJ-NP-Za-km-z]{90,}').Value
	$words = [regex]::Match(($seen -replace '\s+', ' '), '25 WORDS: ((?:[a-z]+ ){25})').Groups[1].Value.Trim()
	[Screen]::Type("exit`r"); [void](Stop-Wallet)

	# Money: a person is asked, and nothing goes without a yes and the password
	$env:TEMP = $dir; $env:TMP = $dir
	& $make console 170 $mine --prize | Out-Null
	$script:d = Start-Process $daemon -ArgumentList '--testnet', '--no-console', "--data-dir=`"$dir\soldo-check-coins-console`"", "--log-file=`"$dir\d.log`"", '--p2p-bind-ip=127.0.0.1', "--p2p-bind-port=$Port", "--rpc-bind-port=$($Port + 1)" -PassThru -WindowStyle Hidden
	[void]$script:d.Handle
	$script:node = "127.0.0.1:$($Port + 1)"
	foreach ($i in 1..150) { try { [void](Invoke-RestMethod "http://$($script:node)/getheight" -Method Post -Body '{}' -TimeoutSec 5); break } catch { Start-Sleep -Milliseconds 100 } }
	# The first wallet was made just now and looks at nothing that was before it
	Start-Wallet "--generate-new-wallet=rich --restore-seed --seed=`"$words`""
	[void](Wait-For 'Make up a password'); [Screen]::Type("secret`rsecret`r"); [void](Wait-For '>> ' 30)
	# Only a prize is bright, 600 and more. The others are 6 or 12
	[Screen]::Type("incoming 4`r"); [void](Wait-For '4 payments, has come')
	$seen = [Screen]::Read()
	$sums = @([regex]::Matches($seen, '\+(\d+)\.\d{6}  fee') | Select-Object -Last 4 | ForEach-Object { [pscustomobject]@{ Sum = [int]$_.Groups[1].Value; Colour = [Screen]::Colour($_.Index) } })
	Test-That ($sums.Count -eq 4 -and $sums[3].Sum -ge 600 -and $sums[3].Colour -eq 10) 'a prize of the lottery is bright'
	Test-That (-not ($sums | Where-Object { ($_.Sum -ge 600) -ne ($_.Colour -eq 10) -or $_.Colour -notin 2, 10 })) 'an ordinary reward is not'
	[Screen]::Type("transfer 0 $mine 5`r")
	Test-That ((Wait-For '(y/n)') -and [Screen]::Read().Contains('You are going to send')) 'a payment is shown first'
	[Screen]::Type("n`r")
	Test-That (Wait-For 'Nothing was sent') 'a no is a no'
	[Screen]::Type("transfer 0 $mine 5`r"); Start-Sleep -Milliseconds 700; [Screen]::Type("y`r")
	[void](Wait-For 'Password of the wallet'); [Screen]::Type("wrong`r")
	Test-That ((Wait-For 'This is not the password') -and -not [Screen]::Read().Contains('successfully sent')) 'a yes is not enough without the password'
	[Screen]::Type("secret`r")
	Test-That (Wait-For 'Money successfully sent') 'with both the money goes'
	[Screen]::Type("exit`r"); [void](Stop-Wallet)
} catch { $script:failed++; $out.WriteLine("$_") }
finally { if ($script:d -and -not $script:d.HasExited) { $script:d.Kill(); $script:d.WaitForExit() }; if ($script:p -and -not $script:p.HasExited) { $script:p.Kill() }; if (-not $script:failed) { Remove-Item $dir -Recurse -Force } else { $out.WriteLine("kept: $dir") } }
exit $script:failed
