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

No animation data is currently created, loaded, saved or exported by the app.
There is no animation UI, cel drawing, playback, onion skin, camera or audio.
The animation undo history is not the existing painting undo history.

## Storage and export blockers

Do not write production animation data into existing projects until its
persistence and interchange are implemented together:

* `DocumentSerializer::exportDirectory` exports only `manifest.json`, a
  thumbnail and recognized files in `tiles/`; `importZip` rejects other entries.
  An animation sidecar or cel tile directory added without changing both paths
  would be lost on export or rejected on import.
* Archive creation currently buffers the ZIP in memory, import reads up to
  512 MiB into memory, and each imported entry is capped at 8 MiB. Long animation
  projects require streaming and explicit size/resource limits.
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
