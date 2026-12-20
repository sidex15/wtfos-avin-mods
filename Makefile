NAME = $(shell cat ./control/control | grep Package | cut -d" " -f2)
ARCH = $(shell cat ./control/control | grep Architecture | cut -d" " -f2)
VERSION = $(shell cat ./control/control | grep Version | cut -d" " -f2)
IPK_NAME = "${NAME}_${VERSION}_${ARCH}.ipk"

# Any recent Android NDK, e.g. "make NDK=~/Android/Sdk/ndk/27.0.12077973".
# GitHub's runners have one and set ANDROID_NDK_LATEST_HOME.
NDK ?= $(firstword $(ANDROID_NDK_LATEST_HOME) $(ANDROID_NDK_HOME) $(ANDROID_NDK_ROOT))
NDK_BIN = $(NDK)/toolchains/llvm/prebuilt/*/bin
CLANG = $(firstword $(wildcard $(NDK_BIN)/clang $(NDK_BIN)/clang.exe))
CFLAGS = --target=armv7a-linux-androideabi21 -Os -s -Wall -Wextra -Werror -fvisibility=hidden

all:
	@test -n "$(CLANG)" || { echo "No Android NDK found, use: make NDK=/path/to/ndk"; exit 1; }

	rm -rf ipk
	mkdir -p ipk
	echo "2.0" > ipk/debian-binary
	cp -r data ipk/
	cp -r control ipk/

	mkdir -p ipk/data/opt/etc/preload.d
	"$(CLANG)" $(CFLAGS) -o ipk/data/opt/bin/avin-guard src/avin-guard.c
	"$(CLANG)" $(CFLAGS) -shared -fPIC -Wl,-soname,libavin_mods.so -o ipk/data/opt/etc/preload.d/libavin_mods.so src/rec-hook.c

	chmod +x ipk/control/postinst ipk/control/prerm
	chmod +x ipk/data/opt/bin/avin-mods.sh ipk/data/opt/bin/avin-guard ipk/data/opt/etc/preload.d/libavin_mods.so

	cd ipk/control && tar --owner=0 --group=0 -czvf ../control.tar.gz .
	cd ipk/data && tar --owner=0 --group=0 -czvf ../data.tar.gz .
	cd ipk/ && tar --owner=0 --group=0 -czvf "./${IPK_NAME}" ./control.tar.gz ./data.tar.gz ./debian-binary

clean:
	rm -rf ipk
