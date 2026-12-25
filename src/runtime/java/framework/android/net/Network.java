package android.net;

/** Opaque snapshot of the host's active network; socket routing remains with the host OS. */
public final class Network {
  final int type;
  Network(int type) { this.type = type; }

  public java.net.URLConnection openConnection(java.net.URL url) throws java.io.IOException {
    return com.venture.runtime.AndroidConnections.openConnection(url);
  }

  // AOSP Network.getNetworkHandle: (netId << 32) | 0xfacade; netIds start at 100.
  public long getNetworkHandle() { return ((long) (100 + type) << 32) | 0xfacadeL; }
}
