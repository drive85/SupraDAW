#!/bin/sh
set -e
cd "$(dirname "$0")"
PKGS="gtk+-3.0 libpipewire-0.3"
cc $(pkg-config --cflags $PKGS) -D_GNU_SOURCE -std=c11 -O2 -Wall -Wextra \
  -o supra-daw daw.c engine.c $(pkg-config --libs $PKGS) -lm -pthread
install -m 755 supra-daw ~/.local/bin/supra-daw
install -d ~/.local/share/applications ~/.local/share/supra-daw/drums
install -m 644 supra-daw.desktop ~/.local/share/applications/supra-daw.desktop
install -m 644 samples/*.wav samples/LICENSE.md ~/.local/share/supra-daw/drums/
printf 'installed ~/.local/bin/supra-daw and factory drum samples\n'
