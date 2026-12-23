# Ghoti.io Shape CPU

Draw 2D pictures into memory, with smooth edges and no graphics card. Give it a
picture made of shapes, strokes, gradients, images, masks and blurs, and it fills
in the pixels. The same picture gives exactly the same pixels on every machine.

It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

**Contents:** [Which shape library do I need?](#which-shape-library-do-i-need) · [A first look](#a-first-look) · [Get it](#get-it) · [What's in the box](#whats-in-the-box) · [More examples](#more-examples) · [Good to know](#good-to-know) · [Learn more](#learn-more) · [Platforms](#platforms-and-status) · [Working on Shape CPU](#working-on-shape-cpu)

## Which shape library do I need?

[Shape Geometry](https://github.com/Ghoti-io/shape-geometry) describes single
shapes. [Shape Scene](https://github.com/Ghoti-io/shape-scene) arranges them into
a picture with colors, strokes and layers. Shape CPU is an output: it turns that
picture into pixels. [Shape DXF](https://github.com/Ghoti-io/shape-dxf) is another
output, which writes the same picture to a CAD file.

You describe your picture with Shape Scene, so you use its functions as well as
these. Installing Shape CPU brings both of the others with it.

## A first look

This program, `draw.c`, draws a blue circle with an orange dashed outline and saves
it as `circle.png`:

```c
#include <ghoti.io/image/image.h>
#include <ghoti.io/shape-cpu/shape-cpu.h>
#include <ghoti.io/shape-scene/shape-scene.h>
#include <stdio.h>

// Describe the picture.
static GSHSCENE_Result describe(GSHSCENE_Store * store, GSHSCENE_List * list) {
  const GSHSCENE_Resource * circle = NULL;
  const GSHSCENE_Resource * dashed = NULL;
  const double dashes[] = {12, 8};

  GSHSCENE_Primitive shape = {.kind = GSHSCENE_PRIMITIVE_ELLIPSE,
      .cx = 100, .cy = 100, .rx = 80, .ry = 80};
  GSHSCENE_Paint blue = {
      .kind = GSHSCENE_PAINT_SOLID, .rgba = {0.1, 0.3, 0.8, 1.0}};
  GSHSCENE_Paint orange = {
      .kind = GSHSCENE_PAINT_SOLID, .rgba = {1.0, 0.6, 0.1, 1.0}};
  GSHSCENE_Stroke_Style style;
  gshscene_stroke_style_init(&style);
  style.width = 6;
  style.dashes = dashes;
  style.dash_count = 2;

  GSHSCENE_Result r = gshscene_store_intern_primitive(store, &shape, &circle);
  if (r == GSHSCENE_OK) {
    r = gshscene_store_intern_stroke_style(store, &style, &dashed);
  }
  if (r == GSHSCENE_OK) {
    r = gshscene_list_fill(
        list, circle, NULL, GSHGEOM_FILL_NONZERO, &blue, 0, 0);
  }
  if (r == GSHSCENE_OK) {
    r = gshscene_list_stroke(list, circle, dashed, NULL, &orange, 0, 0);
  }
  if (r == GSHSCENE_OK) {
    r = gshscene_list_close(list);
  }
  gshscene_resource_release(dashed);
  gshscene_resource_release(circle);
  return r;
}

// Save pixels as a PNG file.
static int save(const GIMG_Raster * pixels, const char * path) {
  GIMG_Doc * doc = NULL;
  GIMG_Stream * out = NULL;
  const void * bytes = NULL;
  size_t size = 0;
  int saved = 0;
  if (gimg_doc_from_raster(pixels, &doc) == GIMG_OK
      && gimg_stream_create_memory_output(&out) == GIMG_OK
      && gimg_doc_save(doc, out, "png", NULL, NULL) == GIMG_OK
      && gimg_stream_output_buffer(out, &bytes, &size) == GIMG_OK) {
    FILE * file = fopen(path, "wb");
    if (file) {
      saved = fwrite(bytes, 1, size, file) == size;
      saved = fclose(file) == 0 && saved;
    }
  }
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return saved;
}

int main(void) {
  GSHSCENE_Store * store = NULL;
  GSHSCENE_List * list = NULL;
  GSHSCENE_Report * report = NULL;
  GSHSCENE_Sink * sink = NULL;
  GIMG_Raster * pixels = NULL;
  GIMG_Pixel_Format format = GIMG_PIXEL_RGBA8;
  int ok = 0;

  if (gshscene_store_create(NULL, NULL, &store) == GSHSCENE_OK
      && gshscene_list_create(NULL, NULL, store, &list) == GSHSCENE_OK
      && gshscene_report_create(NULL, NULL, &report) == GSHSCENE_OK
      && gshcpu_sink_create(NULL, NULL, NULL, &sink) == GSHCPU_OK
      && gimg_raster_create(200, 200, &format, GIMG_RASTER_OWNED, NULL, 0,
             &pixels) == GIMG_OK
      && describe(store, list) == GSHSCENE_OK) {
    // Draw the list into the pixels. The report says if anything was left out.
    GSHSCENE_Target target = {
        .kind = GSHSCENE_TARGET_RASTER, .surface = pixels};
    GSHSCENE_Render_Request request = {.list = list, .target = &target,
        .report = report, .flags = GSHSCENE_RENDER_STRICT};
    ok = gshscene_sink_render(sink, &request) == GSHSCENE_OK
        && save(pixels, "circle.png");
  }
  puts(ok ? "saved circle.png" : "something went wrong");

  gimg_raster_destroy(pixels);
  gshscene_sink_destroy(sink);
  gshscene_report_destroy(report);
  gshscene_list_destroy(list);
  gshscene_store_destroy(store);
  return ok ? 0 : 1;
}
```

It prints:

```
saved circle.png
```

## Get it

Shape CPU comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o draw draw.c $(pkg-config --cflags --libs ghoti.io-shape-cpu-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

## What's in the box

| I want to... | Header | Start with |
| --- | --- | --- |
| Draw a picture into pixels | [`render.h`](include/ghoti.io/shape-cpu/render.h) | `gshcpu_sink_create()` |
| Draw many strokes with several threads | [`render.h`](include/ghoti.io/shape-cpu/render.h) | `gshcpu_sink_create_with_executor()` |
| Change the size and work limits | [`core.h`](include/ghoti.io/shape-cpu/core.h) | `gshcpu_limits_default()`, `gshcpu_limits_for_memory()` |
| Find how much of each pixel one shape covers | [`coverage.h`](include/ghoti.io/shape-cpu/coverage.h) | `gshcpu_coverage_from_path()` |
| Check that a drawing has not changed, in a test | [`render.h`](include/ghoti.io/shape-cpu/render.h) | `gshcpu_render_hash()` |

[`shape-cpu.h`](include/ghoti.io/shape-cpu/shape-cpu.h) includes them all. The
functions that describe a picture and start the drawing are in
[Shape Scene](https://github.com/Ghoti-io/shape-scene#whats-in-the-box).

## More examples

The programs in [`examples/`](examples) each show one thing:

- [Draw an image](examples/image.c), [a pattern](examples/pattern.c),
  [hatch lines](examples/hatch.c) or [strokes](examples/stroke.c)
- [Fade a group with a mask](examples/mask.c)
- [Redraw only the part that changed](examples/damage.c)
- [Run a frame loop that allocates no memory per frame](examples/frames.c)

## Good to know

- **The pixels must be RGBA,** with 8 bits or a 32-bit `float` per channel. Any
  other format is refused with `GSHSCENE_ERR_UNSUPPORTED`.
- **It draws on top of what is there.** Nothing is cleared first. A new raster
  starts out transparent.
- **y points down,** and (0, 0) is the top left corner of the top left pixel. Set
  `map` in the target to scale or move the whole picture.
- **Make one sink and keep it.** It remembers the outlines of strokes it has
  drawn, up to 64 MiB by default. If a scene has many complex strokes and is
  drawn every frame, a larger `max_cache_bytes` can make it faster.
- **Read the report.** Something too large or too complex is left out, and the
  call still returns `GSHSCENE_OK`. Use `GSHSCENE_RENDER_STRICT`, as above, to get
  an error instead.
- **Exact is the default.** `fill_coverage` and `stroke_coverage` in
  `GSHCPU_Limits` can each be set to a `..._FAST` mode, which trades a little
  accuracy for speed where parts of a shape overlap.
- **It starts no threads of its own,** but one sink can be used from several
  threads at once, each drawing into its own raster. You can also give it your
  threads to split up one drawing. That works only for a picture made of nothing
  but strokes, with fast stroke coverage, on 8-bit premultiplied pixels.

## Learn more

[Design](documentation/design.md) explains how each kind of item is drawn, and
the comments in [`core.h`](include/ghoti.io/shape-cpu/core.h) describe every
limit. For the full reference, run `make docs` and open `docs/html/index.html`.

## Platforms and status

Shape CPU has not had its first release, so its API can still change. It draws
every kind of item, paint, blend, mask and filter in Shape Scene. Three cases have
limits:

- An image drawn with the `AREA` filter under a rotated or skewed map can reach
  `max_area_pixel_work`, and is then left out and reported.
- A filter on the backdrop is left out and reported when it is inside a pattern,
  or inside a group that is not isolated or is a knockout group.
- A pattern whose tile may spill into its neighbors is cut at the tile's edge when
  its full size cannot be worked out in advance. The report says so.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested with every change. Also tested on 64-bit Arm. |
| Windows | Built with MinGW, and its pixels compared with Linux under Wine, not on Windows itself |
| macOS | Has build support, but no confirmed test results |

## Working on Shape CPU

Shape CPU needs these libraries, which the suite installs for you:

- [Shape Scene](https://github.com/Ghoti-io/shape-scene), for the picture
- [Shape Geometry](https://github.com/Ghoti-io/shape-geometry), for the outlines
- [Image](https://github.com/Ghoti-io/image), for the pixels
- [Color](https://github.com/Ghoti-io/color), for color spaces
- [Math](https://github.com/Ghoti-io/math), for functions that give the same bits
  on every machine
- [CUtil](https://github.com/Ghoti-io/cutil), for memory allocation and thread
  tools

The tests also need [GoogleTest](https://github.com/google/googletest) and
Python 3, and the fuzzer needs Clang.

From the directory that holds `suite/` and `libs/`, after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
make -C libs/shape-cpu test PREFIX="$PWD/.local"
```

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests and the build checks |
| `make test-asan` | Runs them with memory and undefined-behavior checks |
| `make test-tsan` | Runs them with checks for data races |
| `make run-examples` | Builds and runs the example programs |
| `make check-corpus-hash` | Checks that drawings still match the stored ones, bit for bit |
| `make help` | Lists everything else |

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
