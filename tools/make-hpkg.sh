#!/bin/sh
# make-hpkg.sh - turn dist/<arch>/rweather into an installable package.
#
#   tools/make-hpkg.sh x86_gcc2     # or x86_64, arm64; default: this machine
#
# Build dist/<arch>/rweather first, with tools/cross-build.sh <arch> (or
# `make` on Haiku and copy it there). On RenkuOS/Haiku the system's package
# tool is used; anywhere else the Linux build of it in the arm64 RenkuOS build
# tree inside a local Docker container. The package only holds files, so
# either can make the package of any architecture.
#
# The x86_gcc2 package keeps the plain name rweather (no _x86 suffix): the
# binary is a gcc2 Deskbar add-on built with the hybrid's primary compiler.
# The user runs `rweather` once to add the tray item.
#
# Writes dist/rweather-<version>-<revision>-<arch>.hpkg.
#
#   REVISION   package revision (default 1)
#   PACKAGER   packager field (default "RENKU <renku@localhost>")
#   VENDOR     vendor field (default "RENKU")
#   ARM64_CONTAINER, ARM64_GENERATED   for the Docker route (default
#              haiku-builder, /root/renku-arm64-work/generated.arm64)
set -eu

VERSION=1.2.0
REVISION=${REVISION:-1}
ARM64_CONTAINER=${ARM64_CONTAINER:-haiku-builder}
ARM64_GENERATED=${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}

die() { echo "error: $*" >&2; exit 1; }

here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ "$(uname -s)" = Haiku ]; then
	native=1
else
	native=0
	docker exec "$ARM64_CONTAINER" true 2>/dev/null \
		|| die "not on RenkuOS/Haiku, and container $ARM64_CONTAINER is not running"
fi

if [ $# -ge 1 ]; then
	arch=$1
else
	[ $native = 1 ] || die "pass the architecture: x86_gcc2, x86_64 or arm64"
	arch=$(getarch)
fi
case $arch in
	arm64|x86_64|x86_gcc2) ;;
	*) die "unknown architecture $arch: x86_gcc2, x86_64 or arm64" ;;
esac

name=rweather
dist=$here/dist/$arch
[ -f "$dist/rweather" ] || die "missing $dist/rweather (run tools/cross-build.sh $arch)"

stage=$here/dist/.stage-$arch
rm -rf "$stage"
mkdir -p "$stage/bin" "$stage/documentation/packages/$name"
install -m 0755 "$dist/rweather" "$stage/bin/rweather"
cp "$here"/README*.md "$here/LICENSE" "$stage/documentation/packages/$name/"
chmod 0644 "$stage/documentation/packages/$name"/*

cat > "$stage/.PackageInfo" <<INFO
name		$name
version		$VERSION-$REVISION
architecture	$arch
summary		"Deskbar tray weather"
description	"R Weather shows the current weather and temperature in the Deskbar tray, next to the clock, from Open-Meteo. Click it for the details (feels like, humidity, wind) and a short forecast, to refresh, to change the place or to switch between Celsius and Fahrenheit. The last forecast is kept on disk: it is shown at once when the item starts and, marked with its age, whenever the network is unreachable. The menu also has a graph of the next 24 hours (temperature and chance of precipitation). In South Korea, weather warnings of the Korea Meteorological Administration for the place put a mark on the tray icon, are listed in the menu and are announced with a notification. On battery power it refreshes every hour instead of every 15 minutes. Run rweather once to add the tray item and rweather --remove to take it away; rweather --print prints the weather in a terminal. Weather data by Open-Meteo.com (CC BY 4.0); weather alerts by the Korea Meteorological Administration."
packager	"${PACKAGER:-RENKU <renku@localhost>}"
vendor		"${VENDOR:-RENKU}"
copyrights {
	"2026 rainygirl"
}
licenses {
	"MIT"
}
urls {
	"https://github.com/rainygirl/renkuos-rweather"
}
provides {
	$name = $VERSION
	cmd:rweather = $VERSION
}
requires {
	haiku
}
INFO

out=$here/dist/$name-$VERSION-$REVISION-$arch.hpkg
rm -f "$out"
if [ $native = 1 ]; then
	(cd "$stage" && package create -q "$out")
	package list "$out"
else
	remote=/tmp/rweather-hpkg.$$
	docker exec "$ARM64_CONTAINER" mkdir -p "$remote/root"
	COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -cf - -C "$stage" . \
		| docker exec -i "$ARM64_CONTAINER" tar xf - --no-same-owner -C "$remote/root"
	# The Linux build of `package` reads file attributes from its build
	# tree's attribute emulation, <generated>/attributes/<inode>/, which
	# keeps the attributes of deleted files: a staged file that gets a reused
	# inode would carry another file's type, signature or icon into the
	# package (1.1.0-1 had another package's SYS:PACKAGE attributes on its
	# documentation folder). So the tool runs with a private copy of its
	# libraries whose emulation uses an empty directory of this run: the
	# package carries no file attributes, and the shared database is neither
	# read nor changed. The path in the library is replaced by one of the
	# same length.
	docker exec -i "$ARM64_CONTAINER" sh -s "$ARM64_GENERATED/objects/linux/lib" "$remote" <<'EOS'
set -e
mkdir -p "$2/lib" && cp "$1"/*.so "$2/lib/"
old=$(grep -ao '/[[:alnum:]/._-]*/attributes' "$2/lib/libroot_build.so" | head -1)
new="$2/a"; while [ ${#new} -lt ${#old} ]; do new="${new}a"; done
[ -n "$old" ] && [ ${#new} -eq ${#old} ] || { echo "cannot redirect $old" >&2; exit 1; }
OLD=$old NEW=$new perl -0777 -pi -e 's/\Q$ENV{OLD}\E\0/$ENV{NEW}\0/' "$2/lib/libroot_build.so"
grep -q "$new" "$2/lib/libroot_build.so" && mkdir "$new"
EOS
	# arm64 packages are zlib-compressed: the arm64 kernel once had trouble
	# with zstd heaps. The others keep the tool's default (zstd).
	compression=
	[ "$arch" = arm64 ] && compression="-z zlib"
	docker exec "$ARM64_CONTAINER" sh -c "
		set -e
		export LD_LIBRARY_PATH=$remote/lib
		P=$ARM64_GENERATED/objects/linux/arm64/release/tools/package/package
		cd '$remote/root' && \$P create -q $compression ../pkg.hpkg && \$P list ../pkg.hpkg
		if \$P list -a ../pkg.hpkg | grep -q '^ *<'; then
			echo 'the package has file attributes:' >&2
			\$P list -a ../pkg.hpkg | grep -B1 '^ *<' >&2; exit 1
		fi"
	docker cp "$ARM64_CONTAINER:$remote/pkg.hpkg" "$out"
	docker exec "$ARM64_CONTAINER" rm -rf "$remote"
fi
rm -rf "$stage"
echo "$out"
