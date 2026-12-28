// Run before and after DEX conversion. Each handler below protects an
// operation that can throw even when all of its operands are local.
public final class ArrayHandlers {
    private static int checks;
    private static int failures;
    private static int completed;
    private static final Object LOCK = new Object();

    static int read(int[] a, int i) {
        try { return a[i]; }
        catch (ArrayIndexOutOfBoundsException e) { return -1; }
        catch (NullPointerException e) { return -2; }
    }

    static int write(int[] a, int i) {
        try { a[i] = 9; return 10; }
        catch (ArrayIndexOutOfBoundsException e) { return -3; }
        catch (NullPointerException e) { return -4; }
    }

    static int store(Object[] a, Object obj) {
        try { a[0] = obj; return 11; }
        catch (ArrayStoreException e) { return -5; }
    }

    static int rem(int a, int b) {
        try { return a % b; }
        catch (ArithmeticException e) { return -6; }
    }

    static long wide(long a, long b) {
        try { return a % b; }
        catch (ArithmeticException e) { return -7; }
    }

    static int nested(int[] a, int i, int b) {
        try {
            synchronized (LOCK) {
                try { return a[i] % b; }
                catch (ArithmeticException e) { return -8; }
                finally { completed++; }
            }
        } catch (IndexOutOfBoundsException e) {
            return Thread.holdsLock(LOCK) ? 0 : -9;
        }
    }

    static int classLock(int[] a, int i) {
        try {
            synchronized (ArrayHandlers.class) {
                return a[i];
            }
        } catch (RuntimeException e) {
            return Thread.holdsLock(ArrayHandlers.class) ? 0 : -10;
        }
    }

    static int classRead(int[] a, int i) {
        synchronized (ArrayHandlers.class) { return a[i]; }
    }

    static int classChecks() {
        try { classRead(new int[1], 1); }
        catch (IndexOutOfBoundsException e) {
            if (!Thread.holdsLock(ArrayHandlers.class)) return classRead(new int[]{42}, 0);
        }
        return -1;
    }

    // The unlocked branch shares the return following monitor-exit.
    // Its locals must never reach the monitor cleanup handler.
    static void sharedReturn(boolean skip, int[] values) {
        if (!skip) {
            synchronized (LOCK) {
                completed = values[0];
            }
        }
    }

    static int repeat(int n) {
        int result = 0;
        for (int i = 0; i < n; i++) {
            synchronized (LOCK) {
                result = result * 65541 + i;
                completed = result;
            }
        }
        return completed;
    }

    static int discard(int n, int d) {
        try {
            int ignored = n % d;
            return 7;
        } catch (ArithmeticException e) {
            return -11;
        }
    }

    static int various(int i) {
        int count = 0;
        try { boolean[] a = new boolean[1]; if (a[i]) return 0; }
        catch (IndexOutOfBoundsException e) { count++; }
        try { byte[] a = new byte[1]; a[i] = 1; }
        catch (IndexOutOfBoundsException e) { count++; }
        try { short[] a = new short[1]; count += a[i]; }
        catch (IndexOutOfBoundsException e) { count++; }
        try { char[] a = new char[1]; a[i] = 'a'; }
        catch (IndexOutOfBoundsException e) { count++; }
        try { long[] a = new long[1]; count += (int) a[i]; }
        catch (IndexOutOfBoundsException e) { count++; }
        try { double[] a = new double[1]; a[i] = 1.0; }
        catch (IndexOutOfBoundsException e) { count++; }
        try { Object[] a = new String[1]; if (a[i] == null) return 0; }
        catch (IndexOutOfBoundsException e) { count++; }
        return count;
    }

    static long run(int test) {
        int[] a = {8};
        switch (test) {
            case 0: return read(a, 0);
            case 1: return read(a, 1);
            case 2: return read(null, 0);
            case 3: return write(a, 0) + a[0];
            case 4: return write(a, -1);
            case 5: return write(null, 0);
            case 6: return store(new String[1], "abc");
            case 7: return store(new String[1], new Object());
            case 8: return rem(23, 7);
            case 9: return rem(23, 0);
            case 10: return wide(1L << 50, 3);
            case 11: return wide(1L << 50, 0);
            case 12: return nested(a, 0, 3);
            case 13: return nested(a, 0, 0);
            case 14: return nested(a, 5, 0);
            case 15: return completed;
            case 16: return classLock(a, 0);
            case 17: return classLock(null, 0);
            case 18: return classLock(a, 1);
            case 19: return classChecks();
            case 20: return repeat(3);
            case 21: return various(1);
            case 22: return discard(42, 0);
            case 23: return discard(42, 2);
            case 24: completed = 10; sharedReturn(true, null); return completed;
            case 25: sharedReturn(false, a); return completed;
            case 26:
                try { sharedReturn(false, null); }
                catch (NullPointerException expected) { return Thread.holdsLock(LOCK) ? -1 : 1; }
                return 0;
            default: throw new AssertionError(test);
        }
    }

    public static void main(String[] args) {
        long[] expected = {8, -1, -2, 19, -3, -4, 11, -5, 2, -6, 1, -7, 2, -8, -9, 3, 8, -10, -10,
                           42, 65543, 7, -11, 7, 10, 8, 1};
        for (int test = 0; test < expected.length; test++) {
            checks++;
            try {
                long actual = run(test);
                if (actual == expected[test]) continue;
                System.err.println("case " + test + " returned " + actual + " instead of " + expected[test]);
            } catch (RuntimeException e) {
                System.err.println("case " + test + " leaked " + e);
            }
            failures++;
        }
        System.out.println("handler checks=" + checks + " failures=" + failures);
        if (failures != 0) throw new AssertionError(failures);
    }
}
