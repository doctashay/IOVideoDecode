# IOVideoDecode

A C library for hardware H.264 decoding on PowerPC Mac OS X. It finds a
compatible IOKit accelerator, manages the session and returns NV12 frames.
Your parser supplies picture parameters and Annex B slices. Version 1
supports progressive 8-bit 4:2:0 with short-term references.

## Build and test

```sh
make
build/iovdinfo
build/iovdinfo --self-test
```

The default report lists driver capabilities without opening a decode
session. The self-test decodes a [128×96 red frame](examples/red_frame.h)
and checks every byte. Both commands exit 1 if no usable decoder is found.
Use `--version` or `--help` without a GPU.

`make test` runs hardware-independent checks on macOS or Linux.
`make check` also runs the native examples and hardware self-test.

## Install and link

```sh
make install PREFIX=/usr/local
cc -std=c99 examples/probe.c $(pkg-config --cflags --libs iovideodecode) -o probe
```

Packages can set `DESTDIR` for staging. The install includes headers, a
versioned dylib, a static archive, `iovdinfo` and the framework under
`$PREFIX/Library/Frameworks`. For a private prefix, add `$PREFIX/lib/pkgconfig`
to `PKG_CONFIG_PATH`.

For app bundles, copy `build/IOVideoDecode.framework` to `Contents/Frameworks`
and link with `-Fbuild -framework IOVideoDecode`.

Include `<IOVideoDecode/IOVideoDecode.h>`. Compare `iovd_api_version()` with
`IOVD_API_VERSION` for compatibility. `iovd_library_version()` returns the
library release. The [probe](examples/probe.c) demonstrates enumeration.

Drivers implement the [v1 ABI](ABI.txt). The library also recognizes
RadeonNI's original `rdnv` interface. Tested on a Power Mac G5 with
Mac OS X 10.5.8, using the 10.4u and 10.5 SDKs.
