#!/bin/sh
# Cross-compile rweather on a workstation with Docker, producing
# dist/<arch>/rweather with its resources (signature, flags, version, icon)
# attached:
#
#   tools/cross-build.sh x86_gcc2   gcc 2.95, the primary compiler of the
#                                   32-bit hybrid (container vaio-p-builder):
#                                   Deskbar there is a gcc2 program and loads
#                                   only gcc2 add-ons
#   tools/cross-build.sh x86_64     haiku/cross-compiler:x86_64-r1beta4 image
#   tools/cross-build.sh arm64      container with a Haiku arm64 build tree
#   tools/cross-build.sh all
#
#   ARM64_CONTAINER   default haiku-builder
#   ARM64_GENERATED   default /root/renku-arm64-work/generated.arm64
#   X86_CONTAINER     default vaio-p-builder
#   X86_GENERATED     default /vaio-p/work/generated.x86_gcc2h
#   X86_SOURCE        default /vaio-p/work/renku (Haiku source tree, for gcc2's headers)
#
# rc and xres come from the arm64 tree's host tools, which handle any ELF.
set -e

HERE="$(cd "$(dirname "$0")/.." && pwd)"
ARM64_CONTAINER="${ARM64_CONTAINER:-haiku-builder}"
ARM64_GENERATED="${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}"
X86_CONTAINER="${X86_CONTAINER:-vaio-p-builder}"
X86_GENERATED="${X86_GENERATED:-/vaio-p/work/generated.x86_gcc2h}"
X86_SOURCE="${X86_SOURCE:-/vaio-p/work/renku}"
FLAGS="-Wall -Wno-multichar -O2 -o rweather rweather.cpp -lbe -lbnetapi -lnetwork -Xlinker -soname=_APP_"

require_container()
{
	docker exec "$1" true 2>/dev/null \
		|| { echo "container '$1' is not running" >&2; exit 1; }
}

source_tar()
{
	( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - rweather.cpp )
}

attach_resources()
{
	OUT="$1"
	require_container "$ARM64_CONTAINER"
	( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - rweather.rdef -C "$OUT" rweather ) \
		| docker exec -i "$ARM64_CONTAINER" sh -c "
			set -e
			W=/tmp/rweather-res-\$\$; mkdir -p \$W && cd \$W && tar xf -
			T=$ARM64_GENERATED/objects/linux/arm64/release/tools
			RC=\$T/rc/rc; [ -x \$RC ] || RC=\$T/rc
			export LD_LIBRARY_PATH=$ARM64_GENERATED/objects/linux/lib
			\$RC -o rweather.rsrc rweather.rdef >&2
			\$T/xres -o rweather rweather.rsrc >&2
			tar cf - rweather; cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	chmod +x "$OUT/rweather"
}

build()
{
	ARCH="$1"
	OUT="$HERE/dist/$ARCH"
	mkdir -p "$OUT"
	rm -f "$OUT/rweather"
	case "$ARCH" in
	x86_gcc2)
		# Flags as jam uses them for the hybrid's own gcc2 programs.
		require_container "$X86_CONTAINER"
		G="$X86_GENERATED"
		H="$X86_SOURCE"
		source_tar | docker exec -i "$X86_CONTAINER" sh -c "
			set -e
			W=/tmp/rweather-cross-\$\$; mkdir -p \$W && cd \$W && tar xf -
			CROSS=$G/cross-tools-x86_gcc2
			GCCLIB=\$(ls -d \$CROSS/lib/gcc-lib/i586-pc-haiku/2.95.3-*)
			O=$G/objects/haiku/x86_gcc2/release
			LIB=$G/objects/haiku/x86_gcc2/packaging/packages_build/regular/hpkg_-haiku.hpkg/contents/lib
			SYSLIBS=\$(ls -d $G/build_packages/gcc_syslibs_devel-*/develop/lib | head -1)
			INC=\"-I$H/headers/cpp -I$H/headers/glibc -I$H/headers/posix
				-I$H/headers/build/gcc-2.95.3 -I$H/headers -I$H/headers/os
				-I$H/headers/config\"
			for d in app device drivers interface kernel locale net storage support; do
				INC=\"\$INC -I$H/headers/os/\$d\"
			done
			\$CROSS/bin/i586-pc-haiku-g++ -c rweather.cpp -Wall -Wno-multichar -O2 \
				-march=pentium -nostdinc -DARCH_x86 \$INC -o rweather.o >&2
			\$CROSS/bin/i586-pc-haiku-g++ -nostdlib -Xlinker --no-undefined \
				-Xlinker -soname=_APP_ -o rweather \
				\$O/system/glue/arch/x86/crti.o \$GCCLIB/crtbegin.o \
				\$O/system/glue/start_dyn.o \$O/system/glue/init_term_dyn.o \
				rweather.o \$LIB/libbe.so \$LIB/libbnetapi.so \$LIB/libnetwork.so \
				\$LIB/libroot.so \$LIB/libstdc++.r4.so \
				\$SYSLIBS/libgcc.a \$GCCLIB/crtend.o \$O/system/glue/arch/x86/crtn.o >&2
			tar cf - rweather; cd /; rm -rf \$W" \
			| tar xf - -C "$OUT"
		;;
	x86_64)
		source_tar \
			| docker run --rm -i --platform linux/amd64 haiku/cross-compiler:x86_64-r1beta4 \
				sh -c "mkdir -p /work && cd /work && tar xf - && x86_64-unknown-haiku-g++ $FLAGS >&2 && tar cf - rweather" \
			| tar xf - -C "$OUT"
		;;
	arm64)
		require_container "$ARM64_CONTAINER"
		GEN="$ARM64_GENERATED"
		P="$GEN/objects/haiku/arm64/packaging/packages_build/minimum"
		source_tar \
			| docker exec -i "$ARM64_CONTAINER" sh -c "
				set -e
				W=/tmp/rweather-cross-\$\$
				mkdir -p \$W/sysroot/boot/system \$W/lib && cd \$W && tar xf -
				ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop \$W/sysroot/boot/system/develop
				SYSLIBS=\$(ls -d $GEN/build_packages/gcc_syslibs-*-arm64/lib | head -1)
				ln -sfn \$SYSLIBS/libstdc++.so.6 \$W/lib/libstdc++.so
				ln -sfn \$SYSLIBS/libgcc_s.so.1 \$W/lib/libgcc_s.so
				$GEN/cross-tools-arm64/bin/aarch64-unknown-haiku-g++ --sysroot=\$W/sysroot \
					-L$P/hpkg_-haiku.hpkg/contents/lib -L\$W/lib $FLAGS >&2
				tar cf - rweather; cd /; rm -rf \$W" \
			| tar xf - -C "$OUT"
		;;
	*)
		echo "usage: $0 x86_gcc2|x86_64|arm64|all" >&2
		exit 1
		;;
	esac
	attach_resources "$OUT"
	file "$OUT/rweather"
}

if [ "$1" = all ]; then
	for a in x86_gcc2 x86_64 arm64; do
		build $a
	done
else
	build "$1"
fi
