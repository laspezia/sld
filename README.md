# Soldo

Soldo (SLD) is a coin of the CryptoNote family: ring signatures, one-time addresses, a block every 2 minutes. The proof of
work is Argon2d with 4 MB of memory, any computer can mine.

This is how it is from block 14 500 000 on, about the 29th of January 2027. Until then a block comes every 20 seconds and the proof of
work is a variant of CryptoNight. **Programs older than build 782 stop at that block, update before it.** What else changes there is in
`ReleaseNotes.txt`.

| Program | What it is |
|---|---|
| `sldd` | the node: keeps the chain, talks to other nodes, mines |
| `slddsvc` | the same node as a Windows service |
| `sldw` | the wallet: for a person in the console, for shops and exchanges by JSON-RPC, and the same as a Windows service |
| `sldm` | a separate miner |

There is also `sldg` in the sources, it makes the first block of a new coin. `sldwhd` and `sldp` of build 785 and earlier are gone, `sldw`
does their work and opens their files.

Releases: https://github.com/laspezia/sld/releases. Those before build 786 are at https://github.com/monselice/sld/releases, where the
project lived until the end of 2026.

## Running a node

Start `sldd`. At the first start it puts `sldd.conf` next to itself: all the settings are there with explanations, commented
out. Remove the `#`, save, start again. The same names work in the command line with two dashes: `sldd --data-dir D:\sld`.

The chain is in the data directory, `%APPDATA%\sld` on Windows and `~/.sld` on Linux by default:

- `chain.data` - the blocks;
- `index` - the database that finds things in them. It can be deleted, the node will make it again from `chain.data`;
- `p2p.data` - the nodes we know of.

An older chain (`chain.data`, `idx.data`, `cache.data`, `chainidx.data`) is taken as it is: at the first start the index is
made from `chain.data`. The other three files are not needed any more. An older `sldd` cannot work with the files after that,
keep a copy if you may want to go back.

Turning the computer off without stopping the node is not a disaster: a few last blocks will be downloaded again.

Commands in the console of the node:

- `help` - all of them;
- `stat`, `connects`, `peers` - the state of the chain and of the network;
- `rollback 100` - take the last 100 blocks off and get them from the network again. The same as `sldd --rollback 100`;
- `start_mining <address> <threads>`, `stop_mining`;
- `checkpoints` - write `checkpoints.txt` from the chain of this node, see below;
- `exit`.

A node that has been off for a long time has to check a lot of new blocks. It uses half of the processor for that,
`check-threads` in `sldd.conf` changes it.

### As a Windows service

`slddsvc` is the same node without a window. It starts together with Windows, before anybody logs in, and is started again if it falls.
Stop `sldd` first: only one of them can work with a chain. Then in a console opened as administrator:

    slddsvc install --data-dir D:\sld

Without `--data-dir` it takes the folder from `sldd.conf`, or the usual one of the user who installs it. The other settings are in the
same `sldd.conf`, the log is `slddsvc.log` in the data directory.

- `slddsvc status`, `slddsvc stop`, `slddsvc start`;
- `slddsvc uninstall` - take it out, the chain stays;
- `slddsvc run` - work in this window without installing, to try.

The service has an account of its own that may only write to the folder with the chain. There is no console: to use its commands stop
the service and start `sldd`.

### Checkpoints

The program knows the hashes of some blocks: the chain up to the last of them is checked quickly, and nobody can replace it. Newer
ones can be added without a new program. The owner of a node that is known to be right types `checkpoints` in its console and gives
the file `checkpoints.txt` to the others. They put it next to `sldd` and start it again.

A node that has got onto a wrong branch goes back to the last right checkpoint by itself and takes the rest from the network again.
A damaged file, or one that does not agree with the program, stops the node. Take the file only from somebody you trust: a false one
leads the node to a false chain.

### A node alone

A node does not mine while it has no neighbours or has not caught up with them: nobody would take its blocks, and it would build a dead
branch of its own. `start_mining` may be given at any time, the work begins when there is somebody to show the blocks to.

If there has been nobody for 5 minutes and the network by the difficulty of the last blocks has less than 1 KH/s (4 KH/s after the
fork, Argon2 gives about four times more hashes on the same machines), the chain looks like such a branch. The node throws the last 100
blocks away and starts anew. It does so once, until there are neighbours or new blocks, and never touches the blocks under the checkpoints.

`below-minimum = true` in `sldd.conf`, or `--below-minimum`, forbids both. It is for the one who starts a network or keeps its last node.

### If the node finds nobody

Name a node you know in `sldd.conf`, a line for each:

    add-peer = node.example:33711
    add-peer = 192.0.2.1:33711
    add-peer = [2001:db8::1]:33711

Nodes in one home network find each other too once one of them is named. For the others to reach your node, port 33711 has to
be open in the firewall and on the router; the node asks the router itself by UPnP, `no-upnp = true` forbids it.

## Wallet

    sldw --generate-new-wallet mywallet
    sldw --wallet-file mywallet.wallet

The wallet needs a running node; `--daemon-address host:port` names one on another computer. If that node asks for a password,
put it there too: `--daemon-address name:password@host:port`. The same goes for `sldm`. Without anything in the command line `sldw` asks
what to do.

**Write down the 25 words** that are shown when the wallet is made: they bring it back when the file or the password is lost, and whoever reads
them can take the money. The last word is a check, a mistake in the others is noticed. The 24 words of older programs are taken too.

    sldw --generate-new-wallet mywallet --restore-seed

Two private keys do the same, `--restore-keys`. No file with the keys in plain text is written any more; if you want one, say
`--save-keys-backup`. If you have such a `*.backup.txt` from before, print it and erase it.

`help` in the wallet lists the commands. Some of them:

- `transfer <address or name> <amount>` - what is going to be sent is shown first, and nothing goes without a yes and the password (scripts are not
  asked, see below). `-m "text"` adds
  a comment that only the receiver can read. A number before the address, `transfer 3 <address> ...`, is how many coins of others hide yours;
- `address new [name]` - one more address, as many as you like. The seed brings them back with `--addresses <how many>`, or `address find <count>`
  looks for them. Whoever sees two of them sees that they are of one wallet;
- `contacts add <name> <address>` - and send to the name afterwards;
- `optimize` - joins small coins into big ones for nothing. Needed when a big sum does not fit into one payment;
- `list`, `incoming`, `outgoing`, `comments`, `csv` - the history. `csv` writes a table for a spreadsheet;
- `reset` - looks through the whole chain again; comments, names and contacts stay;
- `seed`, `keys`, `pass`, `hardware_key`.

More than one wallet from the same 25 words: `--restore-seed --wallet-number 1`, `2` and so on. Nobody sees that they belong to one person.

A wallet that only looks sees what comes in, but not what is spent, and cannot spend:

    sldw --generate-new-wallet shop --view-only --address <address> --view-key <private view key>

### The file

The password makes the key of the file slowly and with 64 MB of memory, so guessing is expensive. The file is written anew next to the old one and
then takes its place, a power cut does not spoil it. Two programs cannot open one file at the same time.

Files of older programs are read: `.wallet` of `sldw`, files of `sldwhd` and `sldp`, `.keys` of the first wallets. Older programs will not open
the file after that, so a copy for them is kept: `mywallet.wallet.before-787`.

### Scripts

Scripts written for older `sldw` go on working. Questions are asked only of a person at the keyboard. Nothing is asked, neither a yes nor the password again, if

- the command and `--password` are both in the command line: `sldw --wallet-file w.wallet --password p transfer 0 <address> 5`;
- the commands come from a file or from another program: `sldw --wallet-file w.wallet --password p < commands.txt`.

**The scale:** since build 782 there are 6 digits after the point and 1 coin of older programs is 100 now. A script written before that sends a hundred times
less than it was meant to: multiply its amounts and fees by 100, the old least fee `0.00000001` is `0.000001`.

When there is nothing more to read, the program saves the wallet and ends. If the wallet is open in another program, it waits for up to 10 seconds. A name
of a site instead of an address is refused in a script: nobody is there to compare what the site has answered.

### A hardware key

On Windows 11 22H2 or newer `hardware_key on` locks the file with a FIDO2 key besides the password: Trezor Model T, Safe 3 and Safe 5, YubiKey and
others with `hmac-secret`. A stolen file cannot be opened without the key, its PIN and a touch. It does not sign payments: while the wallet is
open, the money is as safe as the computer. If the key is lost, only the 25 words bring the money back; a Trezor can be replaced by another one with
the same recovery words.

1 SLD of the programs before build 782 is shown as 100 SLD now. It is the same money, but when you talk about a sum with somebody who has
an old program, say which one you mean.

### For shops and exchanges

    sldw --wallet-file shop.wallet --rpc-bind-port 33719 --rpc-password <another password>

The wallet serves programs by JSON-RPC and saves itself after every payment and every new address. The methods are in
`doc/payments-quick-start.md`. Whoever knows this password controls the money. Without `--rpc-password` every program of this computer can take
it, and other computers are not served at all. It listens only to this computer unless `--rpc-bind-ip` says otherwise. The connection is not encrypted.

Other programs see the command line, `--password-file <file>` is better: the password of the wallet in the first line, the one for programs in the second.

As a Windows service, from a console opened as administrator:

    sldw service install --wallet-file D:\shop\shop.wallet --rpc-bind-port 33719

It asks for both passwords and hides them in `shop.wallet.service`: only the service and administrators can read it, and only on this computer. The
service gets the rights to the whole folder of the wallet, keep no other wallets there. `sldw service status`, `stop`, `start`, `uninstall`.
A wallet with a hardware key cannot be a service, there is nobody to touch the key.

## Building

CMake 3.21 or newer and a compiler with C++20, nothing else.

Windows, checked with Visual Studio 2026:

    cmake -S . -B build -A x64
    cmake --build build --config Release

Linux:

    sudo apt install build-essential cmake
    cmake -S . -B build
    cmake --build build

Linux programs can be made on Windows as well, with [Zig](https://ziglang.org) instead of a compiler and Ninja:

    cmake -S . -B linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/zig-linux.cmake -DZIG=C:/zig/zig.exe
    cmake --build linux

They need glibc 2.28 or newer: Debian 10, Ubuntu 20.04 and everything later.

Options: `-DSOLDO_WALLETS=OFF` builds the node only, `-DSOLDO_ARCH=native` makes programs for this processor only.

## Checks

- `ctest --test-dir build -C Release` - everything that needs neither the network nor the chain, about a minute.
- `tools/offline.ps1` - a node on its own: an empty chain, a few blocks, a restart.
- `tools/wallet.ps1` - a wallet on such a node: made, lost and brought back, payments, the service for programs.
- `tools/console.ps1` - the wallet in a real console: passwords, Ctrl+C, a window that is closed. Windows only.
- `tools/service.ps1` - both Windows services put in and taken out. Needs an administrator.
- `replay` - a real chain through the present code, see `tests/replay/main.cpp`.
