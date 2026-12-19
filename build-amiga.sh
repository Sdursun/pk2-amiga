#!/bin/sh
# Builds the AmigaOS 3 version in Docker. Arguments go to make,
# e.g. ./build-amiga.sh clean   or   ./build-amiga.sh dist
cd "$(dirname "$0")"
MSYS_NO_PATHCONV=1 docker run --rm -v "$(pwd -W 2>/dev/null || pwd):/w" -w /w \
	sacredbanana/amiga-compiler:m68k-amigaos \
	make -f Makefile.amiga -j8 "$@"
