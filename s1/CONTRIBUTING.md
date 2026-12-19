# Contributing

Issues and pull requests are welcome. This page says how a change gets into Banana Native, the Android compatibility layer. What the code does and where things are is in [AGENTS.md](AGENTS.md), [android/README.md](android/README.md) and [docs/development.md](docs/development.md).

Banana Native maintains the Android path only: the launcher (`android/app`), the Android host (`android/host`, `dm/host`), the Vulkan backend (`dm/gfx/vk_android`), the shader chain and the tools. The Mac and iOS path (the Metal host, Mac apps and IPAs) is [nxnative](https://github.com/seedds/nxnative)'s: send changes and reports about it there. A change here must not break the Mac tools the shader chain uses, but it does not need to be built or tested on Mac or iOS.

## Reporting a problem

Open an issue with the **Android bug report** form. It asks for what a problem is traced with: the phone, chip, RAM and Android version, the GPU driver (system or Turnip, and its version), the game's title ID and version, the app version, and the log of the run.

- **The log.** Tap a game's ⋯ › **Share log** (that game's newest run), or Settings › **Share log**. After "The game stopped unexpectedly", the dialog's **Share log** also sends a short digest of the run. With `adb`, the logs are in `/sdcard/Android/data/<app>/files/logs/`; for a crash, add `adb logcat -d -b crash` ([android/TESTING.md](android/TESTING.md#7-send-the-log-back)).
- **A summary.** `python3 scripts/log_digest.py <log, folder of logs or zip>` prints about 50-80 lines: the device and driver, the stage the run reached, the crash, the `[RED]` lines and the frame rate. It leaves out key-like lines.
- Look at what you attach before you attach it.

Questions, ideas and reports that a game runs on your phone go in the **Question, idea or development topic** form.

## Never game files or keys

Never commit or attach game files, keys, title keys or anything extracted from a game: RomFS, code modules, shaders, packs, dumps. Game files and their extractions stay with the game's dump folder ([AGENTS.md](AGENTS.md)). Logs, screenshots, title IDs, build IDs and offsets are fine. Do not add anything that asks for keys or explains how to obtain games.

## Before you start

- Read [AGENTS.md](AGENTS.md): it lists where to start for each kind of task, and the rules for profiles, per-build knowledge and the shader translation chain.
- A crash, a hang or a wrong picture: search the [symptom index](docs/agents/symptoms.md) for the text in the log first.
- Work on one game: read its note, `dm/games/<id>/README.md`, from the [games table](dm/games/README.md#games). [Experimental games](docs/guides/experimental-games.md) lists the open problems.
- Prefer a fix that holds for every game to a game-specific rule, and fix a bug at its cause, not by hiding the symptom ([AGENTS.md](AGENTS.md)). Driver differences key on what the driver reports (`driverID`, features), never on its name.
- Performance work (frame pacing, power, heat, memory, load times) counts as much as correctness.

## A pull request

- **One change per PR, off the `dev` branch.** Rebase on `dev` rather than merging it in (Peanuts Native: `dev` follows each release cycle's line; `main` moves only at a release). <!-- PEANUTS: PR base dev, owner 2026-11-28 --> A branch forked before a history rewrite carries old copies of public commits and cannot be merged, whatever the merge button says: start a new branch from the current `dev` and cherry-pick your own commits onto it.
- **Commits.** Each commit message says what changed and why, in plain English sentences, as the history does: the symptom, the cause, the fix, and what was measured or checked.
- **Source only.** No binaries of any kind: no translator DLLs (`dm/gfx/tools/dmsh_xlate_bin`), no `.so`, APK, GPU driver, shader library or prewarm seed. The maintainer builds every binary from source. A translator change is the `.cs` diff plus the shaders it fixes.
- **The shader chain.** Do not change `dm/gfx/tools/dmsh_chain.lock` or the chain headers (`dm/gfx/nvn/dmsh_chain.h`, `dmsh_chain_vk.h`): they are regenerated here, because a new chain version means a shader rebuild for every player. Say which games' shaders your change affects, with evidence: a change to the translator or to a shader chain tool (`dm/third_party/ryujinx`, `dm/gfx/tools/dmsh_*`, `vk_android_*`) needs a **shader impact report** in the PR text. Build the library of one game you have (a sample is enough: every 25th key of its map, `vk_android_build.py` with a key list) once with the current tools and once with yours, and say how many of the sample's entries differ (`vk_delta.tsv` hashes) and in which stage. If old games' entries change, the PR is shipped as an opt-in shader update (old libraries keep playing; the maintainer publishes the delta manifests), so say that too. A PR that adds a game brings that game's profile tables, not a library.
- **Nothing under `dm/third_party/`.** Vendored code is pinned at a version ([dm/third_party/README.md](dm/third_party/README.md)); describe the change you need and the maintainer applies it as a documented version bump.
- **Per-game values** go in the game's profile (`dm/games/<id>/`), not in code. Fixed addresses are gated by the module's build ID ([AGENTS.md](AGENTS.md)). A new environment switch gets its row in `docs/env_switches.tsv`.
- **Where findings go.** A fact about one game goes in its note (`dm/games/<id>/README.md`). A general mechanism gets an entry in `docs/reference/<subsystem>.md` (Symptom, Cause, Fix, Found on), followed by `python3 dm/tools/docs_symptoms.py`. A new game takes its profile, its note and its row in the games table ([dm/games/README.md](dm/games/README.md)).
- **Language.** English in code, comments, log messages and the app's text. Lines in the log for something unimplemented or wrong start with `[RED] `.
- **The PR text.** Fill in the template: what and why, what was checked (tests, games, phone, drivers), and which docs changed.

## Checking a change

CI runs the Peanuts checks on every pull request (`.github/workflows/peanuts.yml`), and still: run the checks yourself and say in the PR which ran ([Checking a change for Android](docs/agents/06-dev-loop.md#checking-a-change-for-android); by what the change touches: [Before you open a pull request](docs/agents/06-dev-loop.md#7-before-you-open-a-pull-request)). <!-- PEANUTS: CI on pull requests -->

1. **Unit tests**: `make -C dm/host/tests GAME=<id> run`, and `make -C dm/gfx/tests GAME=<id> run` when the change reaches graphics or the shader chain. The maintainer runs them on macOS, so new tests must pass there: no `-no-pie`, no AddressSanitizer leak detection, no Linux-only flags such as `MAP_FIXED_NOREPLACE`.
2. **Python tests**: `DM_GAME=<id> python3 -m unittest discover -s dm/tools/tests`. They include the launcher's JVM tests (`test_android_*.py`) and the docs check (`test_docs.py`).
3. **Phone runs** with the test app (`dev.nxnative.android`, [android/TESTING.md](android/TESTING.md)): about 20 s of play past the level load, on the system driver **and** on a Turnip driver ([Custom GPU drivers](android/README.md#custom-gpu-drivers)). Name the games, their versions, the phone and both drivers, and the numbers before and after when the change is about speed, memory, power or heat. Use a copied save, never your only one ([Saves](android/TESTING.md#saves)).

Say what was not checked too.

- **Host unit tests** live in `dm/host/tests/` (e.g. `t_nup_dump.c`, `t_android_gmem.c`, `t_android_pwlist.c`) — run
  through the repository's own CMake/CTest build, not duplicated here.
- **Importer tests** live in `dm/peanuts/import/tests/` (`comp_test.c` + `comp_check.py`, checking the compression
  layer against the reference LZ4). Build the importer standalone for these:
  `cmake -S dm/peanuts/import -B build && cmake --build build`, then run `./build/comp_test` and
  `python3 dm/peanuts/import/tests/comp_check.py`.
- **Importer under AddressSanitizer**: there is no built-in CMake ASan option in
  `dm/peanuts/import/CMakeLists.txt` today — add it yourself for the check
  (`cmake -S dm/peanuts/import -B build-asan -DCMAKE_C_FLAGS="-fsanitize=address -fno-omit-frame-pointer"`, then
  build and run `comp_test`/`nximport_cli` against a representative NSP/XCI). If you add a real ASan build target,
  that's a small addition worth keeping.
- **Companion runtime test**: `dm/peanuts/rt/test/rt_test.cpp` — a Linux-host test that loads a real package against
  fake guest memory and renders PNGs; build with `PEANUTS_RT_TEST` on (see `dm/peanuts/rt/CMakeLists.txt`).

## Coding conventions

- **Keep diffs minimal.** Never reformat or restyle a file you didn't otherwise need to touch.
- **English everywhere** — code, comments, log messages, UI text — matching the repository's convention, including
  `[RED] ` as the prefix for anything unimplemented or wrong.
- **Per-game values stay in profiles**, never hardcoded with a title-ID branch in shared code.
- **Match the surrounding code's density and style** rather than introducing a new one.

## Commit and PR rules

- **Never commit game files, keys, `.nup`s, packs, shader libraries, or anything extracted from a game.** These stay
  with the game's own dump/work folder on the device or build machine, never in the repository, never attached to an
  issue or PR. Logs, screenshots, title IDs, build IDs, and offsets are fine. If you set up a pre-commit hook, have
  it refuse a commit touching a `.nup`, `.so`, `.lib`, an APK, `prod.keys`, or `title.keys` — belt-and-suspenders on
  top of the rule above, not a replacement for actually checking what you're staging.
- **Keep your game dump/work folder outside the repository and git-ignored**, and delete a title's folder once
  you're done with it rather than letting it accumulate — this is a disk-budget practice, not a licensing one, but it
  also makes "did I accidentally stage game data" much easier to answer by inspection (there's nothing there to
  stage).
- **One change per branch**, based on the stable `dev` branch and rebased on it, never merged in. `dev` carries the
  next release; `main` moves only at a release, so a pull request never targets `main`.
- **Commit messages** say what changed and why: the symptom, the cause, the fix, what was measured or checked on the
  device. No secrets, no local paths, no device serials, no personal identifiers in a committed file.
- **No binaries.** No `.so`, no APK, no GPU driver, no shader library, no prewarm seed, no pack. Everything is built
  from source.
- **Nothing under `dm/third_party/`.** Vendored code is pinned at a version
  ([dm/third_party/README.md](dm/third_party/README.md)); describe the change you need and the maintainer applies
  it as a documented version bump.
- **Switches.** A new environment switch gets its row in `peanuts-docs/reference/env_switches.tsv`. A new default for a `DM_VK_*` switch
  that can change a game's look or timing ships as a default gate in that row, so every game keeps the default it was
  checked with until its profile's `baseline` takes the new one. A proven core fix of the replay, one that replaces the
  per-game rows that worked around it, with A/B runs on a phone across games, becomes the default for every game
  without a gate ([peanuts-docs/development/development.md, Default gates](peanuts-docs/development/development.md#default-gates)).
- **Where findings go.** A fact about one game goes in its note (`dm/games/<id>/README.md`). A general mechanism gets
  an entry in `peanuts-docs/reference/<subsystem>.md` (Symptom, Cause, Fix, Found on), followed by
  `python3 dm/tools/docs_symptoms.py`. A new game takes its profile, its note and its row in the games table
  ([dm/games/README.md](dm/games/README.md)).
- **The PR text.** Fill in the template: what and why, what was checked (tests, games, device, drivers), and which
  docs changed.
- **Say what you did not check.** If you only tested on the system driver, or only reached the title screen, say so.
- **Before opening a pull request**, run `python3 peanuts/scripts/pr_ready.py` from a checkout of the branch (the base is the remote's `dev`;
  `--base <ref>` names another, `--body <file>` checks a stacked PR's description for `"Depends on: #<n>"`). It exits 1 on what gets a PR sent back:
  a base that is behind `dev` and conflicts with it, or is built on another PR's head without `"Depends on: #<n>"`, binaries and
  prewarm seeds, a file over about 10 MB or 200,000 rows, hand edits to generated or maintainer-owned files (the games table and credits in `README.md`,
  `peanuts-docs/project/README.github.md`, the game catalog, the release list, the issue forms, the chain lock and headers, `nxGames`, a profile's
  `readiness.tsv`), a new switch or an every-game change together with a game profile, profile faults (`recommend` rows without a comment citing
  `README.md` or `peanuts-docs/reference`, `build` rows with an empty or `?` display version, iOS-only or unknown `game.tsv` keys such as `pad_layout` and
  `zip_store .metallib`, 0-byte or headerless tables, a missing game note, or a note whose Status says it plays while Open still lists device checks),
  em or en dashes, middle dots and bullets in code, and CRLF line endings in `dm/games/`. It also runs `check-publish.sh`
  and `dm/tools/docs_patches.py --check`, warns about merge commits (a landing squashes them), every-game scope, size, C logic without a test, a missing docs entry
  and commit authors not on a `users.noreply.github.com` address, and ends with the checks no script can make (device runs on both drivers, gameplay,
  fps). When a branch touches shared code, it also prints a separate non-blocking impact analysis (also runnable on its own with `--impact`) that
  counts affected release and source-built profiles, suggests 1 game to regression-check, and asks you to post the regression findings in the PR after
  following through the changes; for a shader chain change, the per-game impact table of the games `peanuts/scripts/vk_impact.py` measured
  (`--vk-work <its --work folder>`), or the command that measures them. A PR stacked on another runs it with `--base` set to that PR's head (and
  `--body` for its description). `--logs <log, folder or zip>` (repeatable; `--fetch` with `--body` also reads the attachments the body links to) checks the
  device runs against the evidence tiers (Device evidence, above): a new game's run log, no Turnip 27.0.0-R3, the build against the head, for Tier B a Turnip
  run of 10 minutes, and a `.keys` per driver.
- **Answer the `pr_ready.py` warnings too**, not only what it exits 1 on: a missing docs entry, C logic with no test
  touched and an every-game change without its regression run are what review sends back. Independent changes go in
  separate pull requests even when they share a game or a file, each with its own docs entry and evidence.

### Publishing rules (strict, checked before every push)

`peanuts/scripts/check-publish.sh` must pass before anything is pushed to GitHub or any other shared remote;
`peanuts/scripts/install-hooks.sh` installs a `commit-msg` and a `pre-push` hook that enforce it.

- **No AI attribution, ever.** The person who submits a change is its author and committer. No AI tool or vendor
  appears as an author, a committer, a `Co-Authored-By` / `Signed-off-by` / `Assisted-by` trailer, or a "Generated
  with …" line (Claude, Anthropic, Codex, OpenAI, ChatGPT, Copilot, Gemini, Cursor, Devin, …). A commit that has one
  is rewritten before it is pushed.
- **No private data in a committed file.** No LAN addresses, no adb-over-network addresses, no home or mount paths
  (your home folder, your mount points, Windows user folders), no assistant work folders, no personal e-mail addresses, no hostnames
  of your own machines. Use placeholders: `<work dir>`, `<your dump folder>`, `<device ip>`.
- **The public history starts at the import.** Banana Native's history before the fork point stays upstream; the
  public repository begins with one commit that imports Banana Native at that point (crediting it, its license and
  its authors in the message and in the README), followed by Peanuts' own commits.

### Release prewarm inputs

For a signed generic-host build, set `PN_PREWARM_SEEDS` to a directory containing
`<title ID>.seed` for each selected title listed in `peanuts/prewarm-sha256.tsv`.
The build checks these captures against the recorded SHA-256 values. To reproduce
a published version, extract its signed APK's `assets/profiles/*.seed` into that
directory with `unzip -j`. Development builds can collect their own pipelines
during play when a seed is absent.

### Checks of a release APK

Version numbers, tags, version codes, hotfix branches and the beta channel: [RELEASING.md](peanuts-docs/project/RELEASING.md).

Run both on the APK that is to be published, after it is built and signed:

- `ANDROID_HOME=<the Android SDK> python3 peanuts/scripts/check-min-api.py <apk>` must print "nothing newer than API 33". It lists every platform method
  and field the app's code calls that is newer than the app's minimum Android version; the compiler does not say so, and such a call closes the app on
  older phones (0.1.1 and 0.1.2 did, on Android 13). It reads the code without its version checks, so it stays a check at API 33: the calls behind
  an `SDK_INT >= 33` check would be listed at 31.
- `ANDROID_HOME=<the Android SDK> python3 dm/tools/tests/test_android_api31.py` must pass. The app installs on Android 12 (minSdk 31): every API 32+
  call needs an `if (Build.VERSION.SDK_INT >= 33)` check with the call unchanged inside it, and its lint gate requires 0 NewApi and 0 InlinedApi.
- `python3 peanuts/scripts/check-apk-holes.py <apk>` must print "no holes". Updating an APK in place can leave a replaced entry in the file as dead bytes.
  Peanuts release-type builds recreate the final archive on every invocation and reuse the build outputs that feed it.

### Build kits

Build kits are developed by [@davdxpx](https://github.com/davdxpx). A remote release APK (`-PnxKits=remote`) carries no game's tables: each game's build kit comes from this repository's kits release of the app's line (`kits` for 0.1.x, `kits-<major>.<minor>` from 0.2.0 on)
([BUILD-KITS.md](peanuts-docs/development/BUILD-KITS.md)). Every other build bundles the tables as before. A kit is data only: a profile's `patches.py` stays in the APK,
so a change to it needs an app release.

For developers, `peanuts/scripts/kits.py`:

- `build` makes the release games' kits.
- `verify` checks every kit, the manifest and the index; `--twice` checks that the same tree makes the same bytes.
- `equivalence` proves for every game that a remote `tools.zip` with the kit placed over it is the bundled one.
- `diff` compares two releases: per game unchanged, play only, build, new or gone.
- `install` puts kits on a test phone without GitHub.
- `next` drafts a new version of each game that changed, with its authors, and `stamp` ties it to its kit ([The versions](peanuts-docs/development/BUILD-KITS.md#the-versions)).
- `history`, `published` and `merge` serve the release script.
- `keygen` makes the signing key once, and `sign` signs the manifest, the index and the history. Both need `openssl`.

Your side, per release, from the release's tree:

```
python3 peanuts/scripts/kits.py next
python3 peanuts/scripts/kits.py build --version <version>
python3 peanuts/scripts/kits.py stamp
PN_KITS_KEY=<the releases' private key file> peanuts/scripts/release-kits.sh <version> [--dry-run]
```

then the release APK with `-PnxKits=remote`. `next` and `stamp` write `peanuts/kits/games/`: put the drafts in words for players and commit them before the
release script, which wants them as committed. Set `PN_PREWARM_SEEDS` for `kits.py build` as for the APK (above). The script checks everything
and signs before it uploads anything, and a remote APK takes no manifest, index or history without the signature of the key in
`peanuts/kits/signing-key.pub`. A fix of a game's tables is the same commands from the release's tree with the fixed profile, the script with
`--only <title ID>`; a fix that changes the tools or a `patches.py` needs an app release, and the script refuses it. The private key stays with whoever publishes the kits, never in the repository; a remote APK is not built without the public key
(`-PnxKitsKey=<file>` takes a test key).

### The catalogue

A mod for **Get mods** is a file in `peanuts/catalog/<title ID>/` ([BUILD-KITS.md](peanuts-docs/development/BUILD-KITS.md#the-catalogue)), checked by `kits.py mods verify`:

1. Only mods whose makers allow players to download and install them. No paid mods, no copies of other games' content.
2. The source is the makers' own download page. No upload of a mod elsewhere, no mirror by someone else.
3. A `works` or a `port` is played on a real device with the versions its row names, said in one sentence. Without a test it is `untested`.
4. A mod with code (`build`) only with a test run, and the pull request says what its code does.
5. Makers may have their entry taken out at any time with an issue; it is taken out.

## Using AI agents

You may use coding tools, AI ones included, to prepare a change — but you are its author, you answer for it, and
nothing in the repository or its history attributes it to a tool (see "Publishing rules" above). The checklist below
applies to every change however it was produced. See `AGENTS.md` for the compact, machine-facing version.

- **Verify on a real device before reporting something done.** A build succeeding, or code compiling, is not
  evidence a title boots, a companion loads, or a fix works. Every claim in a status note or commit message should
  trace back to something actually run on the Thor (or another dual-screen handheld) and watched.
- **No game data, keys, or anything extracted from a game in a commit** — ever, regardless of how the commit was
  produced. Print key *names*, never values; describe a crash by address and symbol, never by pasting the game's own
  decompiled code or assets into a commit, issue, or chat log.
- **No shader libraries, packs, or `.nup` files get published**, anywhere, by anyone, agent or human — they're
  derived directly from someone's own game files (see the legal note in `peanuts-docs/project/README.github.md`).
- **Keep diffs small and reviewable.** A large, speculative, multi-concern change is hard to verify and hard to
  review. Prefer several small, verified commits to one large unverified one.
- **Cite the evidence.** A log excerpt, a crash address with its symbolication, a frame-rate measurement, a
  screenshot filename — something a reviewer (human or otherwise) can check independently, not just a claim that it
  works.
- **Respect each upstream's own policy.** The Eden Duo companion runtime is maintained separately, as its own
  project with its own contribution policy; nothing from this repository is sent to it or to Eden. Changes meant for
  Banana Native go through its own repository and rules.

## Large changes

- **Agree on the scope first.** Open an issue before writing a change that adds a device class or a GPU vendor, adds a second implementation of an existing path, or runs to more than about 1,000 lines. A large PR built on an older `dev` can rarely be reviewed or merged, however well it was tested.
- **One concern per PR.** A launcher feature, a host change and one game's fixes are separate PRs, each on the current `dev`. <!-- PEANUTS: PR base dev -->
- **Supported phones** are the ones the [README](README.md) names: Android 13 or later, a Snapdragon (Adreno) GPU, and at least 12 GB of RAM. Supporting other GPUs or smaller phones is the maintainer's decision, so ask in an issue first: it adds code paths that every later change has to keep working and that few contributors can test.

## How changes get in

The maintainer reviews every PR against [the review checklist](docs/agents/07-pr-review.md), builds and tests it on the current tree, runs it on the phone, and merges it into `dev`, so the PR shows as merged and its author as a contributor. <!-- PEANUTS: authorship of a merged pull request --> A merged pull request lands with the contributor as the commit author and the maintainer as the committer, with a `Co-authored-by` line for the maintainer. No AI tool is ever named as an author or co-author. The maintainer may ask for a split, or rebase a PR that conflicts with `dev`. A merged change reaches players with the next release. <!-- PEANUTS: PR base dev -->
