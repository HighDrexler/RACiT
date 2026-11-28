# The Rust engine

RACiT already runs native code: the game's PPU and SPU code is recompiled ahead of time to C and C++. What still holds it back is the PS3's program structure that the recompiled code keeps. The main thread hands work to SPU jobs through memory and waits on them, hundreds of times a frame, and the renderer decodes the RSX command stream the game wrote for PS3 hardware. Profiles on an M1 Pro in Zolar Forest (macOS, NA 1.00 and update 1.20, November 2026) show the game near 65 FPS unlocked, with the main thread spending a large share of each frame waiting on those hand-offs and about 4.8 cores busy in total, so it's limited by waiting more than by raw work. Smaller fixes still help and keep landing (faster wake-ups, less locking), but the measured waits are mostly the other side doing its work in a PS3 order. The plan is to test the bigger step one subsystem at a time: rewrite both sides of a hand-off as one native subsystem, measure the whole frame on Mac and Windows, and keep going where it pays off. Each step says what it measured.

The goal is a full engine in Rust that follows modern game development practice and runs A Crack in Time and Into the Nexus, then Tools of Destruction and Quest for Booty (the same engine generation, with the same set of SPU job modules in their executables), and later the other PS3 Ratchet & Clank games. It gets there gradually. The recompiled code stays the reference and the fallback, the game stays playable after every step, and every platform that ships today keeps building.

## How the engine is built

- **Tasks, not mailboxes.** Work is split into tasks with explicit dependencies on a work-stealing pool, with bounded queues at thread boundaries. No spin-waits on guest memory and no atomic exchange per query.
- **Data for the host.** Native structures store each piece of data once, in layouts that suit the host CPU's caches and SIMD, converted at the boundary only while guest code still reads them.
- **Explicit clocks.** Simulation runs at a fixed 60 Hz, so game speed never depends on frame rate. Rendering interpolates above that. Pause, slow motion, scripted waits and recordings keep their timing.
- **A native renderer.** Scene data (meshes, materials, lights, skinned poses) comes from game state and goes straight to Vulkan or Metal. The RSX translator stays as the fallback for effects not yet recovered.
- **Assets cached offline.** An importer fingerprints the game version and builds a local cache of decoded geometry, textures and animation. The game files are never changed.
- **Safe Rust first.** `unsafe` sits behind small reviewed boundaries, with `cxx` or `bindgen` for the C and C++ that remains.

## Order of work

1. **Keep 1.x as the reference.** Fingerprinted 1.00 and 1.20 baselines, the Zolar Forest route, and separate records of game speed, frame times and save hashes.
2. **One native collision job behind a switch.** Document the broad-phase job's command contract (`B9B580`), implement it in Rust, and check its outputs against the original on copies of the same state before timing it.
3. **The caller and the job as one subsystem.** Replace the PPU side's command hand-off with direct calls, then independent batches. Success is fewer hand-offs, the same contacts and gameplay, and a repeatable gain on the whole frame.
4. **Native animation and data islands, and explicit clocks.** 60 Hz simulation with higher-rate rendering, the old clock selectable until every timed scene agrees.
5. **A native renderer with the original look.** One level first, with correct depth, transparency and shadows, then wider coverage. Texture replacement and presentation options come before new lighting.
6. **2.0.** A playable campaign with reloadable saves on every version and platform. Guest services are removed only when nothing still uses them.

Along the way, any performance-critical code a change touches is written in Rust (see AGENTS.md), so the engine grows from the hot paths outward.
