#!/bin/sh
# Builds dist/AppResizer.exe with MinGW-w64.
#   Ubuntu/Debian:  sudo apt install gcc-mingw-w64-x86-64
#   Windows:        MSYS2 "UCRT64" shell, pacman -S mingw-w64-ucrt-x86_64-gcc  (then: CC=gcc WINDRES=windres sh build.sh)
# The version comes from the VERSION file.
set -e
cd "$(dirname "$0")"
CC=${CC:-x86_64-w64-mingw32-gcc}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
VER=$(tr -d ' \r\n' < VERSION)
MAJ=$(echo "$VER" | cut -d. -f1); MIN=$(echo "$VER" | cut -d. -f2); PAT=$(echo "$VER" | cut -d. -f3)
cat > src/version.h <<H
#define APP_VERSION_A "$VER"
#define VER_MAJOR $MAJ
#define VER_MINOR $MIN
#define VER_PATCH $PAT
H
mkdir -p dist
$WINDRES -I src src/app_resizer.rc -O coff -o src/app_resizer_res.o
$CC -std=c11 -O2 -s -Wall -Wextra -Wno-missing-field-initializers -Wno-cast-function-type \
  -municode -mwindows -static -Isrc src/app_resizer.c src/app_resizer_res.o -o dist/AppResizer.exe \
  -lcomctl32 -luxtheme -lshell32 -lgdi32 -luser32 -ladvapi32 -lwinhttp -lbcrypt
rm -f src/app_resizer_res.o
echo "Built dist/AppResizer.exe (version $VER)"
