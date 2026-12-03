# bluevisor/haiku

My own build of [Haiku](https://www.haiku-os.org): the nightly plus a stack of
personal patches, built for both x86_64 and arm64 from one branch.

| Branch / tag | What it is |
|---|---|
| `bluevisor` | the patch stack, one commit per change, on top of the newest hrev |
| `bv-hrevN` | the stack as it was rebased onto `hrevN` (one per update) |
| `hrevN` | upstream's tag, copied here |
| `master` | upstream's master |
| `ci` (this branch, default) | the workflows and scripts below, nothing else |

## How it stays current

- **Sync with upstream** (every Monday, or by hand from the Actions tab):
  rebases `bluevisor` onto the newest `hrevN` from review.haiku-os.org and
  tags `bv-hrevN`. A commit upstream already has drops out by itself. If a
  commit no longer applies, nothing is pushed and an issue says which commit
  and files.
- **Build x86_64** (started by the sync, or by hand with a tag): builds
  `haiku`, `haiku_devel` and `haiku_datatranslators` as package revision 2,
  so pkgman ranks them above the stock `hrevN-1`, and attaches them to the
  `bv-hrevN` release.
- **arm64** is built on the Mac (repo `haiku-arm64-bootstrap`,
  `scripts/container/build-haiku-system.sh`, which checks out `bv-hrevN`
  from here) and uploaded to the same release with `gh release upload`.

## Changing the stack

Work in a case-sensitive checkout (macOS: a Case-sensitive APFS disk image;
Haiku has files whose names differ only in case). Commit on `bluevisor`, keep
the base where it is, move the newest `bv-hrevN` tag to the new tip, push the
branch and the tag with `--force`, then run "Build x86_64" for that tag.

Workflows live only on this branch so the stack never carries them (a
rebase that touched workflow files could not be pushed with the Actions
token).
