import java.util.HashSet;
import java.util.Set;

/** A loop must revisit the same object unless it also revisits its allocation. */
public class ArrayLoops {
    private static int checks;
    private static int failures;
    private static void check(String name, long actual, long expected) {
        ++checks;
        if (actual != expected) {
            ++failures;
            System.err.println(name + " got " + actual + ", expected " + expected);
        }
    }

    private static int bump(int[] a) { return ++a[0]; }
    private static int ints(int n) {
        int[] a = {3, 5, 7};
        int value = 0;
        for (int i = 0; i < n; ++i) value = bump(a);
        return value;
    }
    private static int eachPass(int n) {
        int result = 0;
        for (int i = 0; i < n; ++i) {
            int[] a = {1, 2, 3};
            result += bump(a);
        }
        return result;
    }
    private static int nested(int n) {
        int result = 0;
        for (int i = 0; i < n; ++i) {
            int[] a = {2, 3};
            for (int j = 0; j < n; ++j) result += bump(a);
        }
        return result;
    }
    private static int catchUse(int n) {
        int[] counts = {3, 1, 4};
        int value = 0;
        for (int i = 0; i < n; ++i) {
            try {
                if ((i & 1) != 0) throw new IllegalArgumentException();
            } catch (IllegalArgumentException expected) {
                value = bump(counts);
            }
        }
        return value;
    }
    private static int identities(int n) {
        Set<Object> seen = new HashSet<>();
        String[] names = {"one", "two"};
        do { seen.add(names); } while (--n > 0);
        return seen.size();
    }
    private static int stored(int n) {
        long[] a = {0x100000000L, 50};
        Object[] all = new Object[n];
        for (int i = n - 1; i >= 0; --i) all[i] = a;
        int same = 0;
        for (int i = 1; i < n; ++i) if (all[0] == all[i]) ++same;
        return same;
    }
    private static int matrixStep(int[][] m) { return ++m[0][1]; }
    private static int matrix(int n) {
        int[][] rows = {{3, 7}, {4, 12}};
        int out = 0;
        while (n-- > 0) out = matrixStep(rows);
        return out;
    }
    private static int mutableElements(int n) {
        int[] a = {n, n + 1};
        int out = 0;
        while (n-- > 0) out += bump(a);
        return out;
    }
    private static int withSwitch(int n) {
        int[] a = {5, 6};
        int count = 0;
        for (int i = 0; i < n; ++i) {
            switch (i % 3) {
            case 0: continue;
            case 1: count = bump(a); break;
            default: break;
            }
        }
        return count;
    }
    private static int afterLoop(int n) {
        int[] keep = {5, 6};
        while (--n > 0) { if (n == 99) return 0; }
        return bump(keep);
    }
    private static int sum(int n) {
        int[] values = {3, 5, 9, 18};
        int sum = 0;
        for (int i = 0; i < n; ++i) sum += values[i & 3];
        return sum;
    }

    private static int step(boolean[] a) { a[0] = !a[0]; return a[0] ? 1 : 0; }
    private static int step(byte[] a) { return ++a[0]; }
    private static int step(short[] a) { return ++a[0]; }
    private static int step(char[] a) { return ++a[0]; }
    private static long step(long[] a) { return ++a[0]; }
    private static float step(float[] a) { return ++a[0]; }
    private static double step(double[] a) { return ++a[0]; }

    private static void primitiveArrays(int n) {
        boolean[] bits = {false, true};
        byte[] bytes = {1, 2, 3, 4};
        short[] shorts = {2000, 3000};
        char[] chars = {'a', 'b'};
        long[] longs = {0x200000001L, 42};
        float[] floats = {0.5f, 1.5f};
        double[] doubles = {1.25, 2.25};
        for (int i = 1; i <= n; ++i) {
            check("boolean", step(bits), i & 1);
            check("byte", step(bytes), i + 1);
            check("short", step(shorts), i + 2000);
            check("char", step(chars), i + 'a');
            check("long", step(longs), i + 0x200000001L);
            check("float", (long) (step(floats) * 2), 2 * i + 1);
            check("double", (long) (step(doubles) * 4), 4 * i + 5);
        }
    }

    public static void main(String[] args) {
        primitiveArrays(6);
        check("int", ints(6), 9);
        check("zero iterations", ints(0), 0);
        check("new each iteration", eachPass(6), 12);
        check("nested", nested(4), 72);
        check("handler", catchUse(8), 7);
        check("object identity", identities(5), 1);
        check("stored reference", stored(7), 6);
        check("nested array", matrix(5), 12);
        check("variable initializers", mutableElements(4), 26);
        check("switch", withSwitch(15), 10);
        check("after loop", afterLoop(4), 6);
        check("read only", sum(8), 70);
        System.out.println("Array loop checks " + checks + ", failures " + failures);
        if (failures != 0) throw new AssertionError("array identity");
    }
}
