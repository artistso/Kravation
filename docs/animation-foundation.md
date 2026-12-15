# Animation foundation and integration boundary

## What exists

`animation/exposure_track.h` represents half-open cel exposures, with implicit
blank gaps and coalesced holds. `animation/sequence.h` adds a standalone,
in-memory multi-track timing model with rational frame-rate settings,
per-track exposure edits, bounded undo/redo, stable track IDs and non-destructive
sequence-length validation. History shares unchanged track timing via immutable
pointers; a timing edit still copies the edited track's spans. Cel IDs in this
model are opaque references, **not artwork storage**. The caller must validate
and manage their ownership.

`animation/playback_clock.h` calculates frames from monotonic nanoseconds and a
rational frame rate. It does not schedule frames, render, perform audio sync,
or manage lifecycle. Changing playback settings requires constructing a new
clock. The timing and clock are tested by host tests; neither is wired into the
app, JNI, or the rendering engine.

A **standalone experimental** v1 cel index and immutable LZ4 tile store now
exist in `animation/project_index.h` and `animation/cel_store.h`. They are host
tested but not connected to the app or the in-memory Sequence. The app still does not create or edit animation projects; its archive path can
round-trip experimental animation projects constructed externally.
There is a separate experimental **layer-backed flipbook**, described below.
It is not integrated with the experimental cel store and is not the intended
multi-track animation workspace. The in-memory animation undo history is not
the existing painting undo history.

## Storage and export blockers

Do not write production animation data into existing projects until its
persistence and interchange are implemented together:

* Experimental v1 animation sidecars now round-trip through `.artdoc`, including
  unreferenced canonical cel blobs retained for recovery. Unsupported, corrupt,
  missing, mismatched or unknown animation data is rejected rather than dropped.
  Import refuses existing destinations and publishes the manifest last.
* Archives stream to/from files rather than buffering the whole ZIP; extraction
  still buffers one entry and miniz holds the central directory in memory. Both
  compressed archive and total expanded content are capped at 512 MiB, individual
  entries at 8 MiB (2 MiB for cel blobs), and archives at 100,000 entries. The
  limit is deliberately not a professional long-sequence guarantee. Export must
  operate on a quiescent project: snapshots/concurrent writer coordination have
  not yet been implemented. The boolean import/export API cannot express a
  post-publication directory-sync failure, and crash/power-loss behavior is not
  verified on Android filesystems. Gallery duplicate is not a consistent snapshot
  if files are modified concurrently.
* Both native and Kotlin code write the existing v1 manifest. Kotlin gallery
  rename/duplicate reconstruct it from known fields, so embedding new fields in
  that manifest without coordinated versioning can discard them.
* `LayerDocument::restorePending` reconstructs a painting's ordinary layers,
  while `retireDocument` clears live GPU tiles and painting undo. Binding a
  different directory per frame would not provide a safe shared-cel timeline,
  atomic saves or unified undo.

## Integration sequence

1. Define a versioned animation project schema and shared cel identity. Give
   cel artwork its own sparse-tile ownership, with explicit references from
   track exposures and safe handling of shared holds, copy/duplicate and
   deletion. Keep existing painting projects readable and unchanged.
2. Implement atomic persistence, recovery, version validation, import/export
   and round-trip tests before enabling edits in the UI. Reject unsupported
   versions rather than silently dropping animation content. Ensure gallery
   rename, duplicate, backup and export preserve all animation data.
3. Integrate cel resolution and switching on the render/document thread,
   including dirty-tile flush, painting and timeline undo semantics, and
   lifecycle safety. Use existing premultiplied linear GPU and sparse-tile
   contracts; do not shuttle full frames through JNI.
4. Build a horizontally frame-aligned, zoomable and scrollable timeline with
   honeycomb cel/exposure shapes. Separately address hit-testing, narrow screens,
   touch, stylus, accessibility and reduced motion. Hex geometry must not change
   frame timing or imply gaps between held frames.
5. Add a lifecycle-aware playback scheduler using the clock, rendering only
   available cels. Implement onion skin, audio sync, camera and output as
   separate, tested capabilities rather than advertising placeholders.

The limits and O(spans) edit cost in the current in-memory model are initial
engineering bounds, not a promise of professional-scale performance. Profile and
replace the representation as necessary before long-sequence support is claimed.

## Experimental cel store v1

The separate binary `animation/index.bin` has magic/version `KRANIM01`, a CRC32,
bounded counts and sizes, dimensions, frame-rate, named tracks, half-open
exposures, cel IDs and references to immutable sparse 256×256 RGBA16F LZ4 tile
blobs. Blob references include length and CRC32; load validates each unique
blob including full-size decompression. CRC32 detects accidental corruption, not
malicious modification. IDs can share a tile without copying. Version mismatch,
invalid references, corrupt blobs and invalid ranges fail closed.

A single project writer must write and sync new immutable blob files before
atomically replacing and syncing the index. Failed commits leave the old index;
a directory-sync failure after rename reports uncertain durability and requires
reopening to reconcile. Existing unsupported or corrupt indices cannot be
overwritten. This is a private-project-directory API, not a concurrent or
untrusted-filesystem security boundary. There is no garbage collection: failed
writes and old versions may leave unreferenced blobs, deliberately retained
until recovery, backup and undo ownership are specified. Decompression and
validation are synchronous and must not run on the drawing path.

The schema and format are experimental until gallery, rendering, recovery,
Android filesystem and compatibility tests are complete. These host
tests do not establish power-loss behavior on every Android filesystem. Do not
enable animation editing or put user artwork in this store yet.

## Experimental independent-cel edit session

`animation/cel_edit_session.h` provides an **offline, single-writer native
prototype** for an existing validated animation index. It can create and
duplicate sparse cels, stage compressed tile changes, change exposure ranges,
resolve a frame, read verified tiles and publish new immutable blobs followed by
an atomic index replacement. Duplicates initially share blobs; changing one cel
replaces only its references, while all holds of that same cel still share its
artwork. A blank frame and an exposed cel with no tiles are distinct.

The session detects a changed on-disk index before commit, retains staged edits
on a failed save, refuses to overwrite recovery blobs, and freezes if durability
is uncertain. Staging is capped at 32 MiB. Caller-supplied cel and blob IDs must
be unique; there is no ID allocator or garbage collection. This is not a
concurrency lock: editing, backup/export and gallery duplication must not run
concurrently, and the index comparison does not close a check/commit race.
Opening and editing are synchronous, copy/validate whole metadata, and perform
file I/O: they must not run on the touch or render threads. They are not yet
suitable for professional long sequences.

Host tests exercise staged edits, shared holds, copy-on-write, retry, corruption,
stale sessions and archive round trips. No Android filesystem failure-injection,
Vulkan upload/readback, process-kill, power-loss or real-device tests have been
performed. **No app code calls this editor**: there is still no independent-cel
creation, drawing, switching or UI. Do not put user artwork in it yet.

## Experimental save-before-switch controller

`animation/cel_workspace_session.h` is a **host-tested, offline controller**
for one active track/frame in an existing experimental cel project. It is not
wired to JNI, GPU rendering, stylus input or the app UI. Switching verifies the
destination's sparse tiles and saves staged changes before changing the active
frame. A failed save, stale-index conflict, or invalid/corrupt destination keeps
the selection and unsaved data in memory; an uncertain-durability result freezes
the editor and requires reconciliation. A blank frame is distinct from an empty
cel. Creating a blank cel or duplicating the active cel replaces only the current
frame's exposure atomically in memory. Duplicated tiles are shared until edited,
while editing a held cel without duplicating changes all its exposures.

The controller is synchronous, thread-confined and single-writer; it has no
locks, worker, undo, automatic ID allocation, GPU upload/readback or crash
recovery. An unchanged session does not detect external edits. Its checks do not
close the existing index check/commit race. Callers must coordinate all other
writers, gallery operations and export, and must use unique cel and blob IDs.
Staged work exists only in memory until a successful save; process death can
lose it. Host tests exercise copy-on-write, held frames, blank cels, save/reopen,
failed saves, corrupt targets and stale sessions. Real-device Android, filesystem
failure injection and renderer integration remain outstanding. Do not use it
for user artwork yet.

## Experimental tile handoff contract

`animation/cel_tile_upload.h` and `switchWithPreparedTiles` define a
synchronous native contract for a future renderer. On a
single-writer worker, the controller resolves one destination cel, checks each
compressed blob and decodes one 256×256 premultiplied-linear RGBA16F tile at a
time into a private sink. It stages all tiles before saving a dirty source and
publishes only after a successful save; any decode, staging, save or publish
failure aborts staging without changing selection. If publication fails after
saving, the old selection remains and the edit is already saved. A blank or
empty cel publishes an empty tile set. The temporary limit is 64 tiles per
prepared cel, in addition to whatever memory the sink needs; this is not a
long-term project or canvas limit.

The host contract tests use a fake transactional renderer. An experimental
Vulkan sink now uses the separate upload batch and experimental serial-based
publication owner (below), but the app has no publisher integration. A real app adapter must ensure false publication cannot change the visible cel, keep
old and private tiles alive until GPU fences permit release, marshal GPU work to
the proper thread, handle cancellation and lifecycle, bound VRAM and staging,
and coordinate writer/export/gallery access. It must not synchronously execute
file I/O or decompression on touch/render threads or move full frames through
JNI. The sink's `stage` data is borrowed only during the call. No production
renderer, app UI, cel drawing or switching is connected to this contract.

## Experimental Vulkan cel upload commands

`animation/cel_vulkan_upload.cpp` records actual Vulkan commands to transition
fresh private RGBA16F tile images, copy full sparse tiles from a staging buffer,
and transition them to `GENERAL` for shader/transfer use. It validates all
coordinates, offsets, image handles and bounds before recording any commands;
an empty cel requires no copies. Source tiles may share a staging offset. It is
limited to 64 tiles per call. Host tests inspect command order and rejected
inputs; CI also runs an upload/readback test on Mesa's software Vulkan driver
with the Khronos validation layer. Software Vulkan is not an Android GPU test.

The recorder itself does not allocate images, submit or wait
on a GPU queue, handle GLES/Vulkan fences, publish the new cel, or draw to the
canvas. The caller must synchronize host writes and noncoherent memory, provide
fresh private transfer-destination images, maintain resources until fences
signal and serialize queue/command access. The safe renderer adapter, batching,
error/device-loss recovery and app integration remain unfinished. The recorder and separate experimental batch
are compiled for Android but not used by the app; no independent-cel drawing or
switching is exposed. Existing painting and the layer flipbook are unchanged.

## Experimental owned Vulkan cel batch

`animation/cel_vulkan_batch.h` implements an isolated native upload batch. It
allocates fresh RGBA16F images and sampled/storage-compatible image views in one
device-memory slab, a bounded coherent host staging buffer (maximum 64 MiB), its own command pool and a fence. The
caller supplies an image-memory budget. It validates coordinates and duplicate
tiles, records the existing Vulkan transfer commands, submits to a caller-owned
queue and only hands off the image set after its fence signals. A blank cel has
no image allocation. The previous image set is not touched by a failed batch.
Software-Vulkan validation tests exercise real allocation, upload, readback,
budget refusal, unfinished staging, empty cels and pending-batch destruction.

This remains **isolated experimental code**, not wired to the canvas. Queue
access must be externally synchronized, and the supplied queue must belong to
the specified graphics/compute family. The device must outlive batches and
image sets. Destroying a pending batch waits for its fence and must not run on a
latency-sensitive thread. After handoff, the caller must wait for all later GPU
consumers before destroying the image set. There is no live-canvas compositor
integration, renderer-thread orchestration, GLES fence integration, undo or
Android device/lifecycle tests. Device loss is reported but not recovered. If
an unexpected fence-wait failure prevents proving safety, destruction leaks the
resources instead of freeing them while potentially in use. No independent-cel
drawing or switching is exposed in the app.

## Experimental storage-to-Vulkan bridge

`animation/cel_vulkan_sink.h` connects the offline cel workspace to the Vulkan
batch. On a worker it verifies and decodes each stored tile, stages a private GPU
batch, saves the outgoing cel when required, submits under a shared queue mutex,
waits for the upload fence, and asks a caller-provided publisher to install the
completed image set. Failure or cancellation before installation preserves the
workspace selection; a save may already have succeeded if publication fails.
Cancellation is best effort and cannot interrupt an in-progress save or a GPU
submission; cleanup may wait for the GPU. CI exercises a complete experimental
storage-to-software-Vulkan path with a simulated publisher, byte-level GPU
readback, blank cels, corrupt storage, failed publication, cancellation and
save/reopen. Mock tests exercise allocation/fence and retirement ownership.

The publisher remains a **trusted, unintegrated app boundary**: it must marshal to
the render owner, atomically transfer ownership, preserve old images until all
GPU readers finish, and make no changes on refusal. All submitters on the queue
must share the same mutex. The app renderer now uses `VulkanContext::queueSync`;
any future cel integration must supply its `mutex()` to the sink and lock it
around readback batch submission. The bridge performs synchronous file I/O and
waits, so never run it on the touch or
render threads. The experimental store still needs single-writer coordination,
ID allocation, undo and recovery. There is no app compositor or stroke
readback integration, JNI, Android GPU/lifecycle tests, or independent-cel UI.
Do not use this path for user artwork yet.

## Experimental serial-based cel publication

`animation/cel_vulkan_publication.h` provides a bounded, standalone publisher
for a single ordered GPU queue. A renderer takes a scoped recording lock before
borrowing the active image set and reports a strictly increasing serial after
a successful submission. Publishing swaps in the new set without destroying the
old one, unless a worker pin temporarily refuses installation; up to three old sets are retained until the caller certifies through
`collectCompleted` that their last-use serial has finished. If the queue is full,
publication fails without changing the current set. If a borrowed set is
released without reporting or explicitly discarding its use, publication and
collection fail closed until the caller verifies queue idle and recovers.

The serials are **caller-supplied assertions**, not Vulkan fences: every reader
must use this owner, completion must be backed by real fence status on the same
ordered queue, and other GPU/GLES queues need separate synchronization. The
caller must stop users, wait for all relevant GPU work and explicitly call
`shutdownAfterQueueIdle` before destroying the owner or device. If shutdown is
forgotten, non-vacant image owners are intentionally leaked rather than freed
while potentially in flight. Mock tests exercise retirement bounds, completion
ordering, unresolved borrows and recovery; software Vulkan tests exercise real
images with a simulated serial owner. It is not connected to the Android app,
renderer thread, canvas, or actual lifecycle and interop-fence management.

## Experimental cel view compositing test

The private uploaded cel set now owns a `VkImageView` per sparse tile and offers
borrowed coordinate lookup. Views and images transfer together and are destroyed
in the correct order only when their owner is released; callers must wait for
all GPU consumers. The views are not painting-layer-pool handles and must not be
freed through that pool. CI compiles the app's existing fallback compositor shader
and uses software Vulkan plus validation to composite a premultiplied cel tile
at 50% opacity into an offscreen RGBA16F image, checking every output pixel.
Failure-injection tests cover image-view creation and partial cleanup.

This proves a private cel view can be sampled by that shader on the software
driver. It does **not** connect independent cels to `LayerDocument`, render to
the live Android canvas, implement GPU readback/painting, or test tablet GPUs.
Renderer publication, previous-image retirement, interop fences, device loss,
lifecycle and input synchronization must be solved before enabling cel editing.

## Experimental GPU readback and staging (not in the app)

A standalone command recorder validates up to 64 full sparse RGBA16F tiles,
then records image-to-buffer copies and transfer/host memory barriers. It does
not allocate, submit, wait, invalidate memory, track GPU writes, retain resources
or save anything. The caller must serialize image access, supply correctly
created resources in `GENERAL`, keep them alive through a successful fence,
synchronize other queues and host access, and invalidate noncoherent memory
with the required alignment. It does not solve GLES/Vulkan interop or device loss.

An offline workspace can capture an in-process session/selection/revision token,
compress completed raw tiles with LZ4, and stage up to 64 replacements or explicit
erasures together. Invalid input, duplicate coordinates, blob conflicts and
capacity failures leave the prior in-memory edits unchanged. Tokens reject
other sessions, selection changes and subsequent workspace edits, including a
switch away and back. Tokens are not persistent or a GPU write tracker: callers
must independently freeze or version **all** GPU modifications until staging,
and may not reuse tokens across process restarts. Successful staging is not a
save; commit remains necessary and failed saves must be retried. The existing
single-writer and crash/durability limitations still apply. Allocation failure
may terminate the process in builds without C++ exceptions.

Host tests exercise stale tokens, isolation, atomic failure, collisions, retry,
compression and reopening; CI also tests a software-Vulkan readback into the
storage path with validation. This is not live canvas integration and is not a
basis for saving real artwork until renderer synchronization, resource lifetime,
concurrency, lifecycle and real-device failure behavior are implemented and tested.

## Experimental owned Vulkan readback

`CelVulkanReadbackBatch` owns one bounded host-coherent staging buffer, a
command pool and a fence for up to 64 borrowed RGBA16F tile images. It exposes
pixels only after `poll` or `wait` reports successful fence completion; timeout
or an unexpected wait error never exposes data. Partial allocation failures are
cleaned up. Its destructor waits for pending work and, if an unexpected wait
failure prevents proving completion, intentionally leaks its own Vulkan objects
rather than freeing possibly in-use resources. The caller must also retain the
borrowed images until completion is established. Host-coherent memory is
required; there is no noncoherent fallback. Allocation and waits must happen
off the input/render thread.

The class does not own source images, submit under a shared queue lock, freeze
drawing, coordinate GLES, validate the source image format/layout, or update the
workspace itself. Callers remain responsible for these duties and for orderly
shutdown and device-loss handling. The software-Vulkan stroke test uses it with
the GPU save gate, and mock tests cover initialization failures and fence
results. It is not connected to the Android renderer and is not a production
artwork-save path.

## Writable cel switch handoff (experimental)

`switchWithWritableCelTiles` joins the save-before-switch controller with a
bounded private Vulkan upload. It prepares all tiles for a nonblank destination
cel, decodes existing sparse tiles and fills the rest transparently, saves any
staged source edits before publishing, and changes selection only after a
successful generation-checked installation. A failed install can occur after a
successful source save. Blank exposures are refused rather than silently
becoming editable; explicitly empty cels are supported. Same-frame refresh with
unsaved CPU edits is refused. GPU-dirty or pending work must first be explicitly
read back and staged; the switch does not perform readback automatically.

Host mocks cover held frames, empty cels, blank refusal, insufficient budget,
source-save failure and retry, GPU dirty gating, and a failed fence wait that
freezes the workspace. Software Vulkan covers a synthetic multi-tile draw,
failed preparation, save-before-switch to a sparse cel, transparent missing
tiles, an empty cel, blank refusal and reopening the saved source. On upload
uncertainty the wrapper returns `RendererFailed` and sets the sticky workspace
GPU-uncertain flag; callers must inspect it and retain affected GPU resources.

This is synchronous, worker-only and externally serialized. It prepares the
entire canvas, at most 64 tiles, and its image budget excludes staging, CPU
memory, old/retired images and driver overhead. It still requires correct queue
ordering, publication serials/fences and resource/device lifetime; it does not
handle live canvas invalidation, GLES interop, undo, Android lifecycle or device
loss recovery. It is not wired to the app and is not safe for user artwork.

## Bounded blank-cel tile preparation (experimental)

`publishBlankCelTiles` prepares transparent private GPU tiles for a saved,
empty independent cel without touching painting layers or writing tile blobs.
It allocates the entire canvas up front, up to 64 tiles, and rejects nonblank,
unsaved or dirty work as well as a duplicate publication of the same cel.
The upload must complete before installation. Publication snapshots carry an
owner and generation; if another cel is installed during preparation, the
prepared set is discarded rather than replacing it. Upload failure or uncertainty
is reported, with the workspace frozen on uncertain GPU outcomes.

This is a **bounded prototype**, not dynamic sparse growth: 64 RGBA16F tiles
already represent 32 MiB of image data, potentially another 32 MiB of staging,
plus driver alignment and any old published images. The provided budget limits
image allocations, not the total memory footprint. Work is synchronous and must
run off input/render/lifecycle threads. Callers must serialize workspace access,
freeze all writers, use the shared queue mutex and manage device/GLES lifetimes.
Host mocks cover transparent initialization, refusal, allocation/fence failure
and a concurrent publication change. Software Vulkan covers non-aligned canvas
sizes and the guarded blank-cel stroke/save/reopen path. There is no Android
canvas integration, undo, incremental tile allocation or Android device/lifecycle
verification; do not use experimental storage for real artwork.

## Preparing a saved cel for further drawing (experimental)

`publishSavedCelTiles` extends the bounded blank-cel preparation path to a saved
independent cel containing artwork. It rechecks each stored tile, decompresses it
into its matching private image and initializes absent tiles as transparent. It
only accepts a clean, saved workspace; failed reads, CRC/decompression errors,
allocation failure or an intervening publication leave the old visible set
unchanged. The caller must still serialize workspace access and ensure the store
has one writer. GPU uncertainty freezes the workspace, as with blank preparation.

Software Vulkan exercises drawing a cel, saving it, reopening it into a new GPU
workspace, drawing again and saving again; a separate non-aligned canvas test
checks both restored and transparent tiles. Host mocks check corruption after
opening and preservation of the prior publication. This uses synthetic strokes,
not stylus input or the Android renderer. It preallocates at most 64 whole-canvas
GPU tiles, has no undo or dynamic sparse growth, and has not been tested for
Android lifecycle, process death or real-device GPU failures. Independent cels
remain disconnected from the live canvas and should not be used for real artwork.

## Composited tile-to-canvas copy (experimental)

The painting renderer and offscreen cel compositor now use the same command
recorder to copy a 256×256 composited tile into its canvas position, clipping
at the right and bottom edges. Host tests check offsets, clipping, out-of-bounds
rejection and very large coordinates. The software-Vulkan test composites a
published cel tiles into a 259×258 private canvas image and verifies a full
tile, clipped right and 3×2 corner copies, and untouched pixels, with validation
enabled.

This only records the Vulkan copy. Callers still own canvas clearing, image
layouts, queue-family transfers, barriers, GPU submission/fence tracking,
GLES handoff, resource lifetimes and error handling. The image in the test is
private and offscreen—not the app's AHardwareBuffer or visible Android canvas.
There is still no live cel integration or real-device lifecycle verification.

## Published-cel fallback compositing (experimental)

`CelPublishedComposite` can record up to 64 normal-blend tile composites in
one publication-guarded submission. It preflights every requested tile before
writing descriptors or recording dispatches, rejecting missing/out-of-range or
duplicate tiles, reused descriptor sets and obvious identical-view aliases. The
one-tile API uses the same path. Each tile requires a separate descriptor set
and distinct scratch/clip views; descriptors must remain unchanged and valid
until GPU completion. Equal handles catch some aliases, but different image-view
handles can still alias the same image or memory. The caller must prevent that.
For 64 full RGBA16F tiles the two caller-owned scratch images per tile alone can
require 64 MiB of image data, before alignment, other images or descriptors.

The scope reports its ordered submission using one publication serial;
unreported or ambiguous submissions leave publication unsafe until explicitly
recovered after verified queue idle. The painting renderer and this experimental
path share the fallback dispatch recorder and shader; cel images are not owned
by the painting tile pool. Host mocks cover batch preflight, descriptor selection
and submission failure. Software Vulkan composites distinct red and green cel
tiles offscreen, then checks their private-canvas copies and untouched pixels.

This does **not** render to the Android canvas: the caller still owns scratch and
canvas images, clears, copies, synchronization, serials, lifetimes and GLES
interop. It must freeze/order writes independently. This bridge handles normal
blend only, with no masks or clipping. Device/lifecycle/failure testing and
in-app integration remain open; it is not safe for user artwork.

## Published-cel stroke recording (experimental)

`CelPublishedStroke` records the production stroke shader against existing
published cel tiles. It verifies the selected track, frame, cel, size, device,
coordinates and descriptor handles; registers all affected tiles with the GPU
save gate before recording; and binds descriptors to the published image views.
The caller reports a successful ordered submission and publication serial while
the recording scope holds its publication lock. A failed, invalid or unreported
submission freezes the workspace and leaves publication unsafe. The caller must
back serial completion with real fences, and discard any failed command buffer.

Software Vulkan exercises this guarded path through offscreen synthetic strokes,
readback, save and reopen. A 513×257 case draws across a tile boundary and
paints a one-pixel right edge, touching three published tiles, rejects incomplete readback
and a blob-ID collision, then stages all three, saves, reopens, and checks every
pixel in all six tiles (including untouched tiles). Host mocks cover rejection
without commands, descriptor selection, failed submission, invalid serial and an
abandoned scope. Obvious equality between the stroke view and a published view
is rejected before recording; different views can still alias the same image.
This is still not in the Android renderer: the caller must serialize every
workspace access, own all descriptors, manage image barriers, queue and GLES
fences, device/resource lifetimes, and register every write. It cannot allocate
new tiles, handle undo or safely recover device loss, and the scope holds the
publication lock through recording and submission. Real stylus, Android driver,
lifecycle and failure-injection testing remain outstanding; do not use it for
user artwork yet.

## Published-cel readback bridge (experimental)

`stagePublishedCelDirtyTiles` resolves dirty tile images from a pinned
`CelVulkanPublication`, rather than trusting raw image handles supplied by the
caller. It checks the selected track, frame, cel ID, dimensions and Vulkan device,
rejects missing tiles or erasures that conflict with a present tile, and retains
the published set until synchronous readback and staging finish. A failed or
uncertain GPU completion leaves the publication unsafe and the workspace frozen;
the caller must retain the device and image owners. Successful staging still
requires a separate durable save. Blob IDs and the full dirty-coordinate set
remain caller-supplied and are validated by the underlying workspace gate.

The synchronous worker now holds a bounded pin rather than the publication mutex
through GPU waits and disk staging. Other recording uses can acquire the short
publication lock, while installation, recovery and shutdown refuse until all pins
are settled. A pin dropped without explicit safe completion marks the publication
unsafe. This prevents the worker's waits and disk operations from holding that
lock; it does not guarantee a nonblocking renderer, and the worker itself still
blocks. The fixed-size published image set does not dynamically allocate new paint
tiles or remove existing ones. The caller must independently
freeze/serialize all writers, order all GPU work, manage queue/device/GLES
lifetimes and prevent unregistered writes; no Android renderer uses this bridge.
Software Vulkan exercises an offscreen production-shader stroke through the
publication, readback, save and reopen. Host mocks hold a readback at its GPU
wait while a recording use acquires the lock, check replacement/shutdown refusal,
wrong selection, pin bounds, failure and retention. These tests do not verify
real Android driver behavior or app lifecycle.

## Experimental fenced GPU-to-cel staging bridge

`stageCelVulkanDirtyTiles` joins the workspace dirty gate and the owned Vulkan
readback batch. A serialized worker provides every dirty coordinate, its borrowed
image and fresh blob ID, or an explicit sparse erasure. The bridge validates the
complete set, submits under the supplied shared queue mutex, waits for a fence,
and atomically stages compressed pixels and erasures. It does not commit: a
separate successful save is required. Invalid sources, allocation failures and
staging collisions leave dirty work available for retry. An uncertain submission
or fence result freezes the gate; the caller must retain source images until
completion can actually be established.

Mock tests exercise ordering, mixed erasure, retry and a failed wait; software
Vulkan tests the production stroke shader through readback, staged-save,
reopen and pixel comparison. This is synchronous, off-thread experimental code.
It does not acquire renderer-owned images, freeze writes on its own, prove image
identity, implement GLES interop or recover device loss. The caller must provide
those guarantees, serialize workspace access and use the renderer's queue mutex.
It is not connected to the live canvas or ready for user artwork.

## Experimental GPU dirty-save gate

`CelGpuWorkspace` owns an offline workspace and gates saves and cel publication
on its registered GPU changes. Before a write is recorded or submitted, a
single serialized owner must register every affected tile; rejection means the
renderer must not perform that write. A matching ticket certifies that the
write was submitted and properly ordered before readback. Only one write may be
outstanding and drawing is frozen during a readback snapshot. A snapshot has a
session-scoped identity; every dirty tile must be supplied in order and staged
successfully before saving or switching is allowed. Up to 64 dirty tiles are
currently tracked; exceeding the bound rejects the write rather than forgetting
it. Failed staging, cancelled readback and failed disk save retain dirty work.
An uncertain write/device/fence state irreversibly freezes this experimental
owner; it cannot recover or safely discard GPU resources for the caller.

This is a **cooperative** guard, not automatic GPU tracking or synchronization:
it cannot detect unregistered writes or verify caller-provided fence completion,
invalidation, queue ordering, image identity, resource lifetime, GLES interop,
or correct thread serialization. It is not wired to the Android renderer; no
real drawing input or project lifecycle is protected by it. Destroying the gate
also does not save edits. Host failure-injection tests and an offscreen Vulkan
stroke/save/reopen test exercise the protocol, not real-device safety. Do not
put user artwork in the experimental cel store yet.

## Shared renderer queue synchronization

The live painting renderer, effects, fallback compositor and Vulkan context now
serialize their host queue submissions using the same `VulkanQueueSync` mutex;
its device-idle helper uses that mutex as well. A future cel worker can share
this mutex with its existing upload sink and readback submission. A multithreaded
mock test checks non-overlap and error propagation; software Vulkan also runs
concurrent renderer-style and cel-style submissions with validation enabled.

This protects **host access to the one queue only**. It does not order or freeze
GPU image access, synchronize GLES, protect command pools or shared semaphores,
retain resources, solve worker/renderer lock ordering, or prevent teardown while
a worker is still alive. Future integration must stop and join workers before
shutdown and avoid holding locks needed by workers while waiting for them. The
live canvas is not connected to the cel store and device testing is still needed.

## GLES fence-export fallback

The live GLES renderer normally exports a native fence after `glFlush` for
Vulkan to wait on. When fence extensions, the EGL display, sync creation or fd
duplication are unavailable, it now calls `glFinish` before returning no fd.
This avoids treating a mere flush as proof of GPU completion on that fallback
path, at the cost of a potentially expensive blocking wait. The fallback assumes
a current, healthy GL context; host tests exercise control flow, not EGL drivers
or context-loss behavior. The normal successful path still uses an asynchronous
native fence.

## Fallback compositor submission checks

The full-canvas fallback compositor now checks command-buffer reset/begin/end,
fence reset, queue submit and the synchronous completion wait. It returns a
failure sentinel instead of treating those errors as a completed no-fd path;
JNI latches a GPU fault and avoids continuing the current render operation.
Canvas layout is marked initialized only after a successful submit.

A small single-owner state tracks whether its reusable fence has a successful
submission pending. A failed queue submit or wait makes that state uncertain;
the code will not wait on a reset fence that may never have been submitted.
It refuses to release the fallback framebuffer/shared surfaces when completion
cannot be proved. If engine destruction encounters that uncertainty, it retains
the engine, its resources and worker until process exit rather than freeing
potentially in-use resources. This deliberate leak is not a recovery mechanism,
and driver/context teardown outside the app's control remains unproven. Host
state-machine tests cover the decision logic; Android compositor failure injection
and lifecycle tests have not been performed. Other rendering paths, GLES context
loss, compositor initialization and device-wide teardown are not fully guarded.

## Android bridge native-handle lifetime

All public `NativeRendererBridge` operations use the same JVM object monitor,
including rendering callbacks, exports, and `releaseEngine`. The monitor is
held from reading the private native handle until the JNI call returns. Release
sets the handle to zero under that monitor before native destruction; a later
queued bridge call observes the destroyed state instead of entering JNI with a
stale pointer. The preallocated point-buffer getter is handle-independent.
A JVM unit test inspects the compiled public bridge methods to catch missing
monitor declarations; it does not execute the Android native renderer.

This is bridge-level handle lifetime serialization, not cancellation of queued
callbacks, save completion, EGL context ownership, GPU completion, or general
Android lifecycle recovery. An in-flight JNI operation may block release, and
release can in turn block later bridge calls; native GPU and storage waits can
be long or unbounded. Main-thread responsiveness, device loss, process death,
actual callback ordering, and Android lifecycle behavior still require device
testing. Callers must not bypass the bridge or expose its private handle.
Independent cels remain disconnected from the live canvas.

## EGL object name ownership during recreation

Each shared surface records the EGL context and display used to create its
GLES objects. Cleanup deletes its framebuffer and texture names only if that
same context and display are current; otherwise those names are abandoned
instead of being deleted in a different context. EGLImage destruction is
attempted only when its recorded display is current. The GLES renderer also
checks both handles, and clears old or partially initialized object names
before rebuilding, without deleting them in a different context. Host tests
cover the handle-matching policy, not real EGL drivers.

This is a narrow wrong-context-deletion guard. Abandoned objects or images can
remain allocated; handle equality cannot detect a recycled EGL handle or prove
context lifetime, sharing, GPU completion, or the validity of a display. It
does not synchronize old GLES work, protect JNI callback lifetimes, or provide
context-loss recovery. Lifecycle and real-device testing remain outstanding;
the independent-cel workspace is not connected to the live canvas.

## Shared-surface Vulkan retirement

The live layer document can submit Vulkan commands using the same shared
stroke and canvas buffers as the fallback compositor. Before replacing those
surfaces on resize/recreation, releasing them, or destroying the engine, the
engine now waits for device idle under the existing queue synchronization and
also retires the fallback compositor's tracked submission. If either check
fails, it reports a sticky interop fault and leaves the surfaces untouched;
engine destruction retains the engine instead of freeing potentially live
resources. Host tests cover ordering and failure short-circuiting only.

This is a conservative, potentially unbounded wait on a lifecycle/GL path,
not a real-time stroke-path wait. It assumes the existing single-queue and
engine-mutex serialization contracts. It does not wait for outstanding GLES
work, verify the owning EGL context, fix context-loss cleanup, guarantee JNI
callback lifetime, or establish Android lifecycle safety. Failure may retain
resources until process exit. Device, context-loss and driver-failure tests
are still required; independent cels remain disconnected from the live canvas.

## Shared-canvas initialization handoff

Creating each shared surface queues a transparent GLES clear. The live renderer
now exports a GLES completion fence after creating both surfaces and passes it
to the initial Vulkan canvas clear, instead of submitting that clear with no
GLES dependency. The Vulkan result is then handed back to GLES as before; a
reported handoff failure latches the document fault and stops initialization.
Host tests exercise operation ordering, synchronous fallbacks and error branches.

This fixes that specific missing dependency, not all initialization or teardown
races. Fence helpers still assume a healthy current GLES context; Android EGL,
AHardwareBuffer ownership, real device drivers, lifecycle and failure injection
have not been verified here. The experimental independent-cel path is still not
connected to the live canvas.

## GLES-to-Vulkan native fence import fallback

The Vulkan handoff now distinguishes a successful semaphore import from a
CPU-completed fence and a failure. If a valid GLES sync fd cannot be imported,
the caller waits on that fd and checks the sync-file fence status before
submitting without a semaphore. Failed completion, invalid negative fd or device
loss fails closed: the layer renderer latches its GPU fault; the fallback
compositor reports an interop failure to JNI instead of submitting that work.
The fd transfers to Vulkan only on successful import; otherwise it is closed
after the fallback. A missing fd (`-1`) still relies on the GLES producer's
existing `glFinish` fallback and a healthy current context. The CPU wait can
block the GL thread indefinitely if the driver never signals.

Host tests exercise ownership and branch decisions, not a real Android EGL/Vulkan
import, the complete live submission path, or driver and lifecycle failure
injection. Device loss and teardown beyond the fallback compositor remain unresolved.
This does not connect cel storage to the live canvas or make it safe for artwork.

## Vulkan-to-GLES native fence wait fallback

The live GLES handoff now checks EGL import and wait results. It retains a duplicate
native sync fd until EGL confirms a server or client wait. If duplication, import
or EGL waiting fails, it waits on the sync file on the CPU and verifies its fence
status; readiness alone is not treated as success. If this also fails, JNI
latches the document's sticky GPU fault and stops that rendering path and guarded
saves instead of immediately reusing the shared surface. The normal EGL server
wait remains asynchronous, though every native-fence handoff now duplicates an fd.
The CPU fallback can block the GL thread indefinitely if the driver never signals.
Host tests cover fd ownership, control flow and rejection of a non-sync file;
they do not exercise real EGL, a real Android sync file or GPU fault injection.

This does **not** complete the wider cross-API contract. In particular, the
other producer paths may still conflate completed work with errors. EGL success
does not prove the context stays healthy. Device
loss, teardown/resource lifetime and Android lifecycle/failure tests remain open.
Do not entrust real cel artwork to the experimental path.

## Shared live stroke command path

The live painting renderer and the offscreen cel integration test now call the
same `recordStrokeCommit` function to bind and dispatch the production stroke
shader. The helper checks arguments and the shader's 28-byte push-constant layout;
the caller still supplies descriptors, image transitions, interop synchronization,
submission and resource lifetime. A mock test checks command order and rejection;
the software-Vulkan test applies normal paint, alpha lock and erasing, then saves,
reopens and verifies the cel pixels. This reduces test/renderer divergence but
does not connect the live canvas, renderer-owned images or GLES input to cel storage.
Device testing and the remaining save, lifecycle and failure contracts still apply.

## First cel drawing slice: offscreen integration test

A software-Vulkan integration test creates an independent empty cel and private
RGBA16F image, applies the **production `stroke_commit.comp` shader** to a
synthetic premultiplied stroke, reads the result back after a fence, stages and
saves it, reopens the cel, uploads it again and checks every pixel. Host tests
also force a blob collision to exercise failed-save retention and retry. This tests the real
stroke blending command and shader, storage and Vulkan transfers together, but the stroke
is synthesized: no stylus input, GLES surface, live Android document or
front-buffer synchronization participates. It is not an in-app drawing mode.

The next live integration must explicitly address these boundaries:

* `LayerDocument::commitStroke` targets `SparseRasterLayer` and its own tile
  pool, descriptor state, Vulkan queue and undo/readback worker. Cel images
  have different ownership; borrowed cel handles must never be freed by the
  painting pool or outlive their owner.
* Its stroke surface comes from GLES and is acquired through a native fence and
  queue-family ownership transfer. A private software-Vulkan test cannot certify
  this cross-API synchronization, or queue serialization with cel upload.
* A workspace token tracks workspace changes, **not GPU writes**. The live path
  needs an explicit write epoch or freeze covering every draw, undo, erasure,
  background/teardown and readback until it has safely staged the matching data.
* Worker fence-wait and submission failures, interrupted saves, low-memory and
  device loss need a fail-closed result that reaches the project owner; mapped
  readback bytes must never be treated as valid merely because a wait returned.
* Opening, lifecycle/close and gallery operations must be coordinated with the
  single writer and existing painting projects before exposing the feature.

Until those contracts and Android-device tests exist, this test is evidence of
an offscreen prototype only; do not save user artwork in the cel store.

## Archive compatibility and safety

A v1 archive contains the painting manifest, recognized painting tiles, optional
thumbnail and the animation index plus all canonical numbered blob files, not
just currently referenced blobs. ZIP64 supports the entry-count bound. Unknown
animation paths and unsupported versions are refused; duplicate archive names,
invalid paths, missing/corrupt referenced blobs and dimension mismatches fail.
Imports extract into a private staging directory, verify before moving data,
and move the manifest last so an interrupted import is not listed as a project.
A successful import can still leave an orphaned staging directory after a crash.
Older Kravation releases must not be used to edit or re-export animation
projects: they do not understand their contents and some older exporters could
silently omit them. Archive validation is not a guarantee against all malicious
ZIPs or concurrent filesystem modification.

## Live painting stroke recording failure guard

An independent review identified a live painting path where failure to begin a
stroke command buffer returned the same `-1` used for a synchronously completed
operation, without setting the document fault or closing the still-owned GLES
fence. JNI could then clear the active stroke as if it had committed. The layer
stroke path now latches the document fault and closes the owned producer fd on
command-buffer begin/end, missing target, tile-allocation, descriptor-allocation,
or recorder failure. It stops after a faulted submission; JNI's existing fault
check returns without clearing that stroke, and guarded save/retire refuse the
faulted document. Intermediate exported fds are closed after the previous batch
is retired. Composite begin/end failures also latch the fault. Fence waiting now
accepts `-1` as completed but rejects other negative values.

Host tests exercise the injected result/fd decision logic, including fd zero and
negative sentinels. They do not inject failures into LayerDocument/JNI on Android
or verify saved pixels on a device. The change freezes work; it does not roll
back earlier batches, guarantee recovery, or protect a process kill. Other
recording/compositing failure paths, pause queue barriers, GLES context loss,
foreign queue-family support, persistence reconciliation and device testing are
still open. Independent cel editing remains disconnected from the live canvas.

## Live stroke readback completion guard

The painting worker now consumes mapped stroke readback only after a successful
Vulkan fence wait. A failed wait, missing mapped memory, failed stroke-submit,
or failed command/fence/pool reset latches a GPU completion fault: the worker
skips that readback's pruning, undo publication and journal update; pending undo
waiters are released; subsequent guarded rendering, save, project switching,
and exports fail rather than presenting the unconfirmed readback as saved. The
fault is written to the in-app diagnostic ring. The completion latch is sticky;
there is no in-process recovery. Host tests cover the guard's control flow,
first-failure latching and concurrent observations; the complete Android worker
failure path has **not** been fault-injected on a device.

This is not a guarantee against all artwork loss: work already only in GPU or
process memory can be lost on failure or force-close, and normal shutdown,
device-loss recovery, semaphores, EGL import/export failures and all effect-path
errors need additional handling. Continue keeping external `.artdoc` backups.
Independent-cel storage is still not connected to the live canvas.

## Save failure prerequisite for cel switching

The painting journal formerly cleared work before checking I/O success and
reported a successful flush even after write failures. A failed journal item is
now retained in memory and retried by a later flush, before newer work; newer
tile versions stay readable and win once the queue drains. Flush and active
project export report failure, switching/rebinding is refused while a save
fails, and leaving the studio retains the active document if retirement fails.
Tests inject tile, deletion and manifest failures and exercise retry/reopen.

This is not a transaction across all painting files. A force-close, process kill,
crash or device failure can still lose edits that remain only in memory;
filesystem power-loss durability and GPU restore errors are not yet proven.
Independent-cel renderer integration and the planned multi-track animation
workspace remain unimplemented; failed-close handling is not a substitute for backup.

## Layer flipbook prototype

Hive → Actions → More → Flipbook opens a temporary honeycomb strip of the
current painting's layers, ordered bottom to top. Each layer is one frame. The
selected layer is isolated for drawing without changing saved visibility, and
+ Frame adds an initially hidden layer above the current frame. Closing restores
the former layer selection and ordinary painting composition. Layers and their
artwork persist through normal painting save and `.artdoc` export/import; the
flipbook view is reopened manually and has no separate project metadata.

Play previews at selectable 6, 12, or 24 fps using monotonic elapsed time;
late requests skip obsolete frames rather than building a backlog. Playback is
not audio-synchronized, display-vsync scheduled, or an animation export. This
is a limited prototype, **not** the separate cel store or a professional
animation timeline: it has no holds, independent tracks, audio, camera,
animation/video export. **Frame PNG** exports the currently selected layer as a
full-canvas transparent PNG. It includes the layer opacity but not the paper,
onion overlay, masks, clipping, or blend mode. Output is 8-bit using the
existing sRGB transfer function, without embedded color-profile metadata or
gamut conversion. It rejects missing/corrupt tiles,
wrong projects/frames and failed pending saves. The PNG is prepared in private
cache first; copying to a document provider can still fail or leave a partial
destination. **Frames ZIP** exports every layer/frame in bottom-to-top timeline
order, including empty or hidden frames, as `frame_0001.png`, `frame_0002.png`,
and so on. Each frame uses the same transparent PNG semantics; there is no
embedded timing, audio or video. Up to 24 frames and the 96-tile canvas limit
apply, and the final ZIP is capped at 512 MiB. The app renders one frame at a
time, blocks edits, checks the document generation and layer IDs between frames,
and cancels when backgrounded. A cancelled or failed copy to the chosen document
provider may leave an empty or partial destination. App-private cache files may
remain if the process is forcibly killed; OS cache cleanup can remove them.
This is not a cross-process snapshot or protection against external project-file
modification. Large exports can be slow and consume substantial cache space.
The optional Onion control
shows the immediately preceding frame behind the current one at 25% of its
layer opacity; it remains visible during playback until turned off. It is a
transient compositor preview, not saved artwork, and respects neither layer masks
nor blending modes, just like the current frame preview. The first frame has no
previous ghost. This is not the planned cel-backed onion-skin system. Existing layer caps
apply (at most 24, often fewer based on the painting's budget). It is limited
to canvases of at most 96 256×256 tiles because the current compositor updates
only 96 tiles in a redraw; larger canvases are refused rather than showing a
mixture of frames. Frame previews use normal blend mode without clipping or
layer masks; layer opacity remains in effect. The picker, effects and layer
panels are unavailable while open. Painting undo remains shared across layers.

The mode has host tests for ordering, composition isolation, transparent frame
PNG pixels, sequence ZIP structure/cancellation and layer archive round-trips,
plus an Android build. A user reported
that onion skin displayed correctly on a Samsung SM-X828U; PNG export, Vulkan
lifecycle, stylus input and playback have not been device-verified by the agent. The intended scalable
cel-backed architecture remains the goal, not a promise that this prototype's
layer representation will be its final format.
