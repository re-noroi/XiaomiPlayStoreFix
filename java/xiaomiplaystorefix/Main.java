package xiaomiplaystorefix;

import android.content.Context;
import android.util.Log;

import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Member;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Set;
import java.util.function.BiPredicate;

/**
 * Keeps Play Store off the ROM's built-in Cronet (android.net.http.HttpEngine, backed by
 * libcronet in the Tethering APEX). Two changes are enough:
 *
 * 1. android.net.http.HttpEngine.Builder#build() throws, so no engine can be created from it.
 * 2. Play Store's bundled Cronet API wraps HttpEngine in
 *    org.chromium.net.impl.HttpEngineNativeProvider. Its boolean checks (isEnabled) report false
 *    and createBuilder() throws, so the provider is skipped and Play Store falls back to
 *    another network stack.
 *
 * Loaded into Play Store processes by the Zygisk library, which implements {@link #hook}.
 */
public final class Main {
    static final String TAG = "XiaomiPlayStoreFix";

    private static final String HTTP_ENGINE_BUILDER = "android.net.http.HttpEngine$Builder";
    private static final String NATIVE_PROVIDER = "org.chromium.net.impl.HttpEngineNativeProvider";

    // Method equality includes the declaring class, so separate class loaders can retry safely.
    private static final Set<Method> providerHooks = new HashSet<>();

    /** Implemented natively on top of LSPlant. Returns the backup method, or null on failure. */
    static native Method hook(Member target, Object hooker, Method callback);

    private Main() {}

    // Called via JNI only when ART does not expose GetMethodShorty. DEX puts the
    // return type first and represents both arrays and reference types as L.
    static String shorty(Method method) {
        StringBuilder result = new StringBuilder().append(shortType(method.getReturnType()));
        for (Class<?> parameter : method.getParameterTypes()) result.append(shortType(parameter));
        return result.toString();
    }

    private static char shortType(Class<?> type) {
        if (!type.isPrimitive()) return 'L';
        if (type == boolean.class) return 'Z';
        if (type == byte.class) return 'B';
        if (type == char.class) return 'C';
        if (type == short.class) return 'S';
        if (type == int.class) return 'I';
        if (type == long.class) return 'J';
        if (type == float.class) return 'F';
        if (type == double.class) return 'D';
        return 'V';
    }

    /** Entry point, called from native code after the process is specialized. */
    public static void init() {
        try {
            Class<?> builder = Class.forName(HTTP_ENGINE_BUILDER);
            int n = 0;
            for (Method m : builder.getDeclaredMethods()) {
                if (m.getName().equals("build") && install(m, Fixed.fail(HTTP_ENGINE_BUILDER + "#build"))) n++;
            }
            if (n == 0) Log.e(TAG, "Phase1: no HttpEngine.Builder#build hooks installed");
            else Log.i(TAG, "Phase1: HttpEngine.Builder#build blocked (" + n + ")");
        } catch (ClassNotFoundException e) {
            Log.i(TAG, "Phase1: no android.net.http.HttpEngine on this device");
        } catch (Throwable t) {
            Log.e(TAG, "Phase1: cannot inspect HttpEngine.Builder", t);
        }

        // The provider lives in Play Store's own class loader, which exists only once the
        // application is being created; hook that moment.
        try {
            Method newApplication = android.app.Instrumentation.class.getDeclaredMethod(
                    "newApplication", ClassLoader.class, String.class, Context.class);
            OnNewApplication h = new OnNewApplication();
            h.original = hook(newApplication, h, OnNewApplication.CALLBACK);
            if (h.original == null) {
                Log.e(TAG, "cannot hook Instrumentation#newApplication");
            } else {
                h.original.setAccessible(true);
            }
        } catch (Throwable t) {
            Log.e(TAG, "init failed", t);
        }
    }

    static synchronized void disableNativeProvider(Class<?> provider, BiPredicate<Method, Fixed> installer) {
        int checks = 0;
        int builders = 0;
        for (Method m : provider.getDeclaredMethods()) {
            String label = NATIVE_PROVIDER + "#" + m.getName();
            // Zero-argument booleans are the availability checks (isEnabled, possibly obfuscated);
            // this also leaves equals(Object) alone.
            boolean check = m.getReturnType() == boolean.class && m.getParameterCount() == 0;
            if (!check && !m.getName().equals("createBuilder")) continue;
            if (!providerHooks.contains(m)) {
                Fixed replacement = check ? Fixed.value(false, label) : Fixed.fail(label);
                if (!installer.test(m, replacement)) continue;
                providerHooks.add(m);
            }
            if (check) checks++;
            else builders++;
        }
        if (checks == 0 && builders == 0) {
            Log.e(TAG, "Phase2: no HttpEngineNativeProvider hooks installed");
        } else {
            Log.i(TAG, "Phase2: HttpEngineNativeProvider hooks installed (" + checks + " checks, "
                    + builders + " builders)");
        }
    }

    private static boolean install(Method m, Fixed replacement) {
        int mod = m.getModifiers();
        if (Modifier.isAbstract(mod) || Modifier.isNative(mod)) return false;
        try {
            return hook(m, replacement, Fixed.CALLBACK) != null;
        } catch (Throwable t) {
            Log.w(TAG, "cannot hook " + replacement.label, t);
            return false;
        }
    }

    private static Method callbackOf(Class<?> cls) {
        try {
            return cls.getDeclaredMethod("callback", Object[].class);
        } catch (NoSuchMethodException e) {
            throw new ExceptionInInitializerError(e);
        }
    }

    /**
     * Replacement body: return a fixed value or throw. Public, like its callback, because
     * LSPlant's generated stub calls it from another package.
     */
    public static final class Fixed {
        static final Method CALLBACK = callbackOf(Fixed.class);

        final String label;
        final Object result;
        final boolean fail;

        private Fixed(String label, Object result, boolean fail) {
            this.label = label;
            this.result = result;
            this.fail = fail;
        }

        static Fixed value(Object result, String label) {
            return new Fixed(label, result, false);
        }

        static Fixed fail(String label) {
            return new Fixed(label, null, true);
        }

        public Object callback(Object[] args) {
            if (fail) {
                Log.i(TAG, "refused " + label);
                throw new IllegalStateException("Built-in Cronet disabled by XiaomiPlayStoreFix");
            }
            return result;
        }
    }

    /** Wraps Instrumentation#newApplication(ClassLoader, String, Context). */
    public static final class OnNewApplication {
        static final Method CALLBACK = callbackOf(OnNewApplication.class);

        Method original;

        public Object callback(Object[] args) throws Throwable {
            try {
                Class<?> provider = Class.forName(NATIVE_PROVIDER, false, (ClassLoader) args[1]);
                disableNativeProvider(provider, Main::install);
            } catch (ClassNotFoundException e) {
                Log.i(TAG, "Phase2: " + NATIVE_PROVIDER + " not present");
            } catch (Throwable t) {
                Log.e(TAG, "Phase2: provider setup failed; continuing startup", t);
            }
            try {
                return original.invoke(args[0], Arrays.copyOfRange(args, 1, args.length));
            } catch (InvocationTargetException e) {
                throw e.getCause();
            }
        }
    }
}
