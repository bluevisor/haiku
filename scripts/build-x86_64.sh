#!/bin/bash
# Build the haiku, haiku_devel and haiku_datatranslators packages for x86_64
# from a stack tag, as package revision REV (default 2; the workflow picks the next one), into ./out.
#
#   scripts/build-x86_64.sh bv-hrev60531 [REV]
#
# Expects ./haiku (the tag checked out) and ./buildtools next to each other.
# Cross tools are built once into haiku/generated.x86_64/cross-tools-x86_64
# and reused when that folder already holds them (the workflow caches it).
set -euxo pipefail
TAG=$1
REV=${2:-2}
N=${TAG#bv-hrev}
J=-j$(nproc)
TOP=$PWD

if ! command -v jam >/dev/null; then
	(cd buildtools/jam && make -s && sudo ./jam0 install)
fi

mkdir -p haiku/generated.x86_64 && cd haiku/generated.x86_64
CT=$PWD/cross-tools-x86_64
if [ -x "$CT/bin/x86_64-unknown-haiku-gcc" ]; then
	../configure --distro-compatibility official \
		--cross-tools-prefix "$CT/bin/x86_64-unknown-haiku-"
else
	../configure --distro-compatibility official \
		--cross-tools-source "$TOP/buildtools" --build-cross-tools x86_64 $J
fi

# a fresh tree has no build/haiku-revision; jam writes it from HAIKU_REVISION.
# HAIKU_BUILD_FEATURE_SSL: Haiku turns OpenSSL on only when an image adds the
# openssl3 package; built on their own, the packages get a network kit with
# no HTTPS (pkgman fails "Operation not supported").
jam -q $J -sHAIKU_REVISION=hrev$N -sHAIKU_PACKAGE_REVISION=$REV \
	-sHAIKU_BUILD_FEATURE_SSL=1 \
	haiku.hpkg haiku_devel.hpkg haiku_datatranslators.hpkg

NETAPI=$(find objects/haiku/x86_64 -name libbnetapi.so -type f | head -1)
if ! readelf -d "$NETAPI" | grep -q 'libssl\.so'; then
	echo "error: $NETAPI is built without OpenSSL" >&2
	exit 1
fi

mkdir -p "$TOP/out"
for p in haiku haiku_devel haiku_datatranslators; do
	cp objects/haiku/x86_64/packaging/packages/$p.hpkg \
		"$TOP/out/$p-r1~beta6_hrev$N-$REV-x86_64.hpkg"
done
ls -la "$TOP/out"
