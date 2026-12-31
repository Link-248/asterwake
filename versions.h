// The versions that decide what a player's games keep after an app update. Raise one only when what it names really changes: everything made with another value is made again.
// A value is any 12 characters of 0-9 and a-f (file names and library headers hold exactly that). For a new one take the date and a counter: 202612300001.
// ./check compares what the tools make with the recorded result and says which one to raise. Python reads this file with prepare/formats/versions.py, the app through build.gradle.
#pragma once

// The translated shaders. Raise it when a shader's library entry changes. Games then make their shaders again and meanwhile play the ones they have.
#define DM_SHADERS_VERSION "70d74679d1a9"
// What the renderer reads of a shader library (dmsh_abi.h, dmsh_abi_vk.h). Raise it, and DM_SHADERS_VERSION with it, when an older library must not be played any more.
#define DM_LIBRARY_VERSION "d6172bd66067"
// The rewritten game code (prepare/rewrite/patch_nso.py and what it uses). Games then rewrite their code again, which takes minutes. The shaders stay.
#define DM_CODE_VERSION "202612310002"
// What preparation finds out about a game by itself (prepare/pack/android_profile.py). Games are then surveyed again at their next preparation.
#define DM_SURVEY_VERSION "202612310001"
// What the search finds in a game's files (prepare/shaders/shader_split.py and its readers). Raise it when it finds more shaders or pairs in files it could read before.
// Prepared games are then searched once more in the background, and only the shaders they lack are made.
#define DM_SEARCH_VERSION "202612310001"
