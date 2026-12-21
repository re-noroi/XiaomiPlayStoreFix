package xiaomiplaystorefix;

import java.lang.reflect.Method;

public final class ShortyTest {
    static void mixed(boolean z, byte b, char c, short s, int i, long j, float f, double d,
                      int[] array, Object[][] nested) {}

    private static void check(String expected, Method method) {
        String actual = Main.shorty(method);
        if (!expected.equals(actual)) {
            throw new AssertionError(method + ": expected " + expected + ", got " + actual);
        }
    }

    public static void main(String[] args) throws Exception {
        check("Z", String.class.getMethod("isEmpty"));
        check("L", String.class.getMethod("toCharArray"));
        check("LLLL", android.app.Instrumentation.class.getDeclaredMethod("newApplication",
                ClassLoader.class, String.class, android.content.Context.class));
        check("VZBCSIJFDLL", ShortyTest.class.getDeclaredMethod("mixed", boolean.class, byte.class,
                char.class, short.class, int.class, long.class, float.class, double.class,
                int[].class, Object[][].class));
    }
}
