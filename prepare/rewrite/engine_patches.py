# The rewriter's engine-wide function patches: fixes of middleware code (Unity, Unreal, ...) that hold for every game shipping that engine code, matched by function
# (prepare/rewrite/nso_match.py) in every game's module of the named kind, whatever the profile and with no build ID. prepare/rewrite/patch_nso.py applies them as it does
# sdk_patches.py's MATCH_CUTS: to a module whose build has no CUTS, with a plain line (no red) where nothing matches, as most games ship other engines. A game's own
# patches.py holds what only that game needs; sdk_patches.py holds Nintendo's SDK. Each rule names the engine versions it was checked on.

MATCH_CUTS = {}   # none at present: Unity's ThreadedStreamBuffer, the only rule so far, is found by its shape in every build (patch_nso.py store_load_sites)
