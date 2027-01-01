package android.app.job;

import android.app.Service;
import android.content.*;
import java.util.ArrayList;
import java.util.List;

public class JobService extends Service {
    public final List<ServiceConnection> connections = new ArrayList<>();
    public final JobScheduler scheduler = new JobScheduler();
    public JobParameters finished;
    public boolean bindService(Intent i, ServiceConnection c, int flags) { return connections.add(c); }
    public void unbindService(ServiceConnection c) { assert connections.remove(c); }
    public void jobFinished(JobParameters p, boolean retry) { finished = p; }
    public <T> T getSystemService(Class<T> type) {
        return type == JobScheduler.class ? type.cast(scheduler) : super.getSystemService(type);
    }
}
