package xiaomiplaystorefix;

import java.lang.reflect.Method;
import java.util.function.BiPredicate;

public final class ProviderTest {
    static class Provider {
        boolean isEnabled() { return true; }
        Object createBuilder() { return null; }
    }

    private static final RuntimeException FAILURE = new RuntimeException();
    private static int starts;

    public static Object start(ClassLoader loader, String name, Object context) {
        starts++;
        if (context == null) throw FAILURE;
        return context;
    }

    public static void main(String[] args) throws Throwable {
        int[] attempts = new int[2];
        BiPredicate<Method, Main.Fixed> installer = (method, replacement) -> {
            if (method.getName().equals("isEnabled")) return ++attempts[0] == 1;
            return ++attempts[1] > 1;
        };
        for (int i = 0; i < 3; i++) Main.disableNativeProvider(Provider.class, installer);
        if (attempts[0] != 1 || attempts[1] != 2) throw new AssertionError("incorrect hook retries");

        ClassLoader broken = new ClassLoader() {
            @Override public Class<?> loadClass(String name) {
                throw new NoClassDefFoundError(name);
            }
        };
        Main.OnNewApplication hook = new Main.OnNewApplication();
        hook.original = ProviderTest.class.getMethod("start", ClassLoader.class, String.class, Object.class);
        Object context = new Object();
        if (hook.callback(new Object[]{null, broken, "app", context}) != context || starts != 1)
            throw new AssertionError("provider failure interrupted startup");
        try {
            hook.callback(new Object[]{null, broken, "app", null});
            throw new AssertionError("application error was swallowed");
        } catch (RuntimeException e) {
            if (e != FAILURE || starts != 2) throw e;
        }
    }
}
