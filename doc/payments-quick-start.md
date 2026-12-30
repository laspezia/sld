# Payments: the wallet for shops and exchanges

`sldw` serves programs by JSON-RPC 2.0. It needs a running node, `sldd` on the same computer or `--daemon-address host:port`.

## Start

Make a wallet, write its 25 words down on paper:

    sldw --generate-new-wallet shop.wallet

Put the password of the wallet into the first line of a file and a password for your programs into the second one, let nobody else read the file, then:

    sldw --wallet-file shop.wallet --rpc-bind-port 33719 --password-file shop.passwords

| Option | |
|---|---|
| `--rpc-bind-port` | the port, there is no usual one |
| `--rpc-bind-ip` | the address to serve on, `127.0.0.1` if it is left out. Whoever has the password controls the money, and the connection is not encrypted: do not open it to the internet |
| `--rpc-user`, `--rpc-password` | what a program has to give (HTTP Basic). Without a password only programs of this computer are served |
| `--password-file` | both passwords in a file. Other programs see what is in the command line |
| `--log-file`, `--log_level` | the log |

In Windows it can be a service, from a console opened as administrator: `sldw service install --wallet-file D:\shop\shop.wallet --rpc-bind-port 33719`,
see README.md. In Linux the same command line goes into a unit of systemd; it is stopped by SIGTERM and saves itself.

The wallet is saved before a new address is told, after every payment, every ten minutes and at the end.

## Requests

`POST /json_rpc`. Sums are whole numbers of the smallest units, 1 SLD is 1 000 000 of them.

    curl -u :password http://127.0.0.1:33719/json_rpc -d '{"jsonrpc":"2.0","id":1,"method":"getBalance","params":{}}'

    {"id":1,"jsonrpc":"2.0","result":{"availableBalance":2500000000,"lockedAmount":0}}

If something is wrong there is `error` instead of `result`, with `code` and `message`:

| Code | |
|---|---|
| -32700 | this is not JSON |
| -32600 | there is no `method` |
| -32601 | there is no such method |
| -32602 | a parameter is wrong, is missing or is not known here. A mistyped name is an error too |
| -32000 | the wallet has refused, `message` tells why: not enough money, the node does not answer |

## Taking payments

Give every customer an address of his own. A payment ID with one address for all does the same, but customers forget to write it.

1. `createAddress` with `{"label":"order 1234"}`, show `address` to the customer.
2. Every minute or so ask `getTransactions` with `firstBlockIndex` where you stopped the last time. Step back a few blocks: the last ones may be replaced.
3. Count the payment when it has enough `confirmations`. Until then it may disappear.

Look at `amount` of the address in `transfers`, not only that something has come: several payments may be made so that only one of them can ever be
spent, the wallet counts such ones as zero.

## Sending

`sendTransaction` makes the payment and sends it at once. If the answer has not reached you, do not repeat it blindly, look into `getUnconfirmedTransactionHashes`
first. To know the hash beforehand, use `createDelayedTransaction`, write the hash down, then `sendDelayedTransaction`.

If a payment is refused as too big, there are too many small coins in the wallet: call `optimize` from time to time.

## Methods

A parameter in brackets may be left out.

### getStatus

`blockCount` - blocks the wallet has read, `nodeBlockCount` - the node has, `knownBlockCount` - there are in the network. While they are not equal,
the balance is not complete. Also `peerCount`, `lastBlockHash`, `addressCount`, `isViewOnly`.

### getAddresses

[`details`]. Gives `addresses`. With `"details":true` also `details`: `address`, `label`, `number`, `availableBalance`, `lockedAmount`. The seed of the
wallet brings back addresses with a `number`, those with `null` have keys of their own and are only in the file.

### createAddress

[`label`]. The next address of the wallet, the seed brings it back too: `address`. With `spendSecretKey` - an address with this key, with
`spendPublicKey` - one that is only looked at. For them the whole chain is looked through again, `"reset":false` forbids it if the key is new.

### deleteAddress, validateAddress

`address`. The first one forgets the address and its history, the second one answers `isValid`.

### getBalance

[`address`]. `availableBalance`, `lockedAmount`: of one address or of the whole wallet.

### getTransactions

`firstBlockIndex` or `blockHash`, `blockCount`, [`addresses`], [`paymentId`]. Gives `items`, one for a block: `blockHash` and `transactions`. A transaction has

- `transactionHash`, `blockIndex` (4294967295 if it waits for a block), `confirmations`, `timestamp`;
- `amount` - how much the wallet has got, less than zero if it has spent; `fee`;
- `transfers` - `address`, `amount`, `type`: 0 is usual, 2 is change;
- `paymentId`, `comments`, `extra`, `unlockTime`, `isBase` - a reward of a miner;
- `state` - 0 is sent, 1 has failed, 2 is cancelled, 3 is made but not sent.

### getTransactionHashes, getTransaction, getUnconfirmedTransactionHashes, getBlockHashes

The first one takes the same as `getTransactions` and gives only hashes, the second one takes `transactionHash`. The third one has [`addresses`] and
gives those that wait for a block. The last one has `firstBlockIndex` and `blockCount`.

### sendTransaction, createDelayedTransaction

| Parameter | |
|---|---|
| `transfers` | whom and how much: `[{"address":"L...","amount":1000000}]`, each one may have a `comment` |
| [`addresses`] | from which addresses of the wallet, from all if it is left out |
| [`changeAddress`] | where the change goes: to the first of `addresses`, to the first address of the wallet |
| [`fee`] | the least one if it is left out |
| [`anonymity`] | among how many coins of others yours is hidden, 5 if it is left out. 0 - not hidden |
| [`comment`] | for all the receivers, only they can read it |
| [`paymentId`] or [`extra`] | 64 characters 0-9 and a-f; `extra` is for those who know what it is |
| [`ttl`] | instead of `fee`: for how many seconds the payment waits for a block, then it disappears |
| [`unlockTime`] | the receiver cannot spend it before that block |

Gives `transactionHash` and `fee`. If there is `warning`, the payment has been sent, but the wallet could not be saved: do not repeat the payment, look at the disk.

### getDelayedTransactionHashes, sendDelayedTransaction, deleteDelayedTransaction

For payments of `createDelayedTransaction`. They live until the program ends. The last two take `transactionHash`.

### optimize

[`threshold`] - join only coins smaller than that, [`anonymity`], [`count`] - how many payments to oneself to make, 10 if it is left out. It is free, the joined
money is locked for some blocks. Gives `transactionHashes`, `coinCount` and `readyCoinCount` - how many more may be joined now.

### reset, save

`reset` looks through the whole chain again, the comments and the labels stay. `save` writes the file now.

## Scripts for sldw before build 787

The methods of the old wallet are here too and answer as they did: `getbalance`, `transfer` (`destinations`, `fee`, `mixin`, `unlock_time`, `payment_id`,
`messages`, `ttl`), `get_transfers`, `get_payments`, `get_messages`, `get_height`, `store`, `reset`. Names they do not know are passed by, a refusal has the
code -1, -4 or -5. They see all the addresses of the wallet as one. For a new script take the methods above: they tell more and notice mistakes.

## If you had sldp

Its file is opened as it is, a copy for the old program is kept. The names of the methods are the same. What has changed:

- the options, see above. There is no configuration file and no node inside, start `sldd`;
- without a password only programs of this computer are served;
- `getSpendKeys`, `getViewKey` and `reset` with a key are gone: secret keys are not told over the network. The console of the same program shows them;
- `text` is `comment` now. It used to be put into the payment for everybody to see;
- `ttl` is in seconds from now, it was a moment of time;
- addresses made by `sldp` have keys of their own, the seed does not bring them back: keep the file. New ones come from the seed.
