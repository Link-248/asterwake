package android.app.job;

public class JobScheduler {
    public JobInfo pending;
    public int schedule(JobInfo job) { pending = job; return 1; }
}
