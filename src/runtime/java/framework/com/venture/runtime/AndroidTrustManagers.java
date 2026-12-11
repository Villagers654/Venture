package com.venture.runtime;

import java.net.Socket;
import java.security.InvalidAlgorithmParameterException;
import java.security.KeyStore;
import java.security.KeyStoreException;
import java.security.NoSuchAlgorithmException;
import java.security.NoSuchProviderException;
import java.security.Provider;
import java.security.Security;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import javax.net.ssl.ManagerFactoryParameters;
import javax.net.ssl.SSLEngine;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.TrustManagerFactorySpi;
import javax.net.ssl.X509ExtendedTrustManager;

/**
 * The JDK's PKIX trust managers, accepting Android's TLS 1.3 server auth type.
 * Conscrypt names a TLS 1.3 handshake's auth type "GENERIC" (AOSP TrustManagerImpl
 * accepts it); the JDK's end-entity check knows that case as "UNKNOWN" and rejects
 * any other name, so every TLS 1.3 connection of an app bundling Conscrypt failed.
 */
public final class AndroidTrustManagers extends TrustManagerFactorySpi {
  private static boolean installed;
  private final TrustManagerFactory jdk;

  public static synchronized void install() {
    if (installed) return;
    installed = true;
    Provider provider = new Provider("VentureTrust", "1.0", "JDK PKIX trust managers with Android auth types") {};
    provider.put("TrustManagerFactory.PKIX", AndroidTrustManagers.class.getName());
    provider.put("Alg.Alias.TrustManagerFactory.X509", "PKIX");
    provider.put("Alg.Alias.TrustManagerFactory.X.509", "PKIX");
    Security.insertProviderAt(provider, 1);
  }

  public AndroidTrustManagers() throws NoSuchAlgorithmException, NoSuchProviderException {
    jdk = TrustManagerFactory.getInstance("PKIX", "SunJSSE");
  }
  @Override protected void engineInit(KeyStore store) throws KeyStoreException { jdk.init(store); }
  @Override protected void engineInit(ManagerFactoryParameters parameters) throws InvalidAlgorithmParameterException {
    jdk.init(parameters);
  }
  @Override protected TrustManager[] engineGetTrustManagers() {
    TrustManager[] managers = jdk.getTrustManagers().clone();
    for (int i = 0; i < managers.length; i++)
      if (managers[i] instanceof X509ExtendedTrustManager manager) managers[i] = new Manager(manager);
    return managers;
  }

  private static String authType(String type) { return "GENERIC".equals(type) ? "UNKNOWN" : type; }

  private static final class Manager extends X509ExtendedTrustManager {
    private final X509ExtendedTrustManager jdk;
    Manager(X509ExtendedTrustManager jdk) { this.jdk = jdk; }
    @Override public void checkClientTrusted(X509Certificate[] chain, String type) throws CertificateException {
      jdk.checkClientTrusted(chain, authType(type));
    }
    @Override public void checkClientTrusted(X509Certificate[] chain, String type, Socket socket) throws CertificateException {
      jdk.checkClientTrusted(chain, authType(type), socket);
    }
    @Override public void checkClientTrusted(X509Certificate[] chain, String type, SSLEngine engine) throws CertificateException {
      jdk.checkClientTrusted(chain, authType(type), engine);
    }
    @Override public void checkServerTrusted(X509Certificate[] chain, String type) throws CertificateException {
      jdk.checkServerTrusted(chain, authType(type));
    }
    @Override public void checkServerTrusted(X509Certificate[] chain, String type, Socket socket) throws CertificateException {
      jdk.checkServerTrusted(chain, authType(type), socket);
    }
    @Override public void checkServerTrusted(X509Certificate[] chain, String type, SSLEngine engine) throws CertificateException {
      jdk.checkServerTrusted(chain, authType(type), engine);
    }
    @Override public X509Certificate[] getAcceptedIssuers() { return jdk.getAcceptedIssuers(); }
  }
}
