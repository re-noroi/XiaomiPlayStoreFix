package android.util;

// The SDK's Log methods throw on a host JVM. Keep this stand-in outside the module DEX.
public final class Log {
    public static int i(String tag, String text) { return 0; }
    public static int e(String tag, String text) { return 0; }
    public static int e(String tag, String text, Throwable cause) { return 0; }
}
