# AGENTS.md

A collection of PS5 payloads, one folder per package. `CLAUDE.md` only points here. When a package has its own `AGENTS.md`, follow it for work in that folder and run its commands from there.

## Adding or updating a package

- A ready-made payload is kept unchanged, with its licence, its SHA-256 and a `README.md` that gives the release, the source commit, the firmware it supports and whether it was tested on our PS5.
- A payload we build ourselves also keeps its source, the SDK commit it was built with and a `build.sh` that gives the same file again.
- `*.elf` is ignored by git: add an exception in the root `.gitignore` for a payload that is kept here.
- Check the SHA-256 against the release before committing.
- Add the package to the table in the root `README.md`.
- On the console, a new version goes to its own slot in Payload Manager. The autoload changes only after it was tested by hand.

## Releases

PS5 Download Manager updates itself from this repository's latest release, and looks there for `PS5-Download-Manager.elf`.

- Only PS5 Download Manager uses `vX.Y.Z` tags and is marked as the latest release.
- Any other package uses a prefixed tag, such as `kstuff-v1.06`, and `gh release create --latest=false`.

## Merging from upstream

The upstream PS5 Download Manager has its files at the root: merge it with `git merge -X subtree=PS5-Download-Manager upstream/main`.
