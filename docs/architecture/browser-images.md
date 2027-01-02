# The browser's images

For anyone about to change how the browser engine fetches, decodes, keeps or draws pictures. Paths are relative to
`userland/desktop/libbrowser/`.

## From the response to the pixels

A page keeps one `struct page_image` for each location and CORS mode (`page/images.c`). A body that the loader brings
(`images_arrived`) and that is a raster picture goes one of two ways: `images_hold` keeps it undecoded, for a picture
far from the viewport or near it while it has to wait, or `images_job_queue` gives it to the decode threads. Either way
the size is read from the header first (`sized`, `bitmap.waiting`), so the page is laid out and the load event fires
before there are pixels. `images_take_job` takes the pixels into the same record, which the display list points at.
Other bodies, and files and `data:` URLs, are decoded on the page's thread (`images_decode`). A page that settles, and a
page that puts none off (`images_defer == 0`, any view but a scrolled window's), holds nothing; a page that settles
also waits for every job.

## The decode threads

There are as many as the processors less one, at least one (`images_limit_make`; `BROWSER_DECODE_WORKERS` sets the
number). The queue has the pictures on the viewport first, then the near ones and the frames of moving pictures in the
order they were queued (`images_job_link`); a picture a script reads is moved to the front (`images_wait_pixels`).
A thread with no job for `IMAGES_IDLE_MS` ends, but one stays.

A job is queued, running or done (`enum images_stage`). Its thread owns it while it runs. A job whose picture goes
meanwhile is marked `dropped`, and its thread frees it; the thread touches the page only under the queue's lock and only
while the job is not dropped.

## Near, far, and the budget

A picture is on the viewport, near it (one screen ahead in the direction of the last scroll and a quarter behind), or
far (`images_item_tier`, from where the last display list had it). `images_classify` decodes those on the viewport, then
the near ones while the threads and their share have room.

The budget is the larger of 64 MiB and eight viewports of pixels (`images_pixel_budget`). What counts is what a picture
would give back (`images_kept_bytes`). Past the budget `images_trim` lets go of far pictures, the furthest first, down to
half the budget, then of near ones while there is more than twice the budget. A picture let go keeps its size and its
body (`held`, `trimmed`, `bitmap.waiting`), so `complete`, the natural size and the load event stay as they were. It is
decoded again when it comes near or a script reads it (`images_release`).

Pixels are not let go of a picture on the viewport, a vector or a small one (under `IMAGES_TRIM_LEAST`), one an SVG
draws or a frame's document shows, one a style names that no list had yet, or one with work on a thread. Nothing is
trimmed while the page settles, is painted or is read by another thread.

## Moving pictures

`image/anim.h` reads the frames of an animated GIF, PNG or WebP file: a frame's own pixels are decoded by making a still
file of it for `img_decode`, and are laid on one canvas as the frames' disposal and blending say.

`struct images_motion` has the body, the reader, the frame shown and the one made ahead. While `job` is set, `anim`
belongs to the decode thread, and the page's thread reads nothing of it.

The clock is two functions. `page_images_next_frame` says when the page's thread is needed next, and `page_images_move`
takes the frames made, shows those due and asks for the next ones. **What one of them does not move, the other must not
time** (`images_may_move`, the tier, the limit of frames in work): otherwise the page's thread goes round with nothing
to do. Only pictures on the viewport are timed. Far ones give up their working memory, and a page that is not seen stops
them all (`page_images_still`).

The frames follow each other in the same record, each with `bitmap.moving` and the same lineage: a scene reads the record
again, and the GPU may write the next frame over the last one's place.

A large moving picture counts in the budget with what it works with (`images_motion_bytes`) and is let go like a still
one (`images_motion_park`). When it comes again, one whose plays were over shows the frame it ended at and stays there;
any other begins at the first frame, with the plays counted so far (`again_frame`, `again_played`, `again_ended`). The
first frame is taken rather than the one it had, which may need every frame before it to be made.

A script (`drawImage`, `createImageBitmap`, `createPattern`, `texImage2D`) has the first frame, whichever the page shows
(`images_script_picture`, from `page_element_bitmap`). While another frame is shown it is made once and kept in the
motion, until the pixels are let go, the page is not seen, or the picture goes.

## Drawn smaller or larger

A smooth picture shrunk by two or more is drawn from an average of its texels. The CPU takes a halved copy
(`image/mip.c`) or averages the area of each pixel (`paint/software.c`); the GPU averages over whole steps of texels, in
a texture of the picture's own (`paint/texture.c`) or in the atlas (`paint/vulkan.c`). The two are close, not equal. A
pixelated picture (`image-rendering`) takes the texel under each pixel's centre, the first of two when the centre is on
their edge (`PAINT_NEAREST_TIE`), the same on both.

## Tests

Each is `tests/browser-image-<name>-host-test.sh`.

- `ahead`: pictures are fetched and decoded from the viewport outward.
- `ahead-room`: the room for decoding ahead, and which pictures are let go first.
- `alt`: broken pictures and alternative text.
- `anim`: the frames read of moving files, under the sanitizers.
- `button`: `<input type="image">`.
- `downscale-mip`: pictures and canvases drawn much smaller.
- `drag`: dragging a picture.
- `legacy-attributes`: `hspace`, `vspace`, `border` and `align`.
- `memory`: pictures let go past the budget and brought back, still and moving.
- `mip-unit`: the halved copies and the area average.
- `motion`: when moving pictures move and stop, and what a script reads of them.
- `moving-scene`: a moving picture in a renewed scene.
- `option-subclass`: classes that extend `Image` and `Option`.
- `scale`: smaller and larger drawing, CPU against GPU.
- `set`: `image-set()`.
- `workers`: the decode threads end when idle.
