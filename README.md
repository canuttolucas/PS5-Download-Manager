# PS5 packages

The payloads used on our PS5 (firmware 14.23), one folder each.

| Folder | What it is | Origin |
|---|---|---|
| [`PS5-Download-Manager`](PS5-Download-Manager/README.md) | Downloads, extracts and installs files on the console | Our fork of [jpemendonca/PS5-Download-Manager](https://github.com/jpemendonca/PS5-Download-Manager), built from the source here |
| [`kstuff`](kstuff/README.md) | Kernel patches for FPKGs and FSELFs | Ready-made build of [EchoStretch/kstuff-ng](https://github.com/EchoStretch/kstuff-ng) |
| [`klogsrv`](klogsrv/README.md) | Sends the kernel log to the PC, to see what happened before a crash | [ps5-payload-dev/klogsrv](https://github.com/ps5-payload-dev/klogsrv), unchanged and built by us for firmware 14.23 |

To install them from Payload Manager, add this source to its repositories:

```
https://raw.githubusercontent.com/canuttolucas/PS5-Download-Manager/main/payloads.json
```

Each folder has its own licence. The rules for adding and releasing packages are in [`AGENTS.md`](AGENTS.md).
