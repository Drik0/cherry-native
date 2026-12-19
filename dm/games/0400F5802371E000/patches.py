# ELDEN RING Tarnished Edition (0400F5802371E000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a
# module's NSO build ID; CUTS as described there ("Registered patches")
CUTS = {
  # 1.0.1 main: the graphics pool defaults. The texture pool (pool 3) filled at 512 MiB before New Game's 128x128 HDR target could be allocated; pool 1 gives 1280 MiB to it,
  # keeping the combined 2688 MiB. The two MOVZ immediates of the pool initializer (as the Elden-Native Android build has them; 350)
  'ae47a0f46afa8322153bc8541855a908': [
    (0x2a69608, '0f00b152', '0f00a752', 'graphics pool 1 default: 2176 to 896 MiB'),
    (0x2a6966c, '0c00a452', '0c00ae52', 'graphics pool 3 default: 512 to 1792 MiB'),
  ],
}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md)
BINDING = [
    {'what': 'graphics pool defaults', 'now': 'build', 'goal': 'unreviewed', 'purpose': 'texture allocation for New Game',
     'why': "measured pool sizes in this build's initializer (Elden-Native's Android bring-up); not checked on the console"},
]
