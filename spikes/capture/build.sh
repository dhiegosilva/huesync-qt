#!/bin/sh
cd "$(dirname "$0")" && cc -O2 -o capture capture.c ext-image-capture-source-v1-protocol.c ext-image-copy-capture-v1-protocol.c ext-foreign-toplevel-list-v1-protocol.c $(pkg-config --cflags --libs wayland-client)
