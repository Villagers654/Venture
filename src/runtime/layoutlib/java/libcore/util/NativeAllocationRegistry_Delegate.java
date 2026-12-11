package libcore.util;

import com.android.layoutlib.bridge.impl.DelegateManager;

/** Layoutlib's NativeAllocationRegistry delegate, except that a free function in an app's
 * native library (guest code) runs on the guest CPU; layoutlib's own host natives keep
 * the native call. Calling a guest address as host code crashed YouTube VR's cleaner. */
public class NativeAllocationRegistry_Delegate {
  private static final DelegateManager<NativeAllocationRegistry_Delegate> sManager =
      new DelegateManager<>(NativeAllocationRegistry_Delegate.class);
  private final FreeFunction mFinalizer;

  private NativeAllocationRegistry_Delegate(FreeFunction finalizer) { mFinalizer = finalizer; }

  public static long createFinalizer(FreeFunction finalizer) {
    return sManager.addNewDelegate(new NativeAllocationRegistry_Delegate(finalizer));
  }
  public static NativeAllocationRegistry createMalloced(ClassLoader classLoader, long freeFunction, long size) {
    if (classLoader == null) classLoader = NativeAllocationRegistry_Delegate.class.getClassLoader();
    return NativeAllocationRegistry.createMalloced_Original(classLoader, freeFunction, size);
  }
  public static NativeAllocationRegistry createMalloced(ClassLoader classLoader, long freeFunction) {
    if (classLoader == null) classLoader = NativeAllocationRegistry_Delegate.class.getClassLoader();
    return NativeAllocationRegistry.createMalloced_Original(classLoader, freeFunction);
  }
  public static NativeAllocationRegistry createMalloced(Class clazz, long freeFunction, long size) {
    return NativeAllocationRegistry.createMalloced_Original(clazz, freeFunction, size);
  }
  public static NativeAllocationRegistry createMalloced(Class clazz, long freeFunction) {
    return NativeAllocationRegistry.createMalloced_Original(clazz, freeFunction);
  }
  static void applyFreeFunction(long freeFunction, long nativePtr) {
    try {
      NativeAllocationRegistry_Delegate delegate = sManager.getDelegate(freeFunction);
      if (delegate != null) delegate.mFinalizer.free(nativePtr);
      else if (freeFunction != 0 && !com.venture.runtime.NativeHost.freeGuestAllocation(freeFunction, nativePtr))
        NativeAllocationRegistry.applyFreeFunction(freeFunction, nativePtr);
    } catch (Throwable ignored) {
      // As layoutlib: a cleaner thread must not die on one failed free.
    }
  }

  public interface FreeFunction {
    void free(long nativePtr);
  }
}
