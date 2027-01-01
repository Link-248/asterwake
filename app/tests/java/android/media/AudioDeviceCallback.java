package android.media;
public abstract class AudioDeviceCallback {
    public abstract void onAudioDevicesAdded(AudioDeviceInfo[] d);
    public abstract void onAudioDevicesRemoved(AudioDeviceInfo[] d);
}
