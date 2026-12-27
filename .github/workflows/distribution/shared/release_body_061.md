# MayaFlux 0.6.1

**Commit**: {{COMMIT_SHA}}

---

A patch release for 0.6: fixes for crashes, leaks, stalls and timing in audio, capture, file writing and GPU work.

## Upgrade notes

Rebuild your programs against 0.6.1: the layout of several exported classes changed.

- **Audio processors attached before a buffer is added now run once.** `add_buffer` ran the buffer's processors twice, so such a program changes in level or tone.
- **A pipeline over the device's push constant limit is refused** and logged. It used to build and read garbage past the limit.
- **The sound and video writers never wait for the file.** `open()` returning true means writing has started. A program that needs the file of a writer it owns takes the future from `close()` before it exits. A failure found while writing reaches that future and the log.
- **The frame clock keeps wall time.** Frame accurate metros, sequences and delays no longer run slow, so loops recorded from a clock that ran slow play faster.
- **Each `get_*_random` helper draws from a generator the calling thread owns.** `get_random_engine().seed(n)` no longer reaches them. A seeded program owns its own `Stochastic`.
- **`AUDIO_PARALLEL` plays every block once, at its position,** and starts late by a lead that `BufferManager::set_parallel_lead_blocks` sets. A block that has not landed in time is silent. A program that tagged blocks from the sample clock can read the sequence instead, with a depth above the blocks one frame makes.

## Fixes

### Crashes, hangs and leaks

- Adding or removing a network while audio runs no longer crashes.
- Stopping, closing and reopening a video writer is safe, and reopening no longer ends the program.
- The sound writer no longer loses a close on a full queue, ends the program on reopen or hangs on a slow file.
- A stored `PickImage` destroyed at exit no longer segfaults.
- A failed window capture submit no longer hangs window cleanup.
- Audio observers and tick sources can be dropped during a notification or held past shutdown.
- GPU field operators and GPU audio blocks no longer leak a fence and a command buffer on every dispatch.

### Audio, buffers and nodes

- `Audio[{...}]` on an audio buffer puts it on exactly the listed channels.
- Queued additions and removals of buffers and processors apply in order.
- Output capture takes only the frames the engine delivered, and takes all of them.
- Ring buffer queues release popped items, a refused push claims nothing, and history drops the oldest when full.

### Graphics and geometry

- A moving skinned mesh, and the refine, displace and normal passes, no longer stop the host waiting on the GPU.
- Integer GPU bindings receive converted channel values instead of the bits of doubles.
- Cluster ids follow the operator's clusters, and the field grows with its paths.
- An instance template is computed before it is read, so skins on a new mesh node are no longer rejected.
- An SDF node that loses its surface clears it.
- The swallow stage accepts a line layout, and chain render processors no longer draw widths in position units as hairlines.
- A missing shader file is reported by name, with the directories searched.
- Contour tracing copies back only the points of the contours it keeps.

### Capture, video and files

- Captured frames arrive in the order they were presented, from reused buffers, with fewer copies.
- A looping film plays across its loop point and follows the loop flag and region while playing.
- An installed package writes relative and bare paths to the working directory, not to folders of the machine that built it.

### Platforms

- macOS builds with current Vulkan headers.
- `MayaFlux_SCHEMA_DIR` points at the installed schema.

## Also in this release

- `MayaFlux.hpp` now includes layer tables, texture collections, influence lists and the stochastic sequences and directions.
- An asset's licence can cite the https page that states it, with `license.url`.
- The documentation says what settings, limits and timings do.

---

**Source**: [github.com/MayaFlux/MayaFlux](https://github.com/MayaFlux/MayaFlux)
**Docs**: [mayaflux.org](https://mayaflux.org)
**License**: GPLv3

