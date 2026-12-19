# Kirby Air Riders (`040077201BE50000`)

A Switch 2 game: update v458752 (display version 1.3.3), SDK 20.5.26 built for the Switch 2 (`Ounce`), NVN2. The engine's namespace is `phx`, its platform layer `Aurora` (`WindApplication`); PhysX 5.2 and NPLN for online play. Modules `main`, `subsdk0` (CUDA), `sdk`; `subsdk1` (NGX) is shipped but `main` imports nothing from it. **Plays on the Mac** (M4 Pro, 48 GB): title, attract mode, menus, a lesson and Air Ride races from start to the results screen, on Floria Fields and other courses (the course is random), with scripted input and sound on. It holds 57 to 60 fps in races after the first run, at about 10 GB resident. No IPA has been built, and a player has not yet played it through a window on this build.

## Android preview

On a 16 GB AYN Thor with the bundled Turnip driver, Floria Fields ran from the menu through the finish and results. Further testing reproduced a menu crash and a dark strip on grass near the cave exit. The tested settings use bilinear upscaling with the game shader's output transfer, whole graphics pipelines, submission boundaries after 96 draws where a pass allows, and file-backed texture pools. The normal import prepares the 1.3.3 build with 3,805 observed pipeline recipes. New areas can still compile more.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_alias 0x400000000`, `mem_reserve 0x550000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | [`game.tsv`](game.tsv) | the Switch 2's 9 GB. The alias region mapped up to +13.78 GB of its 16 GB, 5.0 GB at most at once, through a race; about 10 GB resident, 4.5 GB of it allocated on the GPU |
| `sys_resource 0x2000000` | `game.tsv` | the NPDM declares 32 MB, so virtual address memory is on |
| `modules main subsdk0 sdk` | `game.tsv` | `main` imports 49 `cu*` functions from `subsdk0` (CUDA), nothing from `subsdk1` (NGX) |
| `romfs_marker Asset/assets.cat` | `game.tsv` | the archives' catalog |
| `shader_groups /Asset/=shader /Bin/=shader` | `game.tsv` | where the shaders are |
| `tex_flush_upload`, `tex_dirty_upload` | `game.tsv` | textures the CPU fills while the game plays, without an NVN call over the texels: without them some props and panels are magenta (all-zero ASTC blocks). Binding `game`: no general rule tells a texture written this way from one a shader writes, whose content an upload would replace ([`tex_flush_upload`](../README.md)) |

There is no game-specific patch, and only v458752's build row: the base game, v0, has not been run. The binding of this bring-up is `build` only for that row.

## Files

- A NUP container of 41.8 GB: a base package (v0) and an update package (v458752), each a whole RomFS of 19.5 and 19.8 GB. Packing takes about 6 minutes.
- The RomFS: `Asset/assets_a000.dat` (16.6 GB) and `assets_b000.dat`, with their catalog `assets.cat`; `Asset.Streaming/` (`C93975A2MV.bin`, 4 GB, and 611 `.soundstream` files); `Bin/` (a schema, a config, the upscaler `Nvn2-upper_left.ndsr` and the NRO `Module/EffectScript.nro`); `startup.dat`.
- `assets_a000.dat` holds 194,045 zstd frames, 36.5 GB decoded, of flatbuffers tagged at +4 (`PMAP`, `PMTR`, `PANM`, `PMSH`, `PSND`, `PEFF`, ...).

## Shaders

27,568 in [`shader_map.tsv`](shader_map.tsv): 13,078 pixel, 8,092 compute, 6,322 vertex, 76 geometry. All of them translate. A build takes about 25 minutes on an M4 Pro and 33 GB. See PMAP records in phx's PDAT archives.

## The picture

The 3D renders at 1536x864, with the swap chain 2560x1440 and the window crop 1920x1080: shots of the swap chain hold the picture in their top-left three quarters. Lessons play a short movie of the real game, which is a reference for how a scene should look.

Moving objects get their ambient light from eight values per object in a storage buffer (record size 128 bytes, the object's index at +460 of its 480-byte record), which the compute shader `f59db619b5c0be33` works out each frame from probe atlases named in c[4]; the vertex shader `c564233f7917accc` mixes them with a 12x12 RGBA32F cube. Before the table of handles, most objects' values were black: Kirby was dark red and black underneath, and the ground and props were darker across the course. The far shadow (`WFarShadow`, 4096, 2048 or 1024 square by scene, all three textures on one storage address) is drawn when a scene loads, then its mips by copies level to level; the map in the lesson is the same with render conditions evaluated or drawn unconditionally.

## Driving it on the Mac

`python3 scripts/build_ipa_from_nsp.py <folder> --platform mac` builds the Mac shaders and the host and prints the run command. Headless, through `DM_CTL`: the title is up about 40 s after boot. Attract mode takes over shortly after, so what a press does depends on when it lands: look at a shot before the next press. From a save that has seen the menu: `A` at the title, `A` for the main menu's Air Ride, `A` for Race, `Plus` on the character screen, `Plus` on the take-off screen; the race starts about 30 s later. The first boot opens on the Lessons popup, with `A`, `A` into Lessons, and `A`, `A` into the first one. The machine moves by itself, `LLeft` and `LRight` steer.

## Found on this game

- [Compute texture handles after GPU writes](../../../docs/reference/rendering.md#compute-texture-handles-after-gpu-writes). Compute shader `f59db619b5c0be33` reads a dynamic table. The connection to dark outdoor courses or a timeout remains open.

- [A game that reads the amiibo state without importing Initialize](../../../docs/reference/services.md#a-game-that-reads-the-amiibo-state-without-importing-initialize): current (2026-11-20). 0.3.45-aw24, the first build with upstream v0.3.45, aborted at boot (`nfp:user`, Result 0xe15); answered as before from 0.3.45-aw25 on.
- Compute dispatches that wait for each other: its particle systems.
- PMAP records in phx's PDAT archives: its shaders, and a loose NDSR file.
- A guard band cull in every vertex shader (0x80d).
- Ampere forms with a handle in a register: TMML (0xf69, 0x36a) in 4,776 pixel shaders.
- An array of uniform-buffer handles with its sampler word in c2: most of its lit materials.
- The topology table passed to a helper function: 26 geometry shaders.
- A table of handles longer than the array: characters with no ambient light, and the dark road and ground.
- A captured draw's vertex IDs far apart: the memory watchdog at 28.3 GB.
- [CPU writes with no flush, caught by page protection](../../../docs/reference/nvn-objects.md#cpu-writes-with-no-flush-caught-by-page-protection-tex_dirty_upload): magenta props and panels.
- One key for the two forms of the Opus decoder: a crash at the first decoder finalized.
- [Whether a vibration device is mounted](../../../docs/reference/services.md#whether-a-vibration-device-is-mounted): a crash soon after boot in a run with a window, not in the headless runs.
- `nfp`'s extended application area.
- A warm run opened a 968 MiB driver cache and checkpointed it after two pipelines. Android later recorded a foreground low-memory exit. [Driver cache loading and checkpoint memory](../../../docs/reference/memory.md#private-memory-during-driver-cache-loading-and-checkpoint-writes-android)
- [Texture view comparison and builder offsets](../../../docs/reference/nvn-objects.md#texture-view-comparison-and-builder-offsets). The game also calls `nvnBlendStateSetAdvancedNormalizedDst`.
- [A leftover the app cannot delete made the save read-only](../../../docs/reference/services.md#a-leftover-the-app-cannot-delete-made-the-save-read-only-android): its loading screen never ended.
- [Shader modules kept after their pipelines](../../../docs/reference/memory.md#shader-modules-kept-after-their-pipelines-android): current (2026-11-21). On 0.3.45-aw31 its start ran the AYN Thor out of memory (12,127 MiB at 94 s, swap full): the modules of 7,120 prewarmed pipelines, a whole-cache save after a start that compiled nothing, the layer's copies of the 1,753 shaders played, and the launcher's check of a library kept through a known transition.
- [Driver compiles leave memory maps behind that never come back](../../../docs/reference/memory.md#driver-compiles-leave-memory-maps-behind-that-never-come-back-android): on Turnip its prewarm stopped at half of the maps (86 % through 4,058 keys, 60 % through 5,255); it now goes on from the driver's cache, and the overlay line ends.

## Android on Adreno 740

On Turnip v27 the title menu, attract mode and Floria Fields can render, with incorrect lighting and long frame stalls. In one unattended title-screen test the demo reached the riders on the course, then Vulkan reported device loss at frame 532. The startup warmup checked 1,255 previously recorded pipeline configurations in 1.4 seconds on the same run. An earlier launch instead stopped on a CPU read at address `0x88` after the VP9 decoder started. The failure sites are distinct, and a shared cause has not been established.

After the shader chain moved to `a0229957fa6d` (0.3.45-aw29, 2026-11-21, current): the pack's library was kept through the known transition (27,568 shaders, moved at the launcher's first start, no Prepare job), the pipeline cache was kept (13,250 of the 13,250 shaders it lists the same), prewarm made 6,891 of 6,891 keys in 13.2 s, and the title screen came 75 s after Play at 30 fps with no input sent. The pack has no run-time layer requests, so nothing was built or verified. No kind of `[RED]` line that the aw28 log does not have.

Its start on the AYN Thor after the memory fixes (0.3.45-aw33, 2026-11-21, current; [Shader modules kept after their pipelines](../../../docs/reference/memory.md#shader-modules-kept-after-their-pipelines-android)): two starts with Shaders while playing on reached the demo with no input and were alive at 251 s and 173 s, at 30.1 and 29.9 fps; the game's resident size plus swap peaked at 9,838 and 9,152 MiB (0.3.45-aw31: 12,127 MiB) and the phone's swap never fell under 2,206 MiB free (aw31: 0). Prewarm made 7,524 keys in 13.2 s and left 4 shader modules held (aw31: about 10,800); 16 and 68 pipelines were made on the frame path. The demo's scene loads still read 8.9 to 16 fps for 5 to 10 s.

The Air Ride menu's lighting after races and at boot (0.3.51-aw82, 2026-11-26, current): the menu bakes its vertex lighting once per load with the compute shader `dc18d866b6690050`, which reads its light-probe textures only through the bindless pool, by texture IDs in a uniform-buffer handle table. Pool slots still named images released after the boot menu (the texture objects were finalized; their descriptors stay in the pool), the first bake frames read probes not made yet, and the late slot swap kept texture IDs given to the menu's textures on the race's images: the cards, the title sign or the preview came out white, cyan, grey or dark until a restart. Released slots are now written again (`DM_VK_POOL_REL_REWRITE`), handle-table textures are made before the pass (`DM_VK_POOL_HANDLES`), and the late swap keeps only a moved texture (`DM_VK_POOL_SWAP_LATE_SAME`). Three fresh boots and eleven races came back to a correct menu; before, every boot broke within two races. `DM_VK_POOL_HANDLES_LOG=<lines>` with `DM_VK_BIND_LOG=<compute key>` logs what each handle's slot names at a dispatch.

## Open

A chain move restarted the whole shader step on the phone (fixed in the source 2026-11-21, not yet run on a phone; seen on 0.3.45-aw30): a run of this game's Prepare job (Resume on its card, most likely, which the card offers for a finished job whose recorded chain differs; or a GPU recheck) found the job's shaders made with another chain (`Job.apkChanged`, `5059bb97119b` against `a0229957fa6d`) and began translating all 27,568 again ("the job's shaders are from another app version: translating them again"), although the pack's library had been kept through the known transition and the game played with it. About 85 shaders a minute at its start. The background verify of this game's 1,753 played shaders had done 200 (56 mismatched) when the job took the packer. Now a finished job whose only difference is `dmsh_vk_chain`, in a pack whose library of this version was kept (known transition or sampled keep, accepted), is settled by that library: the pack service records this APK in `job.json` (`kept_from` the older chain) before it decides anything, logs "the job's shaders are from the Vulkan chain … was kept for this one … not translating them again" and translates nothing; and a job already sent back to its shader step for the chain, as this game's was (1,280 of 27,568 translated, then paused), ends done from its complete pack at its next run ("the pack is complete and its library of … was kept for this chain"), the 1,280 results removed with the job's other working files as a finished job's are ([Known transitions](../../../android/SHADERS.md#sampled-keep)).

The Thor's completed offline pass checked 8,092 base compute programs. The next menu launch crashed again at the same CPU instruction. In a separate race, the driver reported 44 frame-thread compute cache misses and 1 hit before device loss at frame 1,274. The frame thread spent 13.37 seconds inside those 45 driver calls. During startup, 742 compute creations from recorded recipes reported cache hits. The GPU trace captured 502 submitted operations after its last confirmed completion, leaving the faulting operation unresolved. See [offline pipeline layout matching](../../../docs/reference/rendering.md#offline-compute-pipelines-missed-the-gameplay-cache-on-android).

- A crash seen once in dozens of runs, in a run slowed by another game on the same GPU: the game's own wait at `main+0x2ecff24` (`ldarb` on a thread object at +0x285, in a loop that sleeps between reads) read an alias page just unmapped, right after `[mem] alias region mapped` fell. Not caused by the host's page protection, which does not unmap; whether the host unmaps earlier than Horizon would is not known.
- The 12x12 cube the vertex shader mixes with the probe values holds 4 to 27 with `tex_flush_upload`, and read zeros without it.
- The guard band cull's real meaning, and the vertex output at `a[0x5c]` that 4,771 vertex shaders write and the translator drops (probably a shading rate, not checked).
- `nn::codec VP9: busy (result 3603), a packet refused with 12 pictures waiting for a released buffer` (4 lines at the first movie; since the decoder has its own thread the line also counts the packets still to decode, not seen on this game yet; a red line until a refusal was known to be no fault); the movies seen play.
- A `pso_manifest.tsv` has not been recorded, so the first race compiles pipelines as it goes.
- What `nvnTextureViewCompare`'s return value means is taken from its name.
- City Trial played by hand, Road Trip, online, the base game, iOS: not tested.
