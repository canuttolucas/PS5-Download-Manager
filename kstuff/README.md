# kstuff

Kernel and shell patches that let the PS5 install FPKGs and run FSELFs. It is a ready-made build, kept here unchanged.

| | |
|---|---|
| Package | kstuff-ng 1.06, by EchoStretch, the build for 14.xx |
| Release | https://github.com/EchoStretch/kstuff-ng/releases/tag/v1.06 (26 Dec 2026) |
| Source | https://github.com/EchoStretch/kstuff-ng at commit `d99b4af5520fcbd3d23ce7d0784dcdc5ded5f7a5` |
| File | `kstuff-14xx.elf`, 2,173,752 bytes |
| SHA-256 | `4774ca67f714d2ea2e26b7cd24f59ea949ecf51ecd3545908e84b903046df002` |
| Firmware | 14.00 to 14.42. The release's `kstuff.elf` is for 13.60 and below and does not work here |
| Licence | GPL-3.0 (`LICENSE`) |
| Tested on our PS5 (14.23) | Yes, with rest mode |

Check the file with `sha256sum -c kstuff-14xx.elf.sha256` in this folder.

## Results on our PS5

27 Dec 2026, firmware 14.23, with PS5 Download Manager 2.1.2-console and ps5-web-browser-fullscreen.

| Version | Normal use | Game after rest mode |
|---|---|---|
| kstuff-ng 1.06 (EchoStretch) | FPKG patches installed, a game opened, no drop in almost 30 minutes | The game opened, three times out of three. The picture takes about a minute to come: the console waits about 50 s for kstuff to put its patches back |
| ElKerninoStuff 0.1.6 (Fenix46) | FPKG patches installed, a game opened, no drop in over 80 minutes | Froze within a minute of waking, as in [issue 43](https://github.com/Fenix46/kstuff-ng-14.xx/issues/43) |

ElKerninoStuff went through rest mode once. Leave the power on while the screen is black after a rest: the console still answers on the network.

## On the console

Payload Manager starts it from the slot `local/kstuff-ng`, first in the autoload. It is the only kstuff installed there: ElKerninoStuff 0.1.6 and the kstuff-ng 1.05 build used before were removed on 29 Dec 2026.

Never load two kstuff builds in the same boot. To test another version, restart, stop the autoload during its countdown and start only that one.
