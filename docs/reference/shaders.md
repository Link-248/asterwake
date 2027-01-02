# Shaders

Finding, keying and translating shaders (`prepare/shaders/shader_split.py`, `shader_job.py`, `dmsh_xlate`, `Program.cs`) and their pipelines. Each entry: symptom, cause, fix, the games it was found on. The [symptom index](../agents/symptoms.md) lists every symptom.

### Compute records followed by metadata

- **Symptom:** The search reports a control section without code in an RDHS cache and skips compute work needed on the first frame.
- **Cause:** Extra bytes after the control section leave a loose compute program without a proven start.
- **Fix:** `shader_rdhs.py` checks the record boundaries, both lengths and the number of three-byte metadata entries in versions 5, 8 and 10. Compressed records must end with the zlib stream. Loose programs keep their usual checks.
- **Check:** `prepare/tests/test_split_libraries.py` verifies stage order, exact bytes and keys, generation filtering and rejection of inconsistent records.

### A length before each NVN section

- **Symptom:** The search skips a single NVN program when four bytes separate the control section from its code.
- **Cause:** The file gives the size of each section immediately before it. Searching only for adjacent code misses the second length.
- **Fix:** The section table in `shader_generic.py` checks that both sizes fill the file and agree with the control section, including any declared trailing data.
- **Check:** `prepare/tests/test_split_apart.py` covers bare and compressed records, missing or extra bytes and ordinary adjacent code.

### Pixel variations in a shared LZ4 block

- **Symptom:** TGP0 archives and loose NHSHD members lose shader programs or their vertex and pixel pairs, including records whose control version is zero.
- **Cause:** The directory addresses uncompressed bytes in one block. A loose search cannot associate several pixel stages with a single vertex stage. Requiring a version of one also discards older controls.
- **Fix:** `lz4_members.py` keeps the LZ4 dictionary and one selected range. `shader_tgp.py` checks the directory and pairs stages only within a member. A zero version requires a complete program header and adjacent code of exactly the declared length.
- **Check:** `prepare/tests/test_split_assets.py` covers dictionary references across members, memory, pair ownership and incorrect extents. It also checks older controls and rejects inconsistent headers.

### A finished search can miss programs that a fresh search finds

- **Symptom:** A prepared game still lacks programs that a fresh search of the same files finds after an update.
- **Cause:** An earlier scan could finish with some programs missing and no unreadable files. The reader digest protects resumed searches, but a completed library can still appear current.
- **Fix:** Raise `DM_SEARCH_VERSION` when the search finds more programs or pairs. `split.tsv` names the version that searched a game. The app then searches each prepared game once more in the background and makes only the shaders its library lacks. The earlier result stays until the new one is published, so the game can be played meanwhile. `DM_SHADERS_VERSION` stays: raising it makes every game translate all its shaders again.
- **Check:** Compare a known archive and the same stages in a previously unreadable container. Check the program keys and pairs as well as the translated bytes for matching inputs.

### Large archives repeat the search for compressed data

- **Symptom:** Scanning large files slows down when they contain many apparent stream headers, including chance matches in unrelated data.
- **Cause:** Once the offset buffer filled, the native search discarded its matches. The portable search then repeated the work from the start of the window.
- **Fix:** Return each full batch in order. Resume one byte after the last match, keeping both the buffer size and the mapped window unchanged.
- **Check:** Compare every offset with the portable search at 255, 256 and 257 matches and over several batches. If the native helper becomes unavailable, the portable search must cover only the remaining bytes.

### Many small assets slow the search or force a whole-file allocation

- **Symptom:** Preparation spends time on assets full of small integers. When a file cannot be mapped, the scan reads all of it into memory even though its apparent pieces end early.
- **Cause:** Each plausible size started a decoder check. The streaming probe deferred the file on a single size without verifying the rest of the chain.
- **Fix:** Follow sizes to the end first, remember failed suffixes and inspect block headers only for complete chains. A stream can seek to each next header and return to the prefix. The optional native filter checks lengths and stream signatures in bulk. Ambiguous results take the portable path.
- **Check:** Compare mapped and streaming scans over dense lengths, valid chains beyond the prefix, split literals and truncated tails. They must agree on stages and pairs, and an incomplete chain alone must leave the file on the streaming path.

### An unversioned control lies next to its program

- **Symptom:** A scan misses a shader whose control and code are adjacent, even when a compressed piece ends inside the control.
- **Cause:** Some controls have a zero version word but declare both section lengths. A split can hide those lengths from the reader.
- **Fix:** Keep the usual readers and explicit tables first. For an otherwise unclaimed layout, accept an unversioned control only with an exact, unique neighbour whose header, constants and stage agree. Join a leading control to its code across consecutive pieces only when the declared end matches a piece boundary. Leave arrays without an index unpaired.
- **Check:** `test_split_assets.py` checks both orders, cuts through the control and code, damage, generation selection, collisions and the priority of existing readers.

### NNDX graphics stages fail the program header check

- **Symptom:** An NVN2 vertex or fragment program is rejected even though its slot and header agree.
- **Cause:** The stage check looked for the first generation's graphics header after the initial padding.
- **Fix:** Select the header location from the control generation and check the NVN2 type, version, slot and declared length.
- **Check:** `test_split_libraries` checks both generations, misplaced headers, mismatched slots and compute programs.

### PCK shader cache stages arrive in different orders

- **Symptom:** The search finds the stages of a variant but misses the matching vertex and fragment pairs.
- **Cause:** The compression frames alone do not identify which specialization a stage belongs to.
- **Fix:** Read the cache directory and associate complete frames by variant and specialization during the existing scan. Retain independent stages when pairing is ambiguous.
- **Check:** `test_split_libraries` reorders stages, repeats a specialization in another variant and damages a cache range.

### Amended APF archives lose shader assets

- **Symptom:** The search misses a compressed program after the asset directory.
- **Cause:** The directory carries the offsets, sizes and compression methods of both original and appended members.
- **Fix:** Validate the header, directory and member ranges, then scan each asset under one shared allowance and verify its checksum before accepting programs.
- **Check:** `test_split_assets` mixes stored, zlib and LZ4 assets, checks amendments and isolates damaged members.

### LSPK materials lose matched graphics stages

- **Symptom:** A package contains both programs but the search misses a stage or its partner.
- **Cause:** The file table is compressed at the end of the package. A material can compress its own stage directory again.
- **Fix:** Read the version 13 single-volume directory and check each material's stage ranges and tags before pairing programs within that material.
- **Check:** `test_split_assets` checks mixed codecs, bad offsets and stage conflicts alongside a valid material.

### RPKG materials store control data after the code

- **Symptom:** The search misses indexed graphics programs in base packages.
- **Cause:** The resource table holds compressed sizes while a second table gives the bounds of each program inside a material.
- **Fix:** Check both tables and the program's relative control offset, size and stage. Read each resource within the shared file budget.
- **Check:** `test_split_assets` checks stored and LZ4 resources, invalid index sizes and incorrect program lengths.

### Compressed resources hide an inner stream

- **Symptom:** A shader inside a compressed RSC0 resource is missed.
- **Cause:** The inner zlib stream begins after the fixed resource header, outside the stream signature check.
- **Fix:** Recognize the resource compression method, bounded sizes and zlib header before letting the normal search inspect the nested stream.
- **Check:** `test_split_assets` checks stored and compressed programs, exact pairs and false prefixes.

### An NX cache block cuts through a program

- **Symptom:** Some stages in a version 13 or 28 cache disappear while later records remain visible.
- **Cause:** The length header, code and trailing control section can all cross zlib block boundaries.
- **Fix:** Read bounded blocks in order. Carry the unfinished record and validate its lengths, control and stage before adding it.
- **Check:** `test_split_assets` checks both versions, cuts through every field, many blocks, unrelated files and inconsistent lengths.

### BLTE blocks interrupt the code and control sections

- **Symptom:** Short blocks break a SHAD stream into fragments with no visible programs.
- **Cause:** Block kinds, checksums and compressed lengths sit outside the logical record.
- **Fix:** Check the directory, SHAD extent and block checksums when present. Feed stored and zlib pieces to the bounded code-first record reader.
- **Check:** `test_split_assets` checks very small blocks, an invalid table, a changed checksum and a damaged record followed by a valid stage.

### An LNK shader crosses an aligned chunk boundary

- **Symptom:** A material loses a program when its header, control or code is split.
- **Cause:** The compression flag is packed into the length and padding separates consecutive chunks.
- **Fix:** Check the directory and the length of every piece, using a fresh unfinished-program buffer for each member.
- **Check:** `test_split_assets` checks mixed stored and compressed pieces, padding, malformed entries and the next intact member.

### A SHARC member ends without an LZMA marker

- **Symptom:** The search misses compiler outputs in version 11 archives.
- **Cause:** The directory separates compressed programs with variable property, side and name records. A compressed stream can omit its end marker.
- **Fix:** Walk the checked tables and expand one bounded member at a time. Require the complete compiler output length, including when the end marker is absent.
- **Check:** `test_split_assets` checks marker variants, truncated names, damaged members and exact program pairs.

### Executable shader records are serialized as text

- **Symptom:** The executable search misses programs inside Haxe byte strings.
- **Cause:** The encoded control and code have no binary markers.
- **Fix:** At a matching serialized header, decode one bounded string and cross-check the embedded control and code lengths. Ignore reflection bytes after the code.
- **Check:** `test_split_libraries` covers both executable entry points, damaged sizes and an intact neighbour.

### SLLZ shader members disappear from PARC archives

- **Symptom:** A compressed effect can be missing while an adjacent stored effect is found.
- **Cause:** Version 2 PARC uses a directory and a separate back-reference stream. Its next flag byte precedes the previous group's last token.
- **Fix:** Validate both tables and decode each selected effect within its advertised size, including overlapping references.
- **Check:** `test_split_assets` checks both byte orders, damaged streams, directory bounds and exact variations.

### A ZIP member reports a different local name

- **Symptom:** A member with a forward slash in the directory and a backslash in its local header is skipped.
- **Cause:** The two names differ byte for byte despite referring to the same path.
- **Fix:** Accept exactly that separator substitution on a copy of the entry. Keep all other ZIP checks.
- **Check:** `test_split_zip` covers both storage methods, another name and a damaged checksum.

### Compressed CPCK entries yield no program

- **Symptom:** The search sees stored records but misses compressed entries in a cache or ZIP member.
- **Cause:** A v10 directory gives stored sizes. The inner LZSS stream uses a space-filled history window and a separate output size.
- **Fix:** Validate every extent first and reset the bounded history for each entry. Keep readable neighbours if one entry is damaged.
- **Check:** `test_split_zip` checks both paths, an overlapping copy and the initial history bytes.

### Shader caches in padded ZIP entries are rejected

- **Symptom:** The ZIP reader interprets zero padding after a stored SDC member as a compressed block.
- **Cause:** The stored length counts padding, while the checksum and logical length cover just the cache.
- **Fix:** Check the local header, padding and checksum. Read one indexed or dated zlib stream at a time and verify each stage descriptor. Accept the alternate NVN2 fragment ordinal only here.
- **Check:** `test_split_zip` checks both headers, both generations, control tails, checksums, malformed indexes and unrelated members.

### A ZIP directory follows a count and member index

- **Symptom:** Indexed ZIP files are omitted from the archive jobs.
- **Cause:** An eight-byte entry per member precedes the local headers. A complete stage begins with a repeated control length.
- **Fix:** Check the count and first local offset against the central directory. Split work into ordinary ZIP ranges. Only accept a program whose control and code exactly fill its member.
- **Check:** `test_split_zip` checks directory counts, graphics, headerless compute, empty code and a damaged neighbour.

### KPK libraries are stored in compressed blocks

- **Symptom:** A library is missed in an archive or inside the executable.
- **Cause:** An aligned directory names members whose aPLib blocks each restart their dictionary.
- **Fix:** Validate the directory in its declared byte order and every block length. Feed one bounded member at a time to the existing program readers.
- **Check:** `test_split_assets` checks both byte orders, embedded data, repeated matches, truncated blocks, overlaps and an intact neighbour.

### TAFS references a shader library in another volume

- **Symptom:** The file search skips stages in a multi-volume archive.
- **Cause:** The part number and aligned location are in a resource collection. Separate CDRM blocks contain portions of the same stage.
- **Fix:** Use the index to schedule each unique library once. Check stored and zlib block spans, then locate code and control by their lengths at the end of each record.
- **Check:** `test_split_libraries` checks both versions, repeated references, targeted scans, variable metadata and a damaged neighbour.

### A program table and its code occupy separate pools

- **Symptom:** The search returns an unrelated control and code combination or misses a whole shader library.
- **Cause:** Self-relative pointers in the first pool reference controls. Code offsets start at the next pool, which can occupy many independently sized frames.
- **Fix:** Validate both tables, each control extent and each code range. Walk the code frames once in offset order and emit the stages in program order.
- **Check:** `test_split_libraries` checks shared pool layouts, reversed code order, matching size prefixes, a damaged pointer and independent graphics beside a bad compute record.

### A refused shader directory hides intact records

- **Symptom:** A bad offset leaves out even the programs which can be read without the index.
- **Cause:** The reader stops the search when it rejects the directory before returning its first record.
- **Fix:** Let the ordinary search inspect the independent records. Preserve the first error for the job and avoid reporting the same file twice.
- **Check:** `test_split_assets` checks adjacent frames, an unverified gap, truncated data, exact keys and one diagnostic. The RDHS, LNK and cache tests also check valid neighbours.

### A damaged program table can join unrelated shader sections

- **Symptom:** A damaged pool index gives a plausible program with a control from one entry and code from another.
- **Cause:** When a confirmed table fails, searching across the boundary of the two pools can accept coincidentally equal lengths.
- **Fix:** Report the damage within the pool reader. Keep the ordinary search available for an unrelated file with the same four leading bytes.
- **Check:** `test_split_libraries` checks reversed sections, an invalid offset in stored and framed data, and a prefix before an independent record.

### NXSD controls and code can occur in different orders

- **Symptom:** A whole shader library is missing or a stage takes its neighbour’s code.
- **Cause:** The control and code regions use independent offsets from a descriptor table.
- **Fix:** Verify both region sizes, the control permutation and complete non-overlapping code ranges before reading in descriptor order.
- **Check:** `test_split_libraries` covers different permutations, damaged offsets, a matching prefix, compute dimensions and the boundary between separate arrays.

### Phyre object arrays can assign code to the following control

- **Symptom:** Two programs of the same stage give one unfamiliar key. Other stages with padding disappear.
- **Cause:** The original effect layout has code first. An NVN cluster can store a control blob before each code area, with separate object sizes.
- **Fix:** Read the instance lists by class and stride, check the stage, and advance by the two aligned sizes. Keep earlier effects within their own arrays.
- **Check:** `test_split_libraries` checks multiple lists, both section orders, repeated stage types, invalid extents and headerless compute with a declared local size.

### A Phyre cluster spans several volumes

- **Symptom:** The individual files of an MT archive have no complete programs.
- **Cause:** A length-prefixed index names the files in stream order. A raw deflate block can cross any part boundary.
- **Fix:** Resolve the listed siblings within the scan. Feed one bounded stream to the cluster reader and verify the last block before keeping the stages.
- **Check:** `test_split_libraries` cuts headers and payloads, changes the file order and checks targets, missing parts, limits and truncated or trailing data.

### Unversioned graphics in a SHADERS library

- **Symptom:** Older graphics records are absent or a scan reports a control section without code.
- **Cause:** The code precedes its control and the uniform count moves the start of the code. The directory also declares the stage.
- **Fix:** Check both uniform tables, ranges and counts in physical order. Require the declared stage and lengths to agree with the record.
- **Check:** `test_split_libraries` reverses the directory, mixes versions and breaks references, ranges and stage tags.

### A BPAK shader archive has no visible records

- **Symptom:** The scan misses the programs of a compressed SBC library.
- **Cause:** Raw LZ4 blocks have no markers. Their sizes and offsets are stored after the payload.
- **Fix:** Check the directory before loading any block. Decode one member at a time and check the stage number and both lengths against its program.
- **Check:** `test_split_libraries` exercises graphics and compute, stage mismatches, bad dimensions, truncated headers and overlapping members.

### A narrow MVGL archive hides its NX shader records

- **Symptom:** A stored record with an older header is missed. Compressed stages have no visible program markers.
- **Cause:** The 32-bit index has smaller tree and name slots. Its compressed members use Doboz.
- **Fix:** Check the table boundaries, split work by size and visit stored and Doboz members in physical order. Verify NX stage tags and ranges independently.
- **Check:** `test_split_bundles` mixes ordinary data, both codecs and broken entries across the three index layouts.

### A DATNX archive gives only its stored programs

- **Symptom:** A scan misses stages in compressed members or accepts bytes inside a damaged raw block.
- **Cause:** The index separates stored and LZHAM members. The compression wrapper alone cannot establish either the decoded size or the end of the member.
- **Fix:** Validate the index and disjoint ranges, then process members in physical order. Decode one checked 32 KiB dictionary stream per compressed entry and verify its exact extent, length and Adler-32. Split large archives into jobs.
- **Check:** `test_split_bundles` covers both block types and the surrounding stored programs, empty entries, large ranges, truncation and damaged checksums. `test_split_resume` covers both search identities.

### Compute networks after a single pack

- **Symptom:** The movie shader search finds a Switch 2 pack and leaves its enhancement programs out.
- **Cause:** A directory with no first pack fell through to a different layout that requires a specific control version.
- **Fix:** Read the network extent after the one NDSR pack. The ROUL wrapper and a standalone network table use the same checks on the compute stage, workgroup and code lengths.
- **Check:** `prepare/tests/test_split_objects.py` covers nested tables, overlap, workgroup limits and the distinction between pack and network programs.

### Local ZIP shader records outside the directory

- **Symptom:** A store or executable contains individual ZIP entries, but preparation misses their shaders.
- **Cause:** A central directory can be absent or cover only the entries after a shader record. The compressed body has its own stage and two lengths.
- **Fix:** Read complete local entries within the search budget. Check the entry name, decompressed size, checksum, wrapper, control and stage together. Split large indexed stores into ranges and give each header one owner.
- **Check:** A record split across a range boundary appears once. A bad checksum produces one `[RED]` line with the record offset and leaves the neighboring programs available.

### Independent SHADERS records lose their inferred pairs

- **Symptom:** Preparation finds every stage in a library but stops making compatible vertex and pixel pairs before play.
- **Cause:** Reading the directory replaced the single-stage location with a record offset. The pairing code no longer recognized those stages as independent.
- **Fix:** Keep the control section offset and the same single-stage marker the general search uses. The directory has no explicit pairs.
- **Check:** With zero, one or two uniforms per record, two compatible vertex and two pixel stages yield four inferred pairs and no declared pairs.

### A program crosses a compressed block boundary

- **Symptom:** The generic search finds only some stages or loses a vertex and pixel pair when a shader spans compressed blocks. The first draw can pause or omit the effect.
- **Cause:** A block can end inside the compiler header, control section or code. A directory can also place the first header beyond the first 64 KiB of a block.
- **Fix:** `shader_pieces.py` keeps the unfinished program until its declared end. The next frame must be adjacent or follow its exact size words. `chunk_tables.py` checks complete size tables and FZLC end offsets before scanning stored and compressed blocks. `raw_pieces.py` checks length-delimited raw deflate and LZ4 blocks within the existing trial allowance.
- **Check:** `prepare/tests/test_split_pieces.py` compares the control and code bytes, keys, order and pairs across cuts and rejects gaps and invalid ends.

### A resumed search skips a file the new reader can open

- **Symptom:** A fresh scan finds shaders that a resumed scan misses.
- **Cause:** A result with no programs could carry across a reader change. The scan and preparation caches also missed changes to native decoders.
- **Fix:** `scan_cache.py` retries empty jobs when the digest changes. A normal resume still keeps them. Both caches include the packaged reader identity and local decoder inputs from `split_reader.py`. Building the reader stamp also tracks the native CPK source.
- **Check:** `prepare/tests/test_split_resume.py` changes the reader, source and library independently and moves an empty job next to a completed one.

## Containers by engine

### One scrambled archive indexed by the NRO

- **Symptom:** the split finds no shaders, and the RomFS is one huge file with a short name (`42`) whose bytes look random past a table at its start (magic `CRA.`).
- **Cause:** [Mario Tennis Fever](../../titles/0400D4201C6EA000/README.md)'s engine keeps its 8,671 files in that archive, listed only in the game's code: a file table in read-only data of an NRO that `main` decodes at run time. Each file is scrambled in 16-byte blocks with a key from its name, and most are NARC containers (the DS's format) whose members are packed by their first byte (LZ4, zstd, deflate, an LZ of the game's own, or chunks of these). The shaders are BNSH in the FSHA, VFXB and SARC members, one FSHA per model, and 40 more in the NRO's own data.
- **Fix:** `prepare/formats/cra.py` (from nxnative `b6dbb851`) finds the table from the code that reads it and reads a file as the game does; the game's checksum of each file catches a wrong key. `shader_archives.py` (`cra_jobs`) reads the NRO from `DM_NRO_DIR`, else from `main` ([Prepare stops at the split of a game whose code a boot stub packs into `main`](packing.md#prepare-stops-at-the-split-of-a-game-whose-code-a-boot-stub-packs-into-main)), scans each file but sound and movies (by their magics) in ranges by its own offsets, and expands NARC members in `scan_blob`. `DM_NRO_DIR` is part of the resume cache's key. The NRO is decoded from `main` by `nro_collect.py` ([The game's code packed into `main` by a boot stub](services.md#the-games-code-packed-into-main-by-a-boot-stub)); its output folder is a `DM_NRO_DIR`.
- **Check:** `prepare/tests/test_split_cra.py`. On 1.1.1 the split makes the profile's four tables byte for byte (35,045 shaders).
- **Found on:** [Mario Tennis Fever](../../titles/0400D4201C6EA000/README.md).

### Sumo Ninty_NX shaders and MuxFDMR streams

- **Symptom:** the split finds no shaders in `main` or RomFS, while reporting control sections in `main` with no code area. The game has `.sp4` resources and loose `.nvnbin` files rather than BNSH archives or whole GLSLC outputs.
- **Cause:** Sumo's `Ninty_NX` descriptors store control/code offsets relative to their container, whose start is recovered from the descriptor's own relative offset. The code is not necessarily adjacent to its control section. `MuxFDMR` version 2 resources wrap these containers in one or two zlib streams; their header holds both the stored and decoded lengths. Loose `NVNsh` version 1 records instead name one stage and its control/code ranges directly.
- **Fix:** `shader_split.py` reads the bounded descriptor ranges and loose records, checks each stage through the existing control/code validation, and scans decoded Mux members recursively. It validates container versions, non-overlapping ranges, complete zlib frames and exact decoded lengths before accepting their shaders. As with Needle, a magic whose container does not fit the data is a literal in executable code and is passed over; the split reads `main` whole, where a stop would end it. Detection follows the format bytes, not a filename or title ID. Original control/code bytes and shader keys are preserved; single-stage vertex programs use the existing pixel-input cover. `test_sumo.py` covers embedded containers, loose records, compressed members, malformed input and file-scanner integration.
- **Found on:** [Team Sonic Racing](../../titles/010092B0091D0000/README.md) 1.0.3: 337 `.sp4` resources contain 28,258 descriptors, `main` holds 586, and two `.nvnbin` files hold four stages. The split finds 4,516 unique shaders (2,116 vertex, 2,399 pixel, one compute), against zero before.

### Phyre NVN effects in Virtuos VBF archives

- **Symptom:** the shader split finds no game programs despite loose `.fx.phyre` effects and multi-GB `.vbf` archives.
- **Cause:** Phyre stores GPU code immediately before its control section, often at unaligned offsets inside `RYHP` effect containers. Virtuos `SRYK` archives keep the effects in 64 KB zlib or raw blocks. These are neither BNSH nor whole GLSLC outputs.
- **Fix:** `vbf.py` reads the Switch archive's two hash tables, file records, names and block lengths through the RomFS adapter. The split reads compiled effects and shader members without extracting textures or audio. `phyre_shaders` verifies the adjacent code header, the control's code length and stage, and preserves the original bytes and keys. Single-stage vertex programs use a pixel-input cover for padding.
- **Found on:** [FINAL FANTASY X/X-2 HD Remaster](../../titles/0100BC300CB48000/README.md); base and both supplied DLC packs yield 5,752 unique shaders.
- **Check:** `test_vbf.py` covers raw and zlib blocks, shared/missing members, truncation, unaligned effects, loose shader keys and inconsistent lengths. All 5,752 programs translate.

### A file no reader reads

- **Symptom:** the shader split stops on one archive with a Python traceback (an `IndexError` or `struct.error` naming no file), or a reader's `[RED]` line about a format it does not know, and nothing is written; the NSP script loses the build at the split.
- **Cause:** a worker's exception (and `red()`, a `SystemExit`) ended the whole split through the process pool, so one archive of a format revision a reader does not know stopped every other file's shaders too. `nlg_dict` read its index without checking the layout, so an index of another revision gave an `IndexError` instead of a line naming the archive.
- **Fix:** `scan_file` leaves out a file whose reader fails, with `[RED] <file>: <why> (its shaders are left out)`, and the split goes on; at the end it prints `[RED] <n> file(s) could not be read, their shaders are left out (first: …)` and writes its tables.
- **Found on:** Mario Strikers: Battle League (no profile; [seedds/nxnative#282](https://github.com/seedds/nxnative/pull/282)): one of its 879 Next Level Games archives, a revision `nlg_dict` does not read.

### A Yaz0 member that expands is not overlap

- **Symptom:** the split leaves out archives whose members do not overlap: `[RED] <file>/<member>.szs/#7: the archive members add up to more than 16 times the file (members that overlap)`, then `[RED] <n> file(s) could not be read`, and a registered profile's build stops there.
- **Cause:** `scan_blob` bounds archives in archives (SARC, PlatinumGames' DAT) so that a damaged or crafted file cannot make its work grow with each level: they nest at most `NEST` (16) deep, and the members a file's archives open add up to at most 16 times the file. It counted a Yaz0 member by what it expands to, then counted that member's members again, so the same decoded bytes were paid twice. A 204 KB SARC holding one layout archive that expands 9 times added up to 18 times the file.
- **Fix:** two budgets, each 16 times the file. The first counts each member by what it takes up in its archive, so it still stops members that overlap. The second counts what Yaz0 members expand to, charged from the Yaz0 header before the member is decoded. Each bound stays what it was, so the work is still within a small multiple of 16 times the file. Charging only the stored size, with no second budget, would have let the work grow by the Yaz0 ratio (about 90 at most) as well. `test_split_budgets.py` covers the layout archive's shape, the fan-out corpus input, a compressed fan-out (stopped after 19 scans; 8^6 without the bounds) and a Yaz0 member that expands 87 times, stopped before it is decoded.
- **Found on:** [Mario Kart 8 Deluxe](../../titles/0100152000022000/README.md) (GitHub issue #640): its race and result layout archives (`UI/<lang>/race.sarc`, `tv.sarc`, `UI/cmn/tv_result.sarc`), 14 files in 4.0.0 and 28 with 4.0.1.

### BNSH in NintendoWare archives and in main

- BNSH (`BNSH\0\0\0\0` + `grsc` block at +0x60) is found inside `bfsha`, particle effects (`esetb`, VFXB), UI layouts (`blarc`), and `main` itself.
- Variation table at +0x80 (count at +0x7c); binary program at variation +0x10; six stage pointers from program +0x08 (vs, hs, ds, gs, ps, cs).
- Stage code descriptor: control ptr +0x08, code ptr +0x10, code size +0x18, control size +0x1c. All pointers are relative to the BNSH start.

### Nintendo EPD (sead / agl / gsys): BNSH, agl sharcb and resource packs

- [Super Mario 3D World + Bowser's Fury](../../titles/010028600EBDA000/README.md): bfsha (BNSH) and agl sharcb (BAHS version 9, [next entry](#bahs-in-agl-sharcb)) in `ShaderData/*.szs`, particle effects (BNSH, including 25 compute shaders) in `EffectData`, six layouts and `SystemData/AglResource.szs` (BAHS), and two BNSH in `main`: 11,080 shaders. All bind with Mario's texture handle layout (`0x20 + 8 × slot`). The fur fins (`RenderFinFur`) use a geometry shader.
- [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md): 19,592 shaders: `Shader/*.sbfsha` (BNSH) and the gsys / ksys / terrain resource packs inside `Pack/Bootup_Graphics.pack` and `Pack/TitleBG.pack`, the particle effects in `Effect/*.sesetlist` (11,373 shaders, 101 compute), layouts (`.sblarc`) and 37 in `main`. All bind with Mario's texture handle layout; the full build had no failure and no unresolved binding.

### BAHS in agl sharcb

- **How it is stored:** agl `sharcb`, the engine utility shaders: code region at header +0x1c (size +0x18). Binary entries in the table area are 16 bytes `{code offset, 0, control size (0x880/0x88c; 0x848 in BAHS version 9, Super Mario 3D World), signed offset from this entry to the control section}`.
- **Pairing:** control sections are shared between programs, so pair by entry, never by searching for code near a control.
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../titles/010028600EBDA000/README.md) (BAHS version 9).

### Zstd files recognised by their magic

- **Symptom:** `shader_split.py` finds 0 shaders in a RomFS of zstd files named `.zst`.
- **Cause:** the split decompressed only `.zs` files.
- **Fix:** it now goes by the zstd magic (`28 b5 2f fd`) whatever the name.
- **Found on:** [Paper Mario: The Thousand-Year Door](../../titles/0100ECD018EBE000/README.md) (8,726 of the RomFS's 9,959 files, the shader archives among them). Of the other 21 games' RomFS on hand only Super Mario Galaxy's `GDDR3.zst` (a Vulkan game, no NVN split) has such a file.

### HAL's `.cmp` containers: a size-prefixed frame

- **Symptom:** the game asks for shaders the map does not have (`[RED] shader ... is not in the shader map`, hundreds of lines), and the split finds far fewer shaders than the game uses (121 against 27,288 on Kirby and the Forgotten Land).
- **Cause:** HAL keeps its assets in `.cmp` containers: a 4-byte little-endian uncompressed size, then a frame (zstd, or LZ4 in the `ubin/` map data). The split decompressed a zstd file by its magic at offset 0, so a frame that starts at offset 4 was read raw, and the shaders inside the BFRES archives of those containers were never seen.
- **Fix:** the split opens a size-prefixed frame as well (`unsized`: zstd, with a dictionary as for a plain zstd file, or LZ4) when the file's bytes 4 to 8 are a frame magic and bytes 0 to 4 are not the zstd magic. A frame whose header records a size other than the prefix is not such a container, and the file is read as it is: Tears of the Kingdom's 1,202 `Cave/…/C.crbin.<hash>/*.quad` files are a 4-byte hash (the one in their folder name) and a zstd frame, the only files with a frame at +4 in the RomFS of 39 other games on hand. A frame that records no size must decompress to exactly the prefix's size; otherwise (it does not decompress, it holds more or less, or it names a dictionary `Pack/ZsDic.pack.zs` does not have) the split prints a `[RED]` line and reads the file as it is.
- **Found on:** [Kirby and the Forgotten Land](../../titles/01004D300C5AE000/README.md): 7,201 `.cmp` files, 5,121 of them zstd frames with 19,364 BNSH inside (11.2 GB decompressed) and 2,080 LZ4 frames, all of the latter in `ubin/` (0.3 GB, and no BNSH); the same layout is in 430 `.cmpbin` files (76 zstd in `lyt/`, 354 LZ4 in `snd/`). Every zstd frame records its size, the same as its prefix; no LZ4 frame does, and each decompresses to its prefix's size. The split now finds 27,288 shaders in the base game (18,476 in `gfx/`, 8,313 in `ptcl/`, 378 in `lyt/`, 67 in the loose `shader` files, 54 in `main`), against 121 before, and 27,302 with update 1.1.0 (v65536: 14 more in `lyt/`).

### BNSH in Bezel Engine archives

- **How it is stored:** the shaders are BNSH in the `.bfsha` entries of the `.bea` archives (zstd entries, [01](../agents/01-extract.md)), most of them the engine's own in `System.nx.bea` (`_BezelSystemResources/<system>/shader/*.bfsha`: PBR shadow maps 846, post effects 770, …), the rest in the layouts' `__ArchiveShader.bnsh` and the per-archive shader packs (`.bnbshpk`), plus one BNSH in `main`.
- **Reader:** `bundle_members.py` scans each archive entry as a file of its own (`bea_members`).
- **Found on:** [Big Brain Academy: Brain vs. Brain](../../titles/0100620012D6E000/README.md) (NintendoWare Bezel Engine 1.56): 2,125 shaders in about 90 s.

### Bezel Engine 2.9 archives keep their entries inline

- **Symptom:** the split finds almost no shaders and reports `[RED] /Archive/<name>.bea: entry 0 @0x4854535341 is not an ASST entry (its shaders are left out)` for every archive (`… file(s) could not be read`); the "offset" is the bytes `ASSTH`.
- **Cause:** the 1.56 form (version 0x10100 at +8) has at +0x28 the offset of an array of entry offsets; the 2.9 form (version 0x60000) has the entries themselves there, back to back, each 0x48 bytes (its size the u32 at `ASST` +4), with an 8-byte type tag (`_G3DSHA`, `_TEXDATA`, …) at +0x1c and a 16-byte hash before the data and name offsets, which are the last two u64 of an entry in both forms.
- **Fix:** `bea_members` reads the entries in place when the array starts with `ASST`.
- **Found on:** [Super Mario Party Jamboree](../../titles/0100965017338000/README.md) (Bezel Engine 2.9, 949 archives, 127,203 entries): 25,693 shaders, against 246 (those in `main`) before, most of them in the 13,839 `.fshb` (`_G3DSHA`) entries; the split takes about 10 minutes.

### BNSH entries of GFPAK archives

- **Symptom:** a provisional split finds only a fraction of the shaders (3,126 of Pokémon Sword's 41,516).
- **Fix:** `game_freak.py` `gfpak_members` reads the BNSH entries of GFPAK archives (LZ4 entries, [01](../agents/01-extract.md)).
- **Found on:** [Pokémon Sword](../../titles/0100ABF008968000/README.md): 41,516 shaders, nearly all BNSH entries of the 7,699 GFPAK archives under `bin/archive` (the models' and effects' shader archives), beside loose BNSH files (`bin/battle/waza/model/**/*.bnsh_vsh` / `_fsh`, `bin/graphics`, `system_resource/shader`) and two in `main`. The YEBIS shaders it also draws are in `main` ([Shaders in a zlib stream in main](#shaders-in-a-zlib-stream-in-main-yebis-tfxo)).

### Oodle entries of GFPAK archives

- **Symptom:** the split counts hundreds of files as unreadable (678 on Pokémon Legends: Arceus), each with `[RED] <file>.gfpak: entry 0 has compression 3 (Oodle), which this reader does not decode`, and leaves their shaders out.
- **Cause:** every entry of Arceus's GFPAKs is compression 3, Oodle Kraken, where every entry of Sword's is LZ4 ([BNSH entries of GFPAK archives](#bnsh-entries-of-gfpak-archives)).
- **Fix:** `game_freak.py` `gfpak_members` decodes compression 3 with the game's own decoder, as it decodes [Trinity packs](#bnsh-in-trinity-packs) (`oodle`, `DM_OODLE_HOST` / `DM_OODLE_MODULES`). `profile_guess.py` `build_sources` counts the GFPAKs that hold an Oodle entry, so the NSP script sets that decoder up for the split (`oodle_packs`). `prepare/tests/test_gfpak.py` covers each compression. The reader was checked without Arceus's files: a GFPAK of 300 Kraken streams from Pokémon Scarlet's packs (28 MB raw), read by `gfpak_members`, decodes the same with Scarlet's and Z-A's `OodleLZ_Decompress`, and `build_sources` sets `oodle_packs` for it but not for an LZ4-only GFPAK.
- **Found on:** Pokémon Legends: Arceus 1.0.2 (`01001F5010DFA000`, no profile yet; `main` has `OodleLZ_Decompress`): all 678 GFPAKs under `bin/archive`, Oodle in every entry. The provisional split finds 12,851 shaders with them, 69 more than without. 73 shader map rows first appear in a GFPAK: `field/resident_release.gfpak` 40, `appli/battle_resident.gfpak` 26, `appli/system_resident.gfpak` 5, `appli/poke_dex.gfpak` 2.

### BNSH in Trinity packs

- **How it is stored:** every shader is a BNSH inside the Oodle-compressed files of `arc/data.trpfs` ([01](../agents/01-extract.md)).
- **Reader:** for any game with Trinity packs (`ONEPACK` files), `trpfs_jobs` / `trinity_shaders` in `shader_archives.py` name the packs from `data.trpfd`, decode every file with the game's own Oodle and scan it like a loose file.
- **Copies that differ:** the layout archives' control sections are 104 KB long, and their stage descriptors run 456 bytes past the control's own length (control +0x20), with bytes that differ between copies of one shader; `same_shader` compares copies only up to the control's own length.
- **Found on:** [Pokémon Legends: Z-A](../../titles/0100F43008C44000/README.md) (Game Freak's engine): 28,603 shaders (11,633 vertex, 16,845 pixel, 125 compute) and 26,051 variation pairs: the material shaders in `system_resource/gfx2/shader/NX64/env_ikkaku` (`material/standard.bnsh`, `material/transparent.bnsh`, `system/light.bnsh`, and the `special/imgui.trsha` pack with the engine's system shaders), particle effects (`.ptcl` / `.trtml` in `ik_effectdata`, 19,842 of the shaders), UI layouts (`__ArchiveShader.bnsh` in the `.truiv` packs of `uidata`) and the 40 BNSH in `main`.

### GLSLC outputs in main and in loose files

- **How it is stored:** 13 Sentinels (Vanillaware's engine) has no shader file in RomFS, whose six CRI CPK archives hold textures, scripts, CRI audio and USM movies: 838 GLSLC compiler outputs sit in `main`'s read-only segment, each referenced from a `{pointer, size, 0}` table in `.data`. Other engines keep whole outputs in loose RomFS files of their own formats (below).
- **Layout:** an output starts with the magic `0x19866891`, its total size is at +0x44, and it holds exactly one control section with the code area right after it (control +0x20 = control length); a debug section with the NV assembly and the GLSL source follows. The stage comes from SPH word 0, as for BAHS. Outputs that hold several stages, and SDK 4's outputs, are read through their section headers ([GLSLC outputs holding several stages](#glslc-outputs-holding-several-stages), [GLSLC outputs read through their section headers](#glslc-outputs-read-through-their-section-headers)).
- **Reader:** `shader_objects.py` reads them in every game's `main`, accepting only outputs that pass the control / code / length check. Loose RomFS files are searched the same way: it reads GLSLC outputs in any RomFS file no other reader takes. When the reader was written, of the other profiles' files only Metroid Dread's MSHD files held any, which `mshd_shaders` reads ([MSHD in MercurySteam's bshdat files](#mshd-in-mercurysteams-bshdat-files)).
- **Found on:**
  - [13 Sentinels: Aegis Rim](../../titles/01003FC01670C000/README.md): 838 in `main`.
  - [Fire Emblem Engage](../../titles/0100A6301214E000/README.md): 11 in `main`, Unity's own.
  - [FINAL FANTASY TACTICS - The Ivalice Chronicles](../../titles/010038B015560000/README.md): 257 whole GLSLC outputs in the engine's technique files (`*.tec`: `resources_nx/release/master/shader/*.tec`, magic `TEC\0`, each output whole after a table of parameter names) beside 49 in `main`.
  - [Absolum](../../titles/0100A83022A22000/README.md): 163 GLSLC outputs in `shaders.nx.bin` (`rom:/shaders.nx.bin`: a u32 count, then per entry a u32 hash, a u32 size and one whole output): 162 unique shaders, 83 pixel and 79 vertex, every vertex shader paired with the single-stage cover ([Single-stage programs paired with a cover](#single-stage-programs-paired-with-a-cover)). Its `.xnb` effects are XNA's D3D9 effects, MOJOSHADER linked in, which the GPU does not run.
  - [Catherine: Full Body](../../titles/0100BF00112C0000/README.md): 3,050 loose files in `data/shaders_binary` (`*.vs` / `*.ps`, one stage each, one output per file), read like FINAL FANTASY TACTICS' technique files; its vertex shaders are in two parts ([VertexA and VertexB parts merged into one vertex shader](#vertexa-and-vertexb-parts-merged-into-one-vertex-shader)).

### GLSLC outputs holding several stages

- **Symptom:** the split found no shader in the game (0 shaders).
- **Cause:** an output may hold several stages compiled together as one program (Baba Is You: the 120 outputs in `Assets.dat`, each a pixel and a vertex shader, then a reflection section), which the single-stage reader does not take.
- **Fix:** such an output is read by its section headers (+0x4c section count, section *i*'s header at +0x90 + 0x90 *i*, type 0 = GPU code; `glslc_program`; the same headers SDK 4's outputs are read through, [GLSLC outputs read through their section headers](#glslc-outputs-read-through-their-section-headers)), and its stages are paired with each other, not as single-stage programs. The NSP script now stops at the split when it finds none.
- **Found on:** [Baba Is You](../../titles/01002CD00A51C000/README.md#shaders).

### GLSLC outputs in a zip archive, and those NROs compile at run time

- **Symptom:** an NVN game's split finds none of its shipped shaders, and the ones it compiles at run time were not captured: the game's renderer is in NROs that call `glslcCompile`, and its whole RomFS is one zip.
- **Cause:** Portal keeps all its files in `game.zip` (41,416 members, Deflate or stored). The Source engine's D3D9 layer (`materialsystem.nro`) links each vertex and pixel shader combination into one program; the programs of the game's precache list (`portal/glbaseshaders.cfg`, 219 entries) ship compiled as `nxcontent/nvsb/<hash>.nvsb` (`NVSB`, version 0x65, the file's length at +8, a 0x60-byte header, then one GLSLC output holding a vertex and a pixel shader). A deflated member hides the GLSLC magic from the loose-file scan. The game compiles the rest with `glslcCompile` (its movie shaders and its own blits: 10 outputs within 30 s of boot), and the capture rule looked only for `main` holding GLSL sources and importing `glslcCompile`.
- **Fix:** `shader_zip.py` reads zip archives member by member in parallel ranges (`zip_jobs` / `zip_shaders`; `zipfile`), each member scanned like a loose file, whole GLSLC outputs included. `profile_guess.py` `shader_sources` asks for the run-time GLSLC capture when an NRO the game loads imports `glslcCompile` and a subsdk defines it (`glslc_capture`). Portal's map: 242 keys from the `.nvsb` files and 13 from the capture, 229 vertex and pixel pairs.
- **Found on:** [Portal](../../titles/01007BB017812000/README.md). No other profile's RomFS has a zip archive holding shaders.

### LZ4-chained zip members behind a VZIP preamble, and shader binaries of one stage

- **Symptom:** a Switch 2 game's RomFS is one `data.zip` that does not start with a zip's local header, zipfile reads a member of it only to stop on `Bad CRC-32`, and the split finds no shader: every member is listed as stored, yet most are smaller on disk than their file size.
- **Cause:** Star Fox's engine keeps the whole game in a zip of its own making (`vfs.zip.c`): an 18 MB `VZIP` index before the first member, and members the central directory calls stored (method 0) that are chains of 64 KB chunks, each a u32 length and an LZ4 block of that length compressed against the previous chunk as its dictionary (a chunk that would not shrink is stored raw); the CRC is the decoded data's. Its shaders are 2,828 members of a wrapper the engine calls `_vrender_shader_binary_t`: the GLSLC output magic, u32 code length, u32 control length, u32 0, a 64-bit hash, then the Ampere code area and the NVN2 control section, one stage each; `glslc_shaders` finds no section headers in it.
- **Fix:** `zip_jobs` takes a `VZIP` file as a zip too, `zip_member` decodes a stored member whose size on disk differs from its file size through the LZ4 chain (`viper_zip_member`, with the CRC checked), and `scan_blob` reads the wrapper as a single-stage program (`viper_shader`, keys `#VIPER`, paired at draw time as GLSLC outputs are). The engine's `VIPR` resource containers are scanned for an embedded NDSR file (two of them wrap `ounce-nvn2-upper_left_ndsr.bin`, the upscaler networks, 40 shaders each): `ndsr_shaders` reads it from the magic on. `prepare/tests/test_split_zip.py` covers the zip and the wrapper with synthetic bytes.
- **Found on:** [Star Fox](../../titles/0400E88025B1A000/README.md): 2,856 shaders, 1,483 vertex, 1,305 pixel and 68 compute, all in `data.zip`.

### GLSLC outputs in Criterion's Bundle 2 resources

- **Symptom:** an NVN game's split finds a few dozen shaders (`main`'s and a loose file's) and the screen stays black but for the loading indicator, with `[RED] shader … is not in the shader map` and `program has no vertex shader`; the RomFS holds `.BNDL` files that start with `bnd2`.
- **Cause:** Criterion's Bundle 2 (Burnout Paradise's format; version 3 here) keeps each resource zlib-compressed: the header gives the entry count and table offset (+0x10, +0x14), four block data offsets (+0x18) and the flags (+0x28, bit 0: compressed); a 0x50-byte entry gives the resource ID, four sizes on disk (+0x20, alignment in the top nibble), four offsets (+0x30) and the type (+0x44). Need for Speed: Hot Pursuit Remastered's `SHADERS.BNDL` holds 2,112 whole GLSLC outputs in block 1 of its type 0x8 resources, none of which a raw scan of the file can see.
- **Fix:** `shader_resources.py` reads a file that starts with `bnd2` resource by resource (`bundle_members.py` `bnd2_resources`) and scans each inflated block for GLSLC outputs (`bnd2_shaders`), by the outputs' magic rather than the resource type, whose numbering is per game. Hot Pursuit Remastered: 89 → 2,154 shaders, the 10 its first frames asked for among them.
- **Resource validation:** the reader believes no size in the file. The header and the entry table must lie inside the file, each block's data after the table and inside the file, and each block's declared size (alignment bits masked) must match what is stored; a block that declares a size and stores nothing is an error too. Inflation stops one byte past the declared size and needs a complete stream, so a size that lies cannot grow without bound. A bundle that fails is named in a red line and its shaders are left out, like any file no reader can read (`scan_file`). The platform field (+0x08) is not checked: nothing here reads it, and a big-endian bundle already fails on its version. Measured on the game: [What it needs](../../titles/010029B0118E8000/README.md#what-it-needs).
- **Version 2:** Burnout Paradise Remastered uses three block slots, 0x40-byte entries and flags at +0x24. Treating it as version 3 made valid blocks appear to start inside the entry table or have no stored bytes. On the AYN Thor all 581 stored blocks in its shader bundle inflated to their declared sizes and contained 242 GLSLC signatures in total. The font that stopped Prepare had three uncompressed blocks and no shaders. With the corrected reader, Prepare completed and published 376 shader keys with the complete-survey check enabled.
- **Found on:** [Need for Speed: Hot Pursuit Remastered](../../titles/010029B0118E8000/README.md) (version 3) and Burnout Paradise Remastered (version 2).

### G2S containers in KTGL RDB archives

- **How it is stored:** each material's shaders are a G2S container (`_S2G3000`, type KTID `0x7bcd279f`; 23,108 entries in `asset/system.rdb.bin*`, 2.3 GB inflated) of GLSLC outputs, as in 13 Sentinels' `main`, inside zlib-chunked IDRK entries ([01](../agents/01-extract.md)). One `_DOK0000` container (type `0x20a6a0bb`, the engine's system resources) holds 151 more bare GLSLC outputs, 21 of them drawn in the first battle.
- **Reader:** `shader_resources.py` maps the RDB files and inflates only entries that start with those two magics (`idrk_shaders`), and the 117 outputs in `main` as in every game. Many outputs carry 0x850-byte control sections and the compute ones have no code header, so `glslc_shaders` accepts controls from 0x760 bytes and takes the stage of headerless code from the thread group size at control +0x748. Pairs come from the single-stage cover (`separable_pairs`).
- **Found on:** [Hyrule Warriors: Age of Calamity](../../titles/01002B00111A2000/README.md) (Koei Tecmo's KTGL): 40,726 shaders (37,043 pixel, 3,440 vertex, 241 compute, 2 geometry), Mario's texture handle layout (`0x20 + 8 × slot`). [ROMANCE OF THE THREE KINGDOMS 8 REMAKE](../../titles/0100C2A01A730000/README.md)'s newer KTGL keeps them (`_S2G5000` / `6000` / `7000`, and `_DOK0000`) in `.fdata` files whose IDRK entries are LZ4 or zlib in chunks of another form ([01](../agents/01-extract.md)): 59,214 outputs there and 149 in `main`, all of them built.
- **Note:** the older KTGL of Three Houses packs the same G2S containers differently ([SPKG packages in KTGL LINKDATA](#spkg-packages-in-ktgl-linkdata)).

### SPKG packages in KTGL LINKDATA

- **How it is stored:** shader packages (`SPKG`: `patch*/nx/shader/*.spkg` and 132 entries of `DATA1.bin`) of G2S containers as in the [RDB entry](#g2s-containers-in-ktgl-rdb-archives), one `_SPK4100` package without G2S (the post effects, `DATA1.bin` entry 549), and map and model archives carrying packages of their own.
- **Reader:** `kt_shaders` inflates every LINKDATA entry and loose `*.gz` / `*.spkg` file ([01](../agents/01-extract.md)), takes every GLSLC output that passes the triple check, and scans its SARCs for BNSH; `DATA1.bin` is split into 64 scan jobs by entry range (`linkdata_jobs`).
- **Symptom:** 24 shaders before the control-length fix, 1,355 after.
- **Cause:** its GLSLC (output version 0x1d.2) writes the 0x848 / 0x850-byte controls and headerless compute code described in the RDB entry, which `glslc_shaders` used to drop. A few outputs of version 0x1d.0 keep something else at control +0x20 (odd values such as 0x136b), so a control length must be a multiple of 4; the section-header reading now takes 8 of them ([GLSLC outputs read through their section headers](#glslc-outputs-read-through-their-section-headers)).
- **Found on:** [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md) (the older KTGL).

### KTGL on NVN2: Switch 2 GLSLC outputs and LD_ / LI_ LINKDATA

- **Symptom:** the split finds almost none of a KTGL Switch 2 game's shaders: the G2S containers in its RDB entries yield nothing, and its programs name no packaged shader.
- **Cause:** the Switch 2's GLSLC writes a longer output header (the output's length at +0x5c, the section count at +0x64, section headers from +0xa8, 0x98 apart; GPU code version 0xc9 at +0x30), its NVN2 control sections are too short for the Switch 1 rule, and the game keeps more outputs in a LINKDATA pair named `LD_<name>.BIN` / `LI_<name>.IDX`, whose larger entries use zlib chunks above 0x10000 bytes.
- **Fix:** `shader_glslc.py` `glslc_layout` reads either header, `kt_archive.py` `linkdata_index` names the index of either pair, and `decomp.py` `kt_gz` takes any power of two from 0x10000 as its chunk size.
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md): 131,426 shaders on update v655360.
- **Note:** nine more shaders exist only at run time ([Built-in shaders compiled with the game's own GLSLC](#built-in-shaders-compiled-with-the-games-own-glslc)).

### GLSLC outputs in base64 in Heaps' shader cache

- **Symptom:** the NSP script stops at `the shader split found no shaders in main or the RomFS` on a game whose `main` imports `glslcCompile` and whose RomFS is one or two `.pak` files.
- **Cause:** Heaps keeps its files in a PAK archive (`PAK`, a version byte, i32 header size, i32 data size; version 1 adds a 64-character hash; then a tree of named entries, `DATA`, and the file data, which starts at the header size). Its `hxsl.CacheFile` for the Switch, `shaders.cache.nx`, holds a table of programs (`!<signature>\t<vertex hash>\t<pixel hash>`), then each stage's GLSL; the GLSL of each program's pixel stage ends with the program's GLSLC output in base64, `//BIN=<base64>#`. The output's magic is hidden by the base64, and GLSL strings are not in `main`, so neither the loose-file scan nor the GLSLC capture rule sees it.
- **Fix:** `shader_resources.py` lists a file that starts with `PAK` by its own header (`game_archives.py` `heaps_pak_files`; a file that does not parse as one, ending in `DATA`, goes on to the other readers), reads only its `shaders.cache.nx`, and decodes each comment (`heaps_shaders`). Each output holds both stages, so they pair with each other ([GLSLC outputs holding several stages](#glslc-outputs-holding-several-stages)).
- **Found on:** [Dead Cells](../../titles/0100646009FBE000/README.md): `res1.pak`, 1,222 outputs, 1,262 unique shaders and 1,222 pairs.

### GLSLC outputs in Alchemy's igArchive files

- **Symptom:** the split finds only the few GLSLC outputs in `main` (`shaders: 12 …; sources main 12`), and the RomFS is hundreds of `.pak` files that start with `IGA\x1a`, one of them named for shaders (`archives/shaders_nx.pak`). Run with such a library, the game logs `not in the shader library` for nearly every draw.
- **Cause:** Vicarious Visions' Alchemy keeps its files in igArchive archives (version 13 here). After a 0x38-byte header come a hash and a 16-byte record per file (offset, ordinal, length, mode), then three block tables of u32, u16 and u8 entries. A file whose mode is not `0xFFFFFFFF` is LZMA (mode's top 4 bits = 2) in blocks of 0x8000 bytes; the rest of the mode is the file's first entry in the table its length picks (at most 0x7F sectors of 0x800 bytes: the u8 table; at most 0x7FFF: the u16 table; else the u32 table). An entry's top bit says its block is compressed (u32 stored length, 5 LZMA property bytes, the raw stream) and its other bits are the block's sector from the file's offset; a block that did not shrink is stored as it is. The shader `.igz` files hold whole GLSLC outputs, one stage each, so their magic is in no stored byte of the archive.
- **Fix:** `shader_resources.py` lists a file that starts with `IGA\x1a` by its own tables (`game_archives.py` `iga_entries`), decodes every file in it (`iga_member`) and takes the GLSLC outputs of those that hold the magic (`iga_shaders`). Which blocks are compressed comes from the block table alone: a stored block can begin with bytes that read as a small length (65 files of this game have one). Each output is one stage, so the vertex shaders get the pixel input cover ([Single-stage programs paired with a cover](#single-stage-programs-paired-with-a-cover)).
- **Found on:** [Crash Team Racing Nitro-Fueled](../../titles/0100F9F00C696000/README.md): 401 archives, 74,311 files, 2,582 outputs in the 86 shader files of `shaders_nx.pak`, 1,933 unique shaders; none in the other 400.

### Gust's chunked zlib `.gz` files

- **Symptom:** every frame black, the title screen included, while the game runs at full rate and draws (about 19,000 NVN calls a frame), with `[RED] shader … is not in the shader map` (26 keys in the first minute) and `program has no vertex shader`; the dumped shaders (`DM_NVN_SHDUMP`) match no file byte for byte, and some differ from a split shader only in the control section's compile information (+0x7d0), which is a sign of another GLSLC compile of the same source, not of a shared section.
- **Cause:** Gust's `*.elixir.gz` files come in two forms: most are `CRAE` archives stored as they are, which the split reads like any loose file, and the rest are chunked zlib, each chunk a u32 stored length and one zlib stream (16 KB inflated, the last shorter), ended by a zero length. The post effects' archive `Data/NX/PostEffect/pe_pack.elixir.gz` is one of them, with 162 GLSLC outputs (128 keys found nowhere else, among them the frame composite and the copy passes), which a raw scan cannot see.
- **Fix:** `decomp.py` inflates a `.gz` file in that form (`gust_gz`: every chunk must be one whole zlib stream and the zero length must end the file, so another format is left alone) and scans it as a loose file. Atelier Ryza DX: 921 → 1,049 shaders, every key of the opening, title, story and field runs.
- **Found on:** [Atelier Ryza: Ever Darkness & the Secret Hideout DX](../../titles/0100199023B2E000/README.md) (Gust's engine on KTGL): 156 of its 4,112 `.gz` files are chunked zlib.

### GLSLC outputs in FromSoftware's BND3 and dvdbnd archives

- **How it is stored:** RomFS is two archives, `dvdbnd0.bdt` and `dvdbnd1.bdt` (3.6 GB), each indexed by the `.bhd5` beside it: `BHD5`, 0xff (little-endian), u32 1, u32 file size, u32 bucket count, u32 0, u64 bucket table offset; each 16-byte bucket `{u32 count, u32, u64 offset}` points at 16-byte entries `{u32 path hash, u32 size, u64 offset}` (paths only hashed). 5,184 entries are DCX containers (`DCX\0`, big-endian header, `DFLT` = a zlib stream at +0x4c), most of them BND3 archives (28-byte entries `{u8 flags, i32 size, u64 offset, i32 ID, u32 name offset, i32 unpacked size}` in formats 0x5c / 0x7c). Six BND3 archives in `dvdbnd0.bdt` hold the shaders, one GLSLC output per entry (`.vpo` vertex, `.fpo` pixel, named `Shader/FRPG_Sfx/NVNShaderBinary/ps/…` or by base name in the two FLVER material archives, 2,602 + 486 entries).
- **Reader:** `game_archives.py` `bhd5_entries`, `bundle_members.py` `undcx`, `bundle_members.py` `bnd3_members`, `shader_resources.py` `bdt_shaders`, in 64 jobs by entry range, about 10 s. Only archives that contain a GLSLC magic are parsed (the others use format 0x78).
- **Note:** SDK 4's GLSLC needs its section headers read ([GLSLC outputs read through their section headers](#glslc-outputs-read-through-their-section-headers)).
- **Found on:** [DARK SOULS: REMASTERED](../../titles/01004AB00A260000/README.md).

### MSHD in MercurySteam's bshdat files

- **How it is stored:** `system/shd/*.bshdat`, the only place the game's shaders live (nothing in `main` or the `.pkg` packs). Each stage is a control section, whose length is at control +0x20, sometimes followed by a small compiler-option table (`fastmath true`), then the code area at the next code header. Every file holds vertex / pixel stages in alternating order (1, 2 or 4 programs) and is paired two by two.
- The control section carries NV assembly text after its first 0x880 bytes, and the SASS disassembly follows each code area, so the binding layout can be read straight from the files (`TEX` / `TEXS` handle immediates).
- **Reader:** `mshd_shaders`.
- **Found on:** [Metroid Dread](../../titles/010093801237C000/README.md) (MercurySteam's engine): 478 files, 1,342 stages, 1,010 unique keys (359 vertex, 651 pixel), 659 pairs.

### SDF definitions in RE Engine PAKs

- **How it is stored:** shader definitions (`SDF\0`, 2,685 files in the PAK view, [01](../agents/01-extract.md)): u16 version 1, u16 entry count, u64, then 0x108-byte entries from +0x10. Entry +0x10 holds six u64 offsets (vertex, hull, domain, geometry, pixel, compute; 0 = none), each to `{u32 control length, u32 code length}` followed by the control section (0x880 bytes) and the code area; compute code has no header. An entry's stages are one program, so its vertex / pixel stages are a pair. Empty definitions are 16 bytes of version 0.
- `kpka_jobs` takes the newest copy of each path. `kpka_shaders` probes four decompressed bytes and reads the full entry for SDF or OCIO. During a phone search, jobs on the same Zstandard member of a NUP map one shared temporary file. If that would leave less than 2 GiB free or the volume fills, the reader checks the frame through its trailer and carries a forward decoder between jobs. A backward read beyond its retained bytes (up to 1 MiB) restarts the frame. Entry and shader order stay the same.
- **PAK header features:** each bit of the u16 at +6 adds a table after the entry table, in this order: 0x10 a u32, 4 nine bytes, 0x40 `{u32 count, u32, count 16-byte records}`, 8 the 128-byte key of an encrypted entry table, 0x20 the block table (`kpka_blocks`). The entries locate every file without the first three, so `kpka_head` only steps over them to reach the block table. An encrypted entry table (8) and any other bit are refused by name. The layout of 4, 0x10 and 0x40 comes from two public readers of the PC releases (Ekey's REE.PAK.Tool, eigeen's ree-pak-rs). It is checked on made-up PAKs, not yet on a Switch 2 game's.
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md): 63,111 shaders (30,233 vertex, 21,475 pixel, 11,271 compute, 53 geometry, 33 hull, 46 domain) and 102,345 pairs, in 5 s with 12 jobs.

### Shader records in Snowdrop SDF data slices

- **Symptom:** the split finds no shaders in a RomFS made of `.sdfdata`, `.sdftoc` and `.sdfver` files.
- **Cause:** Snowdrop stores the shaders in individually compressed records inside its `BERG` data slices. A cache record can itself be wrapped in an SDF zstd chunk. These SDF archives are a different format from RE Engine's shader definitions above. A shader record has a 20-byte header `{u32 codec, flags, 0, raw length, stored length}`: `0xabcd00c5` precedes zlib data, `0xabcd00c6` a zstd frame; reflection data precedes the NVN sections inside it. Both supplied games use SDF version 22, so that version does not select the codec.
- **Fix:** `shader_resources.py` recognizes `BERG` by magic and reads the length-delimited compressed records (`snowdrop_shaders`). Every control section is followed immediately by its code, with lengths from control +0x20 and +0x704; they are byte-packed, so a control need not be aligned. A single record can hold more than one shader. Each section must pass the control / code / stage checks. Programs hold one stage, and the vertex shaders take the [single-stage cover](#single-stage-programs-paired-with-a-cover). The reader also peeks at each zstd frame's decoded header and finishes only frames beginning with a cache record. This finds nested records without treating a coincidental frame magic or a bare frame containing control-like bytes as a shader asset.
- **Switch 2 records:** an NVN2 control section names its own length at +0x30 and its code length at +0x44, not at +0x20 and +0x704. Read as an NVN section it failed the checks and was passed over without a word, so a Switch 2 game's slices seemed to hold no shaders. `snowdrop_shaders` now reads it by its own fields, pairs one whose code is elsewhere in the record as the generic finder does (`gen_loose`), and counts one it cannot pair as unreadable. Checked on made-up slices only (`test_split_objects.py`).
- **DLC:** additional shader records ship in the DLC's data slices. The NSP script includes each extracted DLC RomFS as an extra shader root, without an ExeFS module, and fingerprints its index and extraction timestamps for split reuse. Vulkan and OpenGL builds include the DLC roots too. When installing or removing optional DLC changes an NVN shader union, the script uses an external profile with new shader tables only after every non-DLC shader row and fact matches the registered tables; package indices may change. The registered module builds, settings and build-gated cuts are preserved. A cached proof of this comparison permits repeat builds to reuse the split.
- **Found on:** [Mario + Rabbids Sparks of Hope](../../titles/0100317013770000/README.md) (zstd); [Mario + Rabbids Kingdom Battle](../../titles/010067300059A000/README.md) (zlib records, some wrapped in zstd chunks; shorter control sections and headerless compute code).

### CompiledBytecode resources in Frostbite superbundles

- **Symptom:** the survey finds no shader container in a RomFS of `.toc` and `.cas` files (`Data/NX`, `Patch/NX`, `Data/layout.toc`, `Data/initfs_NX`); the split reads every file loosely and finds nothing.
- **Cause:** Frostbite keeps its data in bundles that superbundle tables (`.toc`, magic `00 D1 CE 01`) list, the bundles' manifests and items in the install chunks' cas files, each item in blocks of at most 256 KB compressed with Oodle Leviathan (`8C 0C`). A toc entry gives each item's cas file by an 8-byte cas id (Data or Patch, the install chunk's `persistentIndex` from `layout.toc`, the cas number), its offset and stored size; items of one bundle need not lie together. The NVN shaders are the bundles' `CompiledBytecode` resources (`shaders/bytecode/<GUID>`, res type `0x0e2b02f7`, the type name's hash): a 0x20-byte header, then a `VNVN` record (`fb::NvnCustomShaderData` of the renderer NRO) with one control section and code area at offsets its trailer gives. `ShaderBlockDepot` resources hold parameter blocks only.
- **Fix:** `prepare/formats/frostbite.py` reads `layout.toc`'s install chunks (a DbObject), every toc's bundle entries, the manifests and the blocks; `shader_resources.py` (`frostbite_jobs`, `frostbite_shaders`) decodes each `CompiledBytecode` resource with the game's own Oodle, as for Trinity packs, and leaves the `.toc` and `.cas` files out of the loose scan. `profile_guess.py` turns the Oodle decoder on for a RomFS with `Data/layout.toc`. Data and Patch are read alike: keys are content hashes, so a base copy the update replaced only adds an unused shader. The resources name no vertex / pixel pairs (Frostbite pairs them in its pipeline data), so the tables have none.
- **Found on:** [EA SPORTS FC 27](../../titles/0100C49025D3E000/README.md) (Frostbite 2025.1.2): 83,325 bundles, 10,401 resources, 10,342 shaders (3,738 vertex, 3,306 pixel, 3,298 compute), 35 MB stored; the split takes about 6 s.

### SPK shader package in an MT Framework ARC

- **How it is stored:** the engine's one shader package, `sc\NX_64\root` (`SPK\0`, type hash `0x02358e1a`) in `nativeNXx64/sa/NX_64/root.arc` ([01](../agents/01-extract.md)). After the package's tables every shader is a code area followed directly by its control section, back to back to the end of the file: 230 vertex shaders, then 230 pixel shaders.
- **Reader:** each control section names its code length (+0x704), so the code is the bytes right before it, and every block must start where the previous one ended (`mtspk_shaders`). The tables that say which vertex and pixel shaders the engine combines are not read: the vertex shaders are paired with the single-stage cover (one pixel shader reads every input any of them reads).
- **Note:** `CustomShaderPackage.mfx` (`MFX\0`, the effect descriptions) holds no shader code, and neither `main` nor any other ARC entry does.
- **Found on:** [The Great Ace Attorney Chronicles](../../titles/010036E00FB20000/README.md) (Capcom's MT Framework): all 460 build, with Mario's binding layout; every binding decodes.

### PKZ version 1 archives

- **Symptom:** `[RED] ... PKZ version 0x10000: only 0x20000 is known` stops the shader split.
- **Cause:** the PKZ reader accepted only the version first found on Bayonetta 3. Version `0x10000` uses the same 0x20-byte header, 0x20-byte entries and relative name offsets; the last header word is zero rather than a v2 alignment. The named compression method still determines how each entry is decoded.
- **Fix:** `game_archives.py` accepts both `0x10000` and `0x20000`, retaining rejection of unknown versions. The existing Zstandard decoder and DAT/shader scanners handle the contents. Synthetic directory fixtures cover both versions in `prepare/tests/test_pkz.py`.
- **Found on:** [ASTRAL CHAIN](../../titles/01007300020FA000/README.md).

### PlatinumGames' shader objects

- PlatinumGames' shader objects: `VSO\0` / `PSO\0` / `CSO\0` / `HSO\0` / `DSO\0` (the stage), u32 compiler version, u32 control length, u32 control offset (0x18), u32 code length, u32 code offset, and nothing else. The engine makes a program of each and binds them per stage at draw time, so they are single-stage programs, paired with a cover pixel shader (`shader_objects.py` `pg_shader`; the archives: [01](../agents/01-extract.md)). It finds its built-in ones by name (`hwfillcolor.vso`, …) and checks each object's GPU code version against the driver's (the NVN layer reports the translator's supported GPU-code range: [Newest GPU code version reported by the driver](nvn-objects.md#newest-gpu-code-version-reported-by-the-driver), SDK 13.3.2).
- **Found on:** [Bayonetta 3](../../titles/01004A4010FEA000/README.md): 8,024 objects in `root_000.pkz` (`shader.dat`, `shader2.dat`, `shadereff*.dat`, `autoshadereff.dat`); 6,424 distinct keys (4,288 pixel, 2,047 vertex, 78 compute, 6 domain, 5 hull).

### Size-delimited PlatinumGames shader objects

- **Symptom:** the split finds zero shaders and refuses the shader build, although the CPK's DAT archives contain the objects passed to NVN at boot.
- **Cause:** another PlatinumGames wrapper stores a binding table before the code and control sections, rather than the stage-tagged object above or a BNSH file: u32 prefix length (including that word), binding bytes, u32 code length, code, u32 control length, control. The observed prefix is `0x88` bytes and the control section `0x880` bytes.
- **Fix:** `shader_objects.py` `pg_sized_shader` recognizes the self-described section boundaries and NVN magics (`0x12345678` for graphics code, `0x12345679` for compute, `0x98761234` for control). The prefix must be aligned and in bounds, both sections must fit, the record must end with its control section, and the control's code length at `+0x704` must agree. Graphics stages come from SPH; the compute magic identifies compute. The reader emits `#PGSO` records so the existing single-stage cover pairing applies. Recognition needs no title or filename rule, and the shader translation chain is unchanged.
- **Found on:** [NieR:Automata The End of YoRHa Edition](../../titles/010056B015FE8000/README.md): the objects in five DAT shader archives inside `data000.cpk`; the game note records the census and the runtime-key checks.

### BNSH files in PlatinumGames DAT archives inside CRI CPK archives

- PlatinumGames' engine in its Wii U form keeps its shaders as BNSH files of one stage each, the `.vso` / `.pso` members of PlatinumGames DAT archives (`shader.dat`, `shader2.dat`, `shadereff.dat`) inside a CRI CPK archive, all CRILAYLA-compressed ([01](../agents/01-extract.md) has the CPK layout). `prepare/formats/cpk.py` reads the @UTF tables (and the masked ones of Unicorn Overlord's CPKs, the same tables as before once unmasked), the TOC and CRILAYLA (a decoder over a bit string, about 29 MB/s); `shader_archives.py` `cpk_jobs` splits the CPKs into jobs and scans each entry (a CPK it cannot read is scanned as one file, with a `[RED]` line).
- Each file is one variation with one stage, so the split pairs nothing; as in Hades II, the vertex shaders write every output their pixel shaders read and no pipeline failed to link.
- **Found on:** [Bayonetta 2](../../titles/01007960049A0000/README.md): 1,856 distinct keys (1,547 pixel, 309 vertex) in `shader.dat`, `shader2.dat` and `shadereff.dat` of `data000.cpk` (the split about 2.5 minutes); [Bayonetta](../../titles/010076F0049A2000/README.md): 458 distinct keys (236 pixel, 222 vertex), the members of `shader.dat` in `data00.cpk` (about 1.7 minutes). All build for both.
- **Not checked:** 13 Sentinels and Catherine: Full Body's CPKs (no files on the drives).

### Monolith ARH1, XBC1 and HCPS/SLCT shader containers

- **Symptom:** archive or loose asset shaders are absent from the map; only boot shaders in `main` are found, sometimes reported as raw controls with no identified code area.
- **Cause:** Monolith uses ARH1/ARD archives and XBC1 streams. HCPS shader containers live inside models, map streams and standalone shader files; a standalone SLCT in `main` omits the HCPS header.
- **Fix:** `shader_split.py` reconstructs paths from the ARH1 XOR trie, reads bounded archive entries in parallel, and decodes stored/zlib/zstd XBC1 streams recursively. The ARH stored size excludes an XBC1 wrapper's 48 bytes. Decoded members are searched for both HCPS and complete GLSLC outputs (effect asset packs); compressed literals are visited only after decoding. HCPS's SLCT/NVSD descriptors locate each variant's control and code ranges; a vertex bundle can include geometry, so stages are split by each control's own lengths. Text-bearing controls advance at eight-byte alignment. Standalone SLCT sections use offsets relative to their own start. Source-only HCPS containers with empty code/control ranges hold no NVN binaries. Pairs stay within their program variant. Synthetic fixtures cover wrapper bounds, embedded geometry, variants, standalone offsets and compressed streams containing literal container magics.
- **ARH2 and mixed HCPS:** ARH2 replaces paths with hashes and records disk sizes including the XBC1 wrapper. The reader accumulates aligned disk sizes, checks the index and each member against its data file, and shares the ARH1 extraction path. HCPS assets may contain both Maxwell and NVN2 programs; each control's version selects its length fields and stage decoder. Treating every control as Maxwell discards an archive job at a short NVN2 control. Synthetic fixtures cover both formats in one asset, alignment, empty members and invalid bounds. Adapted from upstream nxnative `aa9e0ff71d93` by a fork; found on Xenoblade Chronicles X: Definitive Edition (`0100453019AA8000`).
- **Nested effect compression:** Firehawk WIPAC resources can wrap their `BlShaderArchive` GLSLC programs in `cmp\0zlib`: an eight-byte signature, little-endian stored/raw u32 lengths, then zlib. This layer lives inside the decoded XBC1 entry. The recursive reader checks both lengths and the end of the stream; it excludes these compressed ranges from raw container scans too. The four initially missing geometry/pixel keys and two additional vertex/pixel keys from Xenoblade Chronicles 3's opening match `/effect/fld/ma01a.wipac` after this decoding. Synthetic tests cover nested literal streams and incorrect sizes.
- **Loose containers:** HCPS programs, XBC1 streams, DRSM model streams and compressed effect resources also occur outside ARH/ARD archives. Both the file scanner and nested-container scanner dispatch their headers to the same recursive decoder, before the generic shader-magic filter. Otherwise even a complete loose HCPS program is discarded. Synthetic file scans cover direct programs, compressed programs and several embedded streams, independent of filename suffix.
- **Found on:** [Xenoblade Chronicles 3](../../titles/010074F013262000/README.md#files-and-shaders), whose note records the census and runtime key checks; [Xenoblade Chronicles 2](../../titles/0100E95004038000/README.md#files-and-shaders), with the same archive and standalone SLCT layouts on SDK 3.5.0; [Xenoblade Chronicles: Definitive Edition](../../titles/0100FF500E34A000/README.md#files-and-shaders), with loose containers.
- **Format references:** [ARH1 layout](https://github.com/roccodev/ard-tools/blob/master/docs/arh1.md), [xc3_lib shader structures](https://github.com/ScanMountGoat/xc3_lib/blob/main/xc3_lib/src/spch.rs). The reader's lengths and keys were checked against the supplied game files.

### Needle shader containers in main and GFD archives

- **Symptom:** the split finds no shaders, although `main` contains NVN control sections; it reports that no data record or code-address pair identifies their code areas.
- **Cause:** Needle keeps independent shader programs in `HNSHV002` containers, embedded in `main` and in GFD's GSC files inside CRI CPK archives. These are neither GLSLC outputs nor BNSH files. A container can hold many variants separated by reflection metadata.
- **Fix:** `shader_objects.py` `needle_shaders` uses the container's big-endian whole length at +8, then the little-endian NVN section descriptors: 0x90 bytes immediately before each control section, with control offset, code offset, code length and control length at +0x30. Both regions must fit within that container, and the control/code headers and lengths must agree. Graphics stages come from SPH; headerless compute stages from the control's thread-group dimensions. Each program is paired with the single-stage cover, since its draw-time partner is not recorded by this wrapper. Synthetic fixtures check embedded variants, compute, length mismatches and container boundaries.
- **Found on:** [Persona 5 Royal](../../titles/01005CA01580E000/README.md#shaders), with 0x850-byte control sections. The game note records counts and runtime coverage.

### Shaders in a zlib stream in main (YEBIS .tfxo)

- **Symptom:** shaders the game draws are missing from the map (`DM_NVN_SHDUMP`), in no RomFS file and no module, stored or LZ4, and not compiled at run time.
- **Cause:** Silicon Studio's YEBIS post-effect library (bloom, glare, depth of field, vignette; `C:/workspace/YEBIS_draft/src/GPU/…` in `main`) keeps its shaders in a zlib stream in `main`: YEBIS's `.tfxo file`, a text header (the shader count, `hlsl`, `TexUtil_NVN_NX`, the technique list) and the shaders, each a control section (its own length 0x850 on SDK 7) directly followed by its code area.
- **Fix:** `shader_objects.py` inflates it and reads the shaders as single-stage programs (`tfxo_streams`, `tfxo_shaders`).
- **Found on:** [Pokémon Sword](../../titles/0100ABF008968000/README.md): after the [GFPAK reader](#bnsh-entries-of-gfpak-archives), 38 shaders the opening drew were still missing; none was a patched copy of a split shader (the nearest ones of the same length differ in hundreds of bytes). `main` imports `glslcCompile` from `subsdk1` but never calls it and holds no GLSL source. The only zlib stream in `main` that inflates (`main+0x1c98ed9`, 39.5 MB) holds 3,155 shaders (3,015 distinct, 3,112 pixel and 43 vertex); they covered all 38.
- **Check:** a temporary trace in `nvnProgramSetShaders` (the key's code and control addresses, a backtrace and the heap around them) showed control sections packed back to back with technique names such as `ps_BrightPassT1_THRESHOLD_LUMINANCE_S1` beside them; the names are in `main`, and so is the data.

### Loose control sections and code areas in main (Bink 2)

- **Symptom:** two `[RED] shader … is not in the shader map` lines and `program has no vertex shader` as the opening movie starts; every movie drew white.
- **Cause:** the movie player (Bink 2's Unity plugin) builds its programs from 32 control sections and code areas in `main`'s read-only segment that are in no GLSLC output and no BNSH file. 26 are 0x20-byte records in two tables in `.data` (`{code area pointer, control section pointer, u32 code length, u32 control length}`, both pointers relative relocations); the code takes the other 6 by address (`adrp` + `add` to the control section and, a few instructions away, to the code area it copies with `memcpy`), the code area right after the control section's own length (+0x20, 16-byte aligned) or right before it, and two control sections share one code area. The 8 compute shaders' code areas have no header (SDK 10).
- **Fix:** the reader (`raw_shaders`) takes them. Both neighbours can pass the header and length checks, so it takes only a code area the code builds the address of, the nearest one to the control section's.
- **Found on:** [Advance Wars 1+2: Re-Boot Camp](../../titles/0100300012F2A000/README.md) (Unity 2020.2 with Bink 2's Unity plugin). Of 25 `main`s on hand no other has such control sections.

### SNVN program records in Retro Studios' RFRM forms

- **Symptom:** the provisional split finds only `main`'s 294 GLSLC outputs; the 3D scene and the title logo are magenta, with `[RED] shader … is not in the shader map` lines.
- **How it is stored:** Retro's files are RFRM forms (`RFRM`, big-endian u64 data length, u64, then the form type and two u32 versions; chunks inside are a fourcc, u64 length, two u32 versions, then the data). `MaterialArchive.arc` is one `MTRL` form holding an `SDX ` chunk (the same materials' D3D bytecode, 3,468 DXBC programs) and an `SNVN` chunk (the NVN ones). The `.pak` files are `PACK` forms whose `ADIR` chunk lists the resources (u32 count, then 36-byte entries: fourcc type, 16-byte GUID, big-endian u64 offset and length); each `MTRL` resource is an RFRM form whose data is one zlib stream holding another `MTRL` form with an `SNVN` chunk. An SNVN program record is a big-endian u32 code length, u32 control length, a byte, u32 stream length, then a zlib stream that inflates to the program's code areas back to back followed by their control sections in the same order (0x840 bytes each on SDK 4). The chunk's tables differ between files, so the reader finds the records by their own lengths: a stream whose header ends where it says and that inflates to exactly code + control bytes.
- **Startup archive in `main`:** the first programs the game builds (the `CGraphicsUtilCache` quads that draw the title logo) come from a startup material archive compressed into `main` (`NMaterialStartup::get_startup_archive_compressed_buffer`, 5,870 bytes; `NMaterialArchive::ImportStartupArchive` inflates it at boot). Its `CBufferedCompression` header is a type byte (1: LZSS on 8-bit units, `CLZSSDecompressor::DecompressBuffer8`) and three zero bytes; the data inflates to an `MTRL` form like `MaterialArchive.arc`'s. Its programs share code areas with `MaterialArchive.arc`'s but differ in control +0x7d0 (a per-program value), so their keys are their own.
- **Little-endian forms (Metroid Prime Remastered):** the same forms with every length, count and record header little-endian (`rfrm_order` tells the order from the u64 length: the reading that is a length is the small one). A pack's first chunk is a `TOCC` form holding the `ADIR` chunk, whose entries are 52 bytes: fourcc type, GUID, two u32 versions, u64 offset, u64 length and u64 stored length (shorter for a compressed resource; none of the 778 `MTRL` resources is). An `MTRL` resource's zlib stream inflates to an `EXPT` chunk and then the `MTRL` form. Control sections are SDK 12's 0x880 bytes, and four vertex stages of `MaterialArchive.arc` carry 0xc0 bytes more than their own length (+0x20) says: GLSLC's extra data at +0x7e8 (offset 0x880) / +0x7ec (length) / +0x7f0 (16 entries of 12 bytes), which the reader steps over to reach the next stage's section.
- **Reader:** `rfrm_shaders`, `snvn_records`, `retro_main_forms` in `shader_retro.py` and `retro_lzss8` in `decomp.py`; each record is one program, so its stages pair with each other.
- **Found on:** [Donkey Kong Country: Tropical Freeze](../../titles/0100C1F0051B6000/README.md) (SDK 4.4.0): 24,098 shaders (11,644 vertex, 11,734 pixel, 720 geometry, which run as compute kernels): 3,460 first seen in `MaterialArchive.arc` (its 3,468 stages), the rest in the 795 `MTRL` resources of the packs, 8 in the startup archive and 294 GLSLC outputs in `main`; about 8 s.
- **Also found on:** [Metroid Prime Remastered](../../titles/010012101468C000/README.md) (SDK 12.3.1, little-endian): 40,483 shaders (20,233 vertex, 20,233 pixel, 12 geometry, 5 compute): 1,141 stages in `MaterialArchive.arc`, the rest in the 778 `MTRL` resources of the world, preload and UI packs, and 8 in the startup archive (`main+0x1d0e7a4`, the same `CBufferedCompression` type 1); `main` holds no GLSLC output. Tropical Freeze's split gives the same 80,212 stages from its 76 RFRM files with the byte-order-aware reader.

### MGFX effects in MonoGame XNB files

- **How it is stored:** the 13 XNB files in `Content/Effects` (XNB platform `S`, uncompressed, read by `EffectReader`) each hold one MGFX effect, and `main` holds SpriteBatch's built-in one; no other file and no GLSLC output. A compressed XNB (MonoGame's LZX flag 0x80 or LZ4 flag 0x40, as in Stardew Valley) is decompressed first (`xnb_decompress`).
- **Layout:** MGFX version 8 is MonoGame's own layout: `MGFX`, u8 version, u8 profile, u32 effect key, the constant buffers, then each shader as u8 vertex (1) / pixel (0), u32 length, the bytecode (u32 control length, the control section, u32 code length, the code area: GLSLC's output without its header), the samplers, the constant buffer indices and an attribute list (as MonoGame's OpenGL backend writes it), then the parameters and the techniques with their passes (`mgfx_effect`).
- **Reader:** the reader parses every effect to its end, which checks the layout; in `main`, four bytes `MGFX` count only when version 8 and a control section follow.
- **Pairing:** a pass names its vertex and pixel shader by index, 255 for none, and 10 of the 13 effects have no vertex shader: SpriteBatch binds its own and the effect's pass only replaces the pixel shader. Vertex and pixel shaders therefore combine across effects, and they are paired as single-stage programs.
- **Found on:** [Celeste](../../titles/01002B30028F6000/README.md) (MonoGame for the Switch, its C# compiled to C++ by Sickhead's BRUTE): 26 shaders (20 pixel, 6 vertex), all with Mario's binding layout; every binding decodes. [Stardew Valley](../../titles/0100E65002BB8000/README.md) (compressed XNB).

### MGFX version 5 effects (MonoGame 3.0)

- **Symptom:** the NSP script's split stops with `[RED] 24 file(s) could not be read`, each `an XNB effect without an MGFX version 8 effect of NVN shaders`.
- **Cause:** MonoGame 3.0's EffectReader (`MonoGame.Framework, Version=3.0.0.0` in the XNB) writes MGFX version 5: `MGFX`, u8 version, u8 profile and no effect key; constant buffers without names (i16 size, u8 count, {u8 parameter, u16 offset}); each shader's bytecode is a whole GLSLC output of one stage (magic 0x19866891, its +0x44 length equal to the shader's), not a control section and a code area; and the shaders are in MonoGame's DirectX layout: samplers without names and no attribute list. The parameters and techniques are version 8's. The length in front of `MGFX` in the XNB runs about 0xff0 bytes past the effect, all zeros.
- **Fix:** `mgfx_effect` reads version 5 too, taking each shader through `glslc_shaders`; an XNB effect may end in zeros. The 7 `.dx11.mgfxo` files in `Resources` (MonoGame's stock effects) are version 5 as well: 5 hold GLSLC outputs and are read the same way, `EnvironmentMapEffect` and `SkinnedEffect` hold only DirectX bytecode and give no shader.
- **Found on:** [Bastion](../../titles/010038600B27E000/README.md): 72 shaders, 24 pixel shaders in `Content/Effects` (no vertex shader: SpriteBatch's own pairs with them) and 48 in `Resources`.

### Unity 2020.3 Shader objects in UnityFS bundles

- **How it is stored:** Unity 2020.3 keeps each shader's compiled programs in its `Shader` object (class 48), in UnityFS bundles (`StreamingAssets/aa`) and in the player's own serialized files (`data.unity3d`, `Resources/unity default resources`).
- **Reader:** `prepare/formats/unityfs.py` reads them: UnityFS blocks (LZ4 / LZMA), the serialized file, the object through its type tree, then `compressedBlob` per platform (LZ4 segments; each segment starts with a u32 count and 12-byte `{offset, length, segment}` entries).
- **Type trees:** the player's files have no type trees; they borrow the bundles' `Shader` tree with the same type hash (same Unity build, same layout). Type-tree strings with the high bit set index Unity's common string table, which `unityfs.common_strings` reads from the game's own `main` (`AABB\0AnimationClip\0…`).
- **Program code:** on Switch every subprogram is one whole NVN program. Its code is a 0x60-byte header of four `i32 ×6` arrays indexed by NVN stage (0 vertex, 1 fragment, 2 geometry, 3 tess control, 4 tess evaluation, 5 compute): an unused / scratch size, the block offset from +0x60 (−1 = no stage), the control size and the code size. Each block is the control section followed by the code area. The vertex and fragment stages of one program form a pair.
- **Found on:** [Fire Emblem Engage](../../titles/0100A6301214E000/README.md): 209 `Shader` objects in 188 bundles plus the engine files, 9,269 stage shaders (4,634 vertex / pixel pairs and one geometry shader), no compute shaders.

### Legacy Unity stages lose their pass partners

- **Symptom:** `failed to create render pipeline` with a fragment `user(locn1)` input missing from the vertex output, while the split found all shaders but almost no vertex / pixel pairs.
- **Cause:** before Unity 2019.3 each blob entry contains one stage. The vertex and pixel variants of a parsed pass have different blob indices, so pairing by the source's `#var<platform>.<index>` connects none of them. Without its pixel partner, output padding does not know which unwritten vertex attributes the fragment shader reads. Return of the Obra Dinn's `OneBit/Rope` has vertex blob 0 with pixel blob 8 and vertex blob 28 with pixel blob 35; both fragment stages read generic locations 0–4.
- **Fix:** `unity_pass_pairs` in `shader_unity.py` reads the stages listed by each parsed pass, separately per platform, and pairs its vertex stages with a deterministic pixel-input cover in the supplemental `pso_pairs.tsv`. This covers every input used by the pass's pixel variants without depending on equal stage keyword lists or generating every combination. Existing evidence-pair tables, combined-stage Unity programs and source labels stay unchanged; profiles without a stored supplemental table take the generated one beside the shader package.
- **Found on:** [Return of the Obra Dinn](../../titles/010032E00E6E2000/README.md) (Unity 2017.4.28f1, 1.0.1): the two `OneBit/Rope` pipeline failures reported in PR #427.

### Unity 2022 Shader objects with parameter blobs

- **How it is stored:** the program code keeps the 0x60-byte stage header ([Unity 2020.3 Shader objects in UnityFS bundles](#unity-20203-shader-objects-in-unityfs-bundles)), but two things changed. From Unity 2022 the blob also holds each program's parameter tables as entries of their own (the parsed form's `m_ParameterBlobIndices`; their bytes start `PGlobals`), and the player's programs are listed in `m_PlayerSubPrograms[tier][].m_BlobIndex` (`m_SubPrograms` is empty).
- **Reader:** `unity_code_blobs` keeps only those player programs. UnityPy's type trees for 2020.3 (Engage) and 2021.3 have neither field, so those read every entry as before. Subprogram version 202012090 (from Unity 2021.2) also has no local keyword list, so `unityfs.subprogram` reads no second keyword array (with one it read the code length as a keyword count).
- **Type trees:** the player's serialized files have no type trees and the Addressables bundles hold no `Shader`, except the `unitybuiltinshaders` bundle, whose tree has the same hash and is borrowed in the second pass.
- **Found on:** [Ace Attorney Investigations Collection](../../titles/010005501E68C000/README.md) (Unity 2022.3.17f1): 4,951 stage shaders: 2,475 vertex / pixel pairs (4,294 in the player's files, 517 built-ins, 140 in bundles) and one geometry shader.
- **Note:** armyja's issue #17 proposed UnityPy and a reader of its own; neither was needed.

### Unity Shader layouts written out for players without bundles

- **Symptom:** the split stopped with `no bundle has a Shader type tree of the same hash to borrow`.
- **Cause:** a Unity player with no bundle to borrow a tree from: its serialized files have no type trees, and no bundle carries a `Shader` tree of the same hash.
- **Fix:** `unityfs.py` carries the layouts written out (`KNOWN_TREES`; `tree_from_layout` builds the tree a file with type trees would have), and the split's second pass gives one to the stripped files when no bundle lent a tree of that hash. Only there: taken in the first pass, Ace Attorney Investigations Collection's player files came before its `unitybuiltinshaders` bundle and the built-ins' source column and package indices moved, while with the second pass its tables come out byte-identical. The structs both the 2020.3 and 2022.3 layouts share are written once (`_SHADER_COMMON`), and the 2022.3 layout comes out byte-identical.
- **Found on:**
  - [Brain Memory Training Academy](../../titles/0100F5D01DA3A000/README.md) (Unity 2022.3.5f1: only `Data/*.assets`, `level*` and the two engine files in `Data/Resources`, none with type trees). The `Shader` type hash there (`ea424a5f…`) is the one in Ace Attorney Investigations Collection's bundles (2022.3.17f1): the same layout, about 30 structs. Checked against Ace Attorney's own tree: the same 2,324 nodes with the same alignment flags, and its 40 bundle `Shader` objects decode identically with either. 496 stage shaders: 439 engine built-ins, 46 of the game's, 11 of the player's in `main`, and the built-in VR blit's geometry shader, which does not build.
  - [Patrick's Parabox](../../titles/0100E44016C22000/README.md) (Unity 2020.3.30f1, built-in shaders only, no bundles) stopped there with hash `a30e3dcf…`, which one 18 KB shader bundle of Fire Emblem Engage (2020.3.18f1) carries; its tree is now in the table too (`SHADER_2020_3`: per subprogram global and local keyword indices, every subprogram in `m_SubPrograms`, no parameter blobs, keyword names or stage counts), equal to Engage's node for node (2,179 nodes, the alignment flags included), and each of the game's 48 `Shader` objects reads to its exact end.
  - [Raging Loop](../../titles/010020400E1C2000/README.md) (Unity 2018.3.10f1, no bundles: 48 `Shader` objects in `Data/*.assets` and `Data/Resources`) stopped there with hash `8db76007…`, and no game of that Unity version with a bundle was at hand, so `SHADER_2018_3` is written from AssetRipper's TypeTreeDumps (`StructsDump/release/2018.3.10f1.dump`), checked node for node against the dump (1,325 nodes, the alignment flags included). It is a layout of its own, older than the common structs: no conservative raster state, `BufferBinding` without `m_ArraySize`, `ConstantBuffer` without `m_IsPartialCB`, the parameters in each subprogram and no `m_CommonParameters`, one segment per platform (the pre-2019.3 form Cuphead's trees gave `shader_programs`). Each of the 48 objects reads to its exact end: 450 subprograms of version 201802150 (older than the local keyword list, which starts at 201806140).
  - [Return of the Obra Dinn](../../titles/010032E00E6E2000/README.md) (Unity 2017.4.28f1): hash `266d5311…`. `SHADER_2017_4` derives from the 2018.3 layout by removing `m_HasProceduralInstancingVariant` and `m_NonModifiableTextures`, with the instancing flag retaining the alignment. It matches all 1,313 nodes and alignment flags in [AssetRipper's release type tree](https://github.com/AssetRipper/TypeTreeDumps/blob/main/StructsDump/release/2017.4.28f1.dump); the game note records the object census and exact-end checks.
  - [Donkey Kong Country Returns HD](../../titles/01009D901BC56000/README.md) (Unity 6000.0.28f1, no bundles): hash `2ec7223d…` matches BALL x PIT's Unity 6000.0.62f1 bundles. `SHADER_6000_0` derives from the 2022.3 layout by removing each pass's `m_EditorDataHash` and `m_Platforms` arrays and appending the shader's `m_AssetGUID`. The generated tree equals the bundle tree in types, field order and alignment flags; the game note records the object census and build results.
  - LEGO Builder's Journey (Unity 2021.2.13f1, provisional profile: every serialized file is stripped and no bundle carries a `Shader` tree): hash `d8236c9b…`. `SHADER_2021_2` is written from [AssetRipper's 2021.2.13f1 release tree](https://github.com/AssetRipper/TypeTreeDumps/blob/main/StructsDump/release/2021.2.13f1.dump) and matches it node for node (2,174 nodes, the alignment flags included): its subprograms drop the local keyword list (as Unity 2022 does), keep their parameters and use signed 64-bit requirements; each pass appends `m_SerializedKeywordStateMask`, and the parsed form adds keyword names and flags. All 195 `Shader` objects read to their exact ends, and the split finds 9,410 stage shaders (3,567 vertex, 3,571 pixel, 2,271 compute, one geometry) in the player's files and `main`.
  - Dodgeball Academia (Unity 2019.4.21f1, provisional profile: every serialized file is stripped and no bundle carries a `Shader` tree): hash `ed2a06ce…`. `SHADER_2019_4` derives from the 2018.3 layout, checked node for node against [AssetRipper's 2019.4.21f1 release tree](https://github.com/AssetRipper/TypeTreeDumps/blob/main/StructsDump/release/2019.4.21f1.dump) (1,481 nodes, the alignment flags included) and equal to the tree [Subnautica](../../titles/0100429011144000/README.md)'s Unity 2019.4.36f1 bundles carry under the same hash: global and local keyword indices in each subprogram, a ray tracing program in each pass, and 2019.3's segments (one `offsets` / `compressedLengths` / `decompressedLengths` list per platform); the parameters stay in each subprogram, without `m_CommonParameters`. All 62 `Shader` objects read to their exact ends, and the split finds 7,996 stage shaders (4,162 vertex, 3,778 pixel, 55 compute, one geometry) where 11 came from `main` alone.
  - [My Time at Sandrock](../../titles/0100B63016916000/README.md) (Unity 2021.3.26f1, provisional profile: every serialized file is stripped, its asset bundles too, so no bundle lends a tree): hash `f0c18427…`. `SHADER_2021_3` derives from the 2021.2 layout with a program's `m_PlayerSubPrograms` and `m_ParameterBlobIndices` and the Shader's `stageCounts`, as the 2022.3 layout has them; it matches [AssetRipper's 2021.3.26f1 release tree](https://github.com/AssetRipper/TypeTreeDumps/blob/main/StructsDump/release/2021.3.26f1.dump) node for node (2,304 nodes, the alignment flags included), and that tree's type hash is the game's. All 287 `Shader` objects read to their exact ends. Which other 2021.3 releases share the hash was not looked up. The same game's `shader` bundle has a compute kernel variant with 0 bytes of code (`SkyboxCompute`'s `CubemapFilteringSecondPassCS`): reading it raised and the whole bundle, 152 `Shader` objects, was left out; the split now leaves such a kernel or subprogram out and counts it (`unity compute: 1 kernel variant(s) without code left out …`).
- **Note:** a Unity version whose `Shader` hash is not in the table still stops with the same message; read its tree from any bundle of that Unity version, or from AssetRipper's TypeTreeDumps for that exact version (compared node for node, the alignment flags included), and add it with its hash to `KNOWN_TREES` and to `prepare/tests/test_unity_known_trees.py`. To read one file of the RomFS, read it from the dump folder or the packed image (`prepare/formats/romfs.py`).

### Unity 6 Shader objects

- Read with no change: Hollow Knight: Silksong's 2,068 Addressables bundles carry their type trees (they report the engine version `0.0.0`, Unity's stripped version string), so no layout had to be written out.
- BALL x PIT keeps most of its shaders in the player's loose serialized files (`resources.assets`, `sharedassets1.assets`, the built-in resources), which have no type trees; they borrow the `Shader` tree its 10 shader bundles carry (`shader_split.py` defers a file that raises `NoTree` to a second pass), so it needed no layout either.
- **Found on:** [Hollow Knight: Silksong](../../titles/010013C00E930000/README.md) (Unity 6000.0.50f1): 2,450 stage shaders: 1,189 vertex, 1,193 pixel, 67 compute and one geometry shader, which does not build; 11 of them are the player's own in `main`. [BALL x PIT](../../titles/010086A022444000/README.md) (6000.0.62f1): 38,099 shaders, most of them in the loose files. [Silver Pines](../../titles/0100D5B026844000/README.md) (6000.3.15f1): 56,386 stage shaders in its Addressables bundles, read with no change.

### Unity ComputeShader objects

- **Symptom:** the 3D battle scene was black behind a correct UI, with `[RED] shader 854a8afc9d07f88d is not in the shader map` and `the dispatched program has no compute shader`.
- **Cause:** `DM_NVN_SHDUMP` saved the program; its code bytes were in `Data/sharedassets2.assets`, uncompressed, inside a `ComputeShader` (class 72): the post-processing stack's colour grading LUT baker (`Lut3DBaker#KGenLut3D_AcesTonemap`), so the LUT the scene is graded through stayed black. The split read only `Shader` objects. A `ComputeShader` holds per platform variant a list of kernels, each with its unique variants; a variant's `code` is the program code of a `Shader` subprogram (the 0x60-byte stage header, only the compute block present) and its `threadGroupSize` matches control +0x748.
- **Fix:** `unity_compute` in `shader_unity.py` reads them beside the `Shader` objects of every serialized file. The game has no bundle with a class 72 tree, so `unityfs.py` carries Unity 2022.3.54f1's layout (`COMPUTE_2022_3`, written from AssetRipper's TypeTreeDumps for that version; all 12 objects decode, `resourcesResolved` true at each end). 85 compute shaders came in (86 with the player's own).
- **Found on:** [Monster Train 2](../../titles/010051701FB46000/README.md) (Unity 2022.3.54f1).
- **Older layouts:** Unity 2019.4 stores each kernel's code directly, without `uniqueVariants` or `variantMap`. `unity_compute` accepts that form too, and `COMPUTE_2019_4` supplies the stripped-file layout. Found on [Pokémon Brilliant Diamond](../../titles/0100000011D90000/README.md) (2019.4.27f1); its missing runtime shader is the built-in GPU skinning kernel. The layout matches the release dump's 116 nodes and alignment flags, and both built-in compute objects decode to their exact ends.
- **Unity 2021.3:** `COMPUTE_2021_3` covers stripped class 72 hash `abd9135b8ce83d043fef4e9ec7f53366`, matching all 144 nodes and alignment flags in [AssetRipper's 2021.3.18f1 release tree](https://github.com/AssetRipper/TypeTreeDumps/blob/main/StructsDump/release/2021.3.18f1.dump). Kernel parents use `variantMap`, global and local keywords; each kernel holds byte-vector code, a `staticvector` thread group size and signed 64-bit requirements. Unlike 2022.3 there are no `uniqueVariants`, `variantIndices` or dynamic keywords; both versions store code as bytes. `resourcesResolved` aligns after every platform variant, including when another platform follows. The synthetic tests cover two platforms, multiple keyword variants, byte-code padding, exact object consumption and shader provenance. Found on Shin chan: Shiro and the Coal Town (Unity 2021.3.18f1): [PR #440](https://github.com/seedds/nxnative/pull/440) reports recovered GPU skinning kernels.
- **Unity 2017.4:** [Return of the Obra Dinn](../../titles/010032E00E6E2000/README.md) needs hash `20291e02…` for stripped `internalskinning` objects. `COMPUTE_2017_4` restores the nested buffer-counter fields; all 120 nodes and alignment flags match the release dump. The game note records the object census and exact-end checks.
- **Unity 6000.3:** `COMPUTE_6000_3` covers stripped class 72 hash `43a0948a3f403068c0b31bff90ba0c9a`: the 2022.3 layout with an `int resType` after each resource's `texDimension` and `threadGroupSize` a `staticvector` again. All 159 nodes and alignment flags match [AssetRipper's 6000.3.11f1 release tree](https://github.com/AssetRipper/TypeTreeDumps/blob/main/StructsDump/release/6000.3.11f1.dump) and its 6000.3.0b4, 6000.3.0f1 and 6000.3.20f1 trees; a synthetic test reads a fixture to its exact end and into the split. Found on Hello Kitty Party Land (Unity 6000.3.11f1, provisional profile): its characters drew as huge stretched triangles, with `[RED] … unity default resources: ComputeShader objects that no bundle lends a type tree to and unityfs.py has no layout for` in the split and `the dispatched program has no compute shader` in the run, since the built-in `Internal-Skinning` kernels were left out. [PR #857](https://github.com/seedds/nxnative/pull/857) reports that all 11 objects read to their exact ends (`Internal-Skinning` 40 kernels, `Internal-BlendShape` 9), the split finds 92 compute shaders instead of 1; [PR #791](https://github.com/seedds/nxnative/pull/791) reports the same hash on another game. Neither result has been repeated here, since no game with this hash is available. [Silver Pines](../../titles/0100D5B026844000/README.md) (6000.3.15f1) already has these kernels in its table without this layout.
- **Registered tables after a reader update:** a newly supported layout can add kernels to an existing game's shader map. For registered module builds, the NSP script permits a shader-only derived profile only when every original shader's package, stage and source, every original fact and every evidence pair remain unchanged (package indices may move), and every added shader is compute with matching key/source evidence from `unity_compute`. Each added kernel must also have its fact row. Registered settings, build rows and cuts are retained; the repository tables are not edited. A cached comparison pins the registered tables, split inputs and comparison code. Deleted or changed original rows, graphics additions and additions without reader evidence still stop the build. The incremental-build tests cover acceptance, rejection and cache invalidation.
- **Note:** a file whose `ComputeShader` has no tree still goes to the second pass; if it has none there either, the split prints a `[RED]` line and leaves its kernels out instead of stopping. The original bring-up omitted stripped objects in [Cuphead](../../titles/0100A5C00D162000/README.md) (2), [Fire Emblem Engage](../../titles/0100A6301214E000/README.md) (4) and [Raging Loop](../../titles/010020400E1C2000/README.md) (2 built-ins; no compute dispatched). Their type hashes were not recorded, so their compatibility with the newer layouts remains unchecked. Unity 2017.4.9f1, 2017.4.17f1 and 2017.4.28f1's published class 72 release dumps are identical, but that does not establish the hashes in Cuphead or AI: THE SOMNIUM FILES.

### GLSLC outputs in a Unity TextAsset

- **Symptom:** black, jagged holes in the ground of a map (whole tiles of the terrain mesh missing while others draw), with about 25 distinct `[RED] shader … is not in the shader map` keys and `program has no vertex shader`, on a Unity game whose `Shader` objects all split cleanly.
- **Cause:** the game draws its maps and effects with programs of its own, not Unity's: `DM_NVN_SHDUMP` saved 24 of them, and none was in any `Shader` subprogram of the 1,606 `Shader` objects in the RomFS (all of them decoded); their code areas were in `Data/resources.assets`, uncompressed, inside the `TextAsset` (class 49) `shader.switch.vfxsb` (11 MB, first word 0x20160817): 1,160 whole GLSLC outputs of a vertex and a pixel stage each. Their control sections carry GLSLC's full header (control +0x20 = 0xa10 and more), unlike the 0x850-byte sections Unity 2018 stores in its subprograms. The split read only `Shader` and `ComputeShader` objects, and the fallback for loose GLSLC outputs skips Unity files.
- **Fix:** `unity_text_glslc` in `shader_unity.py` reads the `TextAsset`s of a serialized file that holds the GLSLC magic (`unityfs.text_assets`: name and bytes, the two leading fields every Unity version shares, so no type tree is needed) through `glslc_shaders`, which keeps only outputs that pass its checks. A file without the magic is not decoded, so other games' tables do not change. This one TextAsset added 1,207 distinct shaders (the game has 31,635 in all), with 1,156 vertex / pixel pairs; they covered all 57 keys the runs had reported missing.
- **Found on:** [FINAL FANTASY CRYSTAL CHRONICLES Remastered Edition](../../titles/0100CE4010AAC000/README.md) (Unity 2018.4.2f1): the intro's overworld shot.

### Unreal Engine 5 shader code archives (Oodle)

- **How it is stored:** `ShaderArchive-Global-SF_GLSL_SWITCH_MOBILE-SP_GLSL_SWITCH_MOBILE.ushaderbytecode` (1,219 shaders) and `ShaderArchive-Octopath_Traveler0_Chunk0-…` (9,377), both stored in the pak ([01](../agents/01-extract.md)). Version 2 archives of shader map hashes, shader hashes, shader map entries, shader entries `{u64 offset, u32 size, u32 raw size, u8 frequency}` (17 bytes packed; frequency 0 vertex, 3 pixel, 5 compute), preload entries and shader indices, then the code.
- **Compression:** every shader is Oodle-compressed (Mermaid, block header `8C 0A`). The game's own `OodleLZ_Decompress` is statically linked into `main` (Octopath Traveler 0 `main+0x4f77e10`, Pokemon Legends: Z-A `main+0x1a9c9e0`).
- **Record:** a decoded shader is an `LSLG` record: `LSLG`, a stage tag (`SV`, `SP`, `SC`), a header with the source name (`/Engine/Private/…usf:MainPS`), then `u32` code length, the code area, `u32` control length (0x880), the control section and a 24- or 29-byte tail, all at unaligned offsets (`uepak.lslg`).
- **Check:** the host keys came out exactly: 37 of 37 shaders a first run reported missing were in the two archives.
- **Found on:** [Octopath Traveler 0](../../titles/01005270232F2000/README.md): 10,324 unique shaders (1,457 vertex, 6,346 pixel, 2,521 compute); vertex and pixel shaders combine per draw, so every vertex shader is paired with the single-stage cover. Bindings: separate textures and samplers, as Engage's (`0x168` / `0x568`); 61 vertex shaders pick a texture slot at run time (profile key `tex_dyn_slots`, [Texture slots picked at run time](#texture-slots-picked-at-run-time)), 2,084 shaders do atomics on buffer images (Image atomics).
- **Note:** 16 compute shaders do atomics on a 3D `r32ui` image, all Unreal's paged global distance field (`GlobalDistanceFieldCompositeObjects.usf:CompositeObjectsIntoPagesCS`), which the mobile renderer does not dispatch (none in any run). They build since image atomics are native (Image atomics).

### Small archive records abort the streaming decoder during shader discovery

- **Symptom:** A search for inline shaders can stop in the game's decoder on a small record, before reaching the actual shader table.
- **Cause:** Unmarked metadata can look like a compressed row even when the declared output cannot hold a shader.
- **Fix:** Before probing an unmarked row with the game decoder, require room for the length fields, aligned code and control prefix. Marked streams still go through the decoder. An invalid row in an established shader table still fails the split.
- **Check:** `test_split_shared` puts a 256-byte record claiming 259 bytes of output before a real table and checks invalid rows on either side of a valid shader.
- **Found on:** [Yoshi and the Mysterious Book](../../titles/0400245021D2C000/README.md#found-on-this-game). The reported sizes reproduce the abort with a test decoder. The log does not identify the original caller.

### One unreadable item ended the whole shader scan

- **Symptom:** Prepare stops at Finding the shaders with `[RED] cannot publish a complete shader survey: 1 unreadable file(s)`, `[RED] archive decoder service exited or sent an incomplete reply on a 256 → 259 byte stream`, `decoded shader at … is not a known record`, or `PAK version 4, features 0x60`, and a game with no bundled profile cannot start.
- **Cause:** three faults that added up. (1) The Unreal reader took two equal counts around 20-byte rows for a shader map. Other data has them too, also in the engine's global cache, and the game's own Oodle decoder aborts on bytes that are no stream. (2) One bad shader, group, library, PAK or PAK entry raised an error for its whole package, container or scan. (3) A game with no bundled profile has no Try anyway, so any unreadable part was final.
- **Fix (`uepak.py`, `shader_unreal.py`):** the decoder gets only bytes whose block headers form one whole stream of the expected length (`oodle_stream`). Each shader, library, group, PAK and PAK entry is read on its own (`Lost`): what does not read is named in an `unreadable: ` line, counted, and never kept as a finished result. An unknown shader record is reported with its frequency, size, first bytes and the places of its control sections (`ue_unknown`), so that its layout can be learnt from a player's log. Unreal's frequencies 6 to 9 are ray tracing stages, which the host does not run: one of those in an unknown layout is no gap.
- **Fix (launcher):** the first pass stays strict, so a damaged dump is still found by its checksums and the player decides. When the dump is whole and the game can build shaders in play (`ShaderLibs.layerCovers`), `PackService` runs the scan a second time with `DM_SPLIT_INCOMPLETE=1`. It starts from the kept results, so only what did not read is read again. The count goes into `split.tsv` (`unreadable`). The card and a notice at each start of the game say that it starts incomplete (`Pack.incomplete`).
- **An archive whose index does not read** (2026-12-30): each archive kind's reader ran unprotected before the scan, so one failed index ended Prepare with only Retry. `scan_jobs.indexed` now gives its files to the ordinary scan and counts the archive as unreadable, and a ZIP member that does not decode costs itself, not its range.
- **What is missing then:** the host hands the layer the full control section and code of every shader the game uses. A shader the scan missed can therefore still be built in play, late and with a possible gap on first sight. One the translator cannot translate stays missing.
- **A scan that finds no shader at all** [leaves translation to play](packing.md#a-game-whose-shaders-no-reader-finds-could-not-be-prepared) if the dump reads cleanly and no earlier search of this build found shaders. After these checks, the log lists the largest groups of RomFS files by extension and first four bytes, including files inside a picked `.nup`.
- **Checked:** made-up files only (`test_split_shared.py`, `test_split_source.py`, `test_split_oodle.py`). No game file and no device run yet.
- **Reported on:** GitHub Link-248/asterwake#49, #55, #59, #79, #83, #84 and #91.

### Control flow past the end of the code

- **Symptom:** `[RED] translation failed: 1 shaders, e.g. <key>: IndexOutOfRangeException: Index was outside the bounds of the array.` on a Maxwell (Switch 1) shader.
- **Cause:** the Maxwell decoder followed control flow to the first address after the last instruction (a guarded `EXIT` last, a jump to the end, no `EXIT`) and read a word that is not there. The Ampere decoder already ended the program at that place.
- **Fix (translator, `Decoder.cs` `FillBlock`):** the program ends there, as if an `EXIT` stood after the code. A program that also holds a word that is no instruction is refused by name, because it was read from the wrong start or is cut short, and what is left of it could loop for ever on the GPU. For any exception other than `NotSupportedException`, `Program.cs` adds the method it came from.
- **Check:** `prepare/tests/test_dmsh_maxwell_code_end.py`. In 23,520 random single instructions this place gave 480 of the 486 cases of the exception. The other six read a constant buffer from slot 28 up, and a stage has 18.
- **Reported on:** GitHub Link-248/asterwake#36 and #90 (shader `801194938a499dad`). Its bytes were not available, so that this is its fault is inferred from the exception and not yet confirmed.

### Unreal Engine 4.27 shader code archives (LZ4)

- **How it is stored:** the desktop renderer's `ShaderArchive-Global-SF_GLSL_SWITCH.ushaderbytecode` (1,764 shaders) and `ShaderArchive-DOLL_Chunk0-SF_GLSL_SWITCH.ushaderbytecode` (63,185), stored in the pak: the same version 2 archives and the same `LSLG` records as [Unreal Engine 5's](#unreal-engine-5-shader-code-archives-oodle), but every shader is an LZ4 block (the first bytes are LZ4 tokens followed by `LSLG`; LZ4 is Unreal's default shader compression since 4.26).
- **Reader:** `uepak.py` decodes them itself (`lz4_shaders`): every compressed shader must decode to its raw size as an `LSLG` record, else the archive goes to the Oodle job as before.
- **Found on:** [DRAGON QUEST VII Reimagined](../../titles/0100A9D01C446000/README.md) (Unreal Engine 4.27): 62,901 unique shaders (10,114 vertex, 50,756 pixel, 1,968 compute, 63 geometry).
- **Note:** its fragment shaders carry no output types either: one global shader writes integers bit-cast into a float output to an `R8Uint` target, listed in the profile's `shader_facts_manual.tsv` ([Integer fragment outputs declared by hand](#integer-fragment-outputs-declared-by-hand)).

### Unreal Engine 5.6 IoStore shader libraries

- **How it is stored:** the desktop renderer (`SF_GLSL_SWITCH`) with the same `LSLG` records, but no archive in the pak: the two libraries are IoStore shader libraries in `FFRS-Switch.ucas`, whose shader groups are Oodle-compressed as a whole ([01](../agents/01-extract.md)). Each shader entry packs its frequency (bits 0–3), group (4–33) and offset in the group's decoded bytes (from bit 34), and a shader runs to the next one's offset.
- **Reader:** `uepak.py` writes them out as version 2 archives, so the split reads them as any other. Shader discovery opens all the containers together to resolve patch dependencies. To limit memory use it keeps each compression block record packed in 12 bytes until needed, releases the expanded program before opening the archives and closes the last archive before scanning loose files.
- **Found on:** [FINAL FANTASY RESONANCE](../../titles/0100606026F12000/README.md) (Unreal Engine 5.6.1): 73,496 unique shaders (9,253 vertex, 61,305 pixel, 2,934 compute, 4 geometry).

### Images whose handle is in the game's uniform buffer

- **Symptom:** the Android library build fails compute shaders with `NotSupportedException: SUATOM handle in bank 3` (and `SURED handle in bank 3`), and its summary counts many more under `shaders with a binding whose slot was not decoded`, as `IMG cp_i_cb3_0_`, `cp_i_cb3_2_` … (`fp_i_cb3_…` in pixel shaders): images the replay would bind as null.
- **Cause:** Unreal Engine 5.6 on the Switch 2 keeps the handle of every image a compute shader writes in the game's first uniform buffer, `c[3]` (bank 3), one 32-bit word each, and the shader reads it there, as `TEX_UBO`'s textures. The translator took the bank of a SULD's or SUST's handle (`ATexHandle`) but refused SUATOM and SURED with another bank than 2, and the Android ABI had no kind for an image named by a uniform buffer: `decode_tex` reads bank 2's image slots only.
- **Fix:** three parts. The translator passes the bank on for SUATOM and SURED as for SULD and SUST (`InstEmitAmpereMem.cs` `ASuatom` / `ASured`, `InstEmitSurface.cs` `EmitSuatom` / `EmitSured`; upstream nxnative does the same). The library build files `<stage>_i<type>_cb<3..16>_<handle>` as `IMG_UBO` (`vk_layout.py` `ubo_img`: uniform slot bank − 3, byte offset the handle's word × 4; flags `ATOMIC` and `RW` as `IMG`'s). The replay reads the handle at bind time and binds the storage image of its texture ID with the pool base, as `TEX_UBO` does (`vka_bind.c`).
- **Found on:** [Orbitals](../../titles/040032B023CA4000/README.md): 1,034 compute shaders refused (1,006 SUATOM, 28 SURED), 2,871 bindings with no slot in 2,820 compute, 50 pixel and 1 vertex shader (handles at `c[3]` words 0 to 0xE). With the fix, 7,044 `img_ubo` bindings and no binding without a slot.

### A store through an image descriptor array marked read-only

- **Symptom:** a later user of an image can see stale data after a shader writes an element of an image descriptor array.
- **Cause:** `vk_layout.py` looked for an image loaded straight from the descriptor variable. An array first uses an access chain to point at an element, so `OpImageWrite` lost its connection to the binding. The host treated it as [a read-only view](rendering.md#a-shader-image-the-shader-only-reads-marked-gpu-written-android).
- **Fix:** `m_writes` follows access chains, copies and loads from each image variable in one pass. An image write marks the binding writable. A texel pointer also marks it atomic.
- **Check:** `test_vk_image_ops.py` uses separate arrays for reads, writes and atomics and checks the three access flags after placing the bindings.

### A shader chooses between storage images

- **Symptom:** a shader that chooses one image to update at run time can read zero, lose its store or fail translation on an image atomic.
- **Cause:** a select lost its handle in bindless elimination. A merge of two loads could instead produce a 32-element image array without a slot. Issuing one operation for each candidate would write to every image.
- **Fix:** when all paths lead to a finite set of known handle words, `UniformSlotImages.cs` binds those images. `ImageChoice.cs` compares the original handle with the candidates in the shader and branches to exactly one ordinary image operation. All result components, including the old value of an atomic, return to the caller. This needs no descriptor indexing feature. It leaves open handles from arbitrary memory without a known set of bindings.

### A particle effect tears into giant flat shapes

- **Symptom:** giant flat triangles in a particle effect, in other places at every start (Stellar Blade's ships in space).
- **Cause:** the handle of a guarded store came from a register that held a computed value on the path where the store does not run. Bindless elimination took that for an unknown handle and removed the store. Unreal's GPU sort (`2bf575c1811a62a3`) lost one of its 32 stores that way, so every eighth key at the end of the sort kept what the buffer held before, and each draw took the sorted numbers of its neighbour.
- **Fix:** `UniformSlotImages.cs` skips a computed value (`IsComputed`) among the sources of a handle, as `BindlessElimination.TryTableHandle` does for reads. A handle loaded from unknown memory is still left open.
- **Check:** `DMSH_BINDLESS_TRACE=1 dmsh_xlate <job.json> <folder>` names every access it removes (`bindless … handle:`). `test_vk_slot_images.py` has the guarded store and atomic.
- **Check:** `test_vk_slot_images.py` executes both choices after a select, a branch or a spill and checks the selected descriptor, the return value and both images.

### A storage image handle saved in local or shared memory

- **Symptom:** a surface store disappears or an image atomic fails translation after the compiler saves and reloads the image handle. A conditional choice between two loads of the same handle can do this too.
- **Cause:** the spill walk stopped at a direct constant buffer word or a select. Only a compute global load through a uniform slot address could identify the image. The later binding pass no longer saw the original word.
- **Fix:** `UniformSlotImages.cs` and `SpilledValues.cs` follow the stored word, both values of a select and incoming control flow on both instruction sets. A driver image slot, game uniform or push word can name the image. Only Switch 2 compute uses the uniform address table to identify the same word through a global load. A single binding requires agreement on both the bank and the word.
- **Check:** `test_vk_slot_images.py` checks the bindings, mixes direct and indirect loads and runs a Maxwell atomic through both kinds of spill.

### A spill overwritten through a different address

- **Symptom:** a dispatch writes the wrong image when another local or shared memory store can overwrite the uniform address it saved.
- **Cause:** `SpilledValues.cs` walked past every write whose address expression differed from the load's. A computed index can hit the very same word. Shared byte and half-word stores have a separate storage kind and still use byte offsets when this pass runs.
- **Fix:** follow both possible whole-word values until a definite overwrite. An overlapping partial write or atomic invalidates the proof. Constant offsets and word-aligned differences from the same base still prove that spills are separate. A handle without a unique source still needs a binding the host can resolve.
- **Check:** `test_vk_slot_images.py` covers indexed overwrites, bytes and half-words and disjoint words at a computed address.

### The fully bound library check reports empty storage images

- **Symptom:** The library check reports empty image bindings with every slot bound, including for compute modules that passed conversion and validation.
- **Cause:** The check supplied uniform buffer addresses but returned zero for every read through them. An image handle of zero correctly resolves to an empty binding.
- **Fix:** Only the fully bound fixture supplies nonzero handles for word reads and aligned storage addresses for double-word reads. The binding code and the separate checks for zero handles stay unchanged.
- **Check:** In `t_android_shlib.c`, `test_real` walks each entry of a saved library. Use a library with image handles read from uniform buffers.

### Images whose handle is loaded through a uniform slot's address

- **Symptom:** a Switch 2 game's 3D scene stays black or dark behind a correct 2D interface, at full speed. The build fails compute shaders with `NotSupportedException: Metal image atomics require a statically resolved image handle.` (on Vulkan too: the message is older than the Android build), and its summary counts nearly all other compute shaders under `shaders with a binding whose slot was not decoded`, as `IMG cp_i2d_cb0_40000000_`, `cp_i3d_cb0_40000000_`, `cp_ib_cb0_40000000_`. Some have `Failed to find handle source for bindless access of type "image3D"`.
- **Cause:** the compute shaders read their uniform buffer with global loads (LDG) through the address `c[0]` holds for each uniform slot, the images' handles too. The storage pass turned such a load into a storage buffer read. Bindless elimination then made an array of 32 images of it, which the host has nothing to bind to, refused an atomic, and dropped the access when the load was under a guard. So the shaders ran, but what they wrote was lost.
- **Fix:** general. `UniformSlotImages.cs` runs before the storage pass: a handle loaded from slot r's address plus a constant, in the instruction or in the shader's own constants (`c[1]`), is the word `c[3 + r][offset]`, bound as [images whose handle is in the game's uniform buffer](#images-whose-handle-is-in-the-games-uniform-buffer). The address is followed through registers the compiler parked in local or shared memory (`SpilledValues.cs`): the last store to the same place on every way to the load counts. For a choice between known handles, see [a shader chooses between storage images](#a-shader-chooses-between-storage-images).
- **Also:** SULD.P and SUST.P with the handle in a uniform register were taken for 2D images only. Every dimension is now (31 shaders stored to a 1D buffer).
- **Players' games:** no game prepares again. Shaders that failed are tried again after an app update. Those that ran without their images are in the prepared library, so the host takes the library to lack a compute shader with an unplaced image (`vka_shlib_unplaced_image`), and the run-time layer translates it once more. The launcher keeps such a request at a game's start (`LayerGuard.dropCovered`), and a new app version drops those the layer itself built that way (`LayerPending.retryFailures`).
- **Check:** `test_vk_slot_images.py`, `t_android_shlib` ("translated again"). 2,861 captured compute shaders of Ocarina of Time and Kirby Air Riders come out byte for byte as before.
- **Found on:** Persona 3 Reload (Unreal Engine 4.27, GitHub issue #162), from its logs: 449 shaders refused, 773 of the 781 others without their images. The game was not at hand, so the fix has not been seen in it. Stellar Blade (Unreal Engine 4, Switch 2): 11,876 of 13,011 compute shaders refused, 220 of them asked for in its first five minutes, with a 3D picture washed out to white. All convert with the fix: 11,765 need the constant from `c[1]`, the other 111 a parked address; not seen in the game yet.

### Black surfaces and an unfilled light volume when handles lie in the game's uniform buffer

- **Symptom:** surfaces and characters nearly black, light missing, no refused shader and nothing unbound in the log. In the library, texture bindings of kind `tex_ubo` whose sampler word lies before the texture word.
- **Cause:** two faults with handles in the game's own buffer. Unreal Engine 5 stores the texture ID (low 20 bits) and the sampler ID (high 12 bits) as two words and ORs them in either order; the replay took the texture ID from the first word only, so with the sampler first it was 0 and nothing was bound. And a size query on an image named there was typed 2D, as only handles in c[2] took the type of the shader's other image instructions: a 3D volume answered 0 x 0 with a depth of 1 and was filled in one of its 64 layers.
- **Fix:** `vka_bind.c` `walk` takes the texture ID from the second word, and the sampler ID from the first, when the first names no texture and the second does. The translator keys the images' types by constant buffer and handle (`Program.cs` `ImageTypesOf`), and the bound TXQ asks with its buffer (`InstEmitAmpereMem.cs` `ATxq`). The second changes three of 7,314 captured shaders (Kirby Air Riders, compute shaders with the same fault); libraries made before keep the old one.
- **Check:** `t_android_shlib` ("sampler word first"), `test_dmsh_ampere_untried.py` `OwnBufferSizes`.
- **Found on:** Orbitals (Switch 2): 29,204 bindings of 6,189 pixel shaders and 3,175 of 724 compute shaders with the sampler first, one compute shader with the size query.

### An image write's coordinate lost by promote_locals

- **Symptom:** the Android library build fails shaders with `spirv-val failed  error: line …: ID '…' has not been defined`, the undefined id the coordinate (or the image) of an `OpImageWrite`; the translator's own module validates.
- **Cause:** `promote_locals` (`spv_locals.py`) replaces the loads of a single-store Function variable with the stored value, deletes the loads, and rewrites their uses with `_remap_operands`, which takes an instruction's ids from operand 3 unless its opcode is in `NO_RESULT_OPS`. `OpImageWrite` has no result, so its image and coordinate are operands 1 and 2, and it was not in the set: a coordinate kept in a local (the translator's temporary for a buffer image's index) lost its load. The same set tells the passes which instructions define their operand 2, so the write was also taken for the coordinate's definition.
- **Fix:** `NO_RESULT_OPS` holds every instruction with no result and id operands the modules have: `OpImageWrite`, `OpCopyMemory`, `OpCopyMemorySized`, the geometry stream instructions, `OpAtomicStore`, `OpEmitMeshTasksEXT`, `OpSetMeshOutputsEXT` (`prepare/tests/test_vk_image_ops.py` `PromoteImageWrite`).
- **Found on:** [Orbitals](../../titles/040032B023CA4000/README.md): 189 compute shaders.

### Shared memory with a buffer's array stride

- **Symptom:** `spirv-val failed  error: line …: [VUID-StandaloneSpirv-None-10684] Invalid explicit layout decorations on type '…[%_arr_uint_uint_8]', the Workgroup storage class has an explicit layout from the ArrayStride decoration`, in the translator's own module.
- **Cause:** the translator's SPIR-V generator reuses an identical type, so a shared (or local) memory of 8 words took the support buffer's `uint[8]`, which carries `ArrayStride 16`; Workgroup and Private variables may have no explicit layout.
- **Fix:** shared and local memory arrays get a type of their own (`CodeGen/Spirv/Declarations.cs` `DeclareMemories`, `TypeArray(…, forceIdAllocation: true)`).
- **Found on:** [Orbitals](../../titles/040032B023CA4000/README.md): 24 compute shaders.

### IoStore compression names with different capitalization

- **Symptom:** `compression method oodle is not read` while reading a chunk from an IoStore container.
- **Cause:** `Toc.read_range` compared the method name from the container table to the exact spelling `Oodle`, so it rejected `oodle` before calling the decoder.
- **Fix:** Match Oodle, Zlib and LZ4 without regard to case at dispatch. Preserve the original spelling in container metadata and errors for unsupported methods.
- **Found on:** Synthetic IoStore containers in `test_uepak_iostore.py`. The Oodle tests use a stand-in decoder.

### IoStore patch containers keep their shader groups in the base container

- **Symptom:** `ValueError: …/Glow-Switch_0_P.utoc: shader group 0 has no chunk` from `uepak.py io_archive` while the NSP script decodes the shaders (`decode_ue_shaders`, after `[4/8] UE shader decode`).
- **Cause:** an update's IoStore container is a patch: its shader libraries have the base game's chunk IDs (so they replace their tables), and an unchanged shader group is listed with the base container's chunk ID. `io_archive` looked every group up in the container the library chunk came from.
- **Fix:** `uepak.py` reads every `.utoc` under the RomFS (`io_tocs`, in mount order: the base game's containers, then `_P` patches and numbered `_0_P`, `_1_P`, … patches, `mount_order`, case-insensitive `_P` marker) and resolves a group's chunk ID in any of them; a library chunk ID two containers share is taken from the later (patch) one, whose tables are the current set. TOC metadata is read without a key; `Toc.read` refuses encrypted data without a key only when the selected library or group needs it, so an encrypted group-only container is refused and a fully superseded encrypted library is never read.
- **Found on:** LEGO Horizon Adventures (update v262144, Unreal Engine 5; provisional profile): the update's `Glow/Content/Paks/Glow-Switch_0_P.utoc` over the base's `Glow-Switch.utoc`; 20,889 shaders in its two libraries, 20,880 unique after the split.

### An Unreal pak key split into two 16-byte literals

- **Symptom:** `[RED] …/Nicola-Switch_0_P.pak: the index is encrypted and no window of main decrypts it` from the NSP script before `[5/8] UE shader decode` (the message now reads `no key in main (a 32-byte window or two 16-byte literals its code stores together) decrypts it`).
- **Cause:** `uepak.py find_key` tried every 32-byte window of `main`'s read-only and data segments. The engine gets the key from a callback that copies a 32-byte array into its argument (`UE_REGISTER_ENCRYPTION_KEY`), and clang compiled the copy as two 16-byte constants loaded from separate places: `adrp`, `adrp`, `ldr q0`, `ldr q1`, `stp q0, q1, [x0]`, `ret`, so the key's halves are not side by side and no window holds it.
- **Fix:** `find_key` first tries the keys the code builds that way (`code_keys`: each `stp qA, qB, [x0]` with both registers loaded by `ldr q` from an `adrp` page within the 8 instructions before it, a register written by anything else in between dropped), then the windows as before. The right key is the one that decrypts the index start to a short mount point, as for a window. Covered by `prepare/tests/test_uepak_key.py` (a synthetic `main` and pak, no game files).
- **Found on:** [DRAGON QUEST III HD-2D Remake](../../titles/01003E601E324000/README.md) (Unreal Engine 4.27): 8 candidate pairs in `main`, the key found in about 2 s.

### Unreal Engine 4.18 shaders inline in cooked packages

- **How it is stored:** legacy version 4 paks with LZ5-compressed blocks ([01](../agents/01-extract.md)) and no shader code archive. Each material's shader map is serialized in its `.uexp` (38 to 87 shaders in the ones looked at) and the engine's global shaders in `Engine/GlobalShaderCache-GLSL_SWITCH.bin` (945: 597 pixel, 104 vertex, 241 compute, 3 geometry). Each shader's code is a byte array (`i32` length, then the bytes) holding one zlib stream that inflates to the same `LSLG` record as Unreal Engine 5's.
- **Reader:** `shader_unreal.py` (`ue_legacy_jobs`, `ue_inline_shaders`) decodes every file of the newest copy of each path with the game's own LZ5 and takes each zlib stream that inflates whole from exactly the length in front of it and starts with `LSLG` (every such stream in the files looked at). Records stored uncompressed are taken too, but none were seen.
- **Found on:** [DRAGON QUEST XI S](../../titles/01006C300E9F0000/README.md): 38,892 unique shaders (4,654 vertex, 33,981 pixel, 234 compute, 23 geometry) from 1,740 files; vertex and pixel shaders are paired as single-stage programs, as for Octopath Traveler 0.

### Unreal Engine 4.27 shaders inline in cooked packages (LZ4)

- **Symptom:** `the RomFS has Unreal paks, but none … holds a shader code archive`, then `the shader split found no shaders in main or the RomFS`.
- **How it is stored:** a version 11 pak (Zlib blocks, index not encrypted) with no `.ushaderbytecode`: the project turned `bShareMaterialShaderCode` off, so each material keeps its shaders in its own `.uexp` and the engine's global shaders are in `Engine/GlobalShaderCache-SF_GLSL_SWITCH.bin`, as in [Unreal Engine 4.18](#unreal-engine-418-shaders-inline-in-cooked-packages). Unreal 4.27 serializes each one as an entry of `FShaderMapResourceCode`: the code (`i32` length, then an LZ4 block, the engine's shader compression since 4.26), the raw size (`i32`) and the frequency (`u8`).
- **Reader:** `uepak.py` `inline_shaders` tells such a pak from one with archives by its directory index (cooked packages and no `.ushaderbytecode`; an encrypted index is taken for one with archives), and `shader_unreal.py` `ue_legacy_jobs` reads it file by file, Zlib and LZ4 blocks decoded in Python (`Pak.read`), so no host runs. `ue_inline_shaders` finds each LZ4 block by its first literals, the record's `LSLG`, with the token and literal length bytes in front of it, and takes it when it decodes to exactly the raw size after the block.
- **Found on:** [OCTOPATH TRAVELER II](../../titles/0100A3501946E000/README.md): 13,980 unique shaders (1,910 vertex, 11,346 pixel, 694 compute, 30 geometry) from the 3.3 GB pak in 13 s.

### Inline LSLG records with a Switch 2 control section

- **Symptom:** the split of a Switch 2 game with Unreal Engine 4.27 prints `[RED] …GlobalShaderCache-SF_GLSL_SAGE.bin: the shader record at 0x281c is not an LSLG record of the known layout (its shaders are left out)`.
- **Cause:** the `LSLG` record holds an NVN2 control section (version 0xc9), which has the code area's length at +0x44. `uepak.lslg` read it at +0x704, the Switch 1 place, found no code area of that length and refused the record.
- **Fix:** `uepak.lslg` takes the length from the place the control section's version gives. `ue_inline_shaders` checks an NVN2 record's stage tag against its control section and leaves a ray tracing record (tags `S1`, `S2`, `S3`) out alone, with a `[RED]` line; its file's other shaders stay. `uepak.lslg_ray` first checks that record against the table of its modules after the control area (a zero word, the count, then control offset, code offset, control length and code length of each; a hit group has several modules): each module starts where the one before ends, its control section is an NVN2 one with stage byte 8 and that code length, and together they fill both areas. A ray module's section goes on past the length it names at +0x30, so the table gives its end. A record that fails stops its file, as before. A shader code archive's record still goes by its frequency and control section (`ue_record`), whether it has an `LSLG` header or not, so [its ray modules](#ray-modules-in-unreal-shader-archives) are left out as before.
- **Found on:** Persona 3 Reload (`040091C0232EE000`, update 262144, no profile yet): its global shader cache gives 1,795 different shaders, and 7 ray tracing records are left out.
- **Check:** `python3 prepare/tests/test_uepak_lslg_nvn2.py`.

### Unreal Engine 3 shader caches

- **Symptom:** Finding the shaders stops in the archive decoder on a cooked Unreal Engine 3 package (`.xxx`), or the split finds no shaders among cooked packages and movies. The survey can mistake stored or LZO1X blocks for Oodle.
- **Cause:** The old reader sent every compressed block without a leading `78` to Oodle. In LZO1X the first byte can give a literal count. Even `78 9c` and `8c 0a` can start valid LZO1X blocks.
- **Reader:** `ue3.py` locates `CompressionFlags` immediately before the chunk count and the array of raw offset, raw size, stored offset and stored size. The first chunk's own sizes and position identify the array across different summary layouts. Equal block sizes mean stored bytes. The low four flag bits select zlib (1), LZO1X (2) or LZX (4). `lzo1x.c` checks each read, match and write, the end marker and both final lengths. It builds with LZHAM in `libnxaes.so` on Android.
- **Other layouts:** A fully compressed file starts with a chunk, so its summary is inside. Without a reliable directory the reader checks the stream itself. Both zlib and LZO1X must consume the entire block and produce exactly the stated length. Oodle, under a port's own compression bit or the flag of the format it replaced, needs a complete chain of block and quantum headers (`decomp.oodle_stream`). A block that fits both Oodle and LZO1X without a deciding flag, an unknown method or LZX leaves the file unreadable. The line gives the package, flags and first 16 bytes. [Try anyway](#one-unreadable-item-ended-the-whole-shader-scan) keeps the rest of the search. Errors from the Oodle service keep their usual handling.
- **Survey:** A leading `8c` in the first block used to count as Oodle even when the block was stored whole. `profile_guess.build_sources` now follows the chunk table past stored blocks, checks the same flags and reads the Oodle headers of the first compressed block by offset. It needs the entire block only to rule out an ambiguous LZO1X stream.
- **Check:** `test_lzo1x.py` assembles each instruction form and damages the streams. `test_ue3_cache.py` checks a shader across four blocks in two chunks, a stream whose bytes also fit Oodle framing and the survey's package count. `test_split_oodle.py` checks strict and incomplete publication.

#### Unreal Engine 3 shader caches (Oodle packages)

- **How it is stored:** the engine's global shaders are in `GlobalShaderCache-Switch.bin` (magic `BMSG`, not compressed), the materials' in `CombinedShaderCache-Switch.xxx`, an Unreal Engine 3 package (tag `0x9E2A83C1`, a positive file version after it: 864; Unreal Engine 4's is a negative legacy version). After the package summary come compressed chunks, each {tag, block size, compressed and raw size of the chunk, then each block's two sizes} and the blocks: 0x20000 bytes of Oodle Mermaid each (`8C 0A`), a block stored whole having its two sizes equal. Each shader is a record {`u32` length, `u32` code area length, `u32` control length (0x880), in the global cache one more `u32`}, then its code area and right after it its control section.
- **Reader:** After `ue3_body` decodes the chunks, `shader_unreal.py` `ue3_shaders` finds each record by the control section's magic, the code area length (+0x704) back to the code area's magic, and the two lengths in front. All 4,058 packages in the original check decoded in about a minute. None of 68 packages sampled besides the combined cache held a shader.
- **Found on:** [Batman: Arkham Knight](../../titles/0100ACD0163D0000/README.md): 1,847 records in the global cache and 22,874 in the combined one, 21,923 shaders with the profile's [`shader_key_skip`](#control-sections-shared-among-shaders-that-differ-only-in-their-compile-information). Vertex and pixel shaders are paired as single-stage programs.

### The NDSR pack's record start

- **Symptom:** `draw skipped: no render pipeline (vertex - fragment -)` in a game's final passes; shaders "not in the shader map", all from `agl_ndsr.pck`. A short synthetic pack found by fuzzing raised `struct.error: iterative unpacking requires a buffer of a multiple of 16 bytes` while choosing the record start.
- **Cause:** the pack's records start at +0x10 in one SDK's version and +0x14 in another's, by the words in its header (Donkey Kong Bananza 0x300, 0x6efeff, 0xc0000; [Splatoon Raiders](../../titles/0400380020056000/README.md) 0x40100, 0x80300, 0x90, 0x20c00).
- **Fix:** `ndsr_shaders` in `shader_nintendo.py` scores up to 16 complete records at each start and takes the start with more pointers to NVN2 control sections; partial records at the end of a short pack are left out of the score, as from the record walk (upstream seedds/nxnative c8521eeb and ff33639c).
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md).
- **Check:** `python3 prepare/tests/test_split_objects.py`.

### An NDSR pack's lone data entry hides the shader after it

- **Symptom:** a compute shader of agl's upscaler is in no split, though the game dispatches it: only a run-time save (`DM_NVN_SHDUMP`) puts it into a map (source `nvn_shdump`), so a player's split of the same dump lacks it and the pack stops with "the dump's shaders lack …".
- **Cause:** the NDSR pack's table is a list of 8-byte entries (u32 offset, u32 length << 4 | type), not 16-byte records: a shader is a control section's entry (type 0 / 3 / 6) followed by its code area's (type 1 / 4 / 7), and the data entries (types 9-0xe, constant data) come in pairs in Donkey Kong Bananza's `agl_ndsr.pck` but also alone. `ndsr_shaders` walked 16 bytes at a time, so after a lone data entry it read every word pair out of step, and the shader after it (and any until the step came right again) was skipped. The code bytes of the saved shader lie in the pack (found by searching the dump's files with the saved `.code`); nothing is made at run time.
- **Fix:** `ndsr_shaders` walks 8-byte entries: an entry that points at an NVN2 control section takes the next entry as its code area; others are skipped one by one. Donkey Kong Bananza's pack gives the same shaders byte for byte.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md) (`agl_ndsr_vr.pck` and `agl_ndsr_vr_light.pck`: `d17eefaff4f0bc23`, which runs before the light pre-pass `a335c1db6270c355`, and `1fdc85178b60f6ce`, `92918e9b7e2f89a4`).
- **Check:** `python3 prepare/tests/test_split_objects.py`.

### An NDSR pack stored inside a Monolith archive

- **Symptom:** the split finds none of the 36 upscaler shaders of Xenoblade Chronicles X: Definitive Edition's Switch 2 Edition and prints no line about it.
- **Cause:** `ndsr.pck` is an XBC1 member of the game's ARD archive there. `monolith_shaders` decodes the member and searches it for HCPS programs and GLSLC outputs only; the NDSR reader was called for loose files and for members of other containers.
- **Fix:** `monolith_shaders` hands a decoded member that starts with `NDSR` to `ndsr_shaders` (from upstream seedds/nxnative d9a70339a), and searches it as before when that gives no shader.
- **Found on:** Xenoblade Chronicles X: Definitive Edition's Switch 2 Edition (`0400453019AA8001`, no profile yet): 36 shaders (3 vertex, 3 pixel, 30 compute) in one member of `stso.ard`, where the older scans find none; the other 61 members give the same shaders as before. Upstream found it on Xenoblade Chronicles 2's Switch 2 Edition (`bf2.ard`).
- **Check:** `python3 prepare/tests/test_split_objects.py`.

### A control section's words read as a BAHS entry

- **Symptom:** the shader build fails one agl or terrain shader no run ever asks for, with `Ampere instruction 481 at 0x0 (000000000000000000000000020c0481) is not implemented` (a vertex shader's SPH read as an instruction); in the map, a shader whose control stage disagrees with its code (a compute control with a vertex SPH) and whose stored control section is longer than the file's real ones (0x200, 0x1100, 0x1400 against 0xe0). Also: no `pso_pairs.tsv` rows from a file whose lowest such entry hides its binary array.
- **Cause:** `bahs_shaders` finds the entries by scanning the table area 4 bytes at a time. An NVN2 control section's +0x38..+0x47 (instruction length, c1 start and end, code length: `L, 0, L, L`) reads as an entry `{code offset L, 0, control size L, control L bytes on}`. When L is a multiple of 0x100 and a later program's control section lies L bytes on, every check passes: the shader pairs that control with whatever code lies at L in the code region. `bahs_variations` finds the binary array at the lowest entry taken minus 0x18, so such an entry below the real ones also hid that file's variation pairs.
- **Fix:** an entry that lies inside a control section another entry names, measured by that section's own length (`ctl_len`, 0x48 key bytes for NVN2), is dropped (upstream seedds/nxnative 04df08d4).
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md) (six such shaders in `agl_common`, `agl_technique`, `agl_technique_pfx` and `tera_common`: `68bbe98b3bfd9876`, `18be578dfdaaffa0`, `7a4936fccf82094e`, `269e3cb1372760f6`, `2bb5cb2b65db33ad`, `e87e4c611ade7637`); its profile's tables kept them until they were split again from update 131072 (its note), and every player's pack stopped with "the dump's shaders lack 7 of the 42852" (the seventh was a [lone NDSR data entry](#an-ndsr-packs-lone-data-entry-hides-the-shader-after-it)). `tera_common`'s lowest false entry had also hidden its variation pairs: `pso_pairs.tsv` gains 175 rows of terrain shaders. [Splatoon Raiders](../../titles/0400380020056000/README.md)' upstream map held three agl keys of this kind (`68bbe98b3bfd9876`, `18be578dfdaaffa0`, `7a4936fccf82094e`); its tables are this tree's split with the fix, without them (its note). A pack whose profile still lists such keys stops with "the dump's shaders lack …", as the split no longer makes them.
- **Check:** `python3 prepare/tests/test_split_objects.py`.

### A row of another table read as a BAHS compute entry

- **Symptom:** `shader_job.py` `job_for` stops with `IndexError: index out of range` at one compute shader.
- **Cause:** `bahs_shaders` finds entries by scanning the table area. A row of another table (0, 0, 0xa0, 0x26c in Tears of the Kingdom's `AglShader.sharcb@0x46bc`) reads as an entry of 0xa0 control bytes whose distance lands on the control section of a real compute shader (the one at 0x48c8), so that section was paired with the code at offset 0 and cut at 0xa0 bytes. `job_for` reads a compute section up to +0xbb.
- **Fix:** an NVN2 section names the length of its fixed part at +0xc4 (0xd0, 0xd8 or 0xe0, by the SDK). A compute entry shorter than that is left out, after the [test for entries inside a control section](#a-control-sections-words-read-as-a-bahs-entry), so that no such entry comes back with it. A graphics entry stays: `job_for` reads none of those bytes for it, and a profile's `shader_map.tsv` may list one.
- **Found on:** The Legend of Zelda: Tears of the Kingdom's Switch 2 Edition (`0400F2C0115B6001`, 1.4.3, no profile yet): 314 entries in `AglShader.sharcb` instead of 315.
- **Check:** `python3 prepare/tests/test_split_objects.py`.

### A binary record mimics a second BAHS entry

- **Symptom:** a generated profile fails strict translation on a compute shader at offset zero with `Ampere instruction 481`. All binaries already have entries, and the failing key points inside a record.
- **Cause:** the BAHS scan can combine a real compute control with an unrelated code range. The words that look like an entry can sit beyond the [control bytes used in the key](#a-control-sections-words-read-as-a-bahs-entry). The binary array has one entry per record at +0x10.
- **Fix:** the generic scanner drops extra NVN2 hits inside the binary array only when both arrays read back before the code, programs start at binary zero and all declared entries were found. Other layouts retain the scan. Curated maps keep their keys. Translation and its validation stay strict.
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md) (generated scan of the Drive archive).
- **Check:** `python3 prepare/tests/test_split_objects.py`.

## Control sections and code

### Code area and control section layout

- **Code area:** graphics = 0x30-byte header (magic `0x12345678`) + 0x50 SPH + instructions (at +0x80); compute = 0x30-byte header (magic `0x12345679`) + **zero padding, instructions at +0x100** (all 71 of Mario's).
- **Control section:** magic `0x98761234`; +0x700 = c1 offset in the code area, +0x704 = code size, +0x748 = compute thread-group size (u32 ×3), +0x754 = compute shared memory bytes.
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md).

### Control sections shorter than 0x880 bytes

- **Cause:** the control section stores its own length at +0x20. Mario's, Engage's, Dread's and 13 Sentinels' are all at least 0x880 bytes; 3D World has 2,888 of 0x850 bytes (its ShaderData bfsha and six layouts) and 0x848 in BAHS version 9, each followed directly by other data.
- **Fix:** the key hashes the first `min(0x880, control +0x20)` bytes (`ctl_len` in `shader_key.py`, `keys_hash` in `nvn_keys.h`); the other games' tables came out byte-identical.
- **Found on:** [Super Mario 3D World + Bowser's Fury](../../titles/010028600EBDA000/README.md) (SDK 10).

### Program keys computed inside `nvnProgramSetShaders`

- **Symptom:** shaders reported missing at random, and their dumped control sections are garbage (Unity).
- **Cause:** NVN lets the caller free a program's control section once `nvnProgramSetShaders` returns; Unity does, and the host used to hash it at the first draw, so keys computed later hashed freed memory.
- **Fix:** the keys are now computed inside `SetShaders` (`nvn_program.c` `prog_key`). Mario calls `SetShaders` for some programs with a code address that is not mapped yet, so a stage whose code is not in a registered memory pool at that moment is hashed at its first draw, as before.
- **Found on:** [Fire Emblem Engage](../../titles/0100A6301214E000/README.md) and Unity games in general (the source names no other); [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (the unmapped code addresses).

### Control sections shared among shaders that differ only in their compile information

- **Symptom:** `[RED] shader … is not in the shader map` for shaders whose control section and code area are both in the game files, but in different records: dumped (`DM_NVN_SHDUMP`), the control section is one record's and the code area another's.
- **Cause:** the engine shares one control section among shaders whose sections differ only in GLSLC's compile information (+0x778..+0x791 and +0x7d0..+0x7e7): the same control pointer was set first with its own code area and later with another shader's. The GPU does not read those bytes, so on hardware it makes no difference; the host's key hashes them. Masked, Batman: Arkham Knight's 24,721 control sections are 5,615; the tools read nothing there.
- **Fix:** the profile key `shader_key_skip <offset>+<length>` (`0x770+0x78`): the key hashes that range as zeros, in `shader_program.py` (`key_ctl`, and `same_shader` ignores it) and in the host (`nvn_keys.h` `keys_hash`). Without the key, every game's keys are as before. It is a profile input of the shader chain, so the libraries follow it. An unlisted game needs no key by hand: the Android survey (`android_profile.py`) writes `0x770+0x78` into every new pack's generated profile and the shared host reads it from there (`generic_profile.c`). A pack surveyed before keeps its keys, so its prepared shaders stay valid.
- **Found on:** [Batman: Arkham Knight](../../titles/0100ACD0163D0000/README.md): 40 shaders missing in the first 45 s before the key. With `0x7d0+0x18` alone the opening cutscene still met one whose section differed at +0x778, as [pull request #340](https://github.com/seedds/nxnative/pull/340) had found, so the range starts at +0x770.
- **Also found on:** [EA SPORTS FC 27](../../titles/0100C49025D3E000/README.md) (`0x7d0+0x18`): Frostbite's NVN renderer keeps one copy of each control section in a cache keyed by a hash that leaves out the compile information (`fb::ShaderPlatformDataNvn`, `s_controlBlockCacheMutex` in `Engine.Render.Core2.PlatformNvn.nro`); 10 programs were missing in the first menus, and the 10,342 keys are 7,873 shaders with the key. Its sections differed only at +0x7d0..+0x7e7 (+0x778 is zero in all of them).

### NVN2 shaders bound at run time from agl's BAHS containers

- **Symptom:** an NVN2 game draws black, and a split that reads only BNSH has none of the shaders the game binds from its engine's utility packs; switch2mac (azmasm/switch2mac, MIT) listed them per game as "run-time shaders" (`games/mario-kart-world/runtime_shaders.tsv`, 321 for Mario Kart World 1.0.0), saved from play sessions and located in the files afterwards.
- **Cause:** they are not assembled at run time: their control sections (0xd8 bytes, a zero hash at +0x20, +0x30 zero) and code areas are agl BAHS programs in `Lib/agl`, `Lib/gsys`, `Lib/Terrain` and `Shader/Drive*.sarc` (`*.sharcb`), plus a few BNSH in `Effect/static.*.esetb.byml.zs` and a `DriveRefreshUber` bfsha, which `shader_split.py` already reads ([BAHS in agl sharcb](#bahs-in-agl-sharcb)).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md) 1.8.0: 11,604 NVN2 shaders in 103 files and `main`, every NVN2 control section paired, all in the 1.8.0 map; 300 of switch2mac's 321 keys are among them (the other 21 are `Shader/Drive` shaders 1.8.0 changed).

### NVN2 task and mesh programs filed under their SPH's stage

- **Symptom:** every domain shader of an NVN2 game fails to translate (Mario Kart World: all 13), and mesh draws (`DrawMeshTasks`) have no program.
- **Cause:** NVN2 names a program's stage in its control section, +0x56 (0 vertex, 1 pixel, 5 compute, 6 task, 7 mesh); a task or mesh code area carries an SPH that says vertex or domain. `shader_program.py` `nvn2_stage` takes only compute from +0x56 and the rest from the SPH, so task programs become vertex shaders and mesh programs vertex or domain shaders; the Vulkan library has no task or mesh stage (`vk_layout.py` `STAGE`).
- **Fix:** shader library side resolved; Android host side implemented: on the phone the world-map title builds its mesh pipelines and draws them, with no failed pipeline (2026-11-03, after azmasm/switch2mac):
  - Split: `nvn2_stage` takes task (6) and mesh (7) from +0x56 too, as `bnsh_shaders` does for programs in a graphics slot. They go to `ts_*.bin` / `ms_*.bin`, map stages `task` / `mesh`. `mesh_facts` writes each one's layout to the answer table: `local` (+0x58 threads); `mesh` [+0x60 most vertices, +0x62 most primitives, +0x5a task memory bytes, the per-vertex planes from the SPH's output map, then -1 and the per-primitive values]; `pair`.
  - Per-primitive values: the output map of the program's second header, a geometry-type SPH at control +0x64 in the code area (0: none; after pahorema/kartnative's notes, MIT). On Mario Kart World 1.8.0 they are 1, 1, 1, 5 and 13 values in the five families, the same counts the translated code stores.
  - Pairing: `bahs_variations` pairs agl BAHS binaries of kinds 4 (task) and 5 (mesh) as it pairs vertex (0) and fragment (1). A variation is (fragment, task, mesh) or (fragment, mesh), so each mesh program has its pixel shader and each task its mesh programs (`pair`). The flat inputs of that pixel shader that the mesh does not write per vertex must be the second header's values (all 19 agree; a difference is a red line). A layout the split cannot read (other output-map bits, a header past the code area) is a red line and leaves the program without a layout.
  - Translator: `InstEmitAmpereMesh.cs` (GPL-3.0-or-later, from switch2mac's `nx2_lower`) takes 0x923 (stage memory loads: the workgroup index, the task payload) and 0x927 (stores: the payload with the mesh workgroup count at +4, the per-vertex planes in 32-vertex chunks, then the per-primitive values in 32-primitive chunks, the primitive bytes with the count at byte 3). `SpirvMeshEntry.cs` writes TaskEXT / MeshEXT for SPV_EXT_mesh_shader:
    - Every per-vertex output is a vec4 array at its generic location, and every per-primitive one the same, decorated `PerPrimitiveEXT`.
    - Indices go to `PrimitiveTriangleIndicesEXT`, and the payload is `TaskPayloadWorkgroupEXT`.
    - A mesh program's GL depth constant comes from the translator (job `gl_depth_spec`), as MeshEXT may not read its outputs.
  - Library (`vk_android_build.py`):
    - Stages `DMSH_VK_STAGE_TS` / `_MS` (6 / 7), with bindings in the ranges of the tess control and vertex stages, and storage buffer tables at c0 `DMSH_C0_SSBO_TS` 0x670 / `_MS` 0x770.
    - The mesh programs' pixel shaders get `PerPrimitiveEXT` on those inputs (`spv_io.py` `per_primitive_inputs`; Vulkan matches only equally decorated variables). This moves them to SPIR-V 1.4, with storage buffers as StorageBuffer blocks, and they are flagged `DMSH_VK_F_MESH_PRIM`.
  - Android host (`runtime/vulkan`; an older host's `vka_shlib.c` refuses entries past `DMSH_VK_STAGE_CS`, so the whole library):
    - `vka_shlib.c` takes stages up to `DMSH_VK_STAGE_MS`. `vka_dev.c` enables `VK_EXT_mesh_shader` with `meshShader` and `taskShader` only (`DM_VK_MESH=0` leaves it off) and logs its limits; a device with `meshShader` but no `taskShader` refuses only the task shaders. Without it `vka_shader.c` refuses task and mesh shaders and every `DMSH_VK_F_MESH_PRIM` entry (the build sets it on mesh shaders with per-primitive outputs too), so a device without mesh shading only skipped those draws; they now go [through compute](rendering.md#mesh-draws-through-compute-android) there. It also refuses a workgroup larger than the device's.
    - NVN stages 6 (task) and 7 (mesh), `VKA_NSTAGE` 8: bind records, program lookup, `BindProgram` stage bits 0x40 / 0x80, the c0 storage buffer tables at 0x670 / 0x770.
    - `hle_nvn.c` records `nvnCommandBufferDrawMeshTasks(cmd, first, count)` as a draw with `NVN_PRIM_MESH`. The replay takes the task and mesh shaders of one program: the fragment stage's when it has a mesh shader, else the one bound at the mesh bit. It builds a pipeline of task (optional), mesh and fragment with no vertex input or input assembly state and no topology, primitive restart or vertex input dynamic state, and draws `vkCmdDrawMeshTasksEXT(count, 1, 1)` through the command encoder. The next vertex draw sets topology and restart again.
    - Open: `first` != 0 is drawn from 0 with a red line (the translated shaders read the workgroup index with no base; switch2mac does the same). The indirect, 3D and multi-draw variants keep the unimplemented stub. Mesh pipelines are made whole on the frame path: no graphics pipeline libraries, not in the prewarm list (its records name five stages). One took 1,990 ms on the phone (task `6098504f5d12ea03`, mesh `1de24686294997d8`), a hitch at the title. The frame capture's interface hash (`vcap_iface`) covers six stages, not task and mesh.
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md) 1.8.0: 7 task programs (as vertex) and 19 mesh programs (13 as domain, 6 as vertex), all in `Shader/Drive.Nin_Ounce_NVN2.release.sarc.zs/DrivePassShaderDefault.sharcb`. All 26 now translate and pass `spirv-val --target-env vulkan1.3`, and so do their 16 pixel shaders, 7 of them with per-primitive inputs. Their interfaces match: 38 pixel inputs checked against the mesh outputs, with locations, `PerPrimitiveEXT` and types.

### Mesh programs with a clip distance had no mesh layout

- **Symptom:** `[RED] ms program <key>: its SPH output map has outputs besides the point size, position and the generic vectors, whose planes are not known` for every mesh program of a game; its meshes are missing.
- **Cause:** the output map has clip distances (byte 0x48). The program stores each to one more plane after its generic vectors.
- **Fix:** general: `shader_program.py` `mesh_facts` gives those planes a generic location that neither the mesh nor its pixel shaders use, so the program is translated and drawn. After 3decker-NX 2dd9b4b15. The line `mesh program <key>: clip distance 0 not applied` names each such program.
- **Open:** nothing is clipped: what the game cuts off (below a water surface, behind a plane) stays visible. The emulated mesh path would have to write `gl_ClipDistance` on its vertex side (`vka_memu_spv.c`). No device run yet.
- **Found on:** Yoshi and the Mysterious Book, all 5,041 mesh programs (3decker-NX).
- **Check:** `test_split_nvn_dumps.py` `test_clip_distance_plane`, `test_shader_layer.py` `test_late_partner_reads_the_clip_location`.

### Point mesh programs had no mesh layout

- **Symptom:** `mesh program without a mesh layout` in the shader build, and in the split `[RED] ms program <key>: its SPH output map has outputs besides position and the generic vectors, whose planes are not known`; the meshes are left out and their draws skipped.
- **Cause:** NVN2 mesh programs that draw points: their SPH output map has the point size (byte 0x35 bit 3, attribute 0x6c) besides position, and control +0x5f, the vertices per output primitive, is 1 where triangle programs have 3. The point size is plane 0, before position (the stores at plane offset 0 and 0x80..0x200 of Ocarina of Time's `28f82c129deea140`), and each point has one index byte at 4 + t. The split refused any output-map bit besides position and the generic vectors, so these programs got no layout; the translator only wrote triangles.
- **Fix:** general: `shader_program.py` `mesh_facts` takes the point size as plane code 132 and writes `"mesh_topology": 1` for a points program (only when it is not 3, so triangle programs' facts stay as they were); `dmsh_xlate` passes it (`QueryMeshShaderTopology`); `MeshShaderInfo` / `SpirvMeshEntry` emit `OutputPoints`, `PrimitivePointIndicesEXT` from the bytes at 4 + t, `CullPrimitiveEXT` for the points past the program's count (a point cannot be made degenerate) and the point size as the per-vertex block's `PointSize` member. A point program without a point size, or another topology, is refused. After Swap2-Native's change for `2582bd7ea6490d33`, written anew; its split does not find the other four.
- **Found on:** [Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): five mesh programs, the agl point mesh `2582bd7ea6490d33` (`AglShader.sharcb`, which also writes one value per primitive) and the four `#var1` variations of the foliage meshes (`28f82c129deea140`, `58d06e7230b59741`, `3a6340a04bf09797`, `a203347bb7bdbd03`), each a points program with position and point size only. None of the other four Switch 2 games on hand has a points program.
- **Check:** `test_dmsh_ampere_mesh.py` `test_point_mesh` and the refusals beside it (`DMSH_TEST_XLATE`).

### Compute code with and without a header

- **Cause:** compute code areas have a header in Mario (`0x12345679`), not in D2R. 3D World's particle compute shaders (SDK 10) start their instructions at code +0 (like D2R), not after a `0x12345679` header.
- **Fix:** `shader_split.py` accepts both; `shader_job.py` strips only a header that is there.
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md) (header); [Super Mario 3D World + Bowser's Fury](../../titles/010028600EBDA000/README.md) (no header, SDK 10).

### Exact program start for the decoder

- **Symptom:** 12 compute shaders (particles, post effects) translated into an endless loop that hung the GPU at the first gameplay scene.
- **Cause:** Ryujinx's decoder treats every 32-byte boundary *relative to the start* as a scheduling word. Mario's compute code was first fed from +0x30: the groups were misaligned by 0x10, and instructions were dropped or misread.
- **Fix:** the program start must be exact (compute instructions at +0x100). `shader_job.py` now refuses compute code whose padding is not zero.
- **Check:** for a new title, the first non-zero word after the header must be a control word, and the trailing `EXIT` (`e30000000007000f`) / `BRA`-to-self (`e2400fffff87000f`) must sit in instruction slots of 32-byte groups counted from your chosen start.
- **Found on:** [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md).

### GLSLC outputs read through their section headers

- **Symptom:** GLSLC outputs fail the reader's check and are dropped (44 of DARK SOULS: REMASTERED's `main`'s 72 outputs and most of its archives' pixel shaders).
- **Cause:** SDK 4's GLSLC outputs (version 0x20.4): pixel shaders' control sections store at +0x20 a value 12 bytes short of their length, so the code area is not right after it.
- **Fix:** an output's own section headers say where everything is: the output's +0x4c is the section count, section i's header is at +0x90 + 0x90 i (`{size, data offset from the output, type}`, type 0 = GPU code), and a GPU code header adds +0x30 control offset, +0x34 code offset (both from the section's data), +0x38 code length, +0x3c control length. `glslc_section` reads them for outputs the old rule rejects.
- **Found on:** [DARK SOULS: REMASTERED](../../titles/01004AB00A260000/README.md) (SDK 4.5.0).
- **Check:** on every output the old rule keeps (1,073 in 13 Sentinels, Three Houses, FINAL FANTASY TACTICS, Engage and Age of Calamity) both give the same key; the new reading also takes 8 outputs of [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md) and 3 of [Hyrule Warriors: Age of Calamity](../../titles/01002B00111A2000/README.md) (GLSLC version 0x1d.0, whose control +0x20 holds odd values) that used to be dropped, so those two profiles' tables gained them.

### VertexA and VertexB parts merged into one vertex shader

- **Symptom:** `shader_split.py` finds no stage for vertex shaders and stops at the first captured output (`no GLSLC output`). Translated, every post pass and the window draw one texel's colour (a black screen with sound); every varying at (0, 0, 0, 1).
- **Cause:** shader type 0 in every vertex shader's SPH (word 0 = `0x0061`; every other game's vertex shaders have `0x0461`). Shader type 0 is Maxwell's first vertex slot (VERTEX_CULL_BEFORE_FETCH), and this GLSLC (GPU code version 1.15) writes every vertex shader as two programs in one code area: part A at code +0 (the type-0 SPH) loads the position attribute and writes only the position; part B, at control +0x700 with a 0x30-byte header of zeros and an SPH of type 1, reads the other attributes and writes the other outputs. Control +0x748 lists both as {SPH offset, length from the SPH, ?}. The hardware runs A, then B. Translated alone, A left every varying at (0, 0, 0, 1), so the full-screen passes sampled their sources at (0, 0) and the 2D draws their atlases' first texel.
- **Fix:** Ryujinx's `ShaderHeader` reads a graphics header's type 0 as a vertex shader; `sph_stage` does too. `shader_job.py` (`vertex_ab`) merges the two parts as Ryujinx's `TranslatorContext.Translate(VertexA)` does: A's instructions with each unconditional `EXIT` turned into a `BRA` to B's first instruction, then B's, under B's SPH with A's flags and input / output maps ORed in and the larger local memory sizes. c1 is what follows part B. A type-0 shader with no part B listed is translated as it is.
- **Found on:** [Catherine: Full Body](../../titles/0100BF00112C0000/README.md): in all 1,244 vertex shaders A writes no generic output, A ends in an `EXIT` predicated on CC FCSM_TR (which Ryujinx never takes; left as it is), an unconditional `EXIT` and a `BRA` to itself, and neither part has an absolute or table jump, so moving B keeps every branch; c1 (what follows part B) is zero padding in all of them. A census of the other games' packages and of every `main` on hand found no other type-0 vertex shader.

## Translation

### Single-stage programs paired with a cover

- **Cause:** a game that builds one NVN program per GLSLC output and combines vertex and pixel programs per draw with `BindProgram` stage bits has its real pairs only at draw time, so the offline build cannot know which pixel shaders a vertex shader must feed.
- **Fix:** the composite-program path ([Programs bound per stage](rendering.md#programs-bound-per-stage)) does all the pairing at replay. When every pixel shader input is a plain `float4` at fixed locations, `shader_split.py` pairs every vertex shader with a *cover*: the fewest pixel shaders whose inputs together are every input any pixel shader reads.
- **Found on:** [13 Sentinels: Aegis Rim](../../titles/01003FC01670C000/README.md): 838 `ProgramSetShaders` at startup; every pixel shader input is a plain `float4` at locations 1–9 (the SPH input map, words 6–13, matches the translated inputs for all 375 pixel shaders), so the cover is one shader.

### Unwritten components of a written output start as (0, 0, 0, 1)

- **Symptom:** outdoors dim and nothing casts a sun shadow (every shadow-map lookup fails).
- **Cause:** a vertex shader may write only part of an output (Link's Awakening writes a world position's x, y and z) while the pixel shader reads the rest (it divides by w). On the hardware the unwritten components read as (0, 0, 0, 1); Ryujinx gets the same by initializing the components the next stage reads when it links stages.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md): 12,281 of 18,410 vertex outputs never write w. The sun's shadow map (2048×2048, depth 32-bit float) was correct; the surface shaders compute the lookup from a world position the vertex shader passes in `locn24`, divided by its w.

### Early fragment tests from the control section

- **Symptom:** rows of dark dots along contour lines of alpha-tested surfaces drawn after a depth pre-pass (Tears of the Kingdom: the stone lattice in front of the Great Sky Island start; not reproduced here).
- **Cause:** byte +0x718 of a pixel shader's NVN control section is its early fragment tests flag: the NVN driver's getter is `ldrb w0, [x8, #0x718]` in the `sdk` of all 21 games on hand, and Ryujinx receives it as the 3D engine's EarlyZForce. The translator always passed `earlyZForce` false. In the lattice's G-buffer pass (EQUAL, no depth write, after a LESS pre-pass) that late depth differed by an ulp from the pre-pass along contour lines, the test failed there and the G-buffer kept its clear value.
- **Fix:** general: `shader_job.py` (`early_fragment_tests`) sets `early_fragment_tests` in the translation job of every pixel shader whose control byte +0x718 is set. `dmsh_xlate` passes it to Ryujinx as `earlyZForce`. A shader whose SPH writes depth (word 19 bit 1) is left as it is, since a test made early would not use the depth it computes.
- **Found on:** [Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md#found-on-this-game): 1,677 of its pixel shaders set the flag, and none of them writes depth. Elsewhere the attribute alone changed 699 of Wonder's 16,268 shaders and 51 of Scarlet's 30,142. Breath of the Wild and ANIMAL WELL set the flag in no shader.
- **Check:** `prepare/tests/test_early_fragment_tests.py`.

### A pixel shader with partial colour masks wrote the wrong depth

- **Symptom:** a pass that writes depth from its pixel shader writes another value of the shader instead (a texture coordinate, a colour, or a register the shader never writes), so what is drawn against that depth later is clipped or lost. Found through the fork Swap2-Native, which traced the missing door of Link's house in Ocarina of Time to it.
- **Cause:** a pixel shader's colour outputs take four registers for each render target with any component enabled in the SPH's `OmapTargets` (word 18), each component in its own slot of the four, and the depth (`OmapDepth`, word 19 bit 1) is two registers after the last of them: 4 x (enabled targets) + 1. Ryujinx's `TranslatorContext.GetDepthRegister` counted components instead (`PopCount(OmapTargets) + 1`), which is the same only when every enabled target writes all four. Its own colour loop (`EmitterContext.PrepareForReturn`) already uses four registers a target. agl's depth passes in `agl_common.sharcb` have `OmapTargets` 0x100 (RT2 R), 0x30 (RT1 RG), 0x10f and 0x3f. In Ocarina of Time's `c668ea1520abf635` (0x100) the last instruction before EXIT writes R5, where the count read R2. In `6eee7c139f0ad863` (0x30) R5 comes from a texture fetch and R3, which the count read, is never written.
- **Fix:** general: `GetDepthRegister` returns 4 x (enabled targets) + 1 (`third_party/ryujinx/README.md`). The output sample mask (word 19 bit 0) would sit at 4 x (enabled targets) and is still not translated; no shader on hand sets it.
- **Found on:** [Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): 46 of its 126 depth-writing pixel shaders, all in `agl_common.sharcb`. The same 46 are in [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md), [Mario Kart World](../../titles/0400C3F00006E000/README.md) and [Splatoon Raiders](../../titles/0400380020056000/README.md); Pokémon Pokopia has none (15,248 depth-writing pixel shaders, every one with full masks). Switch 1 profiles were not scanned (no packages on hand); the rule is the same for Maxwell.
- **Check:** `prepare/tests/test_dmsh_depth_register.py` (`DMSH_TEST_XLATE`).

### Dead-code removal dropped the inputs of atomics

- **Cause:** Ryujinx's `Optimizer.RemoveNode` removes a dead node, then follows each source whose last use went away into the node that produced it. It did so even when that producer has side effects, such as an atomic or a call whose result is unused. Such a producer stays in the block, but its sources lost their uses, so the next dead-code pass deleted the chain that feeds it, and the atomic read undefined values.
- **Fix:** general: `RemoveNode` follows only into producers without side effects (`HasSideEffects`).
- **Found on:** no game on hand so far. Rebuilding the chain changed no shader for this reason in Tears of the Kingdom, Breath of the Wild, Wonder, Scarlet or ANIMAL WELL (94,717 shaders).

### Position invariance across shaders

- **Symptom:** the ground kept stale 32×32 blocks where the G-buffer draw failed the depth test: blocks of a stale image where a depth pre-pass and a later pass with other vertex shaders meet (Odyssey: 32×32 blocks on every fourth frame).
- **Cause:** a game may draw the same geometry with two programs and rely on identical depth, for example a depth pre-pass and then a less-or-equal G-buffer pass. Maxwell evaluates identical position math identically.
- **Found on:** [Super Mario Odyssey](../../titles/0100000000010000/README.md): the Cap Kingdom ground.

- **Mesh programs (Android):** the translator marks `gl_Position` `Invariant` in every vertex stage under relaxed precision (`Declarations.cs`), but NVN2 mesh programs' position went without it, although Ocarina of Time draws its foliage with a depth-only mesh prepass and an EQUAL colour pass of other mesh programs. `SpirvMeshEntry.cs` now decorates the mesh position the same way (after Swap2-Native's change). It does not explain the [prepass spikes on Qualcomm's driver](rendering.md#depth-only-mesh-prepass-drawn-as-spikes-on-qualcomms-driver), whose primitives reference vertex slots never written; whether EQUAL then holds without the cut is for a phone run (`DM_VK_MESH_PREPASS_SKIP=0`). Check: `test_dmsh_ampere_mesh.py` `test_position_invariant_under_relaxed_precision`.

### min, max and clamp with a NaN operand

- **Symptom:** the half of Mario facing the camera's left was white (GitHub issue 72).
- **Cause:** Maxwell's `FMNMX` returns the other operand and its saturation gives 0. Galaxy's GX lighting normalizes light directions the game leaves at (0, 0, 0) (the key and fill lights of its characters) and takes `max(0, dot(ldir, NaN))` as the spot term: 0, so the attenuation is 1. The fill light sits at the camera's left in view space, so its terminator runs down the middle of a character facing the camera.
- **Found on:** [Super Mario Galaxy 2](../../titles/0100FD8022DAA000/README.md) (GitHub issue 72).

### Integer fragment outputs declared by hand

- `shader_split.py` merges `shader_facts_manual.tsv` over the generated table.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md) (agl's BC4 encoder `8e2cc2671cae6020` and its twin for a 2D source `93aa5e22a8202409`); [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md) (the BC4 encoder `0544282c162305db` and the Ultrahand mask `e3fb0bb58a691e10`, R8Uint, found by PR #11); [Pokémon Legends: Z-A](../../titles/0100F43008C44000/README.md) (two system pixel shaders write an ID into an `R8_UI` target on the character creation screen); [DRAGON QUEST VII Reimagined](../../titles/0100A9D01C446000/README.md) (one global shader writing an `R8Uint` target, [Unreal Engine 4.27 shader code archives](#unreal-engine-427-shader-code-archives-lz4)).
- **Note:** the compressed render target side is in [Compressed textures as render targets through an uncompressed shadow](rendering.md#compressed-textures-as-render-targets-through-an-uncompressed-shadow).

### Float colour outputs into integer targets on the Vulkan replay

- **Symptom:** Android: `[RED] vk: fragment shader … writes a float output to a uint target 0: that target is not written`; what the draw writes there is missing.
- **Cause:** the library's integer variants (`MOD_UINT`, `MOD_UINT_MIXED`, from Integer entry points for integer colour outputs) exist only for pixel shaders whose outputs come from integer bits or constants (`vk_finish.py` `ps_variants`). A shader whose output the translator types float, computed or moved through float registers, still writes the register's bits into a UINT target on the hardware. Vulkan leaves a float output into an integer attachment undefined, so the replay did not write that target.
- **Fix:** for a pipeline with no library variant where a written float output meets a UINT / SINT attachment, the base module is rewritten at pipeline time (`vka_spv_types.c` `vka_spv_fout_retype`, the host-only `fs_variant` `VKA_FS_RETYPE`, `vka_shader_fout_module` per pair of masks): those Output variables become the unsigned / signed integer vectors of as many components, each store stores the `OpBitcast` of its value, each load is bit-cast back. The draw takes it only when the rewrite succeeded (`vka_shader_fout_retyped`); a refused one keeps the target unwritten with the red line. `DM_VK_FOUT_RETYPE=0` turns it off. Open: a float output into another integer target of a `MOD_UINT_MIXED` or `MOD_DUAL` pipeline. Checked by `t_android_spvpatch` (the selftest's fragment shader, uint and int, `spirv-val`).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md) 1.8.0 on the phone (after the mesh draws were replayed): fragment `dcb0504c844f1ecc` (DrivePassShaderDefault), paired with the task-less mesh programs `b6d76b6fc9dc926f` and `57af4ebe249f4430` (by their shape the `ShadingRateWrite` family), into a UINT target 0: most likely the shading-rate image, which the replay does not bind yet (`BindShadingRateImage` is a stub), so no visible change is expected there. The phone run with the rewrite is still to come.

### Pixel inputs a geometry shader translated alone does not write

- **Symptom:** (Android, Qualcomm's driver) `[RED] vk: graphics pipeline (vertex … geometry … fragment …, …): -13; its draws are skipped` for a pipeline whose geometry shader is a passthrough one and whose pixel shader reads an input the geometry shader does not write; what those draws make is missing (Donkey Kong Bananza's breakable ground black). The same geometry shader with pixel shaders that read nothing more compiles. Turnip makes the same pipelines.
- **Cause:** a passthrough geometry shader (SPH word 0 bit 24) hands its input primitive on with every attribute as the vertex shader wrote it. Without `SPV_NV_geometry_shader_passthrough` (the `gs_passthrough` answer is false, platform/android/SHADERS.md) the translator emits the vertices itself and copies the attributes the next stage reads (`EmitterContext`, `AttributeUsage.PassthroughAttributes`), which it learns only from a linked pixel shader (`TranslatorContext.SetNextStage`). The library translates each shader alone, so the copies are missing: the module writes `gl_Position` only. A pixel input no stage writes is undefined to Turnip; Qualcomm's Adreno 840 driver (build 718a07726a, compiler E031.50.19.29) refuses the pipeline with `VK_ERROR_UNKNOWN`. Measured with a stand-alone pipeline test on the phone: the vertex, geometry and pixel modules of the library made with 0.1.5 fail the same way, and the same geometry module with a location-19 output copied from its input compiles; promoting locals and the deferred-write guard of PR #77 play no part. Runs without the line (0 failed pipelines on Qualcomm's driver, 2026-11-03 to 11-05) are runs that never made that pipeline: with `DM_VK_PREWARM=0` and a short stay in the level (the PR #12 / #13 base runs) or the play app's short prewarm list; every run that made it (from the prewarm list, before frame 300) failed on the same driver build.
- **Fix:** general, in the replay at pipeline time, where the three modules are known (`vka_spv_geometry.c` `vka_spv_gs_link`, `vka_shader_gs_link_module` per vertex / pixel pair, after the one-invocation subgroup and claim rewrites): each 32-bit scalar or vector pixel input at a location the geometry module does not write gets an output, stored before every `OpEmitVertex` from the vertex shader's output at that location for the vertex emitted (the `gl_in` index of the position read the translator writes just before; else vertex 0), or a null value when the vertex shader does not write it either. `DM_VK_GS_LINK=0` turns it off. The red line names the geometry and tessellation shaders too. Checked by `t_android_spvpatch` (`selftest/pass.geom` between the selftest's shaders, `spirv-val`) and on the phone (Qualcomm and Turnip).
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md): the terrain's culling geometry shader `5d537f7630ec3671` between vertex `f9c807930abd1234` and pixel `7f7781d3621f0ce6` (location 19).

### Indexed vertex input arrays lose attribute bindings

- **Symptom:** refractive glass takes on a blue wash that spreads into the scene over successive frames. The blue channel can reach infinity before bloom.
- **Cause:** Vulkan shader library reflection recorded only the base location for a vertex input array. The window's opaque pass missed the attributes used for instance transforms. Refraction then sampled stale scene color and fed it back into the following frames.
- **Fix:** expand a vertex input array into one binding location per element when writing the shader library metadata. When the Vulkan loader first resolves a vertex shader, it reads those locations and types from the module and corrects its in-memory metadata. Existing libraries and their SPIR-V instructions stay the same.
- **Found on:** Metroid Prime 4: Beyond, Facility windows on Android.

### Depth mode near = 0

- **Symptom:** outdoors the whole screen blurred (depth of field out of focus everywhere).
- **Cause:** a game that sets depth mode near = 0 had every vertex shader translated for GL, so all depths sat in 0.5..1.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md): the depth-of-field composite (`52fcbb4ca2a78907`, `postprocess.bfsha`) blends the sharp frame with two blurred levels by a blur amount computed from the half-size depth copy: `pow(clamp((c5[2].y / (depth + c5[2].x) − c5[3].x) · c5[3].y), c5[3].z)` above a screen line, by screen position below it.

### The window Y-direction register `SR_Y_DIRECTION` stays 1

- On the console the register is −1 under a lower-left window origin and 1 under an upper-left one. The translator answers 1 always (`InstEmitMove.cs`), and that is right for a derivative on this host: do not turn it into −1.
- **Why:** the compiler reads it for `dFdy` alone: `SR_Y_DIRECTION` × (`FSWZADD` of the quad's lower row minus its upper row, lanes 2 and 3 minus 0 and 1). `dFdy` is the change per step of `gl_FragCoord.y`. The host keeps the console's memory rows in both origins ([Lower-left window origin](rendering.md#lower-left-window-origin)), and both its fragment coordinate and its quad lanes count along those rows, so the lane difference already has the sign of `dFdy` under either origin. With −1, every `dFdy` of a lower-left game would point against its own `gl_FragCoord.y`.
- **Checked:** the six pixel shaders that read it (Metroid Prime 4, upper-left) use it only as that factor; two of them multiply by it twice, which drops the sign. A shader that used the register for anything but a derivative would need another look.
- A renderer that turns the picture over instead of keeping the rows needs −1 (a static recompilation of Link's Awakening answers −1).
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md): 2,487 of its pixel shaders read it; in the room shader the value only scales a depth slope under `abs()`.

### Geometry shaders that only pick the layer

- **Symptom:** the tone mapper read an empty LUT and the screen came out a flat blue.
- **Cause:** Unreal Engine 4.18 builds its 32×32×32 colour-grading LUT with `WriteToSliceMainVS` + `FWriteToSliceGS`, one slice per instance.
- **Found on:** [DRAGON QUEST XI S](../../titles/01006C300E9F0000/README.md).

### Passthrough geometry shaders

- **Symptom:** the models a passthrough geometry shader draws are missing: its own draw (a depth prepass) shows nothing, and so do the draws that test against that depth for equality. Before the shader loaded at all, the same models showed as black silhouettes.
- **Cause:** bit 24 of the shader header's first word marks a Maxwell passthrough geometry shader (NV_geometry_shader_passthrough): the input primitive goes on to the rasterizer unchanged, and the shader only writes per-primitive outputs and memory. A viewport mask (`a[0x3a0]`) of 0 sends the primitive to no viewport, which drops it.
- **Found on:** [NieR:Automata The End of YoRHa Edition](../../titles/010056B015FE8000/README.md): `IndexBuildIndependent_{b,x}{cw,ccw}.gso` are the depth prepass, one draw per mesh, and each also writes the mesh's culled index list and its count for the shading pass's indexed indirect draws.

### Geometry draws with many triangles

- **Found on:** [OCTOPATH TRAVELER II](../../titles/0100A3501946E000/README.md): 129,032 triangles of one mesh (vertex `9214254d203a4e45`, geometry `cb17a9453d4789d0`, both from the default material) at the start of the first battle and in the scene after it.

### Tessellation stages

- **Found on:** [Luigi's Mansion 3](../../titles/0100DCA0064A6000/README.md): 15 hull and 18 domain shaders. Two tessellated programs (vertex `28a39709d0adfcfa` / hull `51d2d156bb12c260` / domain `0b95742e863bec50`, and `d4d89931b5a9a514` / `8aa6feeb7d33e9f6` / `f254b4dce2d6c012`) draw twice a frame for about 30 frames, in the title scene behind the file select as it slides out before a new game. [Bayonetta 3](../../titles/01004A4010FEA000/README.md): two domain shaders (`DS_Vanish05_*.dso`).
- **Note:** the vertex shaders that feed a hull or geometry shader can be found from the shader headers (SPH): the generic attribute map at +0x18 of the consumer's header (inputs) equals the one at +0x36 of the vertex shader's (outputs). In Luigi's Mansion 3, 40 vertex shaders match a hull shader and 49 a geometry shader.

### Ampere shader code (Switch 2)

- **Symptom:** a Switch 2 game's shaders do not translate (the translator reads Maxwell: 64-bit instructions behind scheduling words, a 0x50-byte SPH), or, rewritten as Maxwell code, UI text draws as solid boxes or not at all.
- **Cause:** NVN2 ships Ampere (sm_86) code: 128-bit instructions, a 0x80-byte SPH (version 4; its first 0x50 bytes keep version 3's layout), uniform registers UR0–UR62 and uniform predicates, convergence barriers (BSSY / BSYNC) instead of the SSY / SYNC stack, CALL / RET with the return offset in a register, and scoreboards: a variable-latency instruction (one that sets a write barrier, control bits 110..113) writes its registers when its result arrives, and an instruction that does not wait on that barrier (wait mask, bits 116..122) reads the old values. A rewrite into Maxwell code got several meanings wrong: IPA (0x326, 0x526) is IPA.PASS and the shader multiplies by 1 / a[0x7c] itself; IPA's indexed form takes its index from a uniform register; TEX's bit 79 (`.F16`) packs the results as half pairs; an `LDG.128 R0, [R0.64]` must read its address once.
- **Fix:** the translator decodes Ampere natively (`TranslationFlags.Ampere`, job `arch: sm86`; `Decoders/DecoderAmpere.cs`, `Instructions/InstEmitAmpere*.cs`) into the shared IR. Uniform registers and predicates are register types of their own; a CALL into code with no reachable RET is a jump; BRX targets come from the c1 jump table its LDC reads (BRXU's from the uniform LDC of its uniform register), up to the next table another BRX of the program reads: the compiler puts a shader's switch tables back to back in c1, and read on to the end, Donkey Kong Bananza's `SilverStarMaterial` vertex shaders took every later switch's targets, 400 and more nested comparisons (11 shaders). An instruction with a write barrier writes into shadow registers that are copied to its destinations before the first instruction that waits on the barrier, at DEPBAR and at the end of the block (`Translator.EmitOpsAmpere`). Field positions follow Mesa NAK's SM70 encoder, CuAssembler's sm_86 tables and the facts of other projects (Eglantine). Maxwell code takes the old path, unchanged (byte-identical SPIR-V on 7,168 shaders).
  - Semantics that differ from Maxwell: `MUFU.SIN` / `COS` take the angle in turns (the compiler multiplies by 1 / 2π first; Maxwell's came through RRO); bit 76 of FMUL / FFMA is .FMZ (a product with a zero factor is zero).
  - Warp-cooperative instructions (`InstEmitAmpereTensor.cs`): HMMA (m16n8k8 / m16n8k16, F16 sources, F16 or F32 accumulator), LDSM (1, 2 or 4 8×8 matrices, plain or transposed) and MOVM run per thread: each lane gathers the fragments it needs from the lanes that hold them with subgroup shuffles inside the lane's own 32-lane segment ([Warp gathers of the Ampere tensor instructions in a 64-lane subgroup](#warp-gathers-of-the-ampere-tensor-instructions-in-a-64-lane-subgroup)), in the layouts NVIDIA documents for PTX `mma.m16n8k16`, `ldmatrix` and `movmatrix`. HSETP2, HSET2 and HMNMX2 are the packed-half compares; MATCH (.ANY / .ALL, 32- or 64-bit) compares a value across the warp with a ballot of the active lanes and 32 shuffles, and REDUX reduces one into a uniform register the same way.
  - Geometry stage: OUT (0x124, emit / cut; none is OUTFINAL) and ISBERD (the vertex index passes through, as on Maxwell). A geometry shader that ends through an exit stub sets it up with LEPC and 0x357, and the stub runs OUTFINAL and 0x957 before its EXIT; per thread there is nothing to finish, so LEPC writes its own address and 0x357 / 0x957 do nothing.
  - NVN2 compute lays out `c[0]` per shader, from the control section: from 0x10 its push constants (+0xa9, in words), then its uniform buffer entries (+0xb1 of them) and storage buffer entries (+0xb2), 0x10 bytes each, then its texture handles (+0xb3) and image handles, 8 bytes each; the u16 at +0xba is the total (checked on all 205 of Donkey Kong Bananza's compute shaders). `shader_job.py` passes the counts (job `nvn2_cs`) and the frontend maps each range onto the tables the host already fills (`AMapC0`): push constants to `c[24]` (`DMSH_PUSH_BANK`), uniform entries to the compute uniform table, storage entries to the compute storage table, handles to `c[2]`. Graphics stages keep NVN's fixed tables. The push constants themselves come from `nvnCommandBufferPushGraphicsConstants` / `PushComputeConstants` (`OP_PUSH_CONST`, a `DMSH_PUSH_SIZE` block a stage group).
  - Both commands take eight push blocks, and compute's control section gives the size of each (+0xa9 to +0xb0). Block k is `c[24]` + k × 0x100. In compute's `c[0]` they follow one another, each from a 16-byte boundary. Graphics shaders read `c[24]` to `c[31]`: one block of all stages, one of each stage, and two more any stage may read.
  - A storage address added from two constant buffer values (a `c[0]` entry plus an offset from `c[1]`, by UIMAD.WIDE) put the `c[1]` term second, and `GlobalToStorage` took the second operand as the base; it now prefers the driver segment's operand when only one is from it (Maxwell output unchanged, 28,669 shaders).
  - On Android, a compute address can add a pushed pointer in `c[24]` and a word of the shader's own `c[1]` constants. The translator can select the aligned constant word as the base. Both the binding and the aligned address subtracted from the index then come from the wrong bank. `vk_android_build.py` folds the constant into a literal in the temporary translator input for a direct `ULDC.64` of a declared push pair and a `MOV` from that constant immediately before a uniform `LDG` or `STG`, in either producer order. For a store, `fold_push_offsets` also allows one independent, unpredicated `MOV` from `c[0]` into the store's data register between the producers or after them. A write to the address register, a predicate or a branch prevents that match. The high address source disappears during translation, so the final SPIR-V cannot distinguish those cases from a register pair plus a scalar uniform. The shader package, key and control data stay intact. `test_vk_nvn2.py` checks the slots and access flags for both directions.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md#shaders): 22,751 of 22,822 shaders translate; its menu renders, and its gameplay, including agl's upscaler network (`agl_ndsr.pck`, 24 compute shaders with HMMA).
- **Resolved:** 0x593 is SUATOM, an image atomic through a handle (`ASuatom`, `InstEmitAmpereMem.cs`): SUST's handle (40..59) and dimension (61..64), ATOMG's operation (87..91), size (73..76) and predicate result (81..83, PT here). Its two shaders, agl's `agl_technique_pfx` compute shaders, take an append counter with it (SUATOM.ADD.U32 on a 1D image, the old value shuffled to the warp, then their SUST), and now translate: all 22,852 of the package's shaders do. Neither has been met in play so far, so the picture is not checked; `test_dmsh_ampere_mem.py` translates the encoding. A handle in another bank or a predicate result is refused.
- **Resolved:** 0x59f is SURED, SUATOM's form without a result (`ASured`, `InstEmitAmpereMem.cs`, through Maxwell's `EmitSured`): the same handle, dimension and size fields, the operation at 87..90 (Mesa NAK encodes its bindless twin 0x3a0 so), .BA at 72. Mario Kart World 1.8.0's compute `ab77eaee44cfef88` adds to a 2D U32 image with it. UP2UR (0x883) with a mask other than 1 (Mario Kart World 1.8.0's pixel shaders: `URZ, 0x40` and `URZ, 8`) is P2R's form over the uniform predicates: bit k of the mask takes UPk, the other bits come from URa (`AUp2ur`); a byte select is refused. `test_dmsh_ampere_mem.py` translates both encodings.
- **Open:** loads and stores through addresses read from memory, which had no storage buffer to become, go through the memory pools now ([Global memory at an address loaded from memory](#global-memory-at-an-address-loaded-from-memory)).

### The block after a Maxwell CAL

- **Symptom:** a Maxwell shader that calls a function (CAL) computes garbage after the call: switch2mac's Mario Kart World 1.0.0 port, which lowers the SM86 code to Maxwell, lit its world white (NaN) in 144 shaders.
- **Cause:** CAL carries the `Bra` property (it ends its block) and has no predicate, so the Maxwell decoder (`Decoders/Decoder.cs`) took it for an unconditional branch and gave its block no fall-through edge. The block after the call had no predecessor, was never decoded, and the caller ran on into whatever block followed in memory: in "CAL sqrt slow path; BRA merge" the BRA was lost and the fast path's rsqrt ran on 0 after the call (0 × inf).
- **Fix:** a CAL is not an unconditional branch (`IsUnconditionalBranch`), so its block keeps the fall-through edge and `HasNext` agrees (after azmasm/switch2mac, MIT, which adds the edge in the decoder). The Ampere decoder (`DecoderAmpere.cs`) had this already (a CALL is never unconditional there, unless it is a jump), so NVN2 games' Ampere shaders translate as before; Switch games' Maxwell shaders change where they have a CAL (how many has not been counted).
- **Found on:** switch2mac's [Mario Kart World](../../titles/0400C3F00006E000/README.md) port (1.0.0, Maxwell-lowered code); not on this tree's Ampere path.

### MUFU.F16

- **Symptom:** `Ampere instruction 308` refused; a neural upscaler's programs missing, so the frame never reaches the window (a black 3D scene).
- **Cause:** MUFU has an F16 form (bit 73): the source is the half that bits 60..61 select (bit 62 its abs, as in every B slot), and the result goes back as the low half of the register, the high half zero. MUFU is the multi-function unit (op 2 EXP2, 3 LOG2, …), not a multiply.
- **Fix:** `AMufu` in `InstEmitAmpereAlu.cs` (upstream seedds/nxnative c8521eeb, in this tree's translator since the upstream translator port).
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md): 10 compute shaders of `agl_ndsr.pck`.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py` (`MufuF16`).

### Ampere vertex shaders stop at AL2P

- **Symptom:** Translation stops at opcode `0x920` when a vertex shader indexes an attribute.
- **Cause:** The decoder recognized AL2P but the emitter had no handler for the attribute address.
- **Fix:** Add the attribute byte offset to the source register and write the result through the normal destination path. A zero source gives the offset alone.
- **Check:** `test_dmsh_ampere_mem.AttributeAddress` exercises both register and zero bases.
- **Found on:** Metroid Prime 4: Beyond, Switch 2 Edition. The instruction reproduces independently. The failure count alone cannot identify an instruction.

### Ampere jump tables read past their end

- **Symptom:** `BRX with no target`, or code about 20 % larger than it should be.
- **Cause:** a BRX's table in c1 stores no length. The decoder read entries until one failed, so a table ran on into the next one; a target of 0 counted as a jump to the start of the program; and it looked only on one path for the `LDC` that loads the table's base, so a base loaded before an if / else join was not found.
- **Fix:** `FindBrxTargetsAmpere` reads a table one new target per pass, so the next table is known before this one overruns it, and stops at the next known base; an entry of 0 is filler for unused cases. `FindBrxTableAmpere` walks every predecessor and takes the base only when all paths reach the same `LDC` (upstream seedds/nxnative c8521eeb).
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md): 18 `Hoian_UBER` vertex shaders, 5 of them used at boot.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_control_flow.py`.

### An Ampere jump table loaded in a block split later

- **Symptom:** `BRX with no target found in the c1 jump table`, although the shader's `LDC` of the table's base is on the only path to the BRX.
- **Cause:** `Block.Split` gives the right half the left half's successors but leaves their predecessor lists naming the left half. `FindBrxTableAmpere` walks those lists back to the `LDC`, so when the block holding the `LDC` was split after its successors were linked (a later branch lands inside it), the walk from the BRX started in the left half, before the load, and met another write of the register or the program's start.
- **Fix:** `Block.Split` points the moved successors' predecessor entries at the right half, for both decoders: the Maxwell decoder's walk from a BRX (`FindBrxTargetRange`) reads the same lists. No other code reads them except for their count.
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md): 16 pixel shaders (an `LDC c[0x1][R20+0x790]`, then a conditional BRA to the BRX).
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_control_flow.py` (`test_table_loaded_in_a_block_split_later`).

### Goto elimination forcing loops around a whole program

- **Cause:** `MoveOutward` in `GotoElimination.cs` encloses what follows an if in an else when it moves a goto out. When another goto jumps into that range, it needs a loop of its own, and each one encloses the others.
- **Fix:** the else is skipped when a goto would have to jump into it (`HasGotoInto`, the goto's own label included). Only shaders that got a forced loop change (upstream seedds/nxnative c8521eeb).
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md): 26 such loops around the whole program in its uber shaders; the mid-size shader went from 176 loops to 0, the largest from 364 to 5.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_control_flow.py`.

### A translator call that needs reflection fails only on the phone (Android)

- **Symptom:** the phone's Prepare finishes (before the Ready check below, the card says Ready) but part of the world is black; `shaders.log` says `shaders 8157: ok 4773, translation failed 3384` with `NotSupportedException` and `NoMetadataForType, System.Int32` (`EmptyJsonTypeInfoResolver`) for each failed shader, and the game logs `[RED] vk: shader … (program stage 0) is not in the shader library`.
- **Cause:** `prepare/shaders/dmsh_xlate/Program.cs` wrote a shader's 1D-fetch slots (`fetch1d`) with `JsonArray.Add(int)`, which C# binds to the generic `JsonArray.Add<T>(T)`. That method creates a `JsonValue` through `System.Text.Json`'s reflection-based type info, which the NativeAOT phone translator (`dmsh_xlate_android`) does not have, so every shader with a 1D texel fetch failed. The NativeAOT publish warned about it (IL3050, IL2026), and the three `Add(new JsonObject …)` calls bound to the same generic method (those worked, because a `JsonNode` is added as it is).
- **Fix:** every `JsonArray.Add` call takes a `JsonNode` (`f1.Add((JsonNode)h)`).
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md#android) (GitHub issue #35).

## Bindings and handles

- **Note:** the layout of NVN's driver segments `c0` and `c2` (the handle tables, the storage and uniform buffer tables, the words the host fills) and the binding kinds of the reflection JSON have one definition, `runtime/gpu/dmsh_abi.h`. The host includes it (`nvn_obj.h`). The build reads it through `prepare/shaders/dmsh_abi.py`, which stops on any line it cannot read. Both files are part of the chain version. `prepare/tests/test_dmsh_abi.py` checks that the tables fit together, that the host converts every kind the build may write, that the translator's own copy of the `c2` layout (`Program.cs`) agrees, and that the values do not come back as literals in the host or the build. The entries below cite the offsets.

### A stage runs out of set 0 bindings

- **Symptom:** a draw is missing, or a dispatch leaves no result. An older converter lists the shader in `failed.tsv` with `more than 64 bindings in one stage`.
- **Cause:** `place` in `prepare/shaders/vk_layout.py` stopped at the end of a stage's range. Continuing into the next range would give two stages the same binding. Vulkan requires a unique number for each binding in the set. The limits on descriptor counts come from the device.
- **Fix:** `runtime/gpu/dmsh_abi_vk.h` keeps the original numbers through 64 set 0 variables per stage. Set 1 never takes a slot. Each extra variable takes the next number in its stage's row below, in steps of five. The replay can still add 320 to every vertex binding. It leaves 381–384 to mesh emulation in pipelines without a guest vertex shader, 384–388 to transform feedback in other pipelines and 389 to a geometry writer using 255.

| Stage | First 64 | Next bindings |
|---|---|---|
| Vertex, compute or mesh | 0–63 | 390, 395, 400, … |
| Tessellation control or task | 64–127 | 391, 396, 401, … |
| Tessellation evaluation | 128–191 | 392, 397, 402, … |
| Geometry | 192–255 | 393, 398, 403, … |
| Fragment | 256–319 | 394, 399, 404, … |
| Vertex moved behind fragment | 320–383 | 710, 715, 720, … |

- **Types:** only a stage with overflow changes order. Float textures and images get the first slots, then fixed types, separate samplers and buffers. Extra textures work with their declared types. The two integer-view masks in a saved pipeline have one bit per primary binding. A float texture beyond those 64 cannot be retyped for an integer view and keeps the usual float view of the same size. That conversion can change the bits.
- **Replay:** `vka_set_layout.h` sorts the complete layout. On Turnip the extra bindings can follow a partner's descriptors, so both shader parts use their joined layout. Ordinary layouts keep the old hash over 384 zero-padded records. A draw or dispatch has room for 512 writes including array elements and host buffers. A set above `maxPushDescriptors` comes from a descriptor pool. A layout with over 256 texel buffers of one type needs a larger pool.
- **Limits:** on a layout miss `vka_set_limits.h` checks both stage and set limits, including the pool tables and bitmap when needed. It records how many color attachments still fit beside the fragment resources. Pipeline creation checks the active attachments for that pass. A device limit is logged once and counts as a refusal in play and in the compute checkpoints. A driver error still leaves the checkpoint incomplete.
- **Update:** the change to `vk_layout.py` changes the [converter stamp](../../platform/android/SHADERS.md#failed-shaders-and-a-newer-converter). Prepare keeps verified entries. It tries missing shaders again and pads a vertex shader again when its pixel partner failed. Both library versions and saved pipeline formats stay the same.
- **Check:** `test_vk_android_abi.py` checks all stage ranges. `test_vka_tess.py` checks the layout hash, independent parts and limits. `test_vk_large_bindings.py` adds missing shaders to a library. With `SWIFTSHADER` naming a software Vulkan driver it checks a 70-binding pixel draw, a 100-binding dispatch and reads from 69 and 257 unsigned texel buffers. With `DMSH_TEST_XLATE` as well it translates synthetic Ampere programs and checks each of their 68 and 98 image writes.

### Scaled shared memory addresses

- **Symptom:** a compute shader's results in shared memory land in the wrong elements, or only part of its memory is cleared. An exposure histogram came back with its bins at about four times their index, the scene several stops too dark.
- **Cause:** LDS and STS with a register carry a stride at 78..79, so the register counts elements of 4, 8 or 16 bytes (stride 1, 2, 3), not bytes. The decoder ignored it. The field is a scale, not the access size: stride 3 occurs on 4, 8 and 16-byte accesses alike.
- **Fix:** `AStride` in `InstEmitAmpereMem.cs`, for LDL, LDS, STL, STS and ATOMS.
- **Found on:** Fire Emblem Fortune's Weave (upstream seedds/nxnative): 2 LDS and 2 STS with a register in its 16,888 shaders, all in the Lighting compute shaders; `d5bc99ffd183fa20` bounds its register by the element count (0x20) before `[R2 * 8]`. [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md): 921 accesses with stride 1, 68 with 2 and 3,312 with 3, among its 131,426 shaders; `2118ab534fac88c6`'s histogram increments `[R3 * 4]`.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py`.

### HADD2 and HMUL2 with an immediate

- **Symptom:** the GPU hangs (`kIOGPUCommandBufferCallbackErrorHang`) from the first 3D scene on, or frames of about 88 ms, in a shader with a half-float loop.
- **Cause:** the two-source half-pair operations took their second source from the operand order HFMA2 needs: in forms 2, 3 and 7 that is the unused register field at bit 64, not the immediate, constant or uniform register. A blur stepping its loop with `HADD2 Rd, Rd, imm` stepped by whatever R0 held. An immediate also took modifiers from its own bits 62 and 63, flipping the sign of a negative constant.
- **Fix:** `AHalfSecond` in `InstEmitAmpereAlu.cs` for HADD2, HMUL2, HSETP2, HSET2 and HMNMX2; `AHalfSrcs` leaves an immediate's bits alone.
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md): 25,726 of its shaders use those forms; `85446a6753300fc8` is the blur.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py`.

### HFMA2 .H0_NH1

- **Symptom:** wrong shading where a shader needs a cross product or a 2D rotation of half pairs; on Eden-NS2, which first read the mode as a plain negation of the high lane, sun and cloud shadows were lost.
- **Cause:** bit 86 of HFMA2 rotates B: the name gives the lanes high first, so the high lane reads B's low half and the low lane B's high half negated. The decoder ignored the bit.
- **Fix:** `AHfma2` in `InstEmitAmpereAlu.cs`. The lane order comes from Eden-NS2's fix (checked there against Switch 2 footage), not from a shader that proves it here.
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md): 10,177 instructions in 7,590 programs. The fix made no visible difference in its tutorial area.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py`.

### TXD through a uniform register kept no handle

- **Symptom:** `Failed to find handle source for bindless access` in the build's translator notes, for a shader with TXD through a uniform register (0xf6c).
- **Cause:** a bindless read takes its handle as source 0. `ATex` adds it in every other form, but TXD has a branch of its own, which left it out. BindlessElimination then took the first coordinate for the handle, found no source for it and deleted the read.
- **Fix:** the TXD branch adds the handle first, as the others do.
- **Found on:** Yoshi and the Mysterious Book (`0400245021D2C000`): in 14,079 of its 133,154 shaders, none of them among the 1,519 the playtests asked for, so no route has shown it in a picture. Found by [PR 1261](https://github.com/seedds/nxnative/pull/1261); Star Fox (`0400E88025B1A000`) (281 pixel shaders, the characters' fur shells among them).
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py`.

### A handle pair ORed sampler word first

- **Symptom:** `reflection conversion failed: B binding fp_t_cb2_170 has no resolved slot number` at load (the draw is skipped), the build summary counting the binding under *slot was not decoded*; or, once the read's other inputs are known, `Failed to find handle source for bindless access of type "texture2D"` and the read answers 0. `DMSH_BINDLESS_TRACE=1` on a `dmsh_xlate` job prints what a refused handle is made of.
- **Cause:** the compiler ORs the separate texture word and the separate sampler word of c[2] in either order. The bindless elimination took the OR's first operand as the texture: with the sampler word first (`c[2][0x5c0] | c[2][0x248]`, word 0x170 of the separate sampler table at 0x568), the sampler's word was named as the texture, a slot the host cannot decode. Through a phi (the OR predicated, the bare sampler word on the other path) the bare word was a candidate too, so the read was refused.
- **Fix:** `BindlessElimination.cs` orders a pair of c[2] words by the table they lie in: a word of the separate sampler table (`dmsh_abi.h` `DMSH_C2_SAMP`, 128 slots) is the sampler, the other the texture, in the plain OR and among a phi's candidates; a bare sampler word is no texture candidate (chain change).
- **Found on:** Star Fox (`0400E88025B1A000`) (62 pixel shaders, 5 of them loaded at the prologue cinematic).

### Ampere BMSK and the read of a covered pixel

- **Symptom:** `Ampere instruction 21b at … is not implemented` (`…0405721b`) or `Ampere instruction 925 at 0x0 is not implemented` (`040e0200000e4000 …7925`) in the build.
- **Cause:** 0x21b, beside SGXT's 0x21a, is BMSK: a mask of b bits from bit a. Star Fox's `58046f286de779e1` takes it from two bytes of a word, ANDs it with the value shifted by the same a and hands the result to an atomic, a bit field written into a word. 0x925 has no name in the tables at hand (the part of CuAssembler's sm_80 table read so far; Mesa's NAK encoder could not be fetched); what it reads comes from its two shaders, quad efficiency views. They rebuild its value at the quad's three other pixels through SHFL and FSWZADD and add the four: one indexes a 4-entry palette with the sum minus 1, so a shaded pixel's sum is at least 1, and the other draws 0.03125 + 0.15625 sum in red. So it is 1 for a covered pixel and 0 for a helper invocation.
- **Fix:** `ABmsk` follows PTX's `bmsk` definition, its `.W` at bit 75 as SGXT's (only the clamping form has been seen). `APixelCovered` loads a new `IoVariable.HelperInvocation`, as an integer; any other form of 0x925 stays refused (chain change). `test_dmsh_ampere_mem.py` covers both.
- **Found on:** Star Fox (`0400E88025B1A000`): 1 compute and 2 pixel shaders, none asked for in play so far, so neither instruction has run. Neither opcode is in the shaders of Donkey Kong Bananza, Splatoon Raiders, Mario Tennis Fever or Pokopia.

### Ampere instructions new in Pokémon Pokopia

- **Symptom:** `Ampere instruction <op> at 0x… is not implemented`, `F2FP.MERGE_C` or `F2I from a float that is not 32-bit` in the shader build; those shaders are left out and their draws and dispatches skipped.
- **Fix:**
  - F2FP.MERGE_C (bit 78): b converted into the low half, c's low half into the high one.
  - F2I from a half (source size 1): the half that bits 60..61 select.
  - ATOMS.POPC.INC (0xf8c): an add of 1 with no source register, also counted as using shared memory. The game's one encoding is accepted; any other stops the shader.
  - UP2UR (0x883): `URd = UP0 ? 1 : 0` in the game's one encoding (URZ, mask 1); this branch takes any mask in P2R's form (see UP2UR above).
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md).
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py`.

### ATOMG.CAS and multisample fetches with offsets

- **Symptom:** `Ampere instruction 3a9 at 0x… is not implemented` in the shader build: the shader is left out and its dispatches skipped.
- **Cause:** ATOMG.CAS (0x3a9), the compare-and-swap on global memory, was not decoded. Its destination is the old value, unlike ATOMS.CAS's success flag: Ocarina of Time's `3b8ecb1aa4207240` sets R30 = 0xff, swaps with `CAS [R38.64], R30, R31` and compares R30 with 0xff right after. The address is the register form of ATOMG's (bit 72 a register pair, offset 40..63), the new value is the register at 64..71. Found with it, by reading the code: a multisample TEX / TLD appended its sample index after the texel offsets, while the SPIR-V generator and `TexturePass.InsertConstOffsets` read it where an explicit LOD goes, before them, so a multisample fetch with AOFFI took offset x as its sample.
- **Fix:** general: `InstEmitAmpereMem.cs` `AAtomgCas` (32-bit, register address; any other form stops the shader with its own message) as an `AtomicCompareAndSwap` on global memory, which the global-to-storage pass turns into a storage buffer or memory pool table compare-exchange. The sample index now goes before the offsets. The finding of Swap2-Native, written anew.
- **Found on:** [Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): its six `FoliageShader.sharcb` compute shaders, the only users of 0x3a9 in the five Switch 2 games on hand. No multisample fetch with offsets is known on a game.
- **Check:** `test_dmsh_ampere_mem.py` `AtomgCas` (`DMSH_TEST_XLATE`).

### Barrier moves around warp shuffles

- **Symptom:** `Ampere instruction f55 at 0x… (000fe20000000000000000001a0f7f55) is not implemented` in the shader build; those shaders are left out.
- **Cause:** `0xf55` and `0xf56` (BMOV) save convergence barrier B15 into R26 before a block of warp shuffles (SHFL) and restore it after. The translator had no entry for either.
- **Fix:** both are no-ops, as the barriers they save are (BSSY, BSYNC, BREAK, WARPSYNC): per thread they do nothing. In the shaders found, no other instruction reads R26 after them, and the register beside the barrier field (R15) is read live by an FMUL, so neither writes a general register (`InstEmitAmpere.cs`).
- **Found on:** Hyrule Warriors: Age of Imprisonment (upstream seedds/nxnative): pixel shaders `02e49c189b769074` and `49241cf469c76830`, 16 pairs each (chain 95ba69b5403e).
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py` (`BarrierMoves`: the game's encodings leave the translated shader unchanged; it fails on the translator before).

### LDC with the bank in its address register (`.IS`)

- **Symptom:** `Ampere b82 at 0x…: LDC with a bindless bank or an address mode (…00008a00…7b82)` in the shader build; those shaders are left out.
- **Cause:** LDC's address mode 2 (`.IS`, bits 78..79; 3 is `.ISL`) takes the bank as the instruction's plus Ra's upper 16 bits, and the offset from Ra's lower 16 bits plus the instruction's, as Maxwell's LDC does. The compiler uses it for an indexed read of c1 with the bank folded into the address (`(index * stride) + 0x10000`). The Ampere path refused the mode, and the shared load picks a run-time bank only among the banks the accessor reports, none here, so even the Maxwell path reads 0 for it.
- **Fix:** `ALdc` lowers `.IS` / `.ISL` to that bank and offset, and the load selects among the banks the shader can reach: its own constant segment c1, the instruction's bank and every bank its other constant reads name, but not c0 (`ARuntimeBanks`, from a scan of the decoded program; `InstEmitAmpereAlu.cs`). The host fills the driver segment only at offsets known when the shader is built and does not load a shader that indexes it at run time: with c0 among the candidates, the pixel shader below, which reads c0 elsewhere, translated but was not loaded. Maxwell shaders are unchanged. A run-time bank 0 in a compute shader is not remapped as a constant one is (`AMapC0`).
- **Found on:** Hyrule Warriors: Age of Imprisonment (upstream seedds/nxnative): vertex shader `cc679c7b4d3e703c` reads its quad corners (−1,1), (1,1), (0,0), (−1,−1), (1,−1) from c1 by vertex index % 5, and pixel shader `059a0a910ff87a26` reads c1 from 0x60 (chain 316fb82e2f22). The vertex shader is also [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md#shaders)'s.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_ampere_mem.py` (`LdcIndexedBank`; it fails on the translator before).

### Ampere HMMA and warp shuffles of agl's upscaler on Adreno

- **Symptom:** (Android, Vulkan) when the game's dynamic resolution drops the scene to half size (NDSR rate 2.0), the frame gets slower, not faster: `DM_VK_GPUPROF` shows one step of 28-40 ms a frame after a dispatch, agl's upscaler network (`14a8aaf3e0a9edbd`, 48×22 groups of 128 threads), on the Adreno 840 under both the System driver and Turnip; the same program is one of Turnip's multi-second compute pipeline compiles (3-4 s).
- **Cause:** two costs, one per driver (`hmmabench` in the work folder, the module alone with the game's inputs: 34.3 ms on Qualcomm's driver, 29.2 ms on Turnip). (1) The Vulkan library kept the translator's body of the HMMA helper (`dmsh_hmma16816_f16`): per call 8 scratch stores, 64 scratch loads one word at a time with their half-to-float conversions and 64 FMAs, 240 calls a thread; on Qualcomm's driver it is nearly all the time (0.8 ms without it), at 9 % ALU occupancy. An `f16vec2` body (2a4048f5, reverted) was 20 % faster there and no faster on Turnip. (2) Turnip (ir3) has no shuffle instruction with a per-lane index: each `OpGroupNonUniformShuffle` becomes a loop of rotates, one pass per distinct (index − lane) in the subgroup, up to 24 for the translator's LDSM / MOVM gathers ([Warp gathers of the Ampere tensor instructions in a 64-lane subgroup](#warp-gathers-of-the-ampere-tensor-instructions-in-a-64-lane-subgroup)): 389 hardware loops in this module, 16-23 ms of Turnip's 29. Qualcomm's driver shuffles natively (about 3 ms of its total).
- **Fix:** two Vulkan-build passes, for every compute module (`spv_lds.py` and `spv_reduce.py`). `hmma_lds` replaces each call of the helper at its call site: the warp's 256-word scratch block becomes `uvec4` rows (A row-major, B transposed, each row's k words ordered (t, t + 4) so a lane's two words are adjacent; C stays in the lane, the only one that needs it); a gather is the stores, a subgroup barrier, 8 `uvec4` reads converted to f32 once, a barrier; and a call whose A (or B) fragments have the same value numbers as an earlier call's in the block (`BlockValues`: the translator keeps registers in Function variables) reuses those rows: the network multiplies pairs of A tiles by pairs of B tiles, so 8 calls gather 4 A and 6 B. The arithmetic is the translator's (f32 from C over k in order, one rounding to f16): D is bit for bit the same. `shuffle_lds` makes a second module of each compute shader with 32-bit shuffles, `DMSH_VK_MOD_SHUFFLE_LDS` (variant 4): the value goes through two alternating rows of workgroup memory (`SubgroupId × SubgroupSize + lane`), one store and subgroup barrier per value per block (LDSM's four reads of one address share one), a trailing barrier only before a block ends or a function that exchanges is called; 1 KB more shared memory, within `DMSH_VK_SHARED_MAX`. With `keep=True` it makes a third, `DMSH_VK_MOD_SHUFFLE_ROWS` (variant 5), where a value is exchanged in three or more places: that value is stored once after its definition in a row of its own and every exchange of it is a plain read (Ocarina of Time's e855420a39e60874: 380 → 132 barriers, 3 KB of shared memory); `DM_VK_SHUFFLE_LDS=2` takes it, not timed on a device yet, and ir3 may spill more. The replay takes that module on `VK_DRIVER_ID_MESA_TURNIP` (`vka_shader_cs_module`, `DM_VK_SHUFFLE_LDS` 0 / 1, restart), the base one elsewhere. Same inputs: Qualcomm 34.3 → 7.8 ms (base module; 8.5 with the shuffle module), Turnip 29.2 → 9.2 ms; Turnip compiles it in 1.4 s instead of 3.3.
- **Check:** `prepare/tests/test_vk_hmma_lds.py` (the helper as the translator writes it, compiled by glslang: lowered and valid, gathers shared as expected, another shape left alone); `prepare/tests/test_vk_shuffle_lds.py` (LDSM / MOVM patterns, branches, a loop, calls: one store per value, valid).
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md): agl's 24 NDSR compute shaders.
- **In the game** (2026-11-05, Honor PNM-N49, Adreno 840, library `v-b7632cc358f3`, Phone 1080p, `DM_NVN_GPU_TS=segment`, NDSR rate 2.0: scene 768x432, upscaler target 1536x864; `DM_VK_GPUPROF=150`, about 20 s at the mine level; picture right on both): Qualcomm's driver: the upscaler step 3.7-4.6 ms a frame (28-34 before), GPU 10-13 ms a frame (38), 30 fps with spells of 48-60 (the recording, 20 ms a frame, now holds it at 30). Turnip (Mainline Turnip v32, the shuffle module, log `compute subgroup shuffles: through workgroup memory …`): the step 12-17 ms (37-40 before), GPU 26-40 ms a frame, 20 fps with spells of 30, but at a GPU clock of 282-646 MHz (`power/gpu_frequency`, mean 380) where the earlier runs had 1,100-1,200 MHz: about 4-5 ms at the same clock. What holds Turnip near 20 fps now is the clock, not the upscaler ([A GPU clock floor that follows the present period](frame-rate.md#a-gpu-clock-floor-that-follows-the-present-period-holds-a-dynamic-interval-at-its-slowest): Turnip has no queue perf hint and the ADPF reports do not raise the clock).
- **Open:** VK_KHR_cooperative_matrix: Qualcomm's driver has only 64×{16,32,64}×16 f16 shapes at 64-lane subgroup scope (a 16×8×16 per warp wastes 3/4; 14.2 ms against 25 in a micro-benchmark of the old helper), Turnip none; not needed at these numbers. Gathers are still per block (A tiles recur across blocks), and the unoptimized module is larger (2.9 MB of SPIR-V instead of 1.3).

### 64-bit integers and clustered subgroup edits on Qualcomm's 512.676 (Adreno 740)

- **Symptom:** (Android, System driver on the Adreno 740: AYN Thor and Thor Pro, Android 13, driver 0x802a4035) Mario Kart World's GPU Preparation stops with `GPU import preparation returned -2` (GitHub #9); in Ocarina of Time, `compute pipeline …: -13; its dispatches are skipped` lines, and with the profile's shader edits on, a crash in the driver's compiler (`libllvm-qgl.so`) during the prewarm.
- **Cause:** (1) the driver reports `shaderInt64 = 0`, and every module of the library that makes a physical pointer declares `Int64` (the raw global memory accesses: `OpCompositeConstruct` uvec2, `OpBitcast` to a 64-bit integer, `OpConvertUToPtr`), so it refuses those pipelines at once with -13; the import counts each as failed. (2) The subgroup-redux edits of Ocarina's profile declare `GroupNonUniformClustered`, which the driver does not report (`subgroupSupportedOperations` 0xbf; Turnip 0x6ff) and its compiler crashes on.
- **Fix:** on a device without `shaderInt64`, a hook under the pool reads' one makes every module without the 64-bit integers it declares only for pointers (`vka_spv_i64_ptr`: each pointer an `OpBitcast` of its uvec2, which `SPV_KHR_physical_storage_buffer` allows; any other 64-bit use leaves the module as it is, with a red line; `DM_VK_I64_PTR`). A profile edit whose module declares a subgroup capability the device lacks is not applied (`vka_shlib.c` `edit_needs_missing`). A device with `shaderInt64` and every subgroup operation (Turnip) gets the same modules as before.
- **Check:** `runtime/tests/t_android_spvpatch.c` (a pointer lowered and valid, a 64-bit addition refused, a module without `Int64` untouched). On the Thor with the System driver (2026-12-07), each module alone in a small Vulkan program: Ocarina's 16 compute modules that the driver refused unpatched (-13 in 0.01 s) all compile lowered (0.4-7.8 s).
- **Open:** Ocarina's agl upscaler compute `48d00da84b3484df` declares no `Int64` and is still refused (-13 after 5 s, logcat `Failed to link shaders`): its 186 calls of `dmsh_hmma16816_f16` are left in the library and the driver inlines them all (with the helper stubbed it compiles in 0.2 s; `DontInline` changes nothing). `hmma_lds` ([above](#ampere-hmma-and-warp-shuffles-of-agls-upscaler-on-adreno)) lowers only the helper with 11 parameters; the translator's helper in the current libraries has 18 (17 read-only, 7 of them unused), so `hmma_helper` passes it over and the module keeps the translator's body on every driver.

### A texture size query and a sample use different samplers

- **Symptom:** a texture query reads a volume depth or array length of one, or gets a cube's height wrong. An effect may process a single slice.
- **Cause:** TXQ does not encode the view dimension. A sample of the same uniform word with a separate sampler has its own binding. The translator could infer the type across sampler bindings only for the driver texture table, so the query kept a 2D view.
- **Fix:** `dmsh_xlate/Program.cs` matches a game uniform by bank and word when the texture part of the handle is known. The second translation uses the other instructions' view type if they agree. A pair of arbitrary uniform words can have either order.
- **Check:** `test_dmsh_value_pixel.py` reads the size of a volume, array and cube with a separate sampler. A neighbouring word and the same word in another bank keep their own types.

### A texture size query's component past the image's dimensions in the Vulkan library

- **Symptom:** a shader reads a buffer texture's width as its height or depth, or fails validation on a size query with an out-of-bounds vector index or an `OpImageQueryLevels` on a buffer. Its draw or dispatch can be missing.
- **Cause:** TXQ's component mask can request more axes than the view has. A 2D size has no third vector component. A buffer has only a scalar width, so the translator reused that width for every axis. SPIR-V also forbids asking a buffer for its mip count.
- **Fix:** `GenerateTextureQuerySize` in `CodeGen/Spirv/Instructions.cs` returns one for absent axes and for a buffer's level count. An array's layer count remains part of its size. The Vulkan build's existing `txq_extra_components` can repair a vector extract but cannot tell which axis a scalar query meant.
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md#found-on-this-game): 175 effect vertex shaders (`/Effect/*.esetb`).
- **Check:** `test_dmsh_value_pixel.py` checks both instruction sets with a 257-element buffer, a cube, volumes and arrays. `test_vk_image_ops.py` covers the Vulkan build pass.

### Non-constant texel offsets on samples in the Vulkan library

- **Symptom:** (Vulkan library build) `spirv-val failed`: `[VUID-RuntimeSpirv-Offset-10213] Image Operand Offset can only be used with OpImage*Gather operations` on `OpImageSampleImplicitLod … Offset %v`.
- **Cause:** Maxwell's TEX `.AOFFI` takes its texel offsets from a register, and the translator passes them as the `Offset` operand. Vulkan allows a non-constant `Offset` only on gathers unless `maintenance8` is enabled, which Qualcomm's driver of the Adreno 840 does not have. `lower_image_offsets` already moved such offsets of `OpImageFetch` into the coordinates, not those of samples. In Splatoon Raiders' case the offset is a constant on the only path that samples, but the translator keeps it in a Function variable stored in a branch.
- **Fix:** `lower_sample_offsets` (`spv_images.py`, from `lower_image_offsets`): the coordinates of `OpImageSample{,Dref}{Implicit,Explicit}Lod` gain `float(offset) / float(size of the level)`, the level being the `Lod` operand, level 0 with `Grad`, else `OpImageQueryLod`'s level plus `Bias`, rounded and clamped to the image's levels. Exact for a sample of one level; between two levels the hardware shifts each by the offset in its own texels, this by the rounded level's.
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md#found-on-this-game): `Hoian_UBER` pixel shaders `2063291119471f6a`, `5e83c6d05463b8b5`, `ba504f7a86f86d0c`.
- **Check:** `prepare/tests/test_vk_image_ops.py` `SampleOffsets` (implicit with Bias, explicit of a 2D array, depth compare: refused before, valid after, no `Offset` left).

### Gathered HMMA tiles kept through a long block spill registers on Adreno

- **Symptom:** (Android, Vulkan, Qualcomm's driver) one dispatch of agl's upscaler network takes most of the frame: `DM_VK_GPUPROF` shows `7c511cc23ff85d14` (`agl_ndsr_vr_light.pck`, 1,032 groups of 128 threads) at 58.5 ms of a 68-70 ms frame (14.5 fps), and the game's dynamic resolution stays at its floor. `hmmabench` on the module alone: 57.2 ms, 2,284 128-bit scratch slots an invocation (36.5 KB of spill), 6 % ALU occupancy, 48 registers.
- **Cause:** `hmma_lds` ([Ampere HMMA and warp shuffles of agl's upscaler on Adreno](#ampere-hmma-and-warp-shuffles-of-agls-upscaler-on-adreno)) kept every A and B tile it had gathered in a block as converted f32 (32 a tile) for the rest of the block. This network does 192 HMMA calls on 132 tiles in one basic block (12,322 of its 12,523 FMAs), and up to 11 tiles (352 f32) are live at once, against about 192 scalar registers a fiber. The driver spills the rest. Donkey Kong Bananza's network has blocks of 8 calls with at most 3 tiles live, so it does not spill.
- **Fix:** `hmma_lds` keeps at most `HMMA_KEEP` = 2 tiles between calls (3 at first; see the table below). Its first pass lists every call's tiles, so after each call it keeps the 2 needed soonest (Belady's order) and gathers a dropped tile again when a later call needs it. D is the same bits whatever is kept. Measured with `hmmabench`, same inputs, 43×24 groups: keeping all, 57.2 ms; none, 9.0 ms; 2, 6.1; **3, 5.8 ms (scratch 0, 192 tile gathers instead of 132)**; 4, 7.8 (240 slots of scratch); 6, 36 ms. Caching the packed words and converting them at each use was slower (8.8 ms keeping 3, 70 ms keeping all), because the driver merges the conversions back into one. Occupancy stays at 6 % (48 registers). A library version change (`DMSH_VK_CHAIN` `ebe236d6c7f0`) that rebuilds only the HMMA compute shaders. Donkey Kong Bananza's `14a8aaf3e0a9edbd` module is byte-identical with any limit of 2 or more (7.8 ms).
- **The limit, on both drivers** (2026-11-08, Honor PNM-N49, `hmmabench`, the same inputs; Qualcomm's driver with the base module, Turnip Mainline v32 with the shuffle module; ms a dispatch, median):

  | Network (groups) | keep all | 0 | 1 | 2 | 3 | 4 |
  |---|---|---|---|---|---|---|
  | OoT `7c511cc23ff85d14` (43×24), Qualcomm | 57.2 | 9.0 | | 6.1 | 5.8 | 8.0 |
  | the same, Turnip | | 10.6 | | **7.2** | 23.7 | 26.5 |
  | Splatoon Raiders `c1b8edc09e3313b1` (80×36, a guess from the output size), Qualcomm | 640 (scratch 3,318 slots) | 49-51 | 37 | **48-50** | 78 (396 slots) | 263 (1,972 slots) |
  | the same, Turnip | device lost (over the hang timeout) | 52-58 | 68 | **58-60** | 120 | 186 |
  | DKB `14a8aaf3e0a9edbd` (48×22), Qualcomm / Turnip | | 14.4 / 11.8 | | 7.8 / 9.1 | 7.9 / 9.1 | |

  Turnip pays for every live tile sooner than Qualcomm's driver (ir3 at 48 registers, 4 waves: Splatoon Raiders' module has 50-84 private stores whatever is kept), so 3 is the best limit only for one network on one driver. 2 is the best or within about 10 % of it in every other case measured, except Splatoon Raiders on Qualcomm's driver, where 1 is about 25 % faster (37 ms) but slower on Turnip (68). Runs alternate the modules in one command buffer; repeated runs differ by up to 10 %. `DMSH_VK_CHAIN` `d28158a80304` on android-int 600ace5d (`c3a177c4698f` with the image-operand rewrites after it).
- **Check:** `prepare/tests/test_vk_hmma_lds.py` `test_bounded_cache` (the gathers for limits 0, 1 and 2). Open: no output comparison on the phone yet. `hmmabench --dumpimg` of this module leaves its first storage image at zero, even with the upscaler inputs that open Donkey Kong Bananza's blocks, so the right output binding or inputs are still to be found. Donkey Kong Bananza's unchanged module gives a different image from run to run on Qualcomm's driver (about 350-390 of 2.7 million texels, some by up to 65504), so a comparison there needs a tolerance or the race fixed first.
- **Found on:** [Splatoon Raiders](../../titles/0400380020056000/README.md#found-on-this-game): `c1b8edc09e3313b1` (1707×960 → 2560×1440), 372 calls on 222 tiles in one block, all kept: 479 ms of a 535 ms frame on Turnip in the opening cutscene (2 fps). [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): `7c511cc23ff85d14`, in game (2026-11-07, Honor PNM-N49, system driver, library `v-ebe236d6c7f0`): the dispatch takes 6.5-7.7 ms (58.5 before), GPU time is 18.8-20.4 ms a frame (68-70 before), and the game runs at 50-51 fps (14.5 before). The scene stayed at 854×480 during the 20 s run.

### agl's light upscaler network not replaced by the Upscaler setting on Android

- **Symptom:** (Android, Vulkan) the Upscaler setting (`DM_VK_NDSR`, default FSR 1) changes nothing in a game whose upscaler is agl's light network: no `NDSR upscaler replaced` line in the log, and `DM_VK_GPUPROF` shows the network's dispatch every frame (`fa3033d05c0a41d6` / `7c511cc23ff85d14`, `agl_ndsr_vr_light.pck`, 1,020-1,032 groups of 128 threads): 5-7.6 ms of a 28-50 ms frame on Qualcomm's driver and 29-36 ms of a 60-94 ms frame on Turnip v32 (Adreno 840).
- **Cause:** the replay knew agl's network by four Donkey Kong Bananza keys and a shape (8-12 KB of shared memory); the light networks have 4.0-5.6 KB. Two more things kept a plain replacement from being right: their input is not the colour but sqrt(colour), packed as RGB9E5 by the pre-pass `a335c1db6270c355` (it takes `Sqrt` of each component; the network writes the colour), so a stretch of it is too bright; and the output is B10G11R11, which Qualcomm's driver does not take as a storage image, so the FSR passes (which stored floats into it) never ran there, for Donkey Kong Bananza either: it got the linear blit.
- **Fix:** `vka_draw.c`: agl's network is also known by its interface (`ndsr_iface`: HMMA in the module, one combined 2D texture, one written 2D storage image, one read-only storage buffer and the push bank; every agl network in the Donkey Kong Bananza, Ocarina of Time, Mario Kart World and Splatoon Raiders libraries has it) when its input says what it holds: B10G11R11 the colour, E5B9G9R9 sqrt(colour) (`DM_VK_NDSR_INPUT` overrides). The format is the texture's (`vka_tex_id_vkfmt`), not its image's: textures of one memory and shape share an image made in the first one's format, and Ocarina of Time's RGB9E5 input lives in a B10G11R11 image, so judged by the image (the first build of this fix) it was taken for the colour and the picture came out washed out and over-bright; the blit is used only where the images' formats are the textures'. any other input or output format runs the network (Splatoon Raiders' encoded colour). For sqrt(colour) the passes work on the sqrt values (the perceptual space FSR expects) and the last one squares; every mode runs as compute passes there (a blit cannot square). FSR's passes store into B10G11R11 as floats where it has storage use, else as its packed words (6-6-5-bit mantissas rounded from a half's bits) through an R32_UINT view of the image (`vka_tex_id_view_bits`, which leaves the bindless table alone); RCAS's intermediate image is RGBA16F. Shaders: `fsr/ndsr_easu.comp`, `runtime/vulkan/fsr/ndsr_rcas.comp`, `runtime/vulkan/fsr/ndsr_out.h`, regenerated into `vka_ndsr_fsr.h`. Host only: no shader library changes.
- **SGSR 1** (`DM_VK_NDSR=4`, the launcher's Upscaler › SGSR 1): Qualcomm's Snapdragon Game Super Resolution 1 (BSD-3-Clause, [snapdragon-gsr](https://github.com/SnapdragonStudios/snapdragon-gsr) `sgsr/v1`) as one compute pass under the same contract: the same networks and input handling, FSR's stores (`runtime/vulkan/fsr/ndsr_out.h`), log `NDSR upscaler replaced by SGSR 1: …`. Ported from `sgsr1_shader_mobile_edge_direction.frag` to `sgsr/ndsr_sgsr.comp` (regenerated into `vka_ndsr_sgsr.h`) with Qualcomm's settings: RGBA mode (green leads the edge test), edge direction on (as in the high-quality and VR targets of Qualcomm's Unreal plugin), edge threshold 8/255 (its value for mobile), edge sharpness 2; its result is clamped at 0 but not at 1 (the input is a float colour or its square root). Its own sharpening: `DM_VK_NDSR_SHARP` does not apply. Where its pipeline cannot be made, FSR 1 runs.
- **RGB10A2 UNORM** requires a verified spatial network with sRGB input and linear output with opaque alpha. The two distinct, single-level 2D images and their views must match the format. The driver must support linear sampling, extended typed storage and push descriptors. SGSR 1, bilinear and nearest decode sRGB after reconstruction. FSR 4.1 Lite decodes into its linear input and stores the sharpened linear result with opaque alpha. If Lite has no completed output, SGSR 1 handles the pass. Unsupported RGB10A2 networks stay on the game path.
- **Push memo (2026-11-10):** FSR's passes push their own descriptors into set 0 at the compute bind point with their own layout, which disturbs the set the game's dispatches pushed; the memo of the last push (`push_same`, `DM_VK_PUSH_DEDUP`) still named the push before FSR, so a later dispatch with the same writes in that command buffer would skip its push and run with FSR's set (undefined). `nf_pass` now forgets it, as the NaN scan does. Not the cause of the over-bright house on Qualcomm's driver (the dispatches around the network push different writes): see [FSR's RCAS wrote NaN on Qualcomm's driver](#fsrs-rcas-wrote-nan-on-qualcomms-driver-android).
- **Default SGSR 1 (2026-11-10):** the Upscaler's default (launcher `GameUpscaler.MODE_DEFAULT`, host `DM_VK_NDSR` unset) is SGSR 1 (`4`), no longer FSR 1: on Qualcomm's driver Ocarina of Time's house came out over-bright with FSR 1 in most runs (centre luma 98-103 against 30-36 on Turnip V39), and with SGSR 1 right (35-36), at about half FSR's cost (0.43 against 0.89 ms, 1440x810 to 1080p). The over-bright picture was FSR's RCAS writing NaN (the entry below); SGSR 1 stays the default as the cheaper pass. A player's own saved choice is kept.
- **Measured:** skipping both networks (`DM_VK_DISPATCH_SKIP_KEY`, wrong picture, an upper bound) in the house on Qualcomm's driver: dispatches 10.7 → 4.7 ms a frame, GPU p50 33.8 → 24.6-28.0 ms (input 1440x810 RGB9E5, output 1920x1080 B10G11R11). With FSR in place of the network (first build, input taken as linear; 2026-11-10, Honor PNM-N49): house 27 → 32 fps on Qualcomm's driver and 27.5 → 36.2 on Turnip v32, Kokiri Forest 18.8 → 21 and 14 → 16.1. Qualcomm's driver of the Adreno 840 has B10G11R11 storage use (the float store); the packed store is for drivers without it. Picture with the sqrt input: phone run open.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game).

### FSR's RCAS wrote NaN on Qualcomm's driver (Android)

- **Symptom:** (Android, Qualcomm's driver, Adreno 840) with FSR 1 in place of agl's light upscaler (`DM_VK_NDSR=2`, the default) Ocarina of Time's house came out over-bright in some runs and stayed so for the whole run: walls sunlit, ground near white, mean luma 95-103 against 29-36 (final round f2: `f2-h-sys`, `f2-h0-sys`, `f2-hpf0-sys`; verification v3: `v3-h-sys`, `v3-h0-sys`), while other FSR runs on the same driver (`f2-hew0-sys`, `v3-hgv0-sys`), SGSR (one pass, `v3-hsg-sys`), the game's network and Turnip were right. Which run went wrong followed no switch (gate events, event waits): per run, not per setting.
- **Cause:** RCAS (`runtime/vulkan/fsr/ndsr_rcas.comp`, AMD's `FsrRcasF`) limits its lobe with `min(mn4, e) * rcp(4 * mx4)` and `(1 - max(mx4, e)) * rcp(4 * mn4 - 4)`, exact reciprocals that are infinite where the 3x3 ring is black (0) or white (1); 0 * inf is NaN, and AMD's code relies on `min` / `max` dropping a NaN operand (HLSL, and NVIDIA's and AMD's hardware). SPIR-V's `FMin` / `FMax` (what glslc makes of `min` / `max`) leave a NaN operand undefined, and Qualcomm's driver returns the NaN (as the translator already allows for: `spv_caps.py` makes the game's own `NMin` / `NMax`). So every black or white neighbourhood of the upscaled picture was NaN, stored as NaN in the B10G11R11 output (the float store did not clear it; the packed store did). Black neighbourhoods are every frame of a fade and the dark corners. The game measures the upscaled picture's luminance right after the upscaler (the 1x1 R32F linear textures copied back for its CPU, serials about 4075 / 4076, both written in the frame FSR first runs) and adapts its exposure from it on the CPU: a NaN that reaches that loop stays there, which is why a run is either right or over-bright throughout (inference from the timing of the 1x1 readbacks and the picture; not traced on the CPU). EASU takes only AMD's bit-trick reciprocals (finite) and divides by a sum of positive weights; SGSR has neither limiter; Turnip's `min` / `max` drop the NaN.
- **Fix:** `runtime/vulkan/fsr/ndsr_rcas.comp` has RCAS written out with its two limiters dividing by values kept at least 2^-20 away from zero (`max(4 * mx4, 2^-20)`, `min(4 * mn4 - 4, -2^-20)`): a limiter there is large and finite, and the lobe's clamp to [-0.1875, 0] takes it, which is the limit's own meaning (no sharpening where the ring touches 0 or 1). On any other ring the result is AMD's (a Python check over 100,000 random rings: largest difference 2.2e-16). The float store into B10G11R11 (`runtime/vulkan/fsr/ndsr_out.h`) now clears negatives and NaN as the packed store does. Header regenerated (`vka_ndsr_fsr.h`, NDK glslc; `spirv-val` clean). Host shaders only: no change to the shader library chain.
- **Check:** pending the phone check: several FSR runs in the house on Qualcomm's driver (the fault was per run), and `DM_VK_NDSR_SHARP=-1` (EASU alone) on an APK without the fix.
- **Also:** the DLSS stand-in's RCAS (`fsr/dlss_rcas.comp`, FSR 1 and GSR 2, `vka_dlss.c`) ran AMD's `FsrRcasF` with the same reciprocals; it takes the same finite limiters since [The DLSS stand-in ignored sRGB textures](rendering.md#the-dlss-stand-in-ignored-srgb-textures-android) (2026-11-12).
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game).

### The shuffle module of a network with few shuffles spills on Turnip

- **Symptom:** (Android, Turnip v32) agl's light upscaler network `fa3033d05c0a41d6` takes 29-36 ms a frame, against 5 ms on Qualcomm's driver; `hmmabench` on its two modules (Ocarina of Time's library, 43×24 groups): the base module 8.6-9.8 ms, the `DMSH_VK_MOD_SHUFFLE_LDS` module that Turnip takes 27-29.5 ms.
- **Cause:** ir3's statistics: both 48 registers and 4 waves, but 213 private stores (spills) in the shuffle module against 38. The network's 16 shuffles sit in one long block between HMMA work; in the base module each becomes a hardware loop of rotates ([Ampere HMMA and warp shuffles of agl's upscaler on Adreno](#ampere-hmma-and-warp-shuffles-of-agls-upscaler-on-adreno)), and those loops split the block. Through workgroup memory the block stays whole and ir3's scheduler hoists shared loads to its top, where they spill. The final NIR of the two modules differs only in the 16 loads; removing the 8 subgroup barriers `shuffle_lds` adds changes nothing (29.7 ms). Other computes gain as designed (`f8965bffbdf51d78` 4.0 → 0.23 ms, `58f47abfa0a84773` 12.3 → 0.62, `510c344f1b4e4e55` 3.1 → 0.43).
- **Open:** a rule for which module is faster that holds beyond this network; with the Upscaler on FSR the network does not run (above).
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game).

### A full Vulkan library build that takes 16 GB on one compute module

- **Symptom:** (`vk_android_build.py`) a full build of a game's Android library grows to 16.5 GB on one shader and has to be killed or run in chunks: compute `63c503a42355558a` (10 MB of SPIR-V); the process is in `spv_locals.py` `promote_locals` (`_promote`).
- **Cause:** `promote_locals` decided which single-store locals it may replace with dominator sets: one Python set of every block for every block (`dom = {b: set(blks)}`), iterated to the fixed point. Memory and time are O(blocks²) for each function, and the loop recomputed them on every round of promotion. A module with tens of thousands of blocks needs gigabytes.
- **Fix:** `_dominance` gives the same answers in O(blocks) memory: the dominator tree (Cooper, Harvey and Kennedy's iteration) of the blocks reachable from the entry and from every block with no predecessors, with entry and exit times for an O(1) ancestor test, and a block that no root reaches dominated by every block, as the set fixed point leaves its set full. The output does not change (a new `DMSH_VK_CHAIN` only because the file changed). `63c503a42355558a` alone: 316 MB and 10 s. The whole Zelda: Ocarina of Time (`0400486024DEC000`) library: 30 min at J=8, peak 0.9 GB in Python plus 0.9 GB of translator processes.
- **Check:** `prepare/tests/test_vk_android_abi.py` `Dominance` (3,000 random graphs with unreachable cycles, self loops and branches back to the entry, against the set fixed point). On 592 OoT shaders (802 modules) the library modules and `index.json` were byte-identical to the old code's.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): compute `63c503a42355558a`. [Splatoon Raiders](../../titles/0400380020056000/README.md#found-on-this-game): the whole library ran at 0.75 shaders a second at `J=6` (about 65 s of Python on each uber pixel shader of 6 MB, 4-6 GB resident, the other threads waiting for the GIL while the cyclic GC walked the sets); with `_dominance`, 16 min at `J=12` (found separately on that branch with the same function).

### Compute `c0`: dispatch size and uniform buffer table

- **Symptom:** flickering hard-edged white tiles (tiled lighting with every tile row getting row 0's or other rows' lights).
- **Cause:** a compute shader that computes its tile index as workgroup y × `c0[0x200]` + workgroup x reads the dispatch's workgroup count from the driver segment, which the host left zero.
- **Fix:** for compute, `c0` carries the dispatch size at 0x200 (x, y, z) and the uniform buffer table at 0x210 + 16 r (address, size) in front of the storage buffer table at 0x310.
- **Found on:** [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md): the step of Marin and Tarin's doorway. The room shaders use tiled forward lighting: the fragment position picks a 64×64-pixel tile (`trunc(y / 64) × ceil(width / 64) + trunc(x / 64)`), whose light count and light indices come from two storage buffers that a compute shader (`light_culling_compute.bfsha`, one thread per workgroup, one workgroup per tile) fills every frame. Every row's workgroups wrote row 0's entries, the last writer won (a different one each frame), and the bottom tile row, where the step is, got the lights of other rows; a dump of the tile lists showed only the first of 17 rows filled. After the fix every tile row has its lights and the doorway shows the game's soft light from outside.

### Storage-buffer write flag in translation metadata

- **Symptom:** a storage buffer the shader stores to or uses atomically has `rw: false` in its generated reflection; replay does not record its GPU writes for dependent buffer reads.
- **Cause:** Ryujinx's `BufferUsageFlags.Write` is bit 0 (`1`), and `Program.cs` serializes that enum unchanged. The builder tested bit 1 (`2`), incorrectly marking every such descriptor read-only.
- **Fix:** `reflect` tests bit 0 for both driver-table storage buffers and addresses carried in guest uniform buffers. Replay then uses its existing write-access and pending-write tracking paths. Rebuild shaders to replace the old metadata.
- **Found on:** [NieR:Automata The End of YoRHa Edition](../../titles/010056B015FE8000/README.md): its geometry counter atomic and output stream both emitted translator flag `1` but reached reflection as read-only.

### Graphics `c0 + 0x610`: the largest point size

- **Symptom:** point sprites of size 0 (Odyssey's Cap Kingdom fog never parted around Mario).
- **Cause:** a vertex shader that writes `gl_PointSize = min(size, c0[0x610])` read 0, because the host had nothing at that offset of the driver segment.
- **Fix:** `c0 + 0x610` holds the largest point size, and the host writes 2047 there for the graphics stages. Writing the `SetPointSize` value instead (always 1 in Odyssey) left one-pixel splats whose disc weight came out 0 (the fields held `-0.0`).
- **Found on:** [Super Mario Odyssey](../../titles/0100000000010000/README.md): on the Switch the ground fog opens around Mario as he walks through it. The fog's shading reads velocity fields that a small fluid simulation updates every frame: two 256×256 and two 128×128 RG16F targets, with a two-pass blur and a blended composite. Its only input is a point-sprite splat per mover, drawn with `alPointSpriteShader`: one vertex per mover, its size in the vertex data (Mario's main splat asks for about 18 px, others 3–5 px) and a soft disc in the fragment shader (`clamp(1 - 4r², 0, 1)` × velocity). The simulation fields stayed exactly zero. After the fix the fields hold velocities up to ±44, and the fog clears around Mario.

### Graphics `c0 + 0x648` and `c0 + 0x8e0`: the draw's number and a mesh draw's three counts

- **Symptom:** none seen in a game. A shader that reads `gl_DrawID` got 0 for every draw of a multi-draw; NVN2's mesh draws in three dimensions drew only `x` workgroups.
- **Cause:** the console's driver writes the draw's number to `c0 + 0x648` and `x, y, z` of `nvnCommandBufferDrawMeshTasks3D` to `c0 + 0x8e0`. It runs `x * y * z` workgroups in one row and the shader splits its flat number with those counts. The host wrote neither.
- **Fix:** both are written per draw (`vka_bind.c`; the offsets are in `vka_bind.h`, because `dmsh_abi.h` is part of the translator's version). The indirect forms copy the counts on the GPU in the mesh emulation.
- **Limits:** with a device's own mesh shaders the indirect three-dimensional forms are skipped (logged). Draws merged into one `vkCmdDraw*IndirectCount` all read the number of the first.
- **Check:** test group `mesh3d` of `t_vk_nvn.c`. None of 7,301 collected Switch 2 shaders reads either offset.

### Graphics `c0 + 0x644`: the draw's base instance

- **Symptom:** occlusion queries that always return 0 samples (Z-A: characters' legs folded back from the hips once they walked); every instanced draw's transform taken for instance 0.
- **Cause:** a shader that picks its transform with (instance index − base instance) + `c0[0x644]`: Maxwell's instance ID leaves the base instance out, and the NVN driver keeps it in its constant segment, where GLSLC reads it for `gl_InstanceID + gl_BaseInstance`. The host left `0x644` at 0.
- **Fix:** `vka_drv_fill_stage` in `vka_bind.c` writes the draw's base instance there for graphics stages. The word before it, `0x640`, is added to the vertex ID by 58 of Z-A's shaders and stays 0 until what the driver puts there is known.
- **Found on:** [Pokémon Legends: Z-A](../../titles/0100F43008C44000/README.md): from the first step on, the player's legs stuck straight out behind her at hip height, and the rival's forward in a later cutscene; standing still beforehand looked right. The bone palette the game computes on the CPU was already bent. The cause was six occlusion queries a frame, one 36-vertex box each (`a793f436dcabd350`, base instance 61, 62, …), drawn against mip level 2 of the depth pyramid: every box was box 0, every query came back with 0 samples, and the game took its characters for hidden and posed their legs that way. Forcing every result to visible fixed the legs, and depth testing with ALWAYS did not. 793 of the game's vertex shaders read the word.
- **Note:** how it was found: the raycasts were logged with scratch observation gates (all correct), then `DM_HLECOUNT` showed nothing walking-specific, then the counter reports.

### The base instance of indirect draws

- **Symptom:** flat grey or background-coloured triangles with straight edges across part of the scene, changing shape from frame to frame while the camera stands still.
- **Cause:** for an indirect draw (`DrawElementsIndirect` / `DrawArraysIndirect`) the base instance is in the argument record, which the game's GPU culling writes earlier in the same submission. A vertex shader whose instance is (instance index − base instance) + `c0[0x644]` then read its transforms from the first records for every indirect draw.
- **Found on:** [Super Mario Party Jamboree](../../titles/0100965017338000/README.md): every board. Its culling (`2b5485a2a731a231`, 62 points with rasterization off) writes 80-byte transforms per visible instance into a 30 KB buffer and counts them, `276504dc5c987ecf` writes nine indirect records from the count, and the instanced draws (`5a805bbb08421b86` in the depth pre-pass, `4b05556737e9535f` and `eaa3a44ba28f0744` in the colour pass) draws them, both reading record = instance + `c0[0x644]`. 5,249 of its vertex shaders read the word.

### The base instance of indirect draws comes from the device on Android

- **Symptom:** on the Android replay, objects the game places by GPU culling change from frame to frame: at one spot a different kind of tree, a black silhouette or nothing, with the ground and everything drawn directly steady. A given camera angle can give a steady but wrong picture, as the result follows what else is in view. Nothing in the log: no draw is skipped.
- **Cause:** the game's culling writes each indirect draw's base instance into its record earlier in the submission, the vertex shader adds `c0[0x644]` to its instance, and the replay can write only the recorded value into `c0`, 0 for an indirect draw. Every indirect draw then reads the records at the start of the visible list, which hold other objects. The Android build had no `vs_base_instance`: Donkey Kong Bananza, which the port was checked on, has no shader that reads the word.
- **Fix:** on Android jobs (those with `ssbo_align`) `dmsh_xlate` answers `QueryHasConstantBufferDrawParameters`, and `DrawParametersReplace.cs` turns `c0[0x644]` in vertex shaders into the `BaseInstance` builtin, which Vulkan fills from the record. Only that word: `VertexIndex` already holds the base vertex, and the replay draws a multi-draw's records one at a time, so `DrawIndex` would be 0. Direct draws pass the same value as `firstInstance`. Other stages still read the word the replay writes.
- **Check:** `DMSH_TEST_XLATE=<translator> python3 prepare/tests/test_dmsh_base_instance.py`. Mario Kart World 1.8.0: 139 of 3,547 vertex shaders change and no other shader.
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md#found-on-this-game) 1.8.0 on an AYN Odin 3 Ultra (Adreno 830, Turnip T30): 12,000-17,000 indirect draws a second, about 60-90% of them with a base instance other than 0. All foliage flickered; with this it is steady.

### Pixel `c0 + 0x620`: the sample index and GLSLC's sample position table

- **Symptom:** `[RED] shader … reflection conversion failed: reads driver-bank locations at run time that the replay layer cannot fill: c0 dynamic index c0+0x630`, and that shader's draws are missing; the build notes `Shader instruction Pixld is not implemented` for pixel shaders; `[RED] NVN unimplemented function called: nvnProgramSetSampleShading`.
- **Cause:** GLSLC reads the sample index with `PIXLD.MYINDEX` (RZ, offset 0; nouveau reads `gl_SampleID` the same way), which Ryujinx's translator left unwritten, so the register read as 0. For `gl_SamplePosition` (or interpolation at a sample) it then indexes a byte table the NVN driver keeps at `c0 + 0x620`: index = ((((y & w) << z) + (x & z)) << log2 samples) + (sample & mask), with {mask, log2 samples, z, w} at `c0 + 0x630` and x, y the pixel (`gl_FragCoord` over the render scale); each byte holds the sample's x (low nibble) and y in 1/16 pixel. The replay filled neither row, and the build refused any computed index into `c0`.
- **Fix:** the translator writes the sample index for `PIXLD.MYINDEX` (`IoVariable.SampleId`, SPIR-V `SampleId` with `SampleRateShading`) `vka_drv_fill_stage` fills both rows with `c0_sample_rows`.
- **Found on:** [Metroid Prime Remastered](../../titles/010012101468C000/README.md): 438 of the 562 pixel shaders of `MaterialArchive.arc` read the sample index; in 30 the translated shader keeps it, and there it reaches the table, whose byte the G-buffer shaders pack into an integer target (`04023899305e93e1`). Its targets are single-sample (1600×900), so sample 0 was right and only the table mattered: 0 there put every sample in the pixel's corner. No other game here reads either row (58 games' libraries checked). The nibble order for several samples is the hardware's, not seen in a game.

### Texture and sampler pools with overlapping IDs

- **Symptom:** a menu's labels drawn as plain bars, other menus empty except for the cursor (one pool's textures overwritten by another's); a black screen when IDs past a fixed table read as empty slots.
- **Cause:** a game that binds two texture pools and two sampler pools whose IDs overlap; the replay had one ID table.
- **Fix:** each pool has a base in the table, in creation order; `RegisterTexture` / `RegisterSampler` add it, and binds recorded on a command buffer add the base of the pool that command buffer last set (`bind_handles` in `hle_nvn.c`, the base kept in `cmd_t`, [next entry](#bases-of-bound-handles-kept-in-the-command-buffer); log line `pool #2 (…): numbered from N`). Handles read from uniform buffers take the base of the pool bound at replay (DARK SOULS: REMASTERED, `ubo_tex_id` / `ubo_samp_id`, [Handles from uniform buffers take the bound pools' bases](#handles-from-uniform-buffers-take-the-bound-pools-bases)). Deferred binds are not remapped (red line; [Deferred texture binds read at execution](#deferred-texture-binds-read-at-execution)). The table's capacity is the sum of the pools.
- **Found on:** [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md): the scene binds a 12,544-entry texture pool and a 3,856-entry sampler pool, the 2D UI's command buffer binds 4,096-entry ones, and both fill IDs from 256. The scene's default 8×8 white texture overwrote the UI's textures (the title menu's labels drew as plain bars). The scene registers each draw's textures into fresh IDs of a ring (8,729 and up a few seconds in), which used to read as empty slots and left the screen black.

### Bases of bound handles kept in the command buffer

- **Symptom:** red lines from the list of command buffers that bound a non-first pool (6,734 in one DARK SOULS: REMASTERED run).
- **Cause:** that list had 64 entries and was never cleared, and the game binds a non-first pool in more than 64.
- **Fix:** the bases of bound handles live in the command buffer (`cmd_t` `tex_base` / `samp_base`).
- **Found on:** [DARK SOULS: REMASTERED](../../titles/01004AB00A260000/README.md).

### Handles from uniform buffers take the bound pools' bases

- **Symptom:** distant walls and floors smeared sideways (DARK SOULS: REMASTERED): tiling textures took a clamp-to-edge sampler and repeated their edge column.
- **Cause:** the map materials read their combined texture / sampler handles from a uniform buffer (`fp_t_cb13_*`, resolved at replay by `ubo_handle`), and the game keeps several sampler pools, each with its own samplers under the same IDs, one per command buffer that records the scene. The replay resolved uniform-buffer handles in the first pool.
- **Fix:** the replay keeps the texture and sampler pools bound (`OP_SET_TEX_POOL` / `OP_SET_SAMP_POOL`, which it used to skip; a command buffer that binds none keeps the queue's, as on the GPU) and adds their bases to handles read from uniform buffers.
- **Found on:** [DARK SOULS: REMASTERED](../../titles/01004AB00A260000/README.md): the map materials `FRPG_Phn_*Lit*`; 12 sampler pools of 2,304 entries (ID 261 is clamp-to-edge with LOD 0..0 in one pool, repeat with mips in others); the walls' tiling base textures (u ≈ −3.45).

### Deferred texture binds read at execution

- **Symptom:** the 3D scene black, only particles and the HUD drawn.
- **Cause:** `nvnCommandBufferBindTexturesDeferred` passes a pointer to the handle, and "deferred" means the GPU reads the handle from that address *when the command executes*. A game that records its command blocks once, submits them every frame and writes the handles afterwards got the handles the host copied at recording, mostly zeros, so draws read the dummy texture 0.
- **Fix:** the bind record keeps the source address (`p_bind_handles.defer / src`) and every replay-time reader refreshes the handles first.
- **Found on:** [The Legend of Zelda: Breath of the Wild](../../titles/01007EF00011E000/README.md): the engine binds almost every texture this way (`main+0xec2e64`, one handle, the pointer being the handle field inside the texture-sampler object); the deferred-lighting composite (one full-screen triangle per material class, blending into the HDR target) read texture 0 for all of its inputs.

### Handles in uniform buffers written earlier in the same submission

- **Symptom:** bindless handles read from a uniform buffer name the wrong texture when the game writes them earlier in the same submission.
- **Cause:** the replay reads handles on the CPU, and a write queued earlier in the submission has not landed yet.
- **Fix:** inline uniform updates keep where their data sits, so the handle is read from the newest one covering it (`pend_read`). The old limit of 256 writes per submission, after which every address counted as written, is gone: pending writes are now indexed by 4 KB page (8,192 per submission).
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md) (it queues more than 256 writes per submission).

### Storage buffer addresses in the game's own uniform buffer

- **Symptom:** a storage buffer reported with `cb_slot` 3, which had no NVN slot.
- **Cause:** the shader reads a storage buffer's address from the game's own uniform buffer (c3 + 0x38), which Ryujinx reports with `cb_slot` 3.
- **Fix:** the build marks it `sbuf_ubo` (uniform slot `cb_slot - 3`, byte offset), and the replay reads the 64-bit address there at bind time, as it reads bindless handles.
- **Pending updates on Android.** Closing a pass can leave an inline update in the command buffer while the CPU still sees the previous address. Draws and dispatches now follow pending transfers in order on the table's backing (`vka_tex_storage_pointer`). If a possible shader store leaves any byte unknown, `rd_cb` reads the whole pointer as before, including updates deferred in the open pass. Checked by the storage pointer tests in `test_vka_texture_replay.py`.
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md) (about 30 compute shaders).

### Global memory at an address loaded from memory

- **Symptom:** whatever a shader writes through a pointer it read from memory never happens. The build summary counted `Failed to find storage buffer for global memory operation "Store"`. In Donkey Kong Bananza the tunnel's walls and floor were black and only the loose rocks drew.
- **Cause:** Ryujinx turns a global memory access into a storage buffer access by tracing its address back to a constant buffer entry (`GlobalToStorage`). An address the shader loaded from memory traces to none, and Ryujinx dropped the access: a store did nothing, a load read 0. Donkey Kong Bananza's gsys vertex shader `c9a56f796ea4a4cd` draws 96 points every frame. Each point loads one indirect draw record's 64-bit address from its storage buffer and writes {0, 1, 0, 0, 0} there (count 0, one instance) before the terrain's culling geometry shader adds its triangles to the count. Without those stores the records kept instance count 0, and their counts grew frame after frame. NVN2 draws instance count 0 as nothing. Its indirect draw (`sdk+0x6049b0`) calls macro 27 (driver constants at 0x640) and macro 40 with the record's five words. Macro 40, decoded with Mesa's MME decoder after running the driver's macro upload (`sdk+0x60fd40`) in an emulator, skips its draw loop when the instance count is 0 and never writes the record.
- **Fix:** general, in the chain. Accesses traced to one or more storage buffers translate as before; only those traced to none change:
  - **Translator** (`GlobalToStorage.TryGenerateRawStorageOp`): reserves the host's pool table as a storage buffer under a sentinel constant buffer slot (`DMSH_KIND_GMEM_MAP`, `dmsh_abi.h` `DMSH_GMEM_MAP_*`). It finds the pool holding the address by a branchless binary search over the table's starts, adds that pool's delta and accesses the result through a physical storage buffer pointer.

  - **Write log:** where a store through a loaded pointer lands is known only once the GPU has run it. Counting it as a write anywhere refused every uniform shadow of the submission: Donkey Kong Bananza's tunnel ran at about 70 ms a frame, with 4,533 passes ended to land deferred updates. So each store or atomic also puts its guest page into a write log the host hands each draw (`DMSH_KIND_GMEM_LOG`, `gml_take`). The log is a hash set of pages filled with compare-and-swap, not a list: one of those draws stores 7,325 times, into a few dozen pages.
  - **Learned pools:** the host maps each logged page to the memory pool holding it. The stores count as a write anywhere until the learned pools have stayed the same over 8 logs, then as writes over those pools. A later log that shows a page in another pool adds that pool, without going back to a write anywhere (only a log that ran out of slots starts the learning again): a write anywhere makes every later geometry draw of the submission wait for the GPU (`geo_cpu_hazard`), and going back for 8 logs after each miss gave Donkey Kong Bananza streaks of 300-2,000 ms frames (38 such frames in 5,400, 6 after the change, the geometry wait in one 25 s sample 3,490 → 264 ms). The host then checks whether the miss could have mattered: every uniform shadow taken from that submission on (its own and those of the later submissions encoded while it ran, each recorded with its fence) is compared with the pages the stores wrote outside the prediction. Only an overlap, or a record that has wrapped before the check, prints a `[RED]` line; a miss no shadow saw is logged with the pools' ages.
  - **Why pools, not pages:** the game allocates new records as the level streams in, in the same pools. Learned page by page, the tunnel still met a new page 213 logs in.
  - **Result in Donkey Kong Bananza:** 4 pools learned over 9 logs at first, 60 fps (p50 16.64 ms), and no pass ended to land deferred updates. Further into the level the stores keep reaching pools the set does not hold yet: 12 in a 17,700-frame session, 10 in a scripted 13,500-frame run. Those pools are not new: they were added 3.5 to 294 s before the miss (the game streams records into pools it made earlier), so a new pool would not have announced them. None of the 7 misses checked had a page under a shadow (3 to 5 shadows each).
  - **Still dropped:** an address in no pool (on Android the access goes to the replay's sink word: [Raw global memory helpers that searched only the first 64 pools](#raw-global-memory-helpers-that-searched-only-the-first-64-pools)). On Android, once data commands name at least four live [shader-code pools](memory.md#shader-code-pools-placed-though-the-gpu-never-reads-them-android) and more than half of them, taking a pool's address or making a buffer object places it for pointer reads, including pools used that way earlier. Textures alone do not count. Atomics on 8- and 16-bit values are not implemented.
- **Open:** the prediction is checked, not proven: a miss that does reach a shadow is reported (`[RED]`) after the frame, not prevented. The records' pointers come from memory, so the pools they will reach are not known ahead of the draw.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md): its terrain, and agl's compute shader `49bc2268925e25b6` (one load); rebuilding the chain changed only these two of Donkey Kong Bananza's shaders. Vertex shader `588e242a52f5f7aa` (five stores) has one too, the same shader in [The Legend of Zelda: Tears of the Kingdom](../../titles/0100F2C0115B6000/README.md) and [Super Mario Bros. Wonder](../../titles/010015100B514000/README.md), so likely one the SDK ships; neither drew it in its regression route.

### Global memory helper explosion under Turnip inlining

- **Symptom:** (Android, Vulkan on Turnip) Android's Low Memory Killer kills the game process (`dev.nxnative.android:game`, `reason=3 LOW_MEMORY, rss=7.5GB`) while compiling a compute shader during the opening AV1 movie (frame 79), before the first frame presents.
- **Cause:** compute shader `d15370a382630d4e` (NDVE cs_movie#8) inlines 768 calls (384 loads + 384 stores) to Ryujinx's `GlobalToStorage` raw storage helpers (`fn 57` and `fn 59`). Turnip inlines helper functions unconditionally into `main`. The unoptimized SPIR-V helpers had an unrolled 12-step binary search over GMEM_MAP entries, 8 CAS probes for write logging, and conditional branches with merge blocks for `inPool` checks. Inlined 768 times, this created over 200,000 SSA definitions and 1,560+ basic blocks. Turnip's `nir_opt_algebraic` automaton tables exploded in memory, exceeding 7.5 GiB RSS on the phone.
- **Fix:** in `prepare/shaders/spv_gmem.py` (`simplify_helpers`): local variable SSA promotion (`_promote`) runs first; binary search is shrunk to 6 steps ($K=6$, steps 32..1 covering entries 0..63); CAS probes collapse to 1; `inPool` uses branchless selection (`OpSelect` for loads, a flat sequence without conditional branches for stores). Helper instruction counts dropped from 307 to 177 in `fn 57` (1 basic block) and 461 to 191 in `fn 59` (1 basic block). Inlined into `d15370a382630d4e`, `main` has 25 basic blocks instead of 1,561+. Turnip compiles the shader in 8.7 s with ~6.2 GiB peak RSS without triggering LMK. Two parts of it were wrong and are gone ([Raw global memory helpers that searched only the first 64 pools](#raw-global-memory-helpers-that-searched-only-the-first-64-pools)): the search keeps its 12 steps, and an address in no pool goes to a sink word instead of being written unconditionally; the helpers stay one basic block. Not measured again on this game (the search's 6 more steps are straight-line code).
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md) on Snapdragon 8 Elite (Adreno 840, Turnip v32).

### Raw global memory helpers that searched only the first 64 pools

- **Symptom:** (Android) Donkey Kong Bananza's tunnel terrain black: on Qualcomm's driver the walls and the dirt mounds, on Turnip some mounds; loose rocks, Donkey Kong and props draw. No `[RED]` line, no failed pipeline. A library built with `promote_locals` off draws it.
- **Cause:** the library's `simplify_helpers` (`prepare/shaders/vk_android_spv.py`, run by `promote_locals`; added for [Global memory helper explosion under Turnip inlining](#global-memory-helper-explosion-under-turnip-inlining)) cut the raw helpers' binary search over the pool table from 12 steps to 6, so it found only entries 0 to 63, and removed the `inPool` branch, so the access always ran. Donkey Kong Bananza places 159 pools and more ("159 pools whole" in the log). gsys's vertex shader `c9a56f796ea4a4cd` resets the terrain's indirect draw records through pointers loaded from memory ([Global memory at an address loaded from memory](#global-memory-at-an-address-loaded-from-memory)). For a record past the 64th pool, the search stopped at a lower pool, and the store went to the record's address moved by that pool's delta: a wrong device address, written whatever the pool check said. The records were never reset, and the colour pass drew from stale counts. Each driver's memory layout decides what that wrong address hits, so the two drivers showed different pictures. The pass also made every non-entry function's first `if` / `return` branchless and cut any long chain of selects, in every shader, not only the raw helpers.
- **Fix:** general, in the Vulkan chain (`DMSH_VK_CHAIN` d64f157175fd; host change in the replay):
  - `simplify_helpers` changes only the raw helpers (the functions that make a physical pointer, `OpConvertUToPtr`). The search keeps all its steps.
  - The `inPool` branch goes only together with `gmem_sink`: for an address in no pool the helper takes the table's sink, entry 0's words 6 and 7, instead of the computed address, and its write-log probe compares against ~0, which no page is, so it writes nothing. Loads still return 0 there. The helpers stay one basic block, as the Turnip fix wants.
  - The replay keeps a 4 KiB buffer of its own for the sink (`vka_mem_sink`, `vka_mem.c`) and writes its device address into entry 0 of the table (`gmem_map`, `vka_draw.c`). Libraries made before this ignore the word.
  - Checked by `prepare/tests/test_vk_gmem_helpers.py`: raw helpers shaped as the translator's lose their branches but keep 12 search steps and take the sink, a plain helper keeps its branch, and `spirv-val` passes.
- **Open:** the write log's 8 probes stay collapsed to one: a page whose slot another page holds is not logged, and the log's overflow word is not set. Not seen to matter yet.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md) on the Honor PNM-N49 (Adreno 840; Qualcomm's driver and Turnip v32): the tunnel at the level's start. The Legend of Zelda: Ocarina of Time's movie shader, which the 6-step cut was made for, was not tested again.

### The pool table search cut back to 6 steps by a merge

- **Symptom:** (Android) The Legend of Zelda: Ocarina of Time: a white veil over the scene (the froxel fog's light shafts, the upper half of Kokiri Forest), on both drivers, with a library of the current Vulkan chain as with the older one. No `[RED]` line. `DM_VK_GMEM_REACH` (with `DM_VK_SB_PEEK`) puts the fog classifier's pointers in a pool far past the table's 64th entry ("0 by a 6-step search, … only by the whole-table search").
- **Cause:** the merge `4b047678` (the Zelda work branch `fee1bfa7` with `android-prs-int2`) took `e5c087f6`'s `gmem_sink` and its raw-helper gating but kept the branch's copy of the select-chain cut in `simplify_helpers` (`keep_k = 6`), which `e5c087f6` had removed ([Raw global memory helpers that searched only the first 64 pools](#raw-global-memory-helpers-that-searched-only-the-first-64-pools)). It cuts the first chain of `OpSelect`s of every non-entry function (each taking the one before as its false operand) to its last 6. In the translator's raw helpers that chain is the pool table search (13 steps, 4096 down to 1), so only entries 0 to 63 were found. The translator puts the 2 MiB-chunk hint before the search, so `gmem_sink` does not match these helpers and their `inPool` branch stays: an address the hint does not cover and the cut search does not reach reads 0 and is not written. Ocarina of Time places about 4,300 pools; the classifier `9e6b00b050e30801` reads its probe grid's headers from table entry 3,431, read 0 for all of them, and the fog lit the whole volume. `test_vk_gmem_helpers.py` passed with the cut back: its search kept the index in one variable, so `promote_locals` left loads between the selects and the cut never matched.
- **Fix:** the cut removed again; `simplify_helpers` is `e5c087f6`'s (`DMSH_VK_CHAIN` 6d96e42cd517, `DMSH_VK_ABI` 228b73bd10f6 unchanged). `test_vk_gmem_helpers.py` `test_translator_chain` builds the search as the translator emits it (the hint first, then 13 steps, each index a value of its own) and checks that all 13 selects stay in one chain; with the cut it fails (6 of 13). Libraries of the Vulkan chains `200143bea9c1`, `b10f84a24223`, `d28158a80304` and `c3a177c4698f` (android-int from `4b047678` to `fd88caa7`) have the cut and need the shaders with non-entry functions translated again (a delta: the rest is unchanged). With all 13 steps unrolled, Ocarina of Time's large mesh shaders (`73dc0b90c4082e43`, `eed1add7c89f5d34`: 637 raw helper calls, each inlined by the driver) no longer compiled on Qualcomm's driver of the Adreno 840: the game process aborted with `std::bad_alloc` while their pipelines were made, cold, at frame about 1,800-1,890 (five of five runs; with the 6-step search they took 7.5-8 s and about 2.7 GB). So the search is now also a loop: `loop_pool_search` (`vk_android_spv.py`, after `promote_locals`) makes the chain one loop of 13 iterations with `LoopControl DontUnroll`, one step's instructions (two table reads) and the index and step in two Function variables (`DMSH_VK_CHAIN` 72c5210a46e5, ABI unchanged). The helper is 190 instructions instead of 422 (275 with the cut), so the inlined code is smaller than with the cut. `test_loop_search` runs the helper before and after through a small SPIR-V interpreter over a table of 300 pools (entries past 64, an address in a 2 MiB chunk its pool covers only partly, so no hint) and compares with a scan of the pools; a 6-step search fails it. Check (Honor PNM-N49, Qualcomm's driver, 2026-11-08, Ocarina of Time's library `v-72c5210a46e5`, a delta of the 2,240 shaders that bind the table): no `std::bad_alloc` in 9 runs; `73dc0b90c4082e43` and `eed1add7c89f5d34` compile in 6.9-7.0 and 7.0-7.5 s (7.5 and 7.8 s with the 6-step search); the game plays past frame 5,000 and the white veil is gone.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md) on the Honor PNM-N49 (Adreno 840).

### A search cut that came back

- **Symptom:** (Android) none seen on a phone yet: libraries of the Vulkan chains `bccccfbd7fa1`, `200143bea9c1` and `b10f84a24223` (android-int before and after the merge 4b047678) search only the first 64 entries of raw global memory's pool table again, so the Donkey Kong Bananza tunnel terrain of [Raw global memory helpers that searched only the first 64 pools](#raw-global-memory-helpers-that-searched-only-the-first-64-pools) is expected to draw black again with them. Found by reading the merged `simplify_helpers`.
- **Cause:** the merge 4b047678 kept `simplify_helpers`' select-chain cut (`keep_k = 6`, `prepare/shaders/vk_android_spv.py`) of its first parent, which e5c087f6 had removed on the other, in the form the Ocarina of Time work had changed it to (the cut's block found from the chain's own label, its `OpVariable`s kept). It cuts the longest chain of selects in every non-entry function to its last 6: the helper's binary search, 13 steps since the table has 8,192 entries (a319e773), found entries 0 to 63 only. The helpers since a319e773 first try the entry they chose last and the 2 MiB chunk's hint (word 6 of entry `chunk & 8191`), and only then search, so pools that a hint covers still worked and the failure was confined to addresses the hint does not cover (a chunk not held whole by one pool, a colliding chunk). The same change gave the replay a second fault: its hint loop wrote the hints of chunks 8192, 16384, … into word 6 of entry 0, which is the sink's low word (`gmem_sink`).
- **Fix:** general:
  - `simplify_helpers` has no select-chain cut at all. Its intent, fewer instructions in each helper, now comes from the helpers' own fast paths (the last entry, the hint); no cut of the search is safe while the table can hold more than 2^steps pools.
  - The `inPool` branch is removed only when it is the branch around the access (the physical pointer in its true block). The helpers since a319e773 open with the last-entry and hint branches, so they keep all their branches; `gmem_sink` also makes the bitmap write log's `AtomicOr` OR 0 for an address in no pool, and leaves an atomic on the physical pointer (a small integer's store loop) as the access it is.
  - The replay writes no hint at entry 0 (`vka_gmem.h`, `vka_gmem_hints`), zeroes every other entry's hint word first (an unused entry's all-ones word read as a hint for chunk 2^19 - 1), and places the sink at an 8 KiB-aligned address, so its low word never names an entry.
  - The search itself is one loop since `DMSH_VK_CHAIN` 72c5210a46e5 (`loop_pool_search`): [The pool table search cut back to 6 steps by a merge](#the-pool-table-search-cut-back-to-6-steps-by-a-merge), the same cut found on Ocarina of Time; both fixes are in the merged chain.
  - Checked by `prepare/tests/test_vk_gmem_helpers.py` (a helper of today's shape keeps its 13 steps and every branch; the older shape keeps 13 steps, takes the sink and its log ORs 0; it fails on 600ace5d with 6 steps) and `runtime/tests/t_android_gmem.c` (the table read as the helper reads it: 600 pools, each address finds its pool by hint or search, entry 0's sink intact).
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md), by review: its terrain needs the search past entry 63. Not checked on a phone.

### Centroid inputs cost time without multisampling on Adreno

- **Symptom:** a game's large materials take longer than before the translator carried over the centroid mark, with the same picture: Ocarina of Time's castle road went from 41.2 to 42.9 ms of GPU time a frame on the AYN Thor, one pixel shader from 0.87 to 1.61 ms for the same three draws.
- **Cause:** with one sample a pixel's centroid is its centre, but the driver still asks the hardware for a second set of coordinates, and Adreno 740 pays for it.
- **Fix:** `csm_cen` (`vka_shader.c`) makes every module without the mark (`vka_spv_centroid`). A pipeline with several samples takes the module with it (`vka_shader_pfb_pick`). `DM_VK_CENTROID=1` keeps the mark everywhere.
- **Check:** `t_android_spvpatch` puts marks into a module and takes them out again, word for word.

### Raw global memory loads one block each on Turnip

- **Symptom:** (Android, Turnip) a vertex shader that reads memory through pointers it loaded is 10-40x slower than on Qualcomm's driver: in Kokiri Forest the five draws of pixel shaders `06391f2e8fb464d4` / `560bba8ac990993d` took about 27 ms a frame on Turnip v32 (skipping them: 12.9-13.3 → 17.8-18.6 fps), not on Qualcomm's driver. The probe (Adreno 840, 87,576 vertices, a pixel shader that reads every varying) on vertex shader `b1f06157308e3b22`: Turnip 146-171 ms, 58,177 ir3 instructions, 48 registers (4 waves), 253 hardware loops, 1,859 spill stores and 3,832 spill loads; Qualcomm's driver 2.5 ms. Its pixel shaders are not the cost (25 registers, no spills, the same time a pixel on both drivers).
- **Cause:** the shader makes 253 calls of the [raw load helper](#global-memory-at-an-address-loaded-from-memory), 58 runs of four at one 64-bit base (the translator splits a 128-bit global load into four words). The driver inlines each call with its branches (the entry chosen last, the 2 MiB chunk's hint) and its search loop ([one loop since 72c5210a46e5](#the-pool-table-search-cut-back-to-6-steps-by-a-merge)), so `main` became about 1,000 small blocks, and ir3 spills the shader's live values around every one of them. With no lookup at all (a bound: every word through one entry) the same shader runs in 17 ms on Turnip.
- **Fix:** general, in the Vulkan library (`spv_loads.py` `cache_raw_loads`, run by `vk_finish.py` `finish` with the pool table's variable from the reflection): the pool entry of the last access (start, end, delta) stays in six Private words, and each run of up to four calls at one base (base + 0, 4, 8, 12 with the translator's carry, one block, nothing between them that writes or orders memory or calls a function) becomes one call of a generated function: when the kept entry holds every word of the run, the words are read at once (no table read, one branch, taken); otherwise a cold loop looks each word up as the helper does (the hint, else the 13-step search), keeps its entry and reads it, and an address in no pool reads the table's sink and gives 0, as the helper gives 0. Single calls go through the same function. Store and atomic helpers are left as they are, and so is a module with fewer than 4 raw load calls (`GMEM_CACHE_MIN_CALLS`: agl's compute shaders with one or two, which several games ship, keep their library entries). `DMSH_VK_CHAIN` 6257cc4482ac, ABI 228b73bd10f6 unchanged.
- **Measured** (probe, Honor PNM-N49, Adreno 840, 2026-11-10, Turnip v32 one pipeline a process, Qualcomm's driver interleaved): `b1f06157308e3b22` Turnip 158 → 53 ms (29,171 instructions, 140 loops, 1,230 + 2,340 spill instructions; pipeline 5.2 → 1.8 s), Qualcomm 2.47 → 1.42 ms (pipeline 4.6-5.0 → 1.9-2.3 s). Variants measured on the way (Turnip): one lookup a run with the helper's code, 77 ms; a branchless lookup (last entry and hint for every run, the table read in one long block), 111 ms (ir3 hoists the table reads and spills); the cold path's size (hint only, search only) made no difference (53-56 ms). In the probe, several pipelines in one process run the later ones 1.5-3.5x slower on Turnip: time one pipeline a process.
- **Check:** `prepare/tests/test_vk_gmem_cache.py`: a helper shaped as the translator's, after `promote_locals` and `loop_pool_search`; runs of 4, 2 and 1 become one call each, a store between them stays between them, the store helper and a function that adds to a load are left alone; a SPIR-V interpreter runs `main` before and after over a table of 300 pools for addresses found by the hint and by the search, in no pool, runs that leave their pool and runs that go on into the next pool: every word the same (a hot path that checks only the first word fails it). On the phone: `b1f06157308e3b22` and `4671e5e647fc5455` with every output and every load's value stored to a buffer, 4,096 vertices over a patterned table (899 entries split at odd 4-byte boundaries, two hinted pools, the sink): bit-identical before and after on both drivers. Every changed module of Ocarina of Time's library passes `spirv-val`.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): 2,218 of its 42,848 shaders change (527,697 calls; 801 vertex, 716 compute, 605 pixel, 86 mesh, 10 task shaders), among them the large mesh shaders that took 7-19 s to compile on Qualcomm's driver. Donkey Kong Bananza, Pokémon Pokopia, Mario Kart World and Splatoon Raiders: none (their raw loads are agl's one compute shader with two calls).
- **Measured in the game** (AYN Thor, Adreno 740, Turnip 27.0.0-20261117-r3, 0.3.44-aw22, 2026-11-20; Castle Town's heavy view at 960x540, where 38 vertex shaders of this family shade 333,000 indices a frame with 70 raw loads a vertex; every frame of 12 s recorded, two launches a setting, each after its pipelines were made): the pass above does not reach most of those loads. The library's `b1f06157308e3b22` makes 61 of its 70 loads through a helper that loads 16 bytes at once (`%87(lo, hi)`: a `uvec4` through a physical pointer, word 0 returned, words 1 to 3 in a Private array), which `cache_raw_loads` does not recognise (it knows one-word helpers), so each still runs the whole lookup. `DM_VK_RAWLOAD` (restart, default 0; `vka_spv_rawload.c` `vka_spv_rawload`, in the hook over `vkCreateShaderModule`, so the library is unchanged) rewrites them in the host: `1` sends every call of that helper through a function that keeps the pool entry the helper chose last and, when the address lies in it, adds its delta and loads (one branch, no table read), else calls the helper and keeps its entry (exact: 0 differences against the helper over 321,891 address sequences in a SPIR-V interpreter, the town's 38 modules, `spirv-val` clean; a module where anything else uses the helper's entry index is left as it is); `9` is a diagnostic with a wrong picture: every raw load reads the table's sink, no lookup at all. Frames in 12 s: 234 and 236 without the switch (19.1 fps in the log), 243 and 248 with `1` (19.7 to 20.2), 273 with `9` (22.1 to 22.3), 364 with those draws not drawn (`DM_VK_XP_DISCARD=4`, the 30 fps cap). So those draws cost at least 18 ms of the 51 ms frame, every lookup together at most 7.4 ms of that, and the exact form gives back 2.4 ms (4 %, same picture: 0.0 % of 16x15 blocks differ side by side); at least 11 ms remain with no lookup at all, as the probe's 17 ms against 1.42 ms on Qualcomm's driver said. A further form that checks each call's kept entry without a branch in a copy of `main` was not built: its ceiling is the `9` figure. A changed module is a new pipeline: the 4,524 prewarm keys took four launches to compile with `1` (303 s in the last), 131 s with `9`.
- **Open:** the vertex stage of these shaders with no lookup at all (at least 11 ms a frame in Castle Town on Turnip). What ir3 makes of the body has been looked at since: values loaded long before their use, and spills ([Vertex loads all at the top of the shader](#vertex-loads-all-at-the-top-of-the-shader)); `DM_VK_RAWLOAD` stayed off by default until 2026-12-23 (a 4 % gain a player does not see, every pipeline of 512 modules compiled again); it is on with Turnip since, in a build whose new translator makes every pipeline again anyway (Hyrule Field's long route: 48.4 ms of GPU time a frame without it, 44.3 to 44.8 with it). The vertex shader `03bf1d88a318e3be` of `06391f2e8fb464d4`'s draws has no raw loads (18 registers, no spills on Turnip without a pixel shader), so what those draws cost on Turnip is not explained by this. Looked at since on the Thor: the cost is a time per draw, and the library removes the lookups from the vertex path ([Raw global memory loads cost a time per draw](#raw-global-memory-loads-cost-a-time-per-draw)).
- **In groups** (2026-12-23, `vka_spv_rawgroup`, `runtime/vulkan/vka_spv_rawgroup.c`, `DM_VK_RAWGROUP`, restart, on with Turnip; compute and pixel shaders, mesh and task shaders in their compute form): with the entry kept last, each load still had its own check, branch and lookup, inlined, and waited for the load before it. The loads of a block whose addresses do not need one another become one call of a function that checks up to 8 addresses, takes one branch and reads them all; when one leaves the kept entry, a loop looks up the first address still open and reads every other one that entry holds. By Turnip's compiler (static numbers, not a timing) the large mesh shaders of Ocarina of Time wait 14 to 55 % less for memory with 6 to 30 % less code (one shader is 17 % longer and spills), its ordinary compute shaders wait 2 to 66 % less; Kirby Air Riders' have nothing to group. `2` also tries the hints of the chunks around an address before the 13-step search: longer code, a shorter way when a pool begins or ends in the chunk. **Check:** `prepare/tests/test_vk_gmem_group.py`: the interpreter runs a shader before and after at pool starts and ends, across touching pools and in no pool: the same outputs. **Not yet timed on a device.**

### Raw global memory loads cost a time per draw

- **Symptom:** (Android, Turnip) draws whose vertex shader reads memory through pointers the game keeps in a buffer cost a fixed time each, whatever their vertex count. Ocarina of Time's market spawn (AYN Thor, Adreno 740, Turnip 27.0.0-20261117-r3, 0.3.51-aw43, 2026-11-24, about 2,250 draws): 306 draws of 40 such vertex shaders take 21.8 ms of a 49 ms frame, 54 µs a draw for the 27 the profile's edits table covers and 180 µs for the 13 it does not (`701b1d67ac2a0e7b`: 106.5 µs a draw + 0.385 µs a vertex, 1.54 ms for 882 vertices), against 3 µs for an ordinary shader's draw. With rasterization discarded 0.65 of the 21.8 ms goes: it is vertex work.
- **Cause:** these shaders sample a light-probe grid per vertex: five pointers from a storage buffer, then 70 [raw loads](#global-memory-at-an-address-loaded-from-memory) in four dependent rounds. [`cache_raw_loads`](#raw-global-memory-loads-one-block-each-on-turnip) keeps the pool entry of the last access in Private words, which are empty at the start of every invocation, and it does not know the translator's 16-byte load helper (61 of the 70 loads), so every vertex still looks entries up: the table read through the texture path, each read waited for (Turnip's own dump, `IR3_SHADER_DEBUG=vs`: 2,422 instructions, 1,096 nop slots and 75 waits in front of the edits table's direct path of 699 instructions and 17 waits). The game's pointers lie in the first, partly covered 2 MiB chunk of a 38 MiB pool, which has no hint, so the lookup is the 13-step search. A draw pays one pass through that serial path; more vertices cost next to nothing more. The pointers are the same for every vertex of a draw, but nothing in the module says so in a way the driver can use.
- **Fix:** general, in the Vulkan library (`spv_direct.py` `direct_raw_loads`, run by `vk_finish.py` `finish` for vertex shaders after `cache_raw_loads`). For a `main` that is one straight block, stores to outputs only and calls nothing but the raw load helpers (the 16-byte helper and `cache_raw_loads`' functions), each address one pointer read from a storage buffer plus an offset:
  - each pointer's table entry is found from values that are the same for every vertex of a draw: an entry already found for an earlier pointer when it holds this one, else the 2 MiB hint as the helper tests it, else the 13-step search written straight in a block that only then runs. Turnip moves all of it, the blocks included, into its once-a-draw preamble;
  - `main` runs once as a copy in which every load checks its address against its pointer's entry by arithmetic (start <= address, the last byte read < the entry's end or the next entry's start, no wrap) and reads address + delta; the 16-byte loads of one record (pointer + (X + c) * S) share one check; a load whose check fails reads the table's sink and clears a flag;
  - when the flag is clear the module's own `main`, unchanged, runs after the copy and stores every output again. So a vertex whose loads lie in their pointers' pools gets the words the helpers read, and any other vertex the original code's result.

  A module that does not fit is left byte for byte as it was. `DMSH_VK_CHAIN` 3b50893be91e, ABI unchanged; built for Ocarina of Time's phone keys (11,238 entries) with the tools before and after, exactly the 201 vertex entries differ, in their module only (entry, bindings and c1 the same).
- **Measured** (the market spawn as above, every frame of 12 s recorded 60 s after the spawn, GPU times at the driver's tick; the installed build with a copy of its library in which the 201 modules are the rewritten ones, through `DM_VK_SHLIB`, against a copy of the library as it is): GPU busy 49.3 to 39.6 ms a frame (median), the main pass 19.9 to 12.6 ms, the 40 shaders' 306 draws 21.95 to 12.38 ms (the 27 with an edits row 14.6 to 10.6, the 13 without 7.4 to 1.8), 241 to 269 frames in 12 s, 19.2 to 22.9 fps in the log; a baseline launch of the pack's own library before them read 49.0 ms and 240 frames. The fps gains less than the GPU time (a frame takes 43.7 ms at 39.6 ms of GPU work; what holds the rest was not looked at). The surfaces these shaders draw differ from the baseline's by 0.82 levels on average over the recorded stretch (99th percentile 4), as two baseline launches differ (0.94 and 0.78). Per shader: `e9d9c742fbde9072` 4.02 to 2.83 ms, `b1f06157308e3b22` 1.77 to 1.19, `f8ead72a83b146b7` 1.52 to 1.05, `701b1d67ac2a0e7b` 1.53 to 0.45 (33.6 µs a draw + 0.08 µs a vertex). Variants that lost on Turnip: the hint alone (99 ms a frame: the pointers have none, so every vertex runs both paths), a 16/16/32-way search (Turnip waits after at most 8 outstanding fetches), reading the probes in a loop (no change: live values are not the cost). Floors: a draw of this state with next to no vertex shader 2.3 µs, the shader's arithmetic with every load reading zeros 9 µs, the rewrite 30 to 46.
- **Cost:** the 201 modules grow from 16.7 to 41.3 MB of SPIR-V (the library from 230.8 to 239.0 MB). The first launch with them compiles every pipeline that uses one again, about 1 s each on Turnip under the boot hold (202 pipelines, about 5 minutes more, once a driver); the pipeline cache is kept for the rest.
- **Check:** `prepare/tests/test_vk_gmem_direct.py`: a vertex shader shaped as `finish` hands it over (a record of three 16-byte loads, a single one, runs of four and two words, the helper's words read after a run); `main` before and after in `test_vk_gmem_cache.py`'s interpreter over 300 pools for pointers in one pool and in two, found by the hint and by the search, records and runs that leave their pool or go on into the next one, addresses in no pool, an index that wraps: the outputs are the same, the copy alone gives them exactly when every load lies in its pointer's pool, and no address is read that the original did not read, but a pool's or the sink's; a `main` that writes a buffer or branches is left alone. Ocarina of Time's 201 rewritten modules pass `spirv-val`; each against its original in a SPIR-V interpreter over made-up draws (pools with and without hints, pointers sharing a pool, a pool that ends early or is split into two entries with other deltas, a pointer in no pool, random words): 56,280 runs, 33,103 of them on the copy alone, the outputs the same in every one; and over edge-case tables (a load at a pool's last bytes, addresses that wrap, an empty entry inside a pool) for the 179 modules of the probe-grid family: 11,814 runs, no output differs and no address is read that the original did not read. The real build of the phone's keys (11,238 shaders, 13,732 modules, `--check` clean) against the same keys built with the tools before: its 201 changed modules pass the interpreter check too, and the profile's `vk_delta.tsv` is of this version (`from a0229957fa6d 615`: counted against the test phone's library of that version, which was kept through known transitions and differs from that version's own tools in 414 more entries; a library those tools made needs the 201). On that phone (0.3.51-aw44) the delta translated the 615 in about 2.5 minutes.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game): 201 of the 227 vertex shaders of its phone library that bind the pool table (13,882 loads; the other 26 have more than one block in `main`).
- **Open:** not compared bit for bit on the GPU (the picture of the recorded stretch differs from the baseline's as two baseline launches differ). Not measured on Qualcomm's driver, where nothing is known to hoist the entry search out of the vertex path. The search still runs once a draw: a host that handed each draw its pointers' entries would remove it (about 3 ms more at the market, an estimate). The 26 modules with control flow in `main`, and pixel and compute shaders, are not rewritten. 44 other vertex shaders cost more than 20 µs a draw at the market (179 draws, 7.3 ms; not looked at).

### Half words and bytes written to a storage buffer

- **Symptom:** none in the picture; time. The translator only has 32-bit words in storage buffers, so each 16- or 8-bit write is a helper function: an atomic read, a bit field insert and a compare-exchange, again while another lane was faster.
- **Removed on 2026-12-30** (off, and never shown to help; the code is at the Git tag `code-before-refactoring`). The helper's body became one store through a second view of the same buffer with 16- or 8-bit elements.
- **Difference:** an odd address of a half word is rounded down, where the loop wrote across the bytes. The console faults on such a write.
- **Checked:** Turnip's compiler, a light tile program with 48 such writes: 3,920 to 2,562 instructions, 57 to 9 loops, estimated wait for memory 8,215 to 163 cycles. Same results on lavapipe wherever no two lanes write one place. Not timed on a device yet.

### Storage buffer words read one at a time on Turnip

- **Symptom:** (Android, Turnip) a shader that reads structures from storage buffers, such as a full-screen lighting shader over a list of lights, makes one fetch for each word.
- **Cause:** the word of byte T + 4k is read as index `(T + 4k) >> 2`. Turnip reads up to four neighbouring words in one fetch when their indices are one value plus constants, and it does not take a constant out of a shift.
- **Removed on 2026-12-30** (off, and never shown to help; the code is at the Git tag `code-before-refactoring`). The index became `(T >> 2) + k` with an arithmetic shift: the same index for every word inside a buffer, also when T is below zero and 4k brings it back.
- **First version, in Dev 787 only:** a logical shift, on the belief that Turnip drops an index's two top bits. It does not (`ir3_nir_try_propagate_bit_shift`), so such a word was read as 0. PRAGMATA lost the GPU on its first start with the switch on and ran with it off; that this was the cause is likely, not proven.

### Same-size reads

- **Symptom:** (Android, Adreno; Ocarina of Time, 2026-12-24) a red flash at the far edge of the water at Hyrule Castle, for one frame at a time, at some camera positions.
- **Cause:** the game builds a 384x216 water map in several passes of one size. The last one reads the earlier ones at the screen position its vertices carry (a screen-linear input), one of them with a linear filter. On the Adreno 740 that position is up to 0.05 of a texel off on thin triangles, so the filter mixes a trace of the empty texel beside the water into the nearest distance. A wall just before the water then counts as under it, with a negative depth, and its darkening, `exp2(-depth * k)`, grows without limit, most for red.
- **Fix:** general, at run time (`vka_spv_samesize`, `runtime/vulkan/vka_spv_samesize.c`, `DM_VK_SAME_SIZE`, restart, default 1): where the position comes straight from a screen-linear input and lies within 1/16 of a texel of `gl_FragCoord`, x and y each on their own, a plain 2D read takes `gl_FragCoord`. Reads at another scale or with an offset keep their position.
- **Shown** (2026-12-24): the captured castle frame with the position moved by 0.01 of a texel has the flash, and none with the same move and the fix; on the Thor, without the game, 12,347 of 29.5 million points of the map had such a trace, at the cameras and mostly at the points marked in a castle run.
- **Open:** a pass whose viewport does not start at the target's corner keeps its positions. So does, up and down, one that reads the picture upside down. The cost on a device is not measured.
- **Cost:** a changed module is a new one to the driver, so those pipelines compile once more.
- **Check:** `runtime/tests/test_vk_samesize.py`; group `samesize` of `runtime/vulkan/tests/t_vk_nvn.c` draws it.

### Array-of-record components the driver does not know

- **Symptom:** (Android, Turnip) skinned character draws cost far more than their vertex count explains: Ocarina of Time's castle road, three vertex shaders, about 2.5 to 2.9 ms a frame together (AYN Thor, Dev 755).
- **Cause:** a word of a constant buffer is read as `buffer[w >> 2][w & 3]`. For an array of records, `w = (record * 48 + 40) >> 2`, the component is the same for every record, but ir3 does not see it: it reads the whole vec4 and picks the component with compares and selects, 96 times in one of these shaders, and then runs out of registers.
- **Fix:** general, at run time (`vka_spv_lowbits` in `runtime/vulkan/vka_spvpatch.c`, the last rewrite in the hook over `vkCreateShaderModule`; `DM_VK_LOW_BITS`, restart, default 1). The low bits of 32-bit integers are followed through adds, multiplies, shifts and masks, exact modulo 2^32; a result with all 32 known becomes a copy of a constant. Specialization constants, phis, selects and loads count as unknown.
- **Measured** (ir3 itself, before and after; no device time yet): 4,586 of 13,811 modules of three games change. Mario Kart World's 411 compute shaders: 13 % fewer instructions, none worse; its 1,266 vertex shaders 5 % fewer (860 better, 28 worse, at most 12 %). Ocarina's 37 vertex shaders 14 % fewer, registers 1,390 to 791. Kirby's vertex shaders 0.7 % fewer. Fragment shaders not measured.
- **Cost:** a changed module is a new one to the driver, so those pipelines compile once more after the update.
- **Check:** `runtime/tests/t_android_spvpatch.c`; every changed module passes `spirv-val`.
- **Open:** not timed on a device.

### Vertex loads all at the top of the shader

- **Symptom:** (Android, Turnip) the same character shaders, and others that read their attributes from game memory through pointers, spill thousands of values.
- **Cause:** the game's own compiler puts every memory read at the top, up to 80 vec4s alive at once. That is more than Adreno's 48 registers, and ir3's scheduler does not move a load across what lies between.
- **Fix:** general, at run time (`vka_spv_sink`, same file and hook, after the one above; `DM_VK_LOAD_SINK`, restart, default 1; 0 on PanVK, whose compiler crashes on the result: `libvulkan_panfrost.so+0x16b711c`, Ocarina on a Pixel 9 Pro, 2026-12-25). In a vertex module that reads through physical storage pointers and writes nothing but its own variables, every load and calculation goes right before its first user in the same block. Same instructions, same number of words. Other modules are left alone: over 1,900 other vertex shaders it was as often a little worse as better.
- **Measured** (ir3 itself, on top of the fix above; no device time yet): 15 modules change, all Ocarina of Time's. The six of the castle road capture: 7 % fewer instructions, 18 % fewer estimated wait cycles, 31 % fewer spill loads; none worse.
- **Check:** `runtime/tests/t_android_spvpatch.c`; all 15 pass `spirv-val`.
- **Open:** not timed on a device.

### Mesh shaders that find out late that they draw nothing

- **Symptom:** (Android) grass and plants cost several milliseconds a frame even where few of them are visible: Ocarina of Time's Zora's Domain, about 2 ms a frame more than with hand-edited shaders (AYN Thor, Dev 761).
- **Cause:** the shader works out every vertex of a workgroup and only then tests whether the workgroup draws at all, though the distance and flags that decide it are known near its top. A driver cannot move that test: what lies between has too many inputs.
- **Fix:** general, at run time (`vka_spv_early`, `runtime/vulkan/vka_spv_early.c`; `memu_make_cs` calls it before the conversion to compute; `DM_VK_EARLY_OUT`, restart, default 1). The test's own logic is asked at the top of the longest part without an outside effect. When no lane of the subgroup can draw, a copy of what follows that part runs (the same writes a lane that draws nothing makes) and the shader returns. An input of the test that cannot be worked out early counts as "may draw". A shader whose copy would need a value of the long part is left alone. No library needs preparing again.
- **Measured**: of 187 modules of Zora's Domain it changes every version of four shaders (`a76e46990e6799ba`, `eb021183bf9b0092`, `ea764d91256c4b4d`, `65a079a285d693a0`), the ones a hand edit was written for. All pass `spirv-val` before and after the conversion to compute, whose layout stays the same; at most 2 ms a shader.
- **Check:** `runtime/tests/t_android_spvpatch.c`.
- **Open:** not timed on a device. A device with real mesh shaders does not get the rewrite, since its modules do not pass through the conversion; none has been seen yet.

### Geometry shader memory writes repeated by the Adreno driver

- **Symptom:** (Android) jagged black polygons on terrain, in the same places every run, right after a level loads: Donkey Kong Bananza's far cave wall. The depth prepass draws those triangles (their depth hides what is behind) and the colour pass does not. No `[RED]` line.
- **Cause:** the Adreno 840 runs a geometry shader three times for each triangle (a triangle list in, three vertices out), and every run executes the whole body, memory writes included. An atomic add on a word per `gl_PrimitiveIDIn` counts exactly 3 runs for every primitive of every draw. Donkey Kong Bananza's culling geometry shader `5d537f7630ec3671` adds each surviving triangle to its chunk's indirect draw record and writes its three indices after the record's count ([Global memory at an address loaded from memory](#global-memory-at-an-address-loaded-from-memory) for the records). With three runs, every count was three times the triangles that survived and the index writes ran past the chunk's index buffer into the next chunk's, so the colour pass drew the wrong triangles of the chunks that followed, and their depth-equal fragments were lost. Vulkan does not say how many times a geometry shader runs for a primitive. Not the texture tracker, not the one-invocation subgroup rewrite, not render-pass splitting (each tried). Drawing it with rasterizer discard in a pass of its own left the count at three runs; a module declaring one output vertex (and emitting none) brought it to one, so the runs follow the declared output vertices, but such a module cannot draw the triangles.
- **Fix:** general, in the replay (`vka_spv_gs_claim` in `runtime/vulkan/vka_spv_geometry.c`): a geometry module that stores, copies, image-writes or makes atomics into buffer or image memory gets a claim. At entry each run does an atomic exchange on its primitive's word in a zeroed storage buffer (set 0, `vka_gs_claim_binding`; a scratch span of one word per vertex or index of the draw, `vka_drawstages.c`), and only the run that finds 0 makes the writes: each is put in a selection on that result, its block split around it (the input's phis whose parent block was split are re-parented). In the other runs an atomic's result is the memory's current value and a compare-exchange returns its comparator, so Ryujinx's 16-bit store loop ends. What the shader emits is unchanged. Indirect and instanced draws keep the shader as it is (their primitive count is the GPU's, primitive IDs restart per instance): logged once. A shader with more than one invocation per primitive or a PrimitiveId input that is not a 32-bit int is refused (drawn as it is, logged). `DM_VK_GS_CLAIM=0` turns it off (restart only). Checked by `runtime/tests/t_android_spvpatch.c` (`DM_VK_GS_SPV=<module>`: all seven of Donkey Kong Bananza's geometry shaders; four have writes, all valid for `spirv-val`).
- **Open:** on Donkey Kong Bananza's tunnel capture, the CPU's reads of the index pages the shader wrote (after the frame's fence) showed the capture's bytes rather than the replay's, while the records' counts read back as written; the picture is right, so this is the CPU's view of those pages, not yet explained.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md) on the Honor PNM-N49: the black patches on the tunnel's far wall, gone in the tunnel capture's replay and in a fastboot run (about 20 fps as before).

### A full geometry stage shares a binding with its claim buffer

- **Symptom:** a geometry shader that writes memory and uses all 64 bindings can lose its draw or write to the wrong buffer.
- **Cause:** the last descriptor of the stage and the host's per-primitive claim both used set 0 binding 255. Vulkan requires each binding number to appear only once in the set layout.
- **Fix:** `vka_gs_claim_binding` chooses 389, after the transform feedback buffers, when the shader uses 255. The rewritten module, pipeline layout and descriptor write take that number from the loaded shader. Other claims stay at 255.
- **Check:** `test_vka_tess.py` checks the layout with 63 and 64 set 0 bindings.

### Subgroup shaders at Turnip's 128-lane subgroups

- **Symptom:** (Android, a custom Turnip driver) the cave walls and much of the background black in Donkey Kong Bananza's first level, every frame, with the System (Qualcomm) driver drawing them right. The log has `[RED] vk: shader library ...: built for 64-lane subgroups, the device's are 128 (64-128)` (before the fix) or `[vk] subgroup shaders (...)` (after).
- **Cause:** the Vulkan shader library is built for 64-lane subgroups (ballots and shuffles split into 32-lane halves: right on 32 or 64 lanes). Mesa Turnip on the Adreno 840 reports a subgroup size of 128 (64-128) with subgroup operations in every stage, and runs the modules at up to 128 lanes unless a pipeline pins the size; Qualcomm's driver reports 64 (64-64) and has subgroup operations only in fragment and compute shaders. Pinning alone is not enough on Turnip: T30 (PurpleVK, Mesa 26.3) lets every stage pin, and with the geometry stage pinned to 64 the walls stayed black (DKB's terrain culling geometry shader `5d537f7630ec3671` uses subgroup operations); pinned in all stages but geometry they are right. Eden also leaves the geometry stage out of Turnip's subgroup stages.
- **Fix:** general, in the replay (`sg_plan` in `runtime/vulkan/vka_shader.c`, `vka_pso.c`): per stage, for the shaders that use subgroup operations: no subgroup operations in the stage on this device, or a subgroup size that is wrong for the library or varies and cannot be pinned, = the module rewritten as one-invocation subgroups (`vka_spv_subgroup_single`, as for Qualcomm's vertex and geometry stages); a varying size the stage may pin (`subgroupSizeControl`, `requiredSubgroupSizeStages`) = `VkPipelineShaderStageRequiredSubgroupSizeCreateInfo` with the library's size (64, else 32) on its graphics and compute pipelines; the device's fixed size, right for the library = as built. On `VK_DRIVER_ID_MESA_TURNIP` the geometry stage counts as one without subgroup operations (a driver rule: `DM_VK_SUBGROUP_GS=1` restores the device's answer). `DM_VK_SUBGROUP_PIN` (restart): 0 = no pinning, 1 = every stage the device lets pin (default), otherwise a `VkShaderStageFlags` mask. The log line `[vk] subgroup shaders (built for 64 lanes; the device's 128, 64-128, pinnable in 0x30, pinned in 0x30): vertex one lane, ..., fragment pinned 64, compute pinned 64` says what each stage got. Qualcomm's driver is unchanged (fragment and compute as built).
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md) on the Honor PNM-N49 with Mainline Turnip v32 and T30 (platform/android/README.md "Custom GPU drivers").

### Warp gathers of the Ampere tensor instructions in a 64-lane subgroup

- **Symptom:** (Android, Vulkan) the picture pixelated or smeared in blocks: the upscaled 3D image in strips about 16 pixels wide, each stretched from one column, on both the System driver and Turnip; the HUD and the scene before the upscaler (`--dump-gpu` of a frame replay) clean. Worse in dark scenes (Donkey Kong Bananza's opening, "smeared in blocks of about 8 pixels").
- **Cause:** LDSM, MOVM, MATCH and REDUX (`InstEmitAmpereTensor.cs`) gather from the warp's lanes with the IR's two-operand `Shuffle(value, lane)`, lane 0..31, and take the active mask with a ballot's first word. Only SHFL's three-operand form goes through the shuffle helper that keeps the index inside the lane's own 32-lane segment (`ShufflePass`, `GenerateSubgroupShuffleIndex`). The Vulkan library is built for 64-lane subgroups (Adreno: two warps a subgroup), and every lane of the second warp read the first warp's lanes. LDSM took the other warp's row addresses, so half the warps of agl's upscaler network (`5e0110401b4a3d8f`, 128 threads a group, 48×48 output pixels) multiplied the wrong tiles.
- **Fix:** the tensor emitter's gathers go through `AShuffle`, which ORs the lane's segment (`SubgroupLaneId & ~31`) into the index on a host subgroup wider than 32, and MATCH / REDUX take the active mask with `EmitBallot` (the vote path's per-segment ballot).
- **Check:** a frame replay of the opening (`nxreplay --dump-gpu`), the upscaler's output (1536×864 RGBA16F) against the scene it reads; then the game on the phone.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md) on the Honor PNM-N49 (Adreno 840), the 1080p window and the opening.

### Bindless handles through a loop phi

- **Symptom:** `no resolved slot number`, the shader does not load; the translation has a 32-entry texture-pool array (`fp_t2d_cb0_40000000`, handle type Direct).
- **Cause:** the handle is `c2[0x1A0] | 0x10500000` (separate texture slot 7, constant sampler 0x105), kept in a loop variable. Ryujinx's bindless elimination compared only the phi's direct inputs, gave up, and turned the access into an index into a 32-entry texture-pool array, which the replay cannot bind.
- **Fix:** the vendored translator now follows the phis that feed a phi, and treats two `constant buffer | constant` handles as the same value ([third_party/ryujinx/README.md](../../third_party/ryujinx/README.md)). Those accesses become ordinary type-3 handles.
- **Found on:** [Monster Hunter Rise](../../titles/0100B04011742000/README.md) (218 pixel shaders).

### Bindless reads whose handle phi also carries other values

- **Symptom:** none in the log: texture reads come back 0. Particle meshes collapse to a point (their scale reads 0), so effects are missing or show as dark patches. The translator's own message (`Failed to find handle source for bindless access of type "textureBuffer"`) used to be dropped, because `dmsh_xlate`'s accessor had no `Log`; its messages now go into the shader's notes, marked `translator: `, and the build summary counts them apart from unanswered queries.
- **Cause:** the handle reaches the read through a phi. Some inputs are c2 handle words, the others are not handles: undefined, or a value the compiler kept in the same register on a path where the predicated read does not run (float arithmetic, a texture result, the absolute value of a uniform word). Some phis merge two or more different c2 handles too (a float and a half-precision buffer). `TryConvertBindless` cannot trace one handle, and `GenerateBindlessAccess` refuses a phi with such an input, so bindless elimination deleted the read and wrote 0 to its results.
- **Fix:** only for a phi `GenerateBindlessAccess` refuses (`TryTableHandle` in the vendored `BindlessElimination.cs`, marked `nxnative:`), the read takes the c2 handles among the phi's inputs (a word, or a texture word ORed with a sampler word or a constant sampler). With one handle, it takes the phi's place. With several, one read is made per handle and the result is the read whose handle equals the phi's value at run time: the host fills c2 with the bound handles, or with slot indices for `tex_dyn_slots`. A candidate that other reads of the shader use as a texture of another shape is left out, so those reads are converted in a second sweep once every other read has registered its texture (`ResourceManager.GetTextureTypes`). An image store or atomic with several candidates is left alone, since one per candidate would write each of them. A phi made only of handle words keeps `GenerateBindlessAccess` (the dynamic arrays of [Texture slots picked at run time](#texture-slots-picked-at-run-time)), so no other shader changes: in FINAL FANTASY RESONANCE, the SPIR-V of the 69,449 other shaders is byte for byte what it was. A chain change.
- **Found on:** [FINAL FANTASY RESONANCE](../../titles/0100606026F12000/README.md): 58,122 reads removed (57,861 of them texture-buffer reads, mostly in Unreal's Niagara particle vertex factories), of which 58,096 in 3,197 shaders are now resolved: 21,380 with one handle, the rest choosing among 2 to 5 at run time. 26 reads in 14 shaders, whose handle comes from no c2 word, are still removed. Reported in GitHub issue #168.

### Texture slots picked at run time

- **Symptom:** the shaders' bindless arrays have no slot and used not to load; the translator falls back to a 32-entry array such as `array<texture_buffer<float>, 32> vp_tb_cb0_40000000`.
- **Cause:** the shader reads one of several c2 texture-table words, chosen by branches. With separate textures (Octopath Traveler 0) it ORs the word with a sampler-table word; with combined ones (Paper Mario) the handle is read from the combined texture table (c2 `0x20 + 8 × slot`, constant offsets only). The translator cannot trace that to one slot and falls back to Ryujinx's bindless arrays, `array<texture_buffer<float>, 32> vp_tb_cb0_40000000` and `array<sampler, 32> vp_s_cb0_40000000`, indexed by the handle's texture ID (low 20 bits) and sampler ID (high 12), capped at 31; the build leaves them without a slot.
- **Fix:** for buffer textures (and images). A sampled texture of another kind indexes the whole texture pool instead, whatever the handle's source ([Texture handles from game memory index the pools](#texture-handles-from-game-memory-index-the-pools)), which took over Paper Mario's cube and 2D arrays.
- **Check:** check first that the handles come only from c2's tables: in Octopath Traveler 0 every integer read of c2 in those shaders is a table slot (texture slots 0-10, samplers 0-4).
- **Found on:** [Octopath Traveler 0](../../titles/01005270232F2000/README.md): 61 Unreal vertex shaders, particles reading their data from buffer textures (separate textures and samplers). [FINAL FANTASY RESONANCE](../../titles/0100606026F12000/README.md): 2,077 particle vertex shaders. [Paper Mario: The Thousand-Year Door](../../titles/0100ECD018EBE000/README.md): 2,386 pixel shaders (5,476 cube samples, 487 2D), slots 0, 7, 8, 13 and 28 (combined table), until the pools took them over.

### A texture chosen at run time between two uniform-buffer handles

- **Symptom:** Ryujinx's fallback arrays (`fp_t2d_cb0_40000000`) in pixel shaders whose handle comes from the game's own uniform buffers; the shaders do not load and their draws are skipped.
- **Cause:** the handle is one of two words of the game's own uniform buffers, chosen by a flag, packed as texture ID | sampler ID << 20. `tex_dyn_slots` covers only handles from the driver's c2 tables ([Texture slots picked at run time](#texture-slots-picked-at-run-time)).
- **Fix:** the pools: whichever word the flag picks, its texture ID indexes the texture pool ([Texture handles from game memory index the pools](#texture-handles-from-game-memory-index-the-pools)). Not checked on Big Brain Academy.
- **Found on:** [Big Brain Academy: Brain vs. Brain](../../titles/0100620012D6E000/README.md): ten pixel shaders (six in `03GamePerception.bnbshpk`, two PBR, two in `main`); in `e10f24835bbaa5f6` the handle is c3 +0x130 or c12 +0x1d0, chosen by a flag in c12. None of the activities checked uses them; a long run of activities met one once.

### Texture handles from game memory index the pools

- **Symptom:** `[RED] shader … reflection conversion failed: a texture handle the translator could not trace to one slot (profile key tex_dyn_slots off)`, then `failed to load`, and the draws are skipped: in Mario Party Superstars every character and NPC in a lit scene is a flat grey silhouette (the depth pre-pass draws, the colour pass does not), and the opening scene's pipe is grey.
- **Cause:** a lit pixel shader loops over the lights, reading each light's shadow map, cube map and sampler handles from the game's storage buffer (`fp_s1`) at a computed offset. Ryujinx cannot trace such a handle to a slot and falls back to arrays indexed by the handle's IDs (`array<texturecube<float>, n> fp_tcube_cb0_40000000`, `array<sampler, n> fp_s_cb0_40000000`, texture ID in bits 0–19, sampler ID from bit 20), clamped to `n − 1`. The translator's accessor gave `n` = 32 and the replay had no pool to bind there: only `tex_dyn_slots` arrays, whose handles must come from c2.
- **Fix:** a chain change. The accessor sizes these arrays to the whole ID ranges (`Program.cs` `QueryTextureArrayLengthFromPool` 2²⁰, `QuerySamplerArrayLengthFromPool` 2¹²) for sampled textures other than buffer textures; buffer textures and images keep 32-entry slot arrays (vendored `BindlessElimination.cs`, `NvnSlotArrayLength`).
- **Found on:** [Mario Party Superstars](../../titles/01006FE013472000/README.md): 6,370 of its 82,790 shaders, every character and NPC material (`_chara/pc/*.bnbshpk`, `_chara/npc/*.bnbshpk`) and some board variants (`hsmn_bg.bnbshpk`); a 2,304-entry texture pool (1,286–1,314 2D textures, 65 cubes) and a 512-entry sampler pool, about 0.1 ms per rebuild once the textures exist.

### An array of handles in a uniform buffer

- **Symptom:** the host stops at the shader's first load: `unexpected argument buffer layout: encodedLength=640 maxAid=48`.
- **Cause:** a loop reads one handle per light from the game's uniform buffer at a computed offset; Ryujinx's texture array from a buffer indexes it by the handle's byte offset ÷ 8 (an NVN handle is 64-bit, the shader computes `(word >> 2) << 1 | (word & 3) >> 1`). The build reads the name as one bindless texture (`tex_ubo`, offset 0), so the argument buffer was 32 entries longer than the reflection said.
- **Found on:** [Paper Mario: The Thousand-Year Door](../../titles/0100ECD018EBE000/README.md): the reflection shaders (`reflection.bfsha`: `array<texture2d<float>, 32> fp_t2d_cb14_0` and its samplers), c14 (uniform slot 11). The first run showed elements 0–3, 6 and 8–12 holding textures, among them the shader's fixed handles at +8, +16 and +24 and the lights' from +64.

### An array of handles from the driver table c2

- **Symptom:** `shaders with a binding whose slot was not decoded 588`; shadow cascades read through `array<texture2d_array<float>, 32> fp_t2das_cb2_0`.
- **Cause:** Ryujinx's texture array from a buffer, as Paper Mario's uniform-buffer arrays ([An array of handles in a uniform buffer](#an-array-of-handles-in-a-uniform-buffer)), but over the driver table c2, indexed by (0x80 + a cascade offset) ÷ 8.
- **Found on:** [Luigi's Mansion 3](../../titles/0100DCA0064A6000/README.md) (586 pixel shaders, the shadow cascades).

### Arrays of c2 handles cover the whole table, with a separate sampler word

- **Symptom:** `[RED] shader … reflection conversion failed: B binding fp_t2d_cb196610_10570000 has no resolved slot number`, then, with that resolved, `… reads driver-bank locations at run time that the replay layer cannot fill: c2 dynamic index`; the shader does not load and its draws are skipped.
- **Cause:** two gaps in [An array of handles from the driver table c2](#an-array-of-handles-from-the-driver-table-c2). The translator sized every texture array from a buffer at 32 elements (`Program.cs` `QueryTextureArrayLengthFromBuffer`) and clamps the index to the last one, but over c2 the index is any handle word's byte offset ÷ 8: EA SPORTS FC 27's pixel shader `dc446d7f52c14ea6` loops over separate texture slots i = 1, 2, …, reads each handle word at c2 byte 0x168 + 8i and samples element 45 + i, so every element it picked was clamped to 31 (a combined slot). And the handle is type 1: `BindlessToArray` ORs one fixed separate sampler word (c2 byte 0x570, separate sampler slot 1) into every element's handle, which `c2_array` did not decode (it took only `_cb2_` with type 0), so the texture array had no slot and its sampler array took that one slot.
- **Fix:** a chain change. `Program.cs` gives an array over c2 one element per handle word up to the end of the separate sampler table (`C2HandleWords`, 301; other buffers keep 32). `driver_c2` in `vka_bind.c` fills the handle tables. Luigi's Mansion 3's cascade arrays become 301 long as well; the host fills the elements past the handles with the dummy.
- **Found on:** [EA SPORTS FC 27](../../titles/0100C49025D3E000/README.md) (its lights in a match).

### A texture slot that shares its c2 word with an image slot

- **Symptom:** characters and props glowing white, about 10⁴ too bright, in DRAGON QUEST VII Reimagined's opening cutscene only, while walls and gameplay look right.
- **Cause:** a size query (`GetDimensions` on a `RWTexture3D`) is a TXQ on the image's handle, c2 `0x120` (image slot 0): the build numbers it combined texture slot 32, the slot that shares that word, and with no type in the facts table the translator read it as 2D. The host bound the empty texture slot 32, and the 1×1 dummy's size passed only thread (0, 0, 0).
- **Fix:** two general fixes: a texture binding of slot 32–39 reads the image bound in slot 0–7 when there is one, as c2 holds it (Hades II's texture slot 34 without an image still reads the texture), and a query on an image handle the facts do not type is translated again with the type of that image from the first translation (`dmsh_xlate` `ImageTypesOf`).
- **Found on:** [DRAGON QUEST VII Reimagined](../../titles/0100A9D01C446000/README.md): the per-pixel volumetric lightmap read brick (0, 0, 0) of the brick atlas for almost every cell. Unreal merges each streamed level's lightmap into one atlas on the GPU: brick copies (`0a7ff4171bd1a82a`), then a patch of the shared 16³ `RGBA8_UINT` indirection texture (`7b958a7b21e72801`) whose bounds come from `GetDimensions` on the very `RWTexture3D` it writes. Only cell (0, 0, 0) was written, every other cell kept size 0, and the shader fell back to the atlas origin: the first daytime level's bricks, baked about 2¹⁵ brighter (the same bricks in gameplay hold 0.5–1.4). [Monster Hunter Rise](../../titles/0100B04011742000/README.md) has four such size queries (`cp_t_tcb_48` / `_4A`).
- **Check:** how it was found: the raw scene colour (`texraw`) put the characters at 1,000–2,000 and the walls at 0.05; a debug build of one character shader that wrote its terms in alternating 8-pixel columns isolated the volumetric lightmap ambient term; dumps of the atlas (`texlist` / `texraw`), of the uploaded level bricks (the 3D upload dump) and of the indirection texture, with the cell computed from the primitive's origin and View `VolumetricLightmapWorldToUVScale / Add` (View 220 / 221), gave the rest.

## Shaders compiled at run time

### A GLSL language preamble is not a complete shader

- **Symptom:** the NSP script stops with `captured only 0 run-time shaders` although the game reaches its frame loop with precompiled shaders.
- **Cause:** the detection counted every `#version` occurrence. Snowdrop carries a GLSL header containing extensions and type macros, without an entry point; importing `glslcCompile` alongside it does not establish a boot shader compilation.
- **Fix:** `profile_guess.py` counts embedded source strings containing both `#version` and `void main(...)` before their terminating NUL. The survey, build and split share that detector. Three Houses still has its nine complete boot sources; NRO imports retain their separate capture rule.
- **Found on:** [Mario + Rabbids Kingdom Battle](../../titles/010067300059A000/README.md), whose only `#version` string is the 646-byte language preamble also carried by Sparks of Hope.

### Built-in shaders compiled with the game's own GLSLC

- **Symptom:** shaders missing from the map that no game file holds.
- **Cause:** a game whose shaders come from its own GLSLC at boot has no file holding their output. KTGL compiles 9 built-in GLSL shaders at boot with the game's own GLSLC (`glslcCompile` from `main+0x9c89f8`; the sources are strings in `main`).

- **Without a bundled profile** the phone's Prepare starts the game unseen once, takes every output it compiles until none has come for 45 s (120 s at most), and gives them to the search (`PackService.discoverGlslc`; only when `main` or an NRO imports `glslcCompile` and a module of the pack defines it). It never stops a preparation; what a later scene compiles is built by the shader layer during play.
- **Found on:**
  - [Fire Emblem: Three Houses](../../titles/010055D009F78000/README.md) (SDK 6.5.0): the 2D primitive, text and loading-feather shaders.
  - [Catherine: Full Body](../../titles/0100BF00112C0000/README.md) (SDK 8.2.1): its two built-in programs compile only once the host reports the GLSLC's GPU code version ([next entry](#glslc-gpu-code-version-against-the-drivers-range)).
  - [The Legend of Zelda: Link's Awakening](../../titles/01006BB00C6F0000/README.md): `subsdk0` is NVN's runtime GLSL compiler and `main` imports `glslcCompile*`, but up to the house, the beach and the menus every shader the game loaded was in the offline tables.
  - [Captain Toad: Treasure Tracker](../../titles/01009BF0072D4000/README.md) (the rule that a module must define `glslcCompile`): `main` imports `glslcCompile` and holds agl's GLSL sources, but no module defines it, so nothing is compiled at run time.

### GLSLC GPU code version against the driver's range

- **Symptom:** a null read at `main+0x3316dc` in `nnMain`, right after the window setup (the program object's interface pointers at +0xd0 / +0xd8 both null).
- **Cause:** the game compiles two built-in programs at boot with its own GLSLC (`subsdk0`, the same build as Link's Awakening's), and first checks that GLSLC's GPU code version against `nvnDeviceGetInteger` items 0x2E–0x31 (the driver's supported range, `main+0x330dcc`). The host reported Super Mario Odyssey's SDK 7 driver range, 1.5–1.14; this GLSLC writes 1.15, so nothing was compiled and the first uniform lookup read the empty program.
- **Fix:** every SDK's driver runs the code of the GLSLC in the same SDK, so the host now reports at least the version the game's own `glslcGetVersion` returns (`hle_glslc.c` `dm_glslc_gpu_code`, `hle_nvn.c`). The host also advertises the translator's supported range for precompiled shaders ([Newest GPU code version reported by the driver](nvn-objects.md#newest-gpu-code-version-reported-by-the-driver)).
- **Found on:** [Catherine: Full Body](../../titles/0100BF00112C0000/README.md) (SDK 8.2.1, Atlus's GFD engine, CRI middleware; one boot).

## Pipelines and caches

### Compute programs over the device's shared memory

- **Symptom:** on the Android replay, `[RED] compute program … takes 49152 bytes of shared memory, the device at most 32768: not made, its dispatches are skipped`; the pipeline line counts them (`… compute not made for shared memory`), and the library check (`vka_shlib_check_all`) counts them as failed compute programs. Libraries built before the fix below.
- **Cause:** NVN2 gives a workgroup 48 KiB of shared memory; the Adreno 840 reports `maxComputeSharedMemorySize` 32768. A pipeline declaring more is invalid usage: the driver may refuse it, crash or run it with less. The size is the program's declared one (`shader_split.py` control +0x64 rounded to 16, which the translator also sizes its shared array by). The 168 programs index it by the global thread index times uniform values (kartnative: `(index × c3[0].x + i) × 48` bytes), so no bound under 32 KiB can be proved at build time.
- **Fix:** the Android build answers `shared_max` = `DMSH_VK_SHARED_MAX` (32768, [platform/android/SHADERS.md](../../platform/android/SHADERS.md#translator-answers)). A compute program whose shared memory, with the translator's HMMA scratch, is over it keeps its main shared memory in a storage buffer (Ryujinx `StructuredIr/SharedSpillInfo.cs`; `TranslatorContext.SpillSharedMemory` decides after the instructions are emitted): a binding reserved under the sentinel slot 0xff at offset 2 (`DMSH_SHARED_SPILL_CB_OFFSET`), declared `Coherent`; every shared load, store and atomic goes to `data[base + index]` with base = (linear workgroup index mod the slices the bound range holds) × the slice's words, computed once at the start of `main` from `WorkgroupId` and `NumWorkgroups`; workgroup and subgroup barriers order uniform memory too. `vk_android_build.py` records it as `DMSH_VK_KIND_SHARED_SPILL` with the slice bytes and sets the entry's `shared` to 0. The replay (`vka_draw.c` `spill_buf`, `spill_dispatch`) keeps one spill buffer (`DM_VK_SHARED_SPILL_MB`, default 16 MiB: 341 slices of 48 KiB) and binds slices for the dispatch's workgroups; a dispatch with more runs in parts (`vkCmdDispatchBase`, pipelines made with `VK_PIPELINE_CREATE_DISPATCH_BASE_BIT`, a barrier between parts), each part a contiguous run of linear indices no longer than the slices, so workgroups that may run at once never share a slice; the barrier after every dispatch frees the buffer for the next. Open: an indirect dispatch of such a program gets the whole buffer, correct while no two workgroups the slice count apart run at once (logged once).
- **Found on:** [Mario Kart World](../../titles/0400C3F00006E000/README.md#found-on-this-game), 1.8.0 on the phone: 168 compute programs, all from `Drive.Nin_Ounce_NVN2` `DrivePassShaderDefault.sharcb`, declare 49152 bytes.

### The movie library's NDVE shader pack

- **Symptom:** Nintendo's movie library (NintendoSDK_movie) fails to process decoded video frames into output textures, resulting in a black background behind menus.
- **Cause:** the movie library packages its NVN2 video post-processing shaders as an NDVE container (`Ndve-Nvn2-vid_*.dat.zs`), containing 22 compute shaders (11 used along the title path).
- **Fix:** `shader_nintendo.py` extracts NDVE shader packs, mapping each compute shader variation and stamping them for compilation into shader libraries (`cs_movie.bin`).
- **Left out on the Vulkan replay (`DM_VK_SKIP_NDVE`, default 1):** the pack's network refines a film's decoded picture, and its tensor arithmetic runs emulated: 318 ms of the GPU a frame on an AYN Thor (Ocarina of Time's save list at 3 fps, 60 without it). Its shaders are known by the pack they came from, in every game: the split writes their keys to `film-networks.tsv` beside the library and `vka_is_ndve_key` reads it. A list of the 22 keys in the code did this before, for games with a profile only, so the same game prepared without one ran the network. A library made before the split wrote the list (1.3.4 and older) has no such file and stays playable until its update is done: only then the 22 keys of the pack `Ndve-Nvn2-vid_seq5` in `vka_draw.c` stand in for it, in any game that carries that pack. An empty list means no such pack. Check: `prepare/tests/test_ndve.py` (the list holds such a pack's shaders and no others; a missing, a filled and an empty list in the renderer). Open: a ROUL pack's programs (Metroid Prime 4: Beyond) are not on the list, their cost is not measured.
- **A film stays black with the network left out:** the game's enhanced film player draws the network's output, not the decoded picture, so without the network Ocarina of Time showed its logo and menu on black (decoder and frame rate normal). Its profile avoided that with a patch of its build that takes the plain player; the game without a profile had none. `prepare/rewrite/movie_network.py` (main, `--target android`) finds the library's function that lists the film sizes a pack supports, by its code, and makes it return none: the player then shows the decoded picture, as it does for any size the pack lacks. A module with the library but without exactly one such place is left as it is, with a red line. Check: `prepare/tests/test_movie_network.py`; Ocarina's main changes in those two instructions only. Not run on a device yet.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md).

### An NDVE file with two shader packs

- **Symptom:** the menu's movie previews stay black: their compute shader is not in the library.
- **Cause:** a file of version 0x0ff00005 (`UI/cmn/rouleau/Ndve-Nvn2-Legacy-vid_seq4.dat`) can hold the Switch's NDSR pack, the Switch 2's and the networks, each with its own base. Read as one pack, most of its programs were not found.
- **Fix:** every game. The header gives the three lengths, and each part is read at its own base (`shader_nintendo.py` `ndve_shaders`). A file with one pack reads as before. Only the networks are listed in `film-networks.tsv`, so the packs' own shaders run on Android; what they cost is not measured.
- **Found on:** Mario Kart 8 Deluxe's Switch 2 Edition, by BananaNative (dff7c0c5af22), through 3decker-NX (d3e1f6348).
- **Check:** `prepare/tests/test_ndve.py` (a made-up file). The game is not here: not tried with it.

### Task and mesh shaders in NVN2 BNSH program slots 7 and 8

- **Symptom:** mesh-shaded 3D geometry missing entirely (e.g. the door of Link's house in Kokiri Forest), with missing shader keys logged during draw calls.
- **Cause:** `shader_split.py` previously inspected only the first six stage slots of BNSH programs (vertex, tessellation control/eval, geometry, pixel, compute); NVN2 places task and mesh shaders in slots 7 and 8.
- **Fix:** expand `shader_nintendo.py` to inspect stage slots 7 and 8 for task and mesh programs, adding them to `shader_map.tsv` with appropriate stage tags.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md).

### A ray tracing shader in NVN2 BNSH program slot 6 drops its whole archive

- **Symptom:** the split logs `[RED] … BNSH @0x0 variation 0: NVN2 stage slot 6 holds a None shader, not a task or mesh shader`, then `[RED] 1 file(s) could not be read, their shaders are left out`, and the pack stops with `[RED] the dump's shaders lack 1006 of the 6766 in the profile's shader_map.tsv`.
- **Cause:** `bnsh_shaders` (`shader_nintendo.py`) stopped with `red()` on any shader in the NVN2 slots past the six NVN stages that was not a task or mesh shader, and a stop inside a RomFS file leaves the whole file out: Welcome Tour's `libexgfx_resident.ounce.bea` holds `gfxshaderrt/multi_bounce_opaque.bnsh`, a ray tracing shader by its folder, in slot 6, and the archive's other 1,006 shaders went with it. Upstream nxnative's split reads only the task and mesh slots and skips the rest.
- **Fix:** such a shader is left out alone, with one `[RED]` line naming the slot and its control section's stage byte.
- **Found on:** [Nintendo Switch 2 Welcome Tour](../../titles/040057C02159A000/README.md#found-on-this-game).

### A Vulkan shader library past 4 GiB

- **Symptom:** the Android library build translates every shader, then stops in `write_library` with `struct.error: 'I' format requires 0 <= number <= 4294967295` and writes no `dmsh_vk.lib`; before that the build's memory grows with the blob (about 10 GB held at once for the game below, which a 16 GB machine may not have).
- **Cause:** the module record's offset and the entry's c1 offset were 32-bit byte offsets into the blob, so a blob stopped at 4 GiB; the game below has 131,426 shaders and a 9.8 GB blob. `write_library` also built the whole blob in memory, from result files `read_result` had read whole.
- **Fix:** the high bits of both offsets go in reserved fields, `dmsh_vk_module.off_hi` (bits 32-47) and `dmsh_vk_entry.c1_off_hi`, which are 0 in every smaller library, so those are written and read as before and the format stays version 1 ([platform/android/SHADERS.md, Library format](../../platform/android/SHADERS.md#library-format)). The replay reads them through `vka_shlib_mod_off` / `vka_shlib_c1_off`, the tools through `shader_library.py` `mod_off` / `c1_off`; `c1_off_hi` is one of the positions the delta update's entry hash leaves out. `read_result` leaves the stored modules in their result files (`Stored`), `write_library` lays out the tables first and then copies the pieces one at a time, and `--check` maps the library. Checks: `t_android_shlib` (the high bits refused past a small blob, the offsets they give).
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md#found-on-this-game): the full library, 131,426 shaders.

### Shader translation reports only a count and offers an ineffective retry (Android)

- **Symptom:** Details says two shaders failed. Try anyway repeats the stop for a generated profile.
- **Cause:** The last error replaced the stage and shader keys. The generated profile enforces complete coverage at launch, even if an earlier step allowed Try anyway.
- **Fix:** Report up to two examples per failed stage and keep bounded examples with the total. Only offer a partial shader library on the profile path that accepts it.
- **Check:** `PrepareTextJvmTest` and `test_android_preparetext` cover the copied failure and the two profile paths.
- **Found on:** Metroid Prime 4: Beyond, Switch 2 Edition and The Legend of Zelda: Breath of the Wild. Neither report includes the individual compiler errors.

### A shader failure loses its reason after a later batch

- **Symptom:** a layer request still says `fail` in `built.tsv`, but its row in `failed.tsv` disappears after other shaders build. A later converter cannot tell which limit the shader hit.
- **Cause:** `vk_publish.py` removed the previous library's failure list even for a batch. `shader_layer.write_failed` then had only the results of the latest batch.
- **Fix:** leave the list with the layer until it merges the new results. A whole library build still replaces its own list.
- **Check:** `test_prepare_split_space.py` publishes a batch and a whole library over an earlier failure. `test_shader_layer.py` checks that a successful retry removes the row.

### A library with failed shaders passed as finished (Android)

- **Symptom:** the phone's card says Ready, and the game draws black where shaders are missing (`[RED] vk: shader … is not in the shader library`); the shaders step's log lists failed shaders, but the step did not fail.
- **Cause:** the phone's step sets `DMSH_VK_REQUIRE_ALL=1` (a library without every shader is a failed step), but `vk_android_build.py` applied it only to full builds (`if _bad and not want …`). A profile with a selected set (`shader_seen.tsv`, [Selected shaders](../../platform/android/SHADERS.md#selected-shaders)) passes its keys, so its failures were written into a library and the step finished.
- **Fix:** the check holds for a key list too.
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md#android): 3,384 of 8,157 failed ([A translator call that needs reflection fails only on the phone](#a-translator-call-that-needs-reflection-fails-only-on-the-phone-android)) and the card said Ready (GitHub issue #35).

### A tools change leaves every player on an older library (Android)

- **Symptom:** (Android) an APK with a new shader version has no delta manifest or stamp row for its version, so every pack keeps its older library and the game's page offers a 20-35 minute full build, or the layer fills only what the older library lacks.
- **Cause:** the only evidence the launcher accepted that the new tools make the same library was a hash manifest or a byte-identical file, both made on a computer.
- **Fix:** sampled keep (`prepare/shaders/shader_sample.py`, [Sampled keep](../../platform/android/SHADERS.md#sampled-keep)): the phone translates a stratified random sample of the older library's shaders (300 by default, `DM_SHADER_SAMPLE`) with the new tools from the game's own file and compares the entry hashes; all the same takes the older library over as this version's (its header rewritten, a `sampled-keep.json` marker beside it), any difference leaves the pack as it was. The host reads the marker (`vka_shader.c` `g_kept`) and asks the layer for every program it resolves, so the shaders the game plays are translated again in the background (`shader_layer.py --kept --verify`) and compared with the kept entries; a differing entry is the layer's, which wins over the library's. No chain file changed, so no library version moved.
- **Open:** a change that touches fewer than about one shader in the sample size can pass the check (the verify step covers the shaders played, from the next start for programs already resolved); the layer keeps a copy of every played shader's entry (about 9 KB each, heap memory), not only the differing ones; none of this has run on a phone.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md#found-on-this-game): the update path after a tools-only APK release.

### A code update of a pack with an older library forced the whole shader build (Android)

- **Symptom:** (Android) Prepare (or Prepare again) of a game whose code needs rewriting and whose pack holds only older shader libraries offers only the whole job: "delta: none … a full build", every shader translated, no way to rewrite the code alone, although the game played on the older library.
- **Cause:** `Ondevice.checked` took the code-only path only for `layerCovers && libraryOf == null` (and, through `Prefs.layerEnv`, not when the player had switched Shaders while playing off), and treated a pack whose older library the host plays like one with no shaders: code and shaders, required. A code update never needs new shaders (they depend on the profile's shader inputs, not on the code).
- **Fix:** `ShaderState.need` ([Optional shaders](../../platform/android/SHADERS.md#optional-shaders)): with the layer covering the game or an older library the host plays, a code update rewrites the code only and keeps the library, and the shader build is offered as recommended; required only when nothing plays. The delta update, Finish without shaders and the automatic updates follow the same rule.
- **Open:** not run on a phone yet.
- **Found on:** [Fire Emblem: Fortune's Weave](../../titles/04007EF01F8AE000/README.md#found-on-this-game): a pack with `v-19662e4c4a25` and `v-6257cc4482ac`, an APK of `6eaa66f9f1e4`, 16,888 shaders.

### A shader package of another split gives shaders other shaders' code

- **Symptom:** on the Android replay, a black or wrong picture from a pack whose shader library loads without a `[RED]` line: every pipeline gets shaders, but the wrong ones. `pack_android.py` printed `[RED] the dump's shader_map.tsv differs from the profile's` when it split, or was given a package (`--shader-pkg`, or one already in `<work>/android-shaders/pkg`) made by another split.
- **Cause:** a profile's `shader_map.tsv` names each key's record by file and number, as the split that made it numbered them; `shader_split.py` numbers records in the order it finds them, so the map depends on what it scanned (DKB: the update's RomFS gives 22,852 shaders; base, update and DLC RomFS together 28,932, with 22,151 of the profile's keys at other numbers). `vk_android_build.py` read each record by the map's number and never checked its hash, so a library built from another split's package filed each shader under another shader's key.
- **Fix:** `vk_android_build.py` checks every record it is about to build against its key (`shader_key.py` `skey`) and, when the record at the map's place is another shader, takes the key's record from any package file of its stage (`locate`); a key the package does not hold stops the build before any translation. `pack_android.py` splits into a missing `--shader-pkg` folder too, and stops when the dump's split lacks any of the profile's shaders (another version, or incomplete); a split with more shaders than the profile's map builds the same library. The phone's Prepare still requires the split's map to equal the profile's byte for byte (`PackService`), and builds with the same `vk_android_build.py`.
- **Lookup cost.** `open_packs` reads records on demand through the file offsets. On the first mismatch, `locate` skips verified positions and scans for the requested keys of each stage. A duplicate at the map's position wins over the first match in package order. Each interpreter checks vertex pair membership only for pixel shaders used by mesh programs, avoiding a reverse table of every pairing.
- **Found on:** [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md#found-on-this-game): the 0.1.0 release pack's library was built from a base + update + DLC split with the profile's map.

### Shaders in a loose file that only an archive's reader was reached for

- **Symptom:** shaders a RomFS file holds are in no table and the split prints nothing about the file: the game asks for them at run time (`[RED] shader ... is not in the shader map`). The same bytes inside a SARC, a zip or a PKZ are read.
- **Cause:** `scan_files.py` hands a loose file to `shader_blob.py` `scan_blob` only when a test in front of it passes, and that test was a list of some readers' magics. `scan_blob` grew readers the list did not: sead's NVN2 primitive drawer (four offsets, no magic), PlatinumGames' shader objects and `DAT` archives, a `.tfxo file` and Star Fox's `VIPR` containers were read as an archive's members and left out as files of their own.
- **Fix:** general (`may_hold_shaders`). Every shader has a control section, so a file is searched when it holds the control magic, or is a container whose members are packed (a SARC with Yaz0 members, NARC, PACX4, MuxFDMR); the readers' magics still pass, so a reader reports a file of its kind that holds no shader. A file found this way adds rows to its game's tables: a profile whose dump has one is split again. A file that is one whole BNTX (its magic, and the size in its header is the file's) is not searched at all: textures are most of what a search without a profile reads (Ocarina of Time: 43,000 files, 19 of 25 GB, two thirds of the search's time).
- **Open:** Donkey Kong Bananza's tables do not have the two shaders below yet: its profile is to be split again with this change. Only its `Lib` folder was looked at, and no other game's dump; whether the game draws with them is not known.
- **Found on:** reading the code (`prepare/tests/test_split_objects.py`), then [Donkey Kong Bananza](../../titles/040074A01BF12000/README.md#found-on-this-game) (update 458752): `Lib/sead/primitive_renderer/primitive_drawer_nvn2_shader.bin`, 0x1b00 bytes, holds a vertex and a pixel shader (`fce39f1abbb844d8`, `5dde88241d2bf090`) that no profile's table has; `scan_blob` reads both, the test in front of it passed the file over.

### A pak file's label with backslashes on Windows

- **Symptom:** on Windows, the split of a game whose Unreal paks keep their shaders inline makes a `shader_map.tsv` that differs from the profile's: its sources read `#..\..\..\Game\Content\…` and its rows are numbered otherwise, so `targeted split: not taken, the targeted scan made a shader_map.tsv that differs from the profile's` and `pack_android.py`'s `[RED] the dump's shader_map.tsv differs from the profile's`.
- **Cause:** `ue_legacy_shaders` made a file's label with `os.path.normpath`, which gives `\` on Windows; the strip of the mount point's `../` then matched nothing. The label is the map's source column and part of the order that numbers a package's records.
- **Fix:** general (`pak_path`): `posixpath.normpath`, the same string on every system, as `posix_rel` does for RomFS paths. The tables made on the phone do not change.
- **Found on:** reading the code, on a Windows PC; no dump of such a game was split there ([OCTOPATH TRAVELER II](../../titles/0100A3501946E000/README.md) is one whose pak needs no host).

### Split readers that did not end, or stopped short

- **Symptom:** the split stands still on one file with a worker at full load (no `progress:` line moves, no `[RED]` line), which no time limit ends; or a shader in `main` or an agl `.sharcb` is missing with no line about it.
- **Cause:** found by reading `kt_archive.py` and `shader_retro.py`. `idrk_entries` stepped by an entry's length without looking at it, and `snvn_records` by a control section's own length (+0x20): a 0 there was read again without end, past `scan_file`'s net, which catches errors only. `adrp_targets` sign-extended the `adrp` immediate by shifting, which does nothing to a Python integer, so `raw_shaders` never found a code area on a page before the instruction. `bahs_shaders` tried entries up to 20 bytes before the code region, one slot short of the last.
- **Fix:** general. An IDRK entry shorter than its 0x30-byte header or than its stored data, and an SNVN control section shorter than 0x708 bytes, are red lines naming the place (the file is then reported unreadable). The `adrp` immediate is taken as 21 signed bits (as `uepak.code_keys` does); `bahs_shaders` tries the last slot.
- **Found on:** reading the code; synthetic bytes (`prepare/tests/test_split_objects.py`). No game's hang or missing shader is attributed to them: an NSO's data lies after its code, so its `adrp`s point forward.

### Subgroup lanes read as 0 in mesh shaders with a specialization constant on Qualcomm's driver

- **Symptom:** (Android, Qualcomm's system driver on the Adreno 840) mesh-shaded models put their vertices and primitives in the wrong slots: geometry shoots out in spikes, and a depth prepass drawn by mesh shaders goes wrong, so the opaque pass's `EQUAL` depth test fails and a huge overexposed sky dome shows through. Turnip is not affected (it has no mesh shaders), and with `DM_VK_MESH=0` the dome and spikes go away with the mesh draws. No `[RED]` line.
- **Cause:** the translated mesh code takes the NVIDIA lane, its vertex and primitive slot, from `SubgroupLocalInvocationId & 31`. Qualcomm's driver (Vulkan 1.4.295, driver version `0x8034a02c`) reads `SubgroupLocalInvocationId` as 0 in every invocation of a compute or mesh shader whose module declares any specialization constant, used or not, with or without `VkSpecializationInfo`. The subgroup masks derived from the lane (`SubgroupEqMask` and the others) are those of lane 0, while the subgroup operations themselves (shuffle, ballot, scans) still use the real lanes. Pixel shaders read their lanes correctly. Every translated mesh shader of the library carries the GL depth constant (`DMSH_VK_SPEC_GL_DEPTH`), so every lane in it read 0. Measured with a probe on the phone (a small mesh shader and a compute shader storing the lane and `LocalInvocationIndex`): without the constant the lane equals `LocalInvocationIndex` in a 32-invocation workgroup, and with one unused `OpSpecConstantFalse` it is 0. The OoT library has 495 such mesh modules (387 without subgroup operations, 108 with them) and no compute or task module with a specialization constant.
- **Fix:** `vka_shader_spec_module` (`runtime/vulkan/vka_shader.c`) gives a task or mesh shader that reads a lane built-in a module with its specialization constants folded in as plain constants (`vka_spv_spec_freeze` in `vka_spvpatch.c`: the GL depth constant set to the pipeline's value, the others at their defaults, the `SpecId` decorations dropped), one module per GL depth value. `pstate_fill` (`vka_pso.c`) uses it without `VkSpecializationInfo`. The module means the same on every driver, so the fold is not gated on the driver. Checked by `runtime/tests/test_vka_spec_freeze.py`, and on the phone: the probe reads the right lanes from the folded module of `d4171cf9adf0504b`. On by default since the translator stores mesh plane values through a workgroup copy ([Mesh plane stores into outputs exhaust Qualcomm's compiler](#mesh-plane-stores-into-outputs-exhaust-qualcomms-compiler)); `DM_VK_SPEC_FOLD=0` turns it off. In the game on the phone (library `v-39c415842121`), the Kokiri Forest sky dome and spikes are gone and the mesh-shaded models are in place.
- **Open:** mesh `73dc0b90c4082e43` with its task and pixel shader still takes about 2.7 GB of compile memory, folded or not, in its own body (with its plane stores removed by hand it takes 3.0 GB), as it did before the fold; it compiles, but leaves little room when the app is near its memory limit.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game) (mesh shaders `d4171cf9adf0504b` and `e842ebc3779d1d1a` behind the Kokiri Forest sky dome).

### Mesh plane stores into outputs exhaust Qualcomm's compiler

- **Symptom:** (Android, Qualcomm's system driver on the Adreno 840) with right subgroup lanes in mesh shaders (the fold of [subgroup lanes read as 0](#subgroup-lanes-read-as-0-in-mesh-shaders-with-a-specialization-constant-on-qualcomms-driver)), the app aborts with `std::bad_alloc` (Scudo: out of memory) when the first mesh-shaded models of an area are drawn; in a process of its own the same pipeline also aborts.
- **Cause:** the translator's plane store (`SpirvMeshEntry.cs`, `mesh_plane_store`: the program's store of one output word, which NVIDIA's mesh layout files at vertex `(w / chunk) x 32 + w % 32`, plane `(w % chunk) / 32`) was a chain of one guarded store per plane straight into the output arrays, at a vertex the lane decides, inlined at every store of the body (28 planes, 56 stores in `3439aaa071d868ae`). With the lane read as a constant 0 the compiler folded the chain; with right lanes Qualcomm's compiler (`libllvm-qgl.so`) runs out of memory on it.
- **Fix:** a chain change (`DMSH_CHAIN`). The plane stores go to a workgroup copy, one `u32` array per side (vertices and primitives), word `element x planes + plane`: one dynamic store whatever the plane. `main` sets the copy to the outputs' defaults, `(0, 0, 0, 1)`, for its own elements before the body; after the body's last barrier and the primitive indices, each invocation copies its own vertices and primitives (`lid`, `lid + threads`, ...) to the outputs, one `vec4` per output, and applies the GL depth rewrite (`z' = z / 2 + w / 2` when `dm_gl_depth` is true) to the position there. The copy takes `4 x (max vertices x planes + max primitives x values)` bytes of workgroup memory; a program for which it, its own shared memory and its task payload exceed 28 KB (`MeshSharedBudget`: `VK_EXT_mesh_shader`'s guaranteed minimum, so a library is the same for every device) keeps the direct stores. Peak compile memory, measured in a separate process on the phone (task `a5288d0a6c4971fd`, mesh, pixel shader): mesh `3439aaa071d868ae` with pixel `bd09ab5fc4fd7680` 2.65 GB unfolded and an abort folded before, 0.97 GB unfolded and 1.02 GB folded (5 s) after; mesh `73dc0b90c4082e43` with pixel `4a1bf8a23dd76493` 2.72 GB unfolded and an abort folded before, 2.65 GB and 2.73 GB after (see Open above). Checks: `test_dmsh_ampere_mesh` (with `DMSH_TEST_XLATE`), spirv-val on the library. In the game on the phone, the fold on and library `v-39c415842121`, Kokiri Forest loaded and ran to frame 4,800 with no abort and no failed pipeline.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game) (Kokiri Forest's first models).

### Float storage images bound to integer textures on the Vulkan replay

- **Symptom:** (Android) flat, saturated purple, orange and cyan areas in a dark, posterized scene, with the geometry in place: a compute pass packs texels into integer bits and stores them through an integer texture view, and what the next passes read is not those bits. No `[RED]` line: the bindings are bound.
- **Cause:** a formatted surface access (`SULD.P` / `SUST.P`) moves 32-bit registers, and the bound texture's format decides how their bits are read and written. The translator takes an image's format from the shader facts; without them (no PC pairing) it declares every formatted image as a float image of unknown format: in Ocarina of Time's library every storage image of 199 compute and 90 pixel modules but 3. Vulkan leaves a sampled type of another class than the view's undefined, so the replay bound an integer texture view through a float view of the same size (`class_twin` in `vka_tex.c`), which converts: an R16G16 or R8G8B8A8 one as floats, and an R32 float view may flush the bits that make a denormal or NaN on the way. agl's `agl_ndsr_vr_light` compute shader `a335c1db6270c355` builds RGB9E5 texels by hand (the exponent shifted to bit 27, the mantissas times 512 and 262,144) and stores them, bit-cast to float, through an R32_UINT view of an RGB9E5 texture; an RGB9E5 value near 1.0 has exponent 16, which as a float32 pattern is a denormal whenever blue is small. The game also binds RGBA8 and R11G11B10 targets as R32_UINT images, and a 360×203 R16G16_UINT texture as a float image.
- **Fix:** a dispatch whose float storage images (unknown format, not arrays) are bound to textures viewed in an integer format uses a pipeline whose module types those images as the texture's class: `vka_spv_img_retype` (`vka_spv_types.c`) gives each such variable an image type of `uint` / `int` sampled type, bit-casts every texel read back to the float vector the body expects and every texel written from it; `vka_shader_img_module` (`vka_shader.c`) makes it once per pair of binding masks, `cs_obtain` (`vka_pso.c`) keys the pipeline by them, and `img_retype` (`vka_draw.c`) picks the masks from the walk (`vka_tex_id_class`) and asks for views of that class, so no `class_twin` view is made. The bits then pass as on the Switch. A module that cannot be retyped (an atomic through a texel pointer, a sparse read, another use) keeps the base pipeline with a `[RED]` line. `DM_VK_IMG_RETYPE=0` (live) brings back the float views. Checks: `t_android_spvpatch` with `DM_VK_IMG_SPV` (every one of the library's 587 such bindings retyped as uint and as int, spirv-val clean).
- **Also:** a compute shader's float textures bound to integer views are retyped the same way (Ocarina of Time's `d17eefaff4f0bc23` samples a 360×203 R16G16_UINT texture, which `class_twin` read as half floats), and so are a graphics stage's textures and images (`tex_masks` in `vka_draw.c`, `vka_shader_tex_module` in `vka_shader.c`, the pipeline key's `tex_u` / `tex_s`; `DM_VK_TEX_RETYPE=0`, live, turns that off). Checks: `t_android_spvpatch` with `DM_VK_TEX_SPV`. A probe on the phone (Qualcomm's driver) found views of another format bit-exact, R32 float views included, so the float views were wrong in value only for R16G16 and RGBA8 integer views.
- **Also, buffer textures:** a buffer texture bound as a texel buffer ([Buffer textures on Android](rendering.md#buffer-textures-on-android)) has a view of its own format, so a float image or texture of unknown format over an R32_UINT one was the same mismatch, and Turnip on an Adreno 740 converts it: an `imageLoad` of 75 through a float storage texel buffer gave `0x37160000` (75 x 2^-23), 100 gave `0x37480000`. `cs_pipe` (a dispatch) and `tex_masks` (a graphics stage) in `vka_draw.c` now take storage and uniform texel buffer bindings as well; `vka_spv_img_retype` already took Buffer-dimension images. Found by `DM_VK_IND_PEEK=4`, which reads indirect arguments as the GPU will read them and names the dispatch that wrote them.
- **Open:** these do not change Kokiri Forest's false colours on the phone (2026-11-07): the first wrong image found so far is agl's RGB9E5 texture that `agl_ndsr_vr_light` compute `a335c1db6270c355` writes and the NDSR network `7c511cc23ff85d14` reads (the 854×480 scene targets are right); see the game note.
- **Found on:** [The Legend of Zelda: Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game) (Kokiri Forest's false colours on the phone). [Orbitals](../../titles/040032B023CA4000/README.md#found-on-this-game) (texel buffers: a GPU timeout, `adreno-gen7-gmu: gpu timeout` in the kernel log, about 20 s into the first area on Android: Unreal's Niagara draw-argument compute `742f0130cd7af9e4` read particle counts from its `RWBuffer<uint>` converted and wrote 924 million instances into indexed indirect draws of one quad).

### Valid compute SPIR-V rejected by Qualcomm's pipeline compiler

- **Symptom:** `vkCreateComputePipelines` returns `-13` on a module that passes `spirv-val --target-env vulkan1.3`. The compute dispatch cannot run.
- **Cause (open):** the failure is reproducible in Qualcomm 891.11 and 891.14 with the application's actual device, layout and specialization state. The closed compiler reports no internal reason. This is not evidence of unsupported mesh stages or excessive shared memory.
- **Fix (explicit diagnostic adaptation):** SPIRV-Tools `--redundancy-elimination --simplify-instructions` together succeed where each alone fails in the observed case. This is a workaround for the closed compiler, not a diagnosed compiler fix or an automatic policy for other shaders. Module validation and pipeline creation alone do not establish gameplay correctness.
- **Found on:** [Ocarina of Time](../../titles/0400486024DEC000/README.md#found-on-this-game), Foliage compute on Adreno 830.

### A game asked for a shader its library lacks (Android)

- **Symptom:** (Android) draws of one program stay missing for the whole run; the log has `[RED] vk: shader <key> (program stage N) is not in the shader library` and `[shaders-missing] <key><TAB><stage>`, and `missing_shaders.tsv` in the game's temp folder lists the key.
- **Cause:** the prepared library holds the shaders the profile's map or selected set named (`shader_map.tsv`, `shader_seen.tsv`); a shader outside it (content play went past, a variant the scan never saw) has no SPIR-V, so the program's draws are skipped.
- **Fix:** general (`vka_shader.c`, `hle_nvn.c`, `shader_layer.py`, `LayerWatch`, `LayerService`). `DM_VK_LAYER` (default on): the host copies each stage's control section at `nvnProgramSetShaders` (+1.3 KB a program) and, for a program with a missing shader, writes the stages as requests under `$DM_TEMP/shader_layer/req/`; the packer's process builds them with the same chain into a layer library the host maps when it appears and resolves the skipped programs again. The prepared library is never changed and its entries win; no chain version, profile input or player cache changes, so old libraries stay usable. `DM_VK_LAYER=0` returns to skipped draws. Details: [Shaders the library lacks](../../platform/android/SHADERS.md#shaders-the-library-lacks).
- **Open:** the watcher stops asking after 5 runs that settle nothing (a packer killed under battery or RAM-saver limits) and clears its label; build time on the phone while a game runs, frame pacing and heat during it; a Maxwell control section is not copied (list only).
- **Found on:** [Pokémon Pokopia](../../titles/0400A3A01EE4C000/README.md) (faked misses with `DM_VK_LAYER_DROP`).

### NVN2 mesh and task shaders the scan missed were never built in play (Android)

- **Symptom:** a mesh or task shader that is not in the game's scan stays missing for good. The shader layer's log says `mesh program without a mesh layout` for it.
- **Cause:** the translator needs the program's mesh layout. The split writes it into `shader_facts.tsv`, but the layer only made up missing answers for compute shaders.
- **Fix:** `shader_layer.py` `compute_defaults` reads the layout from the captured control and code bytes with the split's own `mesh_facts`. It gives the split's layout for all 51 captured Ocarina of Time mesh and task programs.
- **Its pixel shader:** the host records a program's (mesh, pixel) pair in `pairs.tsv` beside the (vertex, pixel) ones. `compute_defaults` then pads the vectors only the pixel shader reads (19 of the 1,082 programs with known layouts need that), and the library build marks the inputs the mesh writes per primitive (16 of the 1,082), which a native mesh pipeline otherwise reads as undefined values. A new pair translates the mesh and that pixel shader again. Without the pair, 3 of the 7 pixel shaders of 11 captured Mario Kart World mesh programs lost those inputs; with it all 19 modules are the full scan's, byte for byte, as are 118 of Ocarina of Time (48 mesh programs).
- **Limits:** a mesh and a pixel shader bound from two different programs are paired only when one program names both. A program that lacks nothing records no pair.
- **Check:** `test_shader_layer.py` `test_mesh_program_the_scan_missed` and `test_late_mesh_program_knows_its_pixel_shader`, `t_android_layerreq`. Not run on a device.

### A mesh shader that writes a primitive number had no layout

- **Symptom:** `mesh program without a mesh layout` for most mesh shaders of a game (PRAGMATA on 1.3.4: 490 of 535), and in the split `its per-primitive header has outputs besides position and the generic vectors`.
- **Cause:** the second header's output map names the primitive number (byte 0x35 bit 0, attribute 0x60), which the reader refused.
- **Fix:** general: `mesh_facts` gives it plane code -4 before the generic values, and the translator writes `PrimitiveId`. The scan knows it from the program's own bytes. All 36,649 PRAGMATA shaders then built on an AYN Thor.
- **Open:** a layer or viewport index per primitive (bits 1 and 2) and other outputs are still refused. The split's summary counts them as `missing layouts`. No game with one is known here.
- **Check:** `test_split_nvn_dumps.py`, `test_dmsh_ampere_mesh.py` `test_primitive_number`.

### Missing NVN2 compute layouts in the Android shader layer

- **Symptom:** A compute shader compiled from a runtime request passes SPIR-V validation but its `LocalSize` or the library's shared memory size differs from a full scan.
- **Cause:** When the split lacked an entry for an NVN2 compute request, the layer skipped the workgroup dimensions and shared memory recorded in its control section. The translator used defaults. These fields start at offset `0x58`, outside the first `0x48` bytes used by the request key.
- **Fix:** `shader_layer.py` uses the split's `compute_facts` to supply missing fields and preserves existing answers. At the next layer build it checks the derived layout against the last published `built.tsv` row. It tracks partial results separately in `layer_state.json` so an interrupted build cannot mark a replacement complete. A settled library with no new requests may still need an explicit rebuild.
- **Found on:** [Kirby Air Riders](../../titles/040077201BE50000/README.md) requests in a controlled Android comparison with the scan table withheld. The installed layer already had the expected dimensions and shared memory for all 16 compute entries checked.

### Patch paks that delete files

- **Symptom:** the split of an Unreal game with an update stops on the update's pak with `incomplete full directory index (…)` or an entry at `-0x80000000`, and none of the update's shaders are read.
- **Cause:** a version 11 patch pak lists the files the update removes in its full directory index with the location `INT32_MIN`. Read as an entry offset, one such record discards the whole pak.
- **Fix:** general (`uepak.py` `Pak`, `pak_libraries`, `ue_legacy_jobs`). Deletion records go into `Pak.deleted`; a later pak's deletion hides the older mounted file, and the patch's other files are read as usual.

### Unreal pak versions 5, 6, 7 and 9

- **Symptom:** the split stops with `pak version 6, only 4, 8 and 11 are read` (or 5, 7 or 9).
- **Cause:** those versions were not read. Version 5 keeps the short footer and full index entries of version 4 but measures compression block offsets from the entry instead of the start of the file. Version 6 has compact entries (no hash, fixed 64 KiB blocks, an 18-byte header in front of the data); 7 keeps version 4's index; 9 adds a frozen-index flag before the method names and may store its index frozen (a memory image of the index).
- **Fix:** general (`uepak.py` `footer`, `Pak`, `frozen_index`). Version 5 checks for shader archives before assuming inline shaders. Version 6 also gets the inline shaders of Unreal Engine 4.20 games (standalone Oodle records in the cooked packages); compressed members of version 9 paks are decoded before their shader tables are read.

### Prepare decodes Oodle with a native decoder first

- **Symptom:** the split of an Oodle-compressed game spends most of its time waiting on the archive decoder service (the game's own decoder, run as guest code in `:oodle`).
- **Cause:** every stream went through the guest decoder.
- **Fix:** general (`ooz_split.py`, `android_oodle.py`, `shader_split.py`, `OodleService.serveNative`, `third_party/ooz`). The phone's split first decodes with `libunoodle.so` (`DM_OODLE_OOZ_LIB`), a native decoder built from ooz. Its result is published only when the split's tables match the profile's; a refused stream, a decoder that stops, or a table mismatch runs the split once more with the game's own decoder (so a late mismatch can add a whole split). A damaged stream therefore still reaches the game's decoder.

### The archive decoder keeps the priority of Prepare

- **Symptom:** after a long scan the split stops with `decoder request … timed out`, and a retry in the same run with `archive decoder process did not exit`.
- **Cause:** `:oodle` was only a started service. Android stops counting one 30 minutes after its last start (`MAX_SERVICE_INACTIVITY` in `OomAdjuster`), even while it works. Its process then counts as cached, and Android may freeze or kill it. A frozen process cannot run its own `onDestroy`, so the next decoder never started.
- **Fix:** general (`OodleService.Session`). `:pack` binds to the running decoder, without the flag that would start it or keep it alive. A decoder that does not end within 10 seconds is killed. One that is still there after the last reply was checked no longer fails the split.

### A decoder that Android ends, or a game without one

- **Symptom:** the split ends with `Unable to launch app … process is bad`; or every compressed file ends with `main has no "OodleLZ_Decompress" name and no streaming decoder to find`.
- **Cause:** Android had killed the decoder's process (no `CRASH` or `FATAL` line from the host) and refused the next start for a while, which ended the split. The second message is from a game whose program names no decoder: the host has nothing to call and stops on purpose, at every stream.
- **Fix:** general. A refused start is repeated for up to three minutes (`OodleService.Session.start`). A stream whose decoder ended without a word of its own is asked once more in a new one, within the limit of three (`split_decoder.oodle_answer`), so its file is not left out. The step's log gets Android's reason (`archive decoder ended: reason=…`). A program without a decoder's name goes to `libunoodle.so` (`choose_decoder`); a stream it refuses is logged with its first eight bytes, which tell the compression.

### Leviathan backward matches on arm64

- **Symptom:** after a native Leviathan decode, `shader 0 is neither an LSLG record nor an NVN2 one`; the decoded bytes have the right length but their control bytes repeat every eight bytes.
- **Cause:** Leviathan keeps backward match distances in `size_t` and adds them to a pointer; clang's optimizer assumes that addition does not wrap.
- **Fix:** general (`third_party/ooz/CMakeLists.txt`). The decoder is compiled with `-fwrapv -fno-strict-overflow`.

### A counter that the first workgroup resets (Android)

- **Symptom:** a list that a compute shader builds (scenery, grass) can lose entries, differently from run to run.
- **Cause:** the very first invocation of the dispatch resets the list's counter, and every workgroup then adds to it. The console starts workgroups in order. Vulkan promises no order, so a workgroup can add before the reset.
- **Fix:** `DM_VK_FIRST_GROUP=1` (live, off until compared on a device): `vka_spv_first_group` finds such a shader by its shape, and `vka_dispatch` runs workgroup 0 alone, then a barrier, then the others. Any order is valid in Vulkan, so a shader taken by mistake costs a barrier only. The shaders are not changed and nothing is prepared again. Open: an indirect dispatch runs whole, as its workgroup count is known only on the GPU.
- **Check:** `t_android_spv_first_group`.

### A buffer texture read through a 2D slot (Android)

- **Symptom:** a game that keeps its per-object data in buffer textures (Unreal Engine on the Switch 2) is slow: each submission copies them into images first, between full barriers.
- **Cause:** the console's fetch does not say whether its texture is a buffer or 1D, so the translator reads a 2D slot at `(x & 0x3FFF, x >> 14)`, and Vulkan cannot read a buffer through an image descriptor.
- **Fix (`DM_VK_TBUF_DIRECT`, on with Turnip since 2027-01-01):** the slot gets a linear image over the buffer's own memory, without a copy: [Buffer textures on Android](rendering.md#buffer-textures-on-android), at any address: [Lists at any address](rendering.md#lists-at-any-address-read-through-the-pool-android).

### An early discard ahead of texture reads (Android)

- **Symptom:** cut-out foliage is drawn from a far too coarse texture level, so leaves lose their shape; on Turnip the picture can change from run to run.
- **Cause:** a discard before a texture read is translated as a branch that ends in `OpKill`. The discarded pixel leaves its group of four, and the level its neighbours work out from the differences within the group is undefined in SPIR-V. The console's discarded pixels stay as helpers.
- **Fix:** `DM_VK_KILL_DEMOTE=1` (restart, off until compared on a device): `vka_spv_kill_demote` turns such an `OpKill` into `OpDemoteToHelperInvocation` and lets the pixel run on without effect. Only a discard with an implicit level or derivative after it, in a pixel shader's own function, and with no subgroup operation, atomic, interlock or call on the way. It is the last rewrite of a module, so every variant has it.
- **Check:** `t_android_spv_kill_demote`.

### NVN2 stage constants and wide image reductions

- **Symptom:** an NVN2 pixel shader fails to translate a load from `c[29]`, or Vulkan validation rejects an `OpImageTexelPointer` on an `Rg32ui` image.
- **Cause:** the translation job omitted the graphics stage bank and the second compute block size. Replay retained only one block per bind point. Separately, a wide reduction is encoded as two operations on a two-channel image, which cannot be used for those image atomics.
- **Fix:** `shader_job.py` supplies the stage bank or both compute lengths. Replay keeps the shared and stage blocks separate and reads pushed handles from the appropriate range. `vk_android_spv.py` converts only matched, discarded unsigned min or max pairs to a single 64-bit reduction. Vulkan requires 64-bit image atomics and a compatible storage view.
- **Found on:** [PRAGMATA](../../titles/0400C76024710000/README.md). The reported failure classes have synthetic tests. Other translation failures may remain.

### 64-bit image atomics on a device without them

- **Symptom:** on an Adreno 725, 730 or older chip, parts of the picture are missing in Resident Evil Requiem, Resident Evil 4 and PRAGMATA. The log says `shader requires VK_EXT_shader_image_atomic_int64`.
- **Cause:** RE Engine draws some geometry with compute shaders (872 of Resident Evil Requiem's, 334 of PRAGMATA's) that keep the nearest value of a pixel, depth in the high word, with a 64-bit maximum on an image. These chips have no 64-bit atomics, neither on images nor in buffers (Mesa's `has_64b_image_atomics` and `has_64b_ssbo_atomics` begin with the Adreno 740), so the modules were refused and their work left out.
- **Fix:** `vka_spv_wide_lock` (`vka_spv_wide.c`) changes the module when it is made: the image stays R32G32_UINT, and a function takes a lock for the pixel, compares both words and writes them. The locks lie behind the bitmap of the pool reads, in the same buffer (`VKA_WIDE_FIRST`), so no pipeline layout changes and no library is made again. All lanes of a group meet after each try: with a loser spinning while the winner beside it is parked, both would wait until the limit. Without the pool reads (`DM_VK_POOL_FB=0`, or a device that cannot have them) the modules are refused as before.
- **Check:** `runtime/tests/test_vk_wide_lock.py` and `test_vka_wide_image.py`. On a Mali-G715, which has the real operation, one shader made both ways gave the same pixels as the processor in seven cases, up to 262,144 writes to one pixel. It took 1.2 to 2.4 times as long with the writes spread over an image, and 6 to 8 times with all of them on one pixel. `DM_VK_IMAGE_ATOMIC64=0` uses the locks on a device that does not need them. Not run on an Adreno 7xx yet.

### Pixel and compute shaders missing from an NVN2 Unreal archive

- **Symptom:** preparation leaves out pixel and compute records. Draws and dispatches using those stages have to wait for the run-time layer and can be lost altogether.
- **Cause:** some archives number pixel and compute 5 and 7. The reader expected compute and ray miss at those numbers. The archive frequency alone cannot tell these stages apart.
- **Fix:** for a framed, nonempty NVN2 archive record, `shader_unreal.ue_record` checks the stage at control offset `0x56`. Stage 1 at frequency 5 also needs a pixel SPH. Stage 5 at frequency 7 is compute. The usual compute records and stage 8 ray modules keep their meanings.
- **Check:** `test_sage_archive_pixel_and_compute_with_shifted_frequencies` covers both numberings, a ray module, inconsistent headers and empty code. A fresh scan should keep the two stages at their original archive indices.

### Ray modules in Unreal shader archives

- **Symptom:** discovery stops on an unsupported shader frequency such as 8.
- **Cause:** a mixed archive can also contain ray modules outside the graphics and compute stage set.
- **Fix:** `shader_unreal.py` reports and omits a framed, nonempty module only when both the Unreal ray frequency and NVN2 stage byte 8 agree. Keep the original archive indices. Empty or contradictory records remain errors.
- **Found on:** [Stellar Blade report](https://github.com/Link-248/asterwake/issues/55). The report identifies the frequency. Confirm the control byte on the original input.

### Repeated decompression during Unreal shader discovery

- **Symptom:** discovery makes little progress while reading many small pak entries in a compressed NUP.
- **Cause:** seeking behind a buffered read or visiting payloads out of byte order can restart the compressed stream from its beginning.
- **Fix:** retain buffered data across nearby reads in `uepak.py`. When a backwards seek requires it and space permits, the serial scanner can use one temporary random-access copy for that archive. Keep the name order that selects between duplicate shaders.
- **Found on:** [EVERSPACE report](https://github.com/Link-248/asterwake/issues/59). Reproduced with synthetic archives. The log for the reported run is still needed.

### The validator took seconds on deeply nested compute shaders

- **Symptom:** (Android, Prepare) translating Kirby Air Riders' 27,568 shaders took 77 minutes on the Thor, about 360 a minute; Mario Kart World's 11,609 took under 3.
- **Cause:** two things beyond the shaders' size (compute modules of 0.4 to 1.1 MB of SPIR-V). SPIRV-Tools' structured control flow check asks for dominance by a walk up the dominator tree, for every block of every construct: quadratic, 7.4 to 8.6 s a module for the game's 1.1 MB compute shaders, about 80 of them with two modules each. And each compute shader with exchanged values had a third module (`DMSH_VK_MOD_SHUFFLE_ROWS`), translated, checked and stored though only `DM_VK_SHUFFLE_LDS=2` takes it.
- **Fix:** general. `spirv-tools-dominance.patch` (applied by `build_spirv_tools.sh`) numbers each dominator tree once and compares intervals: 0.2 s for the same modules. The app sets `DMSH_VK_ROWS=0`, which leaves the third module out, except where a profile's manifest of this version lists it. The library version stays: no prepared game is prepared again.
- **Check:** old and patched validator give the same verdict and message on 692 modules of two games and 4,160 copies with branch targets changed at random. Without the third module a Kirby sample's library is 22 % smaller, its other modules the same.
- **On the Thor:** (Dev 776, 2026-12-24) about 360 translations a minute became about 510; the step took 53 minutes.

### A module read three times to be checked, and walked whole for every small question

- **Symptom:** (Android, Prepare) with the quadratic check gone, translating is still the longest step before a first play: 53 of Kirby Air Riders' 100 minutes on the Thor.
- **Cause:** SPIRV-Tools' validator parsed every module once to count its instructions, once to make a readable name for each id (only an error's text uses them) and once to check it; it then looked at the type of every instruction again for 8- and 16-bit types. `vk_android_spv.py` walked the whole module to find one function's bounds, to list the variables and to ask whether an instruction occurs at all, a dozen times a module.
- **Fix:** general. `spirv-tools-one-reading.patch` counts by the word counts and looks at each type once; `SpirvValLib` asks for names only when a module fails, by checking it again; the library is built with whole-program optimization. `Module.functions` steps from one function's end to the next, and `Module.had` says which instructions the module was read with, so a pass that has nothing to do returns at once. The library version stays: no prepared game is prepared again.
- **Check:** the old and the new checker give the same verdict and message on 3,405 modules and broken copies (cut short, words, word counts, opcodes, types, storage classes, built-ins, stages and capabilities changed, bytes swapped). 1,735 shaders of three games give the same library byte for byte. The whole step takes 28 to 34 % fewer processor cycles on Kirby samples and 23 % on Ocarina of Time's; the checker alone 45 %.
- **Tried without gain:** CPython built with its tail-calling interpreter and ThinLTO in place of the official Android build: the clean-up waits for memory, not for the interpreter.
- **Open:** the time on a phone. The checker library is part of the pack stage: a stage built before this change keeps the old one, which works with the new tools.

### Looking up definitions and walking long paths during validation

- **Symptom:** large modules with many labels still take a long time to validate during shader translation.
- **Cause:** SPIRV-Tools repeatedly hashes small instruction IDs, searches the opcode table and scans the active path for each control flow edge.
- **Fix:** `spirv-tools-flow.patch` indexes common IDs and opcodes, tracks active blocks during the walk and uses postorder to emit dominator edges. Both ID tables are bounded by the module size, declared bound and a fixed cap. Sparse IDs keep the map lookup. When updating SPIRV-Tools, check every caller that iterates the definition map. The pinned validator needs the full map only outside GLSL450.
- **Check:** the checker used 29% less CPU time over 705 modules from two games. Verdicts and diagnostics agreed on 1,426 upstream examples. All 75,171 enabled tests in the six upstream validation and core test binaries passed.
- **Open:** measure the full translation step on Android with a rebuilt pack stage. Existing stages keep their original validator. The shader library format and version stay the same.

### The same program translated once for each of its names

- **Symptom:** (Android, Prepare) Metroid Prime 4: Beyond has 267,893 shaders to translate, about 1 h 45 min on the Thor by the rate of its first 21,000.
- **Cause:** its material packs hold 77,226 different programs. Copies differ in the control words `+0x20` and `+0x24`, apparently a number of the program, which are in a shader's key and which no step of the translation reads. Each copy was translated on its own.
- **Fix:** general, for every game and both consoles. `vk_android_build.py` groups the shaders by what the translator is given and translates one of each group ([SHADERS.md](../../platform/android/SHADERS.md), "The same program under several names"). The keys, the library and its version stay, so no game prepares again and a preparation stopped before the change goes on.
- **Check:** `prepare/tests/test_vk_android_workers.py`. 1,100 shaders of Ocarina of Time and 1,244 of Kirby Air Riders, captured ones with three copies each under other numbers: the same library, index, summary and result files byte for byte as without the change, with one and three workers, after a run of the old tools stopped at a third, after a kill, and with 48 broken shaders among 192. Translating took 19 s in place of 34 s, and 28 s in place of 105 s.
- **Open:** the time on a phone.
- **Found on:** Metroid Prime 4: Beyond, Switch 2 Edition.

### One drawing part and one stored copy for all names of a program

- **Symptom:** (Android, Prepare) a game whose files name the same shader program many times (Metroid Prime 4: Beyond, 267,893 names of 77,226 programs) gets a library with a copy for each name, and the drawing parts step compiles each copy again.
- **Cause:** `write_library` stored every entry's modules, and a part's id (`pt_id`) holds the shader's key and its entry's hash, which takes the key in. Equal programs under two names never met.
- **Fix:** general, for every game and both consoles. The library stores equal modules once, with the same place in every name's record. The host finds the entries that share it (`vka_shlib_same`: all else equal, bindings and c1 bytes too), and the drawing parts pass and its store go by the first name. Entry hashes, keys and the library version stay, so no game prepares again; a library made before keeps its copies and its parts.
- **Check:** `t_android_shlib` (twins, and entries that only look like them), `prepare/tests/test_prepare_split_space.py`, `t_vk_nvn parts` (a pair under other keys costs no part and is drawn at once). 2,344 shaders of Ocarina of Time and Kirby Air Riders, three quarters of them copies under other numbers: every entry's hash equal with old and new tools, the library 28 % of the size.
- **Open:** the time on a phone.
- **Found on:** Metroid Prime 4: Beyond, Switch 2 Edition.

### Repeated pool searches in large pixel shaders

- **Symptom:** (Android, Prepare, Turnip) Graphics advances very slowly. The same large pixel shader can take seconds to compile in each of several forms.
- **Cause:** each single-word read through the cached address helper still expands into a search on a cache miss. Even when all the reads hit at draw time, the driver has to compile all those searches. Large shaders with hundreds of nearby reads spend much of this time allocating registers.
- **Fix:** `vka_spv_rawpages.c` recognizes the generated single-word helper and groups reads with constant offsets from the same address. Eight or more within a 4 KiB window share the searches for the two pages the window can touch. Only the pool table is read ahead. Each data load stays at its original instruction and checks the bounds of its own mapping. A hole still reads as zero. Physical placements are at least page aligned, so a sparse page can span at most two placements. Other reads keep the existing path.
- **Resume:** each lookup mode has its own fragment IDs. The pass asks the driver which old parts still work and gives matching parts a new name without copying their data. Play keeps the original settings until the replacements are ready. A checkpoint records each part's ID and checksum so a lost write cannot make a previous version look current.
- **Check:** `prepare/tests/test_vk_gmem_pages.py` covers ordered reads, sparse boundaries, address carries, loops and unsupported helpers. `t_android_partforms` checks play during a paused upgrade, the size and free space limits, a truncated index and reuse after completion.
- **Found on:** Resident Evil Requiem.

### Push constant blocks past the sixth, or compute's second

- **Symptom:** (Switch 2) `[RED] invalid push constants block 7 at 0 + 0x8`, thousands of shaders not translated ("constant bank c[31], which is not this stage's buffer bank"), and graphics missing or a loading screen that never ends.
- **Cause:** the host and the translator took six graphics blocks and two compute blocks. The console's driver takes eight of each: it writes compute's eight sizes at control +0xa9 to +0xb0, just before the uniform buffer count. With a block past compute's second in use, every table after it in `c[0]` was also read from the wrong place.
- **Fix:** general. `nvn_push.h` holds eight and eight. A compute shader that uses blocks 2 to 7 names their sizes in its job (`push_blocks`), and `AMapC0` maps each. Graphics may read `c[30]` and `c[31]` from any stage. The other shaders' jobs and output stay as they were.
- **Also:** a shader whose image handle for a 64-bit maximum or minimum comes from a register was refused, though the path for it was there.
- **Players' games:** no game prepares again. A new app version drops the failed rows of the layer's list once (`LayerPending.retryFailures`), so shaders that failed are tried again when the game next runs. The vertex shaders drawn with a failed pixel shader go with them: they were built without its inputs. Not reached: a compute shader that uses blocks 2 to 7 and was translated all the same, with its tables in the wrong place. A prepared library keeps it until the game is prepared again.
- **Check:** `test_dmsh_ampere_image_rules.py` runs a compute shader that reads five blocks; `t_android_shlib` covers the host's table.
- **Open:** no game that uses these blocks was at hand, so none has been run.
