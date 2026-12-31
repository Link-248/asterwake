# The preview worker normally recycles a newly registered buffer before playback.
# Start and this worker take the same guest mutex. If Start runs first, the worker
# must still recycle the initial host buffer once before it can contain a picture.
OBS = {
    '9ede03836568bcd34434dfc29bc61e04': [
        (0xc5f0e8, 40, '71000d1f', 'preview worker: recycle an initial VP9 output buffer before reading its first picture'),
    ],
}

BINDING = [
    {'what': 'prime the VP9 preview output when playback starts before the initial recycle',
     'now': 'build', 'goal': 'game', 'purpose': 'race',
     'why': 'the callback uses the movie worker’s frame layout and its choice of buffer ownership',
     'blocked': 'only the 1.3.3 player layout and its registered main build have been checked',
     'checked': 'v458752 disassembly and decoder startup traces, 2026-11-19'},
]
