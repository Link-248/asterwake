# Reviewing a pull request

Review changes against [AGENTS.md](../../AGENTS.md) and [Contributing](../../CONTRIBUTING.md).

## What a PR may bring

- Source, data tables, documentation and tests for Android, Linux or shared code.
- Leave out compiled files, drivers, shader libraries and prewarm seeds.
- A tool change that alters output must raise the corresponding number in `versions.h`. Check the [version rule](../../platform/android/SHADERS.md#versions) and the evidence for affected games.
- **No edit under `third_party/`.** Vendored code is pinned at a version listed in [third_party/README.md](../../third_party/README.md). A needed change arrives as a patch in the PR text or a separate commit the maintainer applies as a documented version bump, and the README row says the folder is modified.
- **No game data, keys or anything extracted from a game**, no private paths, hostnames or serials, in files or inside blobs.
- **A history that starts from the current public branch.** A branch forked before a history rewrite carries old copies of public commits (same patch, other hash): the merge would put them back. The author re-creates the branch from the current branch and cherry-picks their own commits.

## What to check, in order

1. **Metadata.** Author, base, head, `mergeable`, comments and reviews; the number of files and commits. More than one idea, or more than about 1,000 lines, is asked to be split before anything else is read.
2. **History.** The merge-base with the integration branch; the commits the PR adds, by author; whether any hash is a pre-rewrite copy (the maintainer keeps the list) or any author address is one of ours.
3. **File list.** Every path, with binaries marked (`git diff --numstat` prints `-` for them). Any of the forbidden kinds above stops the review with that finding.
4. **Risk.** Inspect new permissions, network access, subprocesses, dynamic loading, build scripts and changes to file handling.
5. **Apply.** `git merge-tree --write-tree <integration branch> <PR head>` for conflicts; the PR's diff against its own merge-base, not against the branch tip (a newer tip makes unrelated files look reverted).
6. **Read the code** against the rules: general fixes over game-specific rules, root cause over workaround, fixed addresses gated by build ID, no debugging left on by default, no new switch without its row in `docs/env_switches.tsv`, no duplicate of a path the branch already has. For a large PR, one reader for the host and Vulkan replay, one for shader translation.
7. **Build and test** the merged tree. Use the [development guide](../development.md) and check the affected platforms.
8. **Phone runs** only through the maintainer's test rounds, on the system driver and a Turnip driver ([06](06-dev-loop.md#checking-a-change-for-android)); a PR's own run on one driver does not replace them.
9. **Scan** every blob the PR adds or changes for private strings and game data, binaries included.

## The report

Rank findings by severity. Give the file, line, impact and confidence for each. Say what ran, what remains untested and whether the change needs fixes or a split.
