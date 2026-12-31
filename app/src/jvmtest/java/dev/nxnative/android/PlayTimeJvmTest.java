package dev.nxnative.android;

public final class PlayTimeJvmTest {
    public static void main(String[] args) {
        PlayTime time = new PlayTime();
        assert time.sample(0, false) == 0;
        assert time.sample(5_000, true) == 0;
        assert time.sample(19_999, true) == 0;
        assert time.sample(20_000, true) == 15_000;
        assert time.sample(20_200, false) == 200;
        assert time.sample(30_000, false) == 0;
        assert time.sample(80_000, true) == 0;
        assert time.sample(80_650, false) == 650;
        assert time.sample(80_650, false) == 0;
    }
}
