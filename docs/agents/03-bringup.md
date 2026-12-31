# 03 — Host bring-up

## The loop

Use the [Android test app](../../platform/android/TESTING.md) to prepare the dump. Start with a copy of a save. Check the log after each change. On Linux, use the [host run instructions](../../platform/linux/README.md#run) with the same game build.

## Reading the log

Compare the [boot stages](../../platform/android/TESTING.md#what-the-log-says-at-each-stage) with the log. Look for the first missing stage and the errors just before it.

| Marker | Meaning |
|---|---|
| `>>> nnosInitialize`, `>>> nnMain` | Boot stages reached |
| `[RED] …` | Something unimplemented or wrong, printed once per kind. Collect them with `grep -aF "[RED]" log \| sort \| uniq -c` after every run |
| `CRASH sig=… pc=… lr=…` + registers + `bt:` + `stack scan` + thread dump | Crash report: see [05](05-debugging.md) |
| `thread 0x10xx 'name' … waits:<state> addr=…` | Thread dump: what each guest thread waits on (`address` = address arbiter, `mutex` = mutex with holder, `condvar`, `sync object`, `running/not waiting` = running); a thread waiting in an SVC also gets a `guest stack:` line, the words on its guest stack that point into a module (its callers when the code keeps no frame pointers) and x19–x28; a waiting thread a `wait:` line (how long, its timeout, for `WaitSynchronization` each handle's kind and whether it is signalled now, a pending cancel: a waiter on a signalled object is a lost wake-up); every live thread a `history:` line, its last eight synchronisation SVCs newest first (age, SVC, x0, x1, result, time blocked, who ended the wait, how many threads it woke: `0x1d … made 0` just before a freeze is a signal that reached nobody) |

For file opens use `DM_FS=1`. For memory and thread calls use `DM_SVC=1` and `DM_THR=1`. Set `DM_WATCH_STALL=25` for a thread dump after 25 seconds without frame progress.

## Failure catalogue

The failures met so far are filed by subsystem, one entry per mechanism (symptom, cause, fix, the games it was found on): [rewriter](../reference/rewriter.md), [memory and address space](../reference/memory.md), [threads](../reference/threads.md), [services and SDK calls](../reference/services.md), [movies](../reference/movies.md), [audio](../reference/audio.md), [frame rate](../reference/frame-rate.md), [NVN objects](../reference/nvn-objects.md) and [game state](../reference/game-state.md); graphics in [rendering](../reference/rendering.md) and [shaders](../reference/shaders.md). Most new-title failures are one of them in a new form, so search the [symptom index](symptoms.md) for the assertion, `[RED]` text, abort site or visible result first, then read the entry and the game notes it names.

A new finding goes to one place: a general mechanism as an entry in its reference (with a line in the symptom index), a fact about one game in that game's note (`titles/<id>/README.md`).
