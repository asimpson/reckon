#!/bin/sh
# Builds libqalculate and its dependencies as static libraries in ./deps, for a
# Reckon.app that runs on Macs without Homebrew. Homebrew's own build only runs
# on the macOS version it was made for, and reads its units from /opt/homebrew.
set -eu
export MACOSX_DEPLOYMENT_TARGET=14.0
prefix=$PWD/deps
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig" CPPFLAGS="-I$prefix/include" LDFLAGS="-L$prefix/lib"
mkdir -p "$prefix/src"

build() { # url sha256 configure-flags...
	url=$1 sha=$2 file=$prefix/src/${1##*/}
	shift 2
	curl -fsSL --retry 3 --max-time 300 -o "$file" "$url"
	echo "$sha  $file" | shasum -a 256 -c -
	tar -xf "$file" -C "$prefix/src"
	(cd "${file%.tar.*}" && ./configure --prefix="$prefix" --disable-shared --enable-static "$@" && make -j"$(sysctl -n hw.ncpu)" && make install)
}

build https://gmplib.org/download/gmp/gmp-6.3.0.tar.bz2 ac28211a7cfb609bae2e2c8d6058d66c8fe96434f740cf6fe2e47b000d1c20cb
build https://www.mpfr.org/mpfr-4.2.2/mpfr-4.2.2.tar.xz b67ba0383ef7e8a8563734e2e889ef5ec3c3b898a01d00fa0a6869ad81c6ce01 --with-gmp="$prefix"
build https://github.com/Qalculate/libqalculate/releases/download/v5.13.2/libqalculate-5.13.2.tar.gz 81af6c54018d5cbc9ce4df5a82c3ffb7b195193d72dcabb904f522b69936f3e6 \
	--enable-compiled-definitions --disable-nls --without-icu --disable-textport
