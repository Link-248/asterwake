package android.app.job;

import android.content.ComponentName;

public record JobInfo(int id, long delay, boolean charging) {
    public static class Builder {
        int id;
        boolean charging;
        long delay;
        public Builder(int id, ComponentName component) { this.id = id; }
        public Builder setMinimumLatency(long ms) { delay = ms; return this; }
        public Builder setRequiresCharging(boolean value) { charging = value; return this; }
        public JobInfo build() { return new JobInfo(id, delay, charging); }
    }
}
