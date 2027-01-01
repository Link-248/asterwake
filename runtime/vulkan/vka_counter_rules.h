#pragma once

enum { RCK_TS = 1, RCK_CONST = 2, RCK_OQ = 3, RCK_OQC = 4, RCK_MEASURED = 5 };   // OQC continues an occlusion count. MEASURED uses the completed record only.
static inline unsigned vka_counter_kind(int timestamp, int counted, int fresh, int stats, int feedback, int recording) {
    if (timestamp) return RCK_TS;
    if (counted) return fresh ? RCK_OQ : RCK_OQC;
    return stats || (feedback && recording) ? RCK_MEASURED : RCK_CONST;
}
