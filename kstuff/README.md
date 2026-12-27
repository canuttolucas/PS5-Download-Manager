# kstuff

Kernel and shell patches that let the PS5 install FPKGs and run FSELFs. It is a ready-made build, kept here unchanged.

| | |
|---|---|
| Package | ElKerninoStuff (kstuff-ng 14.xx) 0.1.6, by Fenix46 |
| Release | https://github.com/Fenix46/kstuff-ng-14.xx/releases/tag/v0.1.6 (27 Dec 2026) |
| Source | https://github.com/Fenix46/kstuff-ng-14.xx at commit `c74cbcc419adb19404d1bb5d6e54e810d4637d75` |
| File | `kstuff.elf`, 2,101,912 bytes |
| SHA-256 | `d9fed3a5a854c1b8a4dc24e5ad69e7fe4b33e60bda374d710b49d60f53dc74b9` |
| Firmware | 14.00 to 14.42, according to its README |
| Licence | GPL-3.0 (`LICENSE`) |
| Tested on our PS5 (14.23) | Works until the console rests: see below |

Check the file with `sha256sum -c kstuff.elf.sha256` in this folder.

## Known problem on 14.23

[Issue 43](https://github.com/Fenix46/kstuff-ng-14.xx/issues/43), open on 27 Dec 2026, is about this exact file on a retail 14.23 started from Payload Manager 0.6.6. The console froze about 3 minutes after the load, and on another boot it crashed while launching a game after rest mode. Other payloads were loaded too. The reporter says EchoStretch kstuff-ng v1.06 works on the same console with the same payloads.

## Result on our PS5

27 Dec 2026, firmware 14.23, started by the autoload with PS5 Download Manager 2.1.2-console and ps5-web-browser-fullscreen:

- The FPKG patches installed, a game opened, and the console stayed up for over 80 minutes, with downloads running.
- After about a minute in rest mode it woke with the payloads still running, then froze when a game was opened, within a minute of waking. It left the network. This matches the second case of issue 43.

Do not use rest mode with this version: turn the console off instead.

## Testing it

1. Save any open game and restart the console, so no other kstuff is loaded.
2. Let the autoload start `local/elkerninostuff` and wait for "FPKG patch installed successfully".
3. Leave the console on for at least 10 minutes, then open a game. Try rest mode last.
4. If it freezes, restart, stop the autoload in Payload Manager during its countdown, and put `local/kstuff` back in its place: the kstuff-ng 1.05 build used before is still installed.

It has been in the autoload since 27 Dec 2026, before being tested by hand, at the owner's request.

Never load two kstuff builds in the same boot.
