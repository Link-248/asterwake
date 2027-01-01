package android.media;
public class AudioFocusRequest {
    AudioManager.OnAudioFocusChangeListener listener;
    public static class Builder {
        final AudioFocusRequest request = new AudioFocusRequest();
        public Builder(int gain) { assert gain == 1; }
        public Builder setAudioAttributes(AudioAttributes attributes) { return this; }
        public Builder setOnAudioFocusChangeListener(AudioManager.OnAudioFocusChangeListener listener, android.os.Handler h) {
            request.listener = listener;
            return this;
        }
        public AudioFocusRequest build() { return request; }
    }
}
