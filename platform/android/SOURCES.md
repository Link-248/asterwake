# Matching source for the parts of Asterwake 2.0.0 that are built elsewhere

| Part | Source |
|---|---|
| App, hosts, translator, preparation tools, our patches and build scripts | the 2.0.0 source archive |
| Turnip Universal | https://gitlab.freedesktop.org/mesa/mesa at c5ef4bdfabf2e1a76d5e41ab8e5d75ddbc121275, with platform/android/tools/thor-turnip/universal of our source |
| Turnip OQ | Mesa at 944ddb88a181fdc2b9545e17356b00854f2f2518, with quickcap, oqnowfi and pcache-ref of platform/android/tools/thor-turnip |
| Turnip R3 | https://github.com/The412Banner/Banners-Turnip/releases/tag/v27.0.0-20261117-r3 (built by them, Mesa 01638af) |
| Mesa GL (EGL, Zink) | Mesa at 01638af585b5 and libdrm 2.4.133, with platform/android/tools/mesa-gl of our source |
| lsfg-hexagon | https://github.com/daniel-h-0/lsfg-hexagon/tree/87bfb7da742de4127ed155d93f0cc393045028a5 |
| Thor NPU Kit 0.10.0 (only if the helper is included) | https://github.com/daniel-h-0/thor-npu-kit/tree/v0.10.0 |
| Companion packages | https://github.com/igawa6/eden-duo-companions at the tags below; the SDK they build against is https://github.com/igawa6/eden-duo |

| Package tag | Commit | Module source, where not in native/modules of that commit |
|---|---|---|
| super-mario-odyssey-1.0.0 | 383d2d4735f3 |  |
| pokemon-luminescent-platinum-1.0.2 | 1283495d0357 |  |
| super-mario-bros-wonder-1.0.2 | fdf5f22ec21e |  |
| mario-kart-8-deluxe-1.0.1 | 9735299f4069 |  |
| pokemon-shining-pearl-1.0.2 | 1283495d0357 |  |
| pokemon-legends-arceus-1.0.0 | 650cf8a1bdc5 |  |
| skyward-sword-hd-1.0.0 | 2169928d2f30 |  |
| cult-of-the-lamb-1.1.0 | 609405a488bd |  |
| octopath-traveler-0-1.0.0 | 04883715ef31 |  |
| fire-emblem-three-houses-1.0.3 | b9d619bdac13 |  |
| persona5royal-1.1.0 | d6f378f0bbb9 | module: igawa6/eden-duo v1.0.2, src/core/mods/modules (first release after the package; v1.0.1 the last before) |
| final-fantasy-resonance-1.0.2 | 7077f857a894 |  |
| kirbys-return-to-dream-land-deluxe-1.0.0 | 04a506310b4e |  |
| links-awakening-1.0.0 | ac2bf8321f1d | no module, data only |
| animal-crossing-new-horizons-1.0.0 | 7493fd40f823 | module: igawa6/eden-duo v1.1.0, src/core/mods/modules |
| breath-of-the-wild-1.1.0 | 54ab4e2bb76a |  |
| echoes-of-wisdom-1.0.2 | e6f685a883ae |  |
| metroid-dread-1.0.0 | ac2bf8321f1d | module: igawa6/eden-duo v1.0.0, src/core/mods/modules |
| resident-evil-4-1.0.0 | 2169928d2f30 |  |
| monster-sanctuary-1.0.0 | 2169928d2f30 |  |
| fire-emblem-engage-1.0.0 | 04883715ef31 |  |
| my-time-at-sandrock-1.0.0 | 2169928d2f30 |  |
| castlevania-belmonts-curse-1.0.0 | 40219fe5af09 |  |
| yoru-tomosu-1.0.0 | 9f2bcef2db5b |  |
| chained-echoes-1.0.0 | fdf5f22ec21e |  |
| tears-of-the-kingdom-1.0.0 | 3ebce26bcfaa |  |
| pokemon-legends-z-a-1.0.0 | 96a9250882fd |  |
| crash-team-racing-nitro-fueled-1.0.0 | fdf5f22ec21e |  |

Not proven: that a build from these commits gives the same module files. The packages' other files were compared with the commit byte for byte (companions.tsv); what differs is built or generated (modules, manifests, package.json, and 148 drawn pictures in Resident Evil 4, marked "generated" in its own list).
