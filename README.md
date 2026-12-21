# IOVideoDecode

A C library for hardware H.264 decoding on PowerPC Mac OS X. It finds a
compatible IOKit accelerator, manages the decoder session and copies each
frame into a caller-owned NV12 buffer.

Your parser supplies the picture parameters and Annex B slices. Version 1
supports progressive 8-bit 4:2:0 with short-term references.

## Build

```sh
make
build/probe
build/decode
```

The [probe](examples/probe.c) lists providers. The [decode example](examples/decode.c)
checks a red frame against its expected pixel values. Both need a compatible
driver. `make test` runs the conformance suite without hardware on macOS or Linux.

## Link

Include `<IOVideoDecode/IOVideoDecode.h>`. Copy `build/IOVideoDecode.framework`
into your app's `Contents/Frameworks` and link with `-Fbuild -framework IOVideoDecode`.
For a command-line tool, link the static library instead.

```sh
cc -std=c99 -Iinclude examples/probe.c build/libIOVideoDecode.a \
    -framework IOKit -framework CoreFoundation -o probe
```

Drivers implement the [v1 ABI](ABI.txt). The library also recognizes the
original RadeonNI `rdnv` interface. Tested on a Power Mac G5 running 10.5.8
with the 10.4u and 10.5 SDKs.
