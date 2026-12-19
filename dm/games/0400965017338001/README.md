# Super Mario Party Jamboree - Nintendo Switch 2 Edition + Jamboree TV (`0400965017338001`)

> **Cherry Native:** profile imported from Banana Native (`03effde7`) on 2026-12-19, not yet run in Cherry. Banana Native reports a start on Android; the status below is theirs.

Version 2.3.0, SDK 20.5.8 (Ounce). NintendoWare Bezel Engine.

The NX supplies program 1 as its base snapshot (v458752) with one add-on. The Android packer treats this base as v0 when opened directly. The Edition has 949 BEA archives and 249 NROs in its RomFS. Its module list differs from the [original game](../0100965017338000/README.md).

## Android bring-up (open)

The Android host compiled and the code packer rewrote six modules and the 110 NROs registered by the NRR. On an AYN Thor (Android 13), the system driver and Turnip reached the Jamboree TV welcome prompt. Both rendered the curtain, stage, audience and dialog once the shader library finished building. A cold start can show a black background during compilation. Gameplay remains unverified.

The split found 49,525 distinct shader keys, including 23,697 first seen in the add-on. The control sections identify 24,078 NVN2 keys and 25,447 original Switch keys.

The [upstream port](https://github.com/seedds/nxnative/commit/77c6b875b1cc80837d0b0037dfac2903ef96f58a) identifies the 12 stage-8 entries in the add-on as ray tracing. The profile reserves a 64 GiB alias region for the 63 GiB allocation at `main+0x8fd850`. The add-on archive yielded 878 graphics keys plus two linked groups of 3 and 9 ray tracing modules. With the separate [upstream translator update](https://github.com/seedds/nxnative/commit/80f970a1a1bf1d33c6aec5ceb87fbb941aa67823), both translated on Android in a standalone run and passed Vulkan 1.3 SPIR-V validation. Vulkan traversal and dispatch remain open.

## Found on this game

- Welcome screen background (resolved after compilation). The first 87 shaders drew a dialog on black. At 152 the audience appeared, at 229 the curtain and stage appeared, and at 268 the dialog rendered correctly. The starter set covers 242 add-on shaders and 26 embedded in `main`, with 185 pairs.

- [RTCore extraction and translation dependency](../../../docs/reference/shaders.md#a-ray-tracing-shader-in-nvn2-bnsh-program-slot-6-drops-its-whole-archive) (extraction resolved, translation needs the separate update).
- TensorRT and camera event queries (resolved).
- [Compacted size reports](../../../docs/reference/nvn-objects.md#acceleration-structure-sizes-left-unwritten-nvn2-ray-tracing) (allocation crash resolved, GPU builds open).

- Flat pixel inputs at unwritten mesh locations (resolved). Five mesh programs use default inputs at locations 8 and 9. Replaying all seven programs with their 14 pixel shaders preserved every layout.
