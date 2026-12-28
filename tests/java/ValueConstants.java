import java.util.IdentityHashMap;

/** Conversion must keep the sign of zero and the lifetime of a boxed value. */
public class ValueConstants {
    private static int checks;
    private static int failures;

    private static void check(String name, long actual, long expected) {
        checks++;
        if (actual != expected) {
            failures++;
            System.err.println(name + " got " + actual + ", expected " + expected);
        }
    }

    private static float floatZero(boolean negative) { return negative ? -0f : 0f; }
    private static double doubleZero(boolean negative) { return negative ? -0d : 0d; }

    private static void constants() {
        check("float zero", Float.floatToRawIntBits(floatZero(false)), 0);
        check("double zero", Double.doubleToRawLongBits(doubleZero(false)), 0);
        check("negative float", Float.floatToRawIntBits(floatZero(true)), Integer.MIN_VALUE);
        check("negative double", Double.doubleToRawLongBits(doubleZero(true)), Long.MIN_VALUE);
        check("float division", Float.floatToRawIntBits(1f / floatZero(true)), 0xff800000);
        check("double division", Double.doubleToRawLongBits(1d / doubleZero(true)), 0xfff0000000000000L);
        check("angle", Double.doubleToRawLongBits(Math.atan2(-0d, -1d)), Double.doubleToRawLongBits(-Math.PI));
        check("copy sign", (int) Math.copySign(1f, -0f), -1);
        check("compare", Double.compare(-0.0, 0.0), -1);
        check("boxed", Float.valueOf(-0f).equals(Float.valueOf(0f)) ? 1 : 0, 0);
        check("float literal array", Float.floatToRawIntBits(new float[]{0f, -0f, 1f}[1]), Integer.MIN_VALUE);
        check("double literal array", Double.doubleToRawLongBits(new double[]{0d, -0d, 1d}[1]), Long.MIN_VALUE);
    }

    private static final IdentityHashMap<Object, Boolean> seen = new IdentityHashMap<>();
    private static void add(Object value) { seen.put(value, Boolean.TRUE); }
    private static void verify(String label, int expected) {
        check(label, seen.size(), expected);
        seen.clear();
    }

    private static void integers(int n) {
        Object value = Integer.valueOf(1000);
        for (int i = 0; i < n; ++i) add(value);
        verify("integers", n == 0 ? 0 : 1);
    }
    private static void longs(int n) {
        Object value = Long.valueOf(1000L);
        for (int i = 0; i < n; ++i) add(value);
        verify("longs", n == 0 ? 0 : 1);
    }
    private static void floats(int n) {
        Object value = Float.valueOf(3.5f);
        for (int i = 0; i < n; ++i) add(value);
        verify("floats", n == 0 ? 0 : 1);
    }
    private static void doubles(int n) {
        Object value = Double.valueOf(-42.25);
        for (int i = 0; i < n; ++i) add(value);
        verify("doubles", n == 0 ? 0 : 1);
    }
    private static void shorts(int n) {
        Object value = Short.valueOf((short) 1000);
        for (int i = 0; i < n; ++i) add(value);
        verify("shorts", n == 0 ? 0 : 1);
    }
    private static void chars(int n) {
        Object value = Character.valueOf((char) 3000);
        for (int i = 0; i < n; ++i) add(value);
        verify("chars", n == 0 ? 0 : 1);
    }
    private static void strings(int n) {
        Object value = String.valueOf(1000);
        for (int i = 0; i < n; ++i) add(value);
        verify("strings", n == 0 ? 0 : 1);
    }
    private static void nested(int n) {
        for (int i = 0; i < n; ++i) {
            Object value = Double.valueOf(i);
            for (int j = 0; j < 3; ++j) add(value);
        }
        verify("nested", n);
    }
    private static void inLoop(int n) {
        for (int i = 0; i < n; ++i) add(Integer.valueOf(1000 + i));
        verify("in loop", n);
    }
    private static void handler(int n) {
        Object value = Long.valueOf(1000);
        for (int i = 0; i < n; ++i) {
            try {
                if ((i & 1) == 0) throw new IllegalArgumentException();
            } catch (IllegalArgumentException expected) {
                add(value);
            }
        }
        verify("handler", n == 0 ? 0 : 1);
    }
    private static void branch(int n) {
        Object value = Integer.valueOf(1000);
        for (int i = 0; i < n; ++i) {
            if ((i & 1) == 0) add(value);
        }
        verify("branch", n == 0 ? 0 : 1);
    }
    private static void array(int n) {
        Object value = Float.valueOf(-0f);
        for (int i = 0; i < n; ++i) {
            Object[] values = {value, null};
            add(values[0]);
        }
        verify("array", n == 0 ? 0 : 1);
    }
    private static void switchUse(int n) {
        Object value = String.valueOf(1000);
        for (int i = 0; i < n; ++i) {
            switch (i & 3) {
                case 0: add(value); break;
                case 1: case 2: continue;
                default: break;
            }
        }
        verify("switch", n == 0 ? 0 : 1);
    }
    private static void multiple(int n) {
        Object value = Integer.valueOf(1000);
        add(value);
        for (int i = 0; i < n; ++i) add(value);
        verify("multiple", 1);
    }

    public static void main(String[] args) {
        constants();
        for (int n : new int[]{0, 1, 5, 32}) {
            integers(n);
            longs(n);
            floats(n);
            doubles(n);
            shorts(n);
            chars(n);
            strings(n);
            nested(n);
            inLoop(n);
            handler(n);
            branch(n);
            array(n);
            switchUse(n);
            multiple(n);
        }
        if (failures != 0) throw new AssertionError(failures + " of " + checks + " failed");
        System.out.println("ValueConstants passed " + checks + " checks");
    }
}
