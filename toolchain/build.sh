#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Bradley Hawthorne
#
# The FDPIC cross toolchain, arm-uclinuxfdpiceabi: binutils, GCC (C only), the Linux UAPI headers and uClibc-ng,
# each from its release archive, checked by sha256 before it is used.
#
#   toolchain/build.sh [PREFIX]
#   toolchain/build.sh --paths [PREFIX]     check and print the paths it would use; fetch and build nothing
#
# PREFIX defaults to $P2NUX_BUILD/toolchain ($P2NUX_BUILD defaults to ~/p2linux-build). Sources are cached in
# $P2NUX_BUILD/sources and built in $P2NUX_BUILD/toolchain-build, which is emptied first. The tools are then
# PREFIX/bin/arm-uclinuxfdpiceabi-*, the prefix the build tools take as CROSS_COMPILE. Every path is made absolute
# and checked before anything is fetched or removed: none may be the repository or inside it, and PREFIX may not
# hold the sources or the work directory, nor lie inside either.
#
# The stages and their options follow jserv/cortexm-linux's build.sh at commit ca26c0a, which built the toolchain
# this project was first pinned on, and this recipe must keep building the same code (docs/toolchain.md). Its four
# inputs that are not release archives (a binutils revert, the uClibc-ng configuration and two uClibc-ng loader
# patches) are fetched from that commit and checked like the archives: other people's work is an input pinned by
# hash, never a copy in this tree.
set -euo pipefail
# One collation everywhere. uClibc-ng lists its sources with make's $(wildcard), which glob sorts by LC_COLLATE, and
# libc.a's member order, and so every static program's layout, follows it: built under en_US.UTF-8, 19 of the
# reference's programs linked in another order than under C (measured 2026-11-02; with C they rebuild byte for byte).
export LC_ALL=C

TARGET=arm-uclinuxfdpiceabi
BINUTILS=binutils-2.46.0
GCC=gcc-16.1.0
LINUX=linux-7.0
UCLIBC=uClibc-ng-1.0.57

PATHS_ONLY=
if [ "${1:-}" = --paths ]; then PATHS_ONLY=1; shift; fi
HERE=$(cd "$(dirname "$0")" && pwd -P)
REPO=$(dirname "$HERE")
BUILD=$(realpath -m "${P2NUX_BUILD:-$HOME/p2linux-build}")
PREFIX=$(realpath -m "${1:-$BUILD/toolchain}")
SOURCES=$BUILD/sources
WORK=$BUILD/toolchain-build
JOBS=${JOBS:-$(nproc)}

JSERV=https://raw.githubusercontent.com/jserv/cortexm-linux/ca26c0a
J_REVERT=cortexm-linux-ca26c0a-binutils-thumb-only-stubs.patch
J_CONFIG=cortexm-linux-ca26c0a-uClibc-ng-1.0.57.config
J_LDSO1=cortexm-linux-ca26c0a-uclibc-ldso-fdpic-1.patch
J_LDSO2=cortexm-linux-ca26c0a-uclibc-ldso-fdpic-2.patch

# name, url, sha256
ARCHIVES="
$BINUTILS.tar.xz https://ftp.gnu.org/gnu/binutils/$BINUTILS.tar.xz d75a94f4d73e7a4086f7513e67e439e8fcdcbb726ffe63f4661744e6256b2cf2
$GCC.tar.xz https://ftp.gnu.org/gnu/gcc/$GCC/$GCC.tar.xz 50efb4d94c3397aff3b0d61a5abd748b4dd31d9d3f2ab7be05b171d36a510f79
$LINUX.tar.xz https://cdn.kernel.org/pub/linux/kernel/v7.x/$LINUX.tar.xz bb7f6d80b387c757b7d14bb93028fcb90f793c5c0d367736ee815a100b3891f0
$UCLIBC.tar.gz https://github.com/wbx-github/uclibc-ng/archive/refs/tags/v1.0.57.tar.gz f49704e0affc75fde9ee4e870c20e53c1d807eca2a4683377b359b8361e84312
$J_REVERT $JSERV/patches/0001-arm-Do-not-insert-stubs-needing-Arm-code-on-Thumb-on.patch e5a78eee9bb9f33f88eed5db7e9c291878efc9bc49135bcebb6b887990606752
$J_CONFIG $JSERV/configs/uClibc-ng-1.0.57-cortexm-fdpic.config 00cea97b93965abaa9ceb0a2643bfff18456979b90d99d836699cd0846743cba
$J_LDSO1 $JSERV/patches/0021-ldso-arm-fdpic-relocation-descriptor-allocator-and-xip-policy.patch 77e385d686bd687ffd3898aae15d1cab703ce712426b1a19cbe4a9ba717bb8fe
$J_LDSO2 $JSERV/patches/0022-ldso-arm-fdpic-xip-fallback-and-wraparound-fix.patch ae00fc26df2a8180856d84f279a77f0a6ad6f51c9794fadf3977d18852094b5e
"

say() { echo "toolchain: $*"; }

fetch() {
	local name=$1 url=$2 sha=$3
	if [ ! -f "$SOURCES/$name" ]; then
		say "fetching $name"
		curl -fL --retry 3 -o "$SOURCES/$name.part" "$url"
		mv "$SOURCES/$name.part" "$SOURCES/$name"
	fi
	echo "$sha  $SOURCES/$name" | sha256sum -c --quiet - || { say "$name: sha256 differs from the recipe"; exit 1; }
}

# within A B: A is B or lies inside it
within() { [ "$2" = / ] && return 0; case "$1/" in "$2"/*) return 0;; esac; return 1; }
for v in BUILD PREFIX SOURCES WORK; do
	if within "${!v}" "$REPO" || within "$REPO" "${!v}"; then
		say "refusing: $v (${!v}) is the repository, inside it, or holds it; builds live outside it"; exit 1
	fi
done
for v in SOURCES WORK; do
	if within "$PREFIX" "${!v}" || within "${!v}" "$PREFIX"; then
		say "refusing: PREFIX ($PREFIX) and $v (${!v}) overlap"; exit 1
	fi
done
if [ -n "$PATHS_ONLY" ]; then printf 'BUILD=%s\nPREFIX=%s\nSOURCES=%s\nWORK=%s\n' "$BUILD" "$PREFIX" "$SOURCES" "$WORK"; exit 0; fi
mkdir -p "$SOURCES"
while read -r name url sha; do [ -n "$name" ] && fetch "$name" "$url" "$sha"; done <<<"$ARCHIVES"
rm -rf "$WORK" && mkdir -p "$WORK" "$PREFIX"
export PATH="$PREFIX/bin:$PATH"
cd "$WORK"

say "binutils"
tar -xJf "$SOURCES/$BINUTILS.tar.xz"
# 2.46 carries upstream's "arm: Do not insert stubs needing Arm code on Thumb-only" (binutils-gdb 31ed3a9d6914,
# 2024-06-19), and cortexm-linux reverts it, with its hunks rebased onto 2.46: the pinned Images were linked that way
patch -d $BINUTILS -p1 -R -s <"$SOURCES/$J_REVERT"
(cd $BINUTILS && ./configure --target=$TARGET --prefix="$PREFIX" && make -j"$JOBS" && make install) >binutils.log 2>&1

say "gcc"
tar -xJf "$SOURCES/$GCC.tar.xz"
# GMP, MPFR, MPC and ISL at the versions this GCC names, checked against the sha512 sums it ships
(cd $GCC && contrib/download_prerequisites) >gcc-prerequisites.log 2>&1
mkdir $GCC/$TARGET
(cd $GCC/$TARGET && ../configure --target=$TARGET --prefix="$PREFIX" \
	--disable-multilib --disable-shared --disable-libssp --disable-threads --disable-libmudflap \
	--disable-libgomp --disable-libatomic --disable-libsanitizer --disable-libquadmath --disable-libmpx \
	--without-headers --with-system-zlib --with-arch=armv7e-m --with-mode=thumb --with-float=soft \
	--enable-languages=c && make -j"$JOBS" && make install) >gcc.log 2>&1

say "linux headers"
tar -xJf "$SOURCES/$LINUX.tar.xz"
(cd $LINUX && make ARCH=arm defconfig && make ARCH=arm headers_install) >headers.log 2>&1
mkdir -p "$PREFIX/$TARGET"
rm -rf "$PREFIX/$TARGET/include"
cp -a $LINUX/usr/include "$PREFIX/$TARGET/"

say "uclibc-ng"
tar -xzf "$SOURCES/$UCLIBC.tar.gz"
mv uclibc-ng-1.0.57 $UCLIBC
# cortexm-linux's FDPIC loader patches: libdl, and the loader headers libc's static start-up includes
patch -d $UCLIBC -p1 -s <"$SOURCES/$J_LDSO1"
patch -d $UCLIBC -p1 -s <"$SOURCES/$J_LDSO2"
sed -e "s|^KERNEL_HEADERS=.*|KERNEL_HEADERS=\"$PREFIX/$TARGET/include\"|" \
	-e 's|^RUNTIME_PREFIX=.*|RUNTIME_PREFIX="/"|' -e 's|^DEVEL_PREFIX=.*|DEVEL_PREFIX="/"|' \
	"$SOURCES/$J_CONFIG" >$UCLIBC/.config
(cd $UCLIBC && make oldconfig CROSS=$TARGET- TARGET_ARCH=arm </dev/null &&
	make -j"$JOBS" install CROSS=$TARGET- TARGET_ARCH=arm DESTDIR="$PREFIX/$TARGET") >uclibc.log 2>&1

say "done: $("$PREFIX/bin/$TARGET-gcc" --version | head -1); $("$PREFIX/bin/$TARGET-ld" --version | head -1)"
say "CROSS_COMPILE=$PREFIX/bin/$TARGET-"
