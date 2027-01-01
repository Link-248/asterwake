package android.view;

public record Display(int id, String name) {
    public int getDisplayId() { return id; }
    public String getName() { return name; }
}
