package android.app;

/** Local subset of the Android activity manager service used by HardwareRenderer. */
public interface IActivityManager extends android.os.IInterface {
  void setRenderThread(int tid) throws android.os.RemoteException;

  // Match the generated AIDL default used in the 2D runtime.
  class Default implements IActivityManager {
    @Override public android.os.IBinder asBinder() { return null; }
    @Override public void setRenderThread(int tid) {
      // Rendering hints never change how the host schedules threads.
    }
  }
}
