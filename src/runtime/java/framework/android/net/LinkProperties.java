package android.net;

import java.net.InetAddress;
import java.util.Collections;
import java.util.List;

/** A network's link details; ConnectivityManager reports none, as the host owns routing. */
public final class LinkProperties {
  public LinkProperties() {}
  public String getInterfaceName() { return null; }
  public List<InetAddress> getDnsServers() { return Collections.emptyList(); }
  public boolean isPrivateDnsActive() { return false; }
  public String getPrivateDnsServerName() { return null; }
  public String getDomains() { return null; }
}
