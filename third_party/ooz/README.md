# ooz archive decoder

Prepare uses the ooz decompressor to read Kraken, Mermaid, Selkie and Leviathan streams while splitting shaders. The decoder comes from Powzix's ooz revision `05038060aa`. Copyright (C) 2016 Powzix. The notice in `kraken.cpp` licenses it under GPL-3.0-or-later. [Source](https://github.com/powzix/ooz/tree/05038060aa) · [License](COPYING)

`stdafx.h` supplies the integer intrinsics used by the decoder with clang. On arm64, `ooz_neon.h` implements its SSE2 operations with NEON. The Windows command-line utility is conditional. The Mermaid decoder checks that each chunk consumes all its literals and 16-bit offsets. Compressed LZNA and Bitknit data go back to the game decoder.

`unoodle.cpp` serves requests on stdin and stdout in a dedicated process. Each request holds two little-endian 64-bit lengths followed by the compressed bytes. A reply holds the decoded length followed by the bytes, or a zero length on refusal. Both buffers have 64 bytes of slack followed by a guard page. Prepare verifies the resulting shader tables against the profile before writing the split.

The APK's Gradle native build selects the `unoodle` CMake target. It compiles `kraken.cpp` and `unoodle.cpp` directly into `lib/arm64-v8a/libunoodle.so`. The decoder uses `-O2 -fno-strict-aliasing -fwrapv -fno-strict-overflow`. Leviathan encodes backward match distances in an unsigned integer, so its pointer additions must wrap as well. The library exposes `unoodle_main()` for the stream loop and `unoodle_source()` for its source fingerprint. [Build definition](CMakeLists.txt)
