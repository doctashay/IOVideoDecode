# libvideoaccel

A C library for hardware H.264 decoding on PowerPC Mac OS X. It accepts
compressed access units or pre-parsed pictures and returns CPU or GPU frames.
An optional build adds software decoding for three legacy codecs.

The library keeps the existing `iovd_` C symbols and driver ABI. Rebuild
clients with `<libvideoaccel/videoaccel.h>` and `pkg-config libvideoaccel`.

## Build and test

```sh
make
build/videoaccel-info
build/videoaccel-info --self-test
```

The default report lists driver capabilities without opening a decode
session. The self-test checks a [128x96 red frame](examples/red_frame.h)
in each output layout. Both commands exit 1 if no usable decoder is found.
Use `--version` or `--help` without a GPU.

`make test` runs hardware-independent checks on macOS or Linux.
`make check` also runs the native examples and hardware self-test.

## Compressed packets (1.4)

Applications can now pass one demuxed access unit at a time. The native
H.264 parser handles SPS/PPS, reference marking, picture order, scaling
lists, cropping and VUI color information. It is adapted from RadeonNI's
MIT-licensed rdnvd parser. Use avcC extradata for length-prefixed packets
or Annex B parameter sets for a start-code stream. When parameter sets are
in-band, pass NULL and zero for the extradata. The first picture must be an IDR.

```c
iovd_video *video;
int rc = iovd_video_open(IOVD_CODEC_H264, extra, extra_bytes, &video);
if (rc)
    return rc;

for (;;) {
    int more = read_access_unit(&data, &bytes, &pts);
    rc = more ? iovd_video_send(video, data, bytes, pts) : iovd_video_drain(video);
    if (rc)
        break;
    iovd_surface *frame;
    while ((rc = iovd_video_receive(video, &frame)) == IOVD_OK) {
        struct iovd_view visible;
        iovd_surface_view(frame, &visible);
        present_nv12(&visible, iovd_surface_info_get(frame)->pts);
        iovd_surface_release(frame);
    }
    if (rc != IOVD_AGAIN || !more)
        break;
}
iovd_video_close(video);
return rc == IOVD_END ? IOVD_OK : rc;
```

The output queue returns CPU surfaces in display order. Drain available
output before sending the next packet. If send returns `IOVD_AGAIN`,
receive the pending frames and retry the same packet. PTS units are opaque.
Packets are limited to 16 MiB before driver upload limits. On seek, call
`iovd_video_flush` to discard pending frames and retain the current parameter
sets. Close and reopen when switching to another track. Calls are serialized.

For H.264, applications that schedule presentation themselves can use
`iovd_video_decode_gpu` in decode order and immediately import the result into
an OpenGL texture pool. Release the surface after import. On `IOVD_IN_USE`
release the previous surface and retry. The pool lets display scheduling
retain textures without pinning the decoder. `iovd_video_decode_into` writes
directly to caller-owned coded-size planes in decode order. Choose one
output method per video instance between flushes. See tests/gl.c and
tests/packets.c for complete examples.

### Codec limits

The v1 driver ABI accepts progressive 8-bit H.264 4:2:0 with short-term
references. Use `videoaccel-info --codecs` to see driver support and optional software
decoders separately. Its theoretical rows follow the
[X.Org UVD table](https://www.x.org/RadeonFeature/) and never enable a decoder.
The 1.4 hardware backend submits H.264 only. RadeonNI's experimental
MPEG-2, MPEG-4 Part 2 and VC-1 interfaces are separate from this release.
The UVD 6.x and 7.x HEVC, 10-bit and JPEG entries are planning information only.

The default build has no dependency on FFmpeg. Use `make SOFTWARE=1` for
optional libavcodec decoding of MPEG-2, MPEG-4 Part 2 and VC-1 with even-sized
8-bit 4:2:0 output. This build uses build-software. Use the same option
when installing. Check `iovd_software_codecs()` at runtime. The software
backend never handles H.264. Build the FFmpeg +videoaccel dependency with the
default library to avoid a circular package dependency.

`make SOFTWARE=1 packets` builds a demuxing test using libavformat.
Run `build-software/packets clip.mp4 > visible.nv12` and compare against
an NV12 reference in display order. The test logs PTS, visible dimensions,
range and matrix on standard error.

## Streams and presentation (1.3)

Use a stream for automatic reconfiguration. The parser supplies a zero-initialized
`iovd_sample` with the current SPS configuration, picture parameters, packet,
crop margins and color metadata. The library selects an accelerator on the first
IDR. With `IOVD_AUTO`, create the stream or queue with the rendering context
current. The library tries GPU output when available, then native CPU output,
then legacy CPU output. It checks stream limits and skips busy devices.
Both storage modes use hardware decoding. Software fallback belongs to the player.

```c
iovd_stream *stream;
int rc = iovd_stream_create(IOVD_AUTO, &stream);
if (rc)
    return rc;

/* Repeat with the current configuration and metadata for each picture. */
iovd_surface *surface;
rc = iovd_stream_decode(stream, &sample, &surface);
if (!rc) {
    struct iovd_view view;
    iovd_surface_view(surface, &view);
    present(surface, &view);
    rc = iovd_surface_release(surface);
}
iovd_stream_close(stream);
return rc;
```

A changed configuration requires an IDR without references. On
`IOVD_NEED_IDR`, skip to the next IDR. On `IOVD_IN_USE`, release the previous
GPU surface before retrying. Metadata-only changes take effect per picture.
`iovd_stream_decode_into` preserves coded dimensions for clients such as
FFmpeg that handle cropping and color in their own frame structures.

### Crop and color

Crop margins are even counts of luma pixels. For 1920x1088 with eight hidden
rows, set `metadata.bottom = 8`. The coded data and dimensions stay intact.
The view supplies visible dimensions, CPU plane pointers with coded stride,
and normalized texture coordinates. Use `iovd_surface_copy` for a cropped CPU
copy into any supported layout. Keep the surface alive while using its pointers.

Copy matrix, primaries and transfer identifiers from H.264 VUI. Use the range
enum, and use zero for unknown chroma location or the H.264 sample location
type plus one. Preserve unknown color fields when no metadata is available.
`iovd_color_transform` provides three rows for normalized 8-bit YUV to nonlinear
RGB. It supports limited and full range with BT.709, SMPTE 170M, BT.470BG and
BT.2020 non-constant luminance. Unknown range or unsupported matrix returns
`IOVD_UNSUPPORTED`. The caller handles transfer functions and gamut conversion.

### Queued decoding and OpenGL

1. Create an `iovd_async` with `iovd_async_create(IOVD_AUTO, depth, &queue)`
   on the rendering thread. Depth is 1 to 16. One worker serializes decoding.
2. Call `iovd_submit(queue, &sample)`. Accepted packets up to 16 MiB are copied
   with their picture parameters. On `IOVD_AGAIN`, receive before retrying.
3. Receive one result per accepted submission, in decode order, with
   `iovd_receive(queue, wait, &surface)`. A nonzero wait blocks for submitted
   work only. An empty queue returns `IOVD_AGAIN`. A failed decode resets
   the session and subsequent dependent pictures require an IDR.
4. For GPU output, create a pool with `iovd_gl_pool_create(count, &pool)`
   (1 to 32 pairs). Use `iovd_gl_pool_import(pool, surface, 100, &textures)`
   in the same current context with no unpack buffer bound. A full pool
   returns `IOVD_AGAIN` without consuming the surface. Retry after freeing a pair.
5. Release the surface after import to resume the worker. The texture pair
   and its visible view remain valid independently. Queue pairs for display
   using the surface PTS. Call `iovd_gl_pool_release(pool, &textures)` after
   the last draw. The pool synchronizes prior draws before reusing storage.
6. Stop submitting before closing. Drain results or call `iovd_async_close`
   to discard queued work. Serialize close against submit and receive. Close
   returns `IOVD_IN_USE` while a received GPU surface is held. Release all pairs
   before `iovd_gl_pool_close`. On `IOVD_GPU_PENDING`, abandon the GL resources
   and context, release the surface and close the queue and pool.

## Packet and surface API (1.2)

Open one decoder per stream. With a compatible current OpenGL context,
`IOVD_AUTO` tries GPU storage first and falls back to CPU storage if unavailable
or busy at open. Check `iovd_storage_mode(decoder)` for the selected mode.
`IOVD_GPU` requires a GPU session and allows a separate rendering thread.
`IOVD_CPU` returns owned, tightly packed NV12. Neither mode changes midstream.

```c
iovd_decoder *decoder;
int rc = iovd_open(&config, IOVD_AUTO, &decoder);
if (rc)
    return rc;

/* Repeat for each access unit in decode order. */
struct iovd_packet packet = {data, bytes, pts, &picture, 0};
iovd_surface *surface;
rc = iovd_decode(decoder, &packet, &surface);
if (!rc) {
    const struct iovd_surface_info *info = iovd_surface_info_get(surface);
    if (info->storage == IOVD_GPU)
        rc = iovd_surface_to_gl(surface, y_texture, uv_texture, 100);
    else
        consume_nv12(iovd_surface_nv12(surface), info->width, info->height, info->pts);
    int release_status = iovd_surface_release(surface);
    if (!rc)
        rc = release_status;
}
iovd_close(decoder);
return rc;
```

For caller-owned buffers, use `iovd_decode_into(decoder, &packet, &frame)`
with an `IOVD_CPU` session and any of the layouts below. This writes directly
into the destination planes without allocating an intermediate surface.

Set `nal_length_size` to 0 for Annex B or 1, 2 or 4 for big-endian AVCC
lengths. The library extracts type 1 or 5 slices and skips NAL types 6 through 12.
Supply resolved SPS/PPS fields and reference lists in the picture record.
Begin with an IDR. PTS passes through unchanged. The caller handles display
order and cropping. Reopen at an IDR after a configuration change.

Serialize all calls for a decoder and its surfaces, including retain/release.
CPU pixels and metadata remain valid through the last surface reference.
A GPU surface pins the session even after close. A second decode returns
`IOVD_IN_USE` until final release. Retry that packet after releasing the frame.

### OpenGL

RadeonNI's `rdnv` bridge packs the two fields into caller-owned
`GL_TEXTURE_2D` textures on the GPU. Allocate level zero as full coded size
`GL_R8` and half width and height `GL_RG8` (U then V). Use the same GPU and
make the destination context current. Call `iovd_gl_available()` to check
the current context. libvideoaccel resolves the already loaded GL driver at
runtime. Only the test links OpenGL directly.

Import once per surface with a timeout of 1 to 2000 ms. After success, release
the surface immediately and use the textures independently. For B-frames,
queue texture pairs in display order. On `IOVD_GPU_PENDING`, stop submitting,
release the surface, close the decoder and quarantine the destination
textures and context. A release error also requires closing the decoder.

`make check-gl` decodes three frames and verifies both textures by readback.
Normal GPU decoding and packing never read the picture back to the CPU.
The native `iovd` v1 interface continues to provide CPU output only.

## Frame layouts

`iovd_decode_h264` still returns packed NV12. With 1.1 or later, choose
a layout per picture using `iovd_decode_h264_into`. For example, to write
I420 into a contiguous buffer at the coded dimensions, use

```c
struct iovd_frame frame;
int rc = iovd_frame_init(&frame, IOVD_PIX_I420, width, height, buffer, capacity);
if (rc == IOVD_OK)
    rc = iovd_decode_h264_into(decoder, &picture, slices, bytes, &frame);
```

NV12 (Y, UV), NV21 (Y, VU), I420 (Y, U, V) and YV12 (Y, V, U) require
`width * height * 3 / 2` bytes. Y8 copies only luma, preserving the original
range. For padded rows, set each plane's data, stride and capacity in bytes
yourself. The library checks the destination before submitting the picture.

The driver supplies NV12. The library rearranges chroma during readback
without an intermediate frame. Cropping and presentation order belong to
the caller.

## Install and link

```sh
make install PREFIX=/usr/local
cc -std=c99 examples/probe.c $(pkg-config --cflags --libs libvideoaccel) -o probe
```

Packages can set `DESTDIR` for staging. The install includes headers, a
versioned dylib, a static archive, `videoaccel-info` and the framework under
`$PREFIX/Library/Frameworks`. For a private prefix, add `$PREFIX/lib/pkgconfig`
to `PKG_CONFIG_PATH`.

For app bundles, copy `build/libvideoaccel.framework` to `Contents/Frameworks`
and link with `-Fbuild -framework libvideoaccel`.

Include `<libvideoaccel/videoaccel.h>`. Compare `iovd_api_version()` with
`IOVD_API_VERSION` for compatibility. `iovd_library_version()` returns the
library release. The [probe](examples/probe.c) demonstrates enumeration.

Drivers implement the [v1 ABI](ABI.txt). The library also recognizes
RadeonNI's original `rdnv` interface. Tested on a Power Mac G5 with
Mac OS X 10.5.8, using the 10.4u and 10.5 SDKs.

## TODO

- [ ] Verify hardware decoding through RadeonNI's native `iovd` client.
- [ ] Run the test suite on Tiger and Snow Leopard PowerPC.
- [x] Package libvideoaccel for PPCPorts.
- [ ] Add optional `+videoaccel` variants for FFmpeg and mpv and test software fallback.
- [x] Support GPU-resident frames and OpenGL packing on RadeonNI.
- [ ] Adapt the RadeonNI QuickTime 7 component to use libvideoaccel.
- [ ] Prototype a VDA-compatible API for applications that already support it.
