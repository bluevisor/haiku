#!/bin/bash
# Build the pkgman repositories served by GitHub Pages, one per CPU:
#   site/<arch>/{repo.info,repo,repo.sha256,packages/*.hpkg}
# Each holds our haiku, haiku_devel and haiku_datatranslators from the newest
# bv-hrevN release that has them for that CPU. Everything else still comes
# from the stock Haiku repository, which the machine ranks below this one
# (its config gets priority=2; ours is 1, and pkgman prefers the lower
# number), so an update never swaps our system packages for stock ones.
#
# Needs ./haiku (any stack checkout) for the host package_repo tool.
# Env: GH_TOKEN, REPO (owner/name).
set -euxo pipefail
: "${GH_TOKEN:?}" "${REPO:?}"
OWNER=${REPO%/*}
NAME=${REPO#*/}
BASE=https://$OWNER.github.io/$NAME
TOP=$PWD

# host tools only: no cross compiler needed for package_repo
mkdir -p haiku/generated && cd haiku/generated
[ -f build/BuildConfig ] || ../configure --host-only
jam -q "<build>package_repo"
PR=$(find objects/linux -type f -name package_repo -perm -u+x | head -1)
export LD_LIBRARY_PATH=$PWD/objects/linux/lib
cd "$TOP"

rm -rf site && mkdir -p site
TAGS=$(gh release list -R "$REPO" --limit 50 --json tagName -q '.[].tagName' \
	| grep '^bv-hrev' | sort -t v -k3 -n -r)
for ARCH in x86_64 arm64; do
	TAG=
	for t in $TAGS; do
		n=$(gh release view "$t" -R "$REPO" --json assets \
			-q "[.assets[].name | select(endswith(\"-$ARCH.hpkg\"))] | length")
		[ "$n" -ge 3 ] && { TAG=$t; break; }
	done
	[ -n "$TAG" ] || { echo "no $ARCH release yet"; continue; }
	D=site/$ARCH
	mkdir -p "$D/packages"
	gh release download "$TAG" -R "$REPO" -D "$D/packages" -p "*-$ARCH.hpkg"
	# GitHub stores "~" in asset names as "."; pkgman asks for the real
	# file name (<name>-<version>-<arch>.hpkg), so put the "~" back
	for f in "$D"/packages/*.hpkg; do
		g=$(echo "$f" | sed 's/-r1\.\(alpha\|beta\)/-r1~\1/')
		[ "$f" = "$g" ] || mv "$f" "$g"
	done
	cat > "$D/repo.info" <<INFO
name Bluevisor
vendor "Haiku Project"
summary "Haiku system packages with the bluevisor patch stack ($TAG)"
priority 1
baseurl $BASE/$ARCH
identifier tag:$OWNER.github.io,2026:repositories/$NAME/$ARCH
architecture $ARCH
INFO
	(cd "$D" && "$TOP/haiku/generated/$PR" create -q repo.info packages/*.hpkg \
		&& sha256sum repo | cut -d' ' -f1 > repo.sha256)
	echo "$ARCH: $TAG" >> site/versions.txt
done
touch site/.nojekyll
cat > site/index.html <<HTML
<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>bluevisor Haiku packages</title>
<style>:root{color-scheme:light dark}body{font:15px/1.5 system-ui,sans-serif;max-width:720px;margin:32px auto;padding:0 16px}code{font-size:14px}</style>
</head><body>
<h1>bluevisor Haiku packages</h1>
<p>Haiku's system packages with my patch stack
(<a href="https://github.com/$REPO">$REPO</a>).</p>
<pre>$(cat site/versions.txt 2>/dev/null)</pre>
<p>On Haiku: <code>pkgman add-repo $BASE/\$(getarch)</code>, set
<code>priority=2</code> in the stock <code>Haiku</code> repository's config,
then <code>pkgman full-sync</code>.</p>
</body></html>
HTML
find site -maxdepth 3 | sort
