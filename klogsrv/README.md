# klogsrv

Sends the PS5's kernel log over the network, on port 3232. With `capture.py` running on the PC, the last lines before a crash are kept even when the console stops answering.

| | |
|---|---|
| Package | klogsrv 0.9, by John Törnblom |
| Source | https://github.com/ps5-payload-dev/klogsrv at commit `c1b64bd3d3b069a09b1a173a82858cba97a5656f` (v0.9), unchanged in `src/` |
| Built by us | With [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) at commit `dfcd88c5b30c6afd60a8ee771e46fef23e6a6aa0` |
| File | `klogsrv-ps5.elf`, 136,848 bytes |
| SHA-256 | `d678464ea2d6103415ca7193f92a9d3ca79772bc383b6626c379cafe28cd8dba` |
| Firmware | Up to 14.42, 14.23 included |
| Licence | GPL-3.0 or later (`LICENSE`) |
| Tested on our PS5 (14.23) | Starts from Payload Manager, sends the log to `capture.py`, and goes on after rest mode, twice (27 Dec 2026). Not tested yet: what it catches of a crash |

The official 0.9 build is from August 2026, before the SDK knew any 14.xx firmware, and a payload built with such an SDK exits before it starts. That is the only reason for a build of our own: the code is the same.

`build.sh` builds it again and says whether the result is the same file.

## Using it

1. Start `klogsrv` in Payload Manager. A notification shows the address.
2. On the PC, from this folder: `./capture.py <PS5_IP>`. It writes to `ps5-logs/klog-<date>.log`, connects again by itself, and ends with Ctrl+C.

The log can hold details of the console and its accounts: `ps5-logs/` is ignored by git, and a log is read through before it is shared.

Start both before the payload being tested. Anyone on the home network can read port 3232, so keep it out of the autoload and start it only for a test.
