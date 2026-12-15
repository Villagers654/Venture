package com.venture.runtime;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.Key;
import java.security.KeyStore;
import java.security.KeyStoreSpi;
import java.security.MessageDigest;
import java.security.Provider;
import java.security.Security;
import java.security.cert.Certificate;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Base64;
import java.util.Collections;
import java.util.Date;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;
import javax.security.auth.x500.X500Principal;

/**
 * Android's read-only "AndroidCAStore" KeyStore of trusted system roots, here the
 * runtime JDK's own CA certificates. Unity's TLS reads its roots from it on a
 * worker thread and treats the lookup failing as a fatal crash (Alcove).
 * Aliases follow AOSP TrustedCertificateStore: "system:" + subject hash + ".0".
 */
public final class AndroidCAStore extends KeyStoreSpi {
  private static boolean installed;
  private final Map<String, X509Certificate> roots = new LinkedHashMap<>();

  public static int writePemBundle(OutputStream out) throws IOException, java.security.GeneralSecurityException {
    KeyStore store = KeyStore.getInstance("AndroidCAStore");
    store.load(null);
    var pem = Base64.getMimeEncoder(64, new byte[] {'\n'});
    int count = 0;
    for (String alias : Collections.list(store.aliases())) {
      Certificate cert = store.getCertificate(alias);
      if (!(cert instanceof X509Certificate)) continue;
      out.write("-----BEGIN CERTIFICATE-----\n".getBytes(StandardCharsets.US_ASCII));
      out.write(pem.encode(cert.getEncoded()));
      out.write("\n-----END CERTIFICATE-----\n".getBytes(StandardCharsets.US_ASCII));
      count++;
    }
    if (count == 0) throw new IOException("No trusted system CA certificates available");
    return count;
  }

  public static int writeOpenSslCaDirectory(Path directory)
      throws IOException, java.security.GeneralSecurityException {
    KeyStore store = KeyStore.getInstance("AndroidCAStore");
    store.load(null);
    Files.createDirectories(directory);
    if (!Files.isDirectory(directory, java.nio.file.LinkOption.NOFOLLOW_LINKS)
        || !directory.toRealPath().equals(directory.getParent().toRealPath().resolve(directory.getFileName())))
      throw new IOException("Refusing redirected certificate directory");
    try (DirectoryStream<Path> entries = Files.newDirectoryStream(directory)) {
      for (Path entry : entries) {
        if (entry.getFileName().toString().matches("[0-9a-f]{8}[.][0-9]+")
            && Files.isRegularFile(entry, java.nio.file.LinkOption.NOFOLLOW_LINKS)) Files.delete(entry);
      }
    }

    var pem = Base64.getMimeEncoder(64, new byte[] {'\n'});
    var indexes = new HashMap<String, Integer>();
    int count = 0;
    for (String alias : Collections.list(store.aliases())) {
      Certificate cert = store.getCertificate(alias);
      if (!(cert instanceof X509Certificate x509)) continue;
      byte[] contents = pemCertificate(pem, x509.getEncoded());
      X500Principal subject = x509.getSubjectX500Principal();
      writeHashedCertificate(directory, indexes, subjectHash(subject, "SHA-1"), contents);
      writeHashedCertificate(directory, indexes, subjectHash(subject, "MD5"), contents);
      count++;
    }
    if (count == 0) throw new IOException("No trusted system CA certificates available");
    return count;
  }

  private static byte[] pemCertificate(Base64.Encoder pem, byte[] encoded) throws IOException {
    var out = new java.io.ByteArrayOutputStream();
    out.write("-----BEGIN CERTIFICATE-----\n".getBytes(StandardCharsets.US_ASCII));
    out.write(pem.encode(encoded));
    out.write("\n-----END CERTIFICATE-----\n".getBytes(StandardCharsets.US_ASCII));
    return out.toByteArray();
  }

  private static void writeHashedCertificate(Path directory, Map<String, Integer> indexes, String hash,
      byte[] contents) throws IOException {
    int index = indexes.getOrDefault(hash, 0);
    Files.write(directory.resolve(hash + "." + index), contents, java.nio.file.StandardOpenOption.CREATE_NEW);
    indexes.put(hash, index + 1);
  }

  private static String subjectHash(X500Principal subject, String algorithm)
      throws java.security.GeneralSecurityException {
    byte[] encoded = subject.getEncoded();
    // Modern OpenSSL hashes the canonicalized RDN encoding; legacy OpenSSL uses the original DER.
    if ("SHA-1".equals(algorithm)) encoded = canonicalName(encoded);
    byte[] digest = MessageDigest.getInstance(algorithm).digest(encoded);
    int hash = ByteBuffer.wrap(digest).order(ByteOrder.LITTLE_ENDIAN).getInt();
    return String.format("%08x", hash);
  }

  private record DerValue(int tag, int start, int contentStart, int end) {}

  private static byte[] canonicalName(byte[] encoded) throws java.security.GeneralSecurityException {
    int[] offset = {0};
    DerValue name = readDer(encoded, offset);
    if (name.tag != 0x30 || offset[0] != encoded.length)
      throw new java.security.GeneralSecurityException("Invalid X.509 subject name");

    var canonical = new ByteArrayOutputStream();
    offset[0] = name.contentStart;
    while (offset[0] < name.end) {
      DerValue rdn = readDer(encoded, offset);
      if (rdn.tag != 0x31) throw new java.security.GeneralSecurityException("Invalid X.509 relative name");
      var entries = new ArrayList<byte[]>();
      int[] entryOffset = {rdn.contentStart};
      while (entryOffset[0] < rdn.end) {
        DerValue entry = readDer(encoded, entryOffset);
        if (entry.tag != 0x30) throw new java.security.GeneralSecurityException("Invalid X.509 name entry");
        int[] fieldOffset = {entry.contentStart};
        DerValue oid = readDer(encoded, fieldOffset);
        DerValue value = readDer(encoded, fieldOffset);
        if (oid.tag != 0x06 || fieldOffset[0] != entry.end)
          throw new java.security.GeneralSecurityException("Invalid X.509 name attribute");
        byte[] oidDer = Arrays.copyOfRange(encoded, oid.start, oid.end);
        byte[] valueDer = canonicalValue(encoded, value);
        entries.add(derValue(0x30, concatenate(oidDer, valueDer)));
      }
      entries.sort(Arrays::compareUnsigned);
      var rdnContents = new ByteArrayOutputStream();
      for (byte[] entry : entries) rdnContents.writeBytes(entry);
      canonical.writeBytes(derValue(0x31, rdnContents.toByteArray()));
    }
    return canonical.toByteArray();
  }

  private static DerValue readDer(byte[] encoded, int[] offset)
      throws java.security.GeneralSecurityException {
    int start = offset[0];
    if (start >= encoded.length) throw new java.security.GeneralSecurityException("Truncated X.509 name");
    int tag = encoded[offset[0]++] & 0xff;
    if ((tag & 0x1f) == 0x1f || offset[0] >= encoded.length)
      throw new java.security.GeneralSecurityException("Invalid X.509 name tag");
    int length = encoded[offset[0]++] & 0xff;
    if ((length & 0x80) != 0) {
      int count = length & 0x7f;
      if (count == 0 || count > 4 || offset[0] + count > encoded.length)
        throw new java.security.GeneralSecurityException("Invalid X.509 name length");
      length = 0;
      for (int i = 0; i < count; i++) length = (length << 8) | (encoded[offset[0]++] & 0xff);
    }
    int end = offset[0] + length;
    if (end < offset[0] || end > encoded.length)
      throw new java.security.GeneralSecurityException("Truncated X.509 name value");
    DerValue result = new DerValue(tag, start, offset[0], end);
    offset[0] = end;
    return result;
  }

  private static byte[] canonicalValue(byte[] encoded, DerValue value)
      throws java.security.GeneralSecurityException {
    byte[] raw = Arrays.copyOfRange(encoded, value.contentStart, value.end);
    String charset = switch (value.tag) {
      case 0x0c -> "UTF-8";
      case 0x13, 0x16, 0x1a -> "US-ASCII";
      case 0x14 -> "ISO-8859-1";
      case 0x1e -> "UTF-16BE";
      case 0x1c -> null;
      default -> null;
    };
    if (charset == null && value.tag != 0x1c)
      return Arrays.copyOfRange(encoded, value.start, value.end);

    byte[] utf8;
    if (value.tag == 0x1c) {
      if ((raw.length & 3) != 0) throw new java.security.GeneralSecurityException("Invalid UniversalString");
      var text = new StringBuilder(raw.length / 2);
      for (int i = 0; i < raw.length; i += 4) {
        int cp = ((raw[i] & 0xff) << 24) | ((raw[i + 1] & 0xff) << 16)
            | ((raw[i + 2] & 0xff) << 8) | (raw[i + 3] & 0xff);
        if (!Character.isValidCodePoint(cp) || (cp >= 0xd800 && cp <= 0xdfff))
          throw new java.security.GeneralSecurityException("Invalid UniversalString code point");
        text.appendCodePoint(cp);
      }
      utf8 = text.toString().getBytes(StandardCharsets.UTF_8);
    } else {
      try {
        var decoder = Charset.forName(charset).newDecoder()
            .onMalformedInput(java.nio.charset.CodingErrorAction.REPORT)
            .onUnmappableCharacter(java.nio.charset.CodingErrorAction.REPORT);
        utf8 = decoder.decode(ByteBuffer.wrap(raw)).toString().getBytes(StandardCharsets.UTF_8);
      } catch (java.nio.charset.CharacterCodingException invalid) {
        throw new java.security.GeneralSecurityException("Invalid X.509 name string", invalid);
      }
    }

    int start = 0;
    int end = utf8.length;
    while (start < end && isAsciiSpace(utf8[start])) start++;
    while (end > start && isAsciiSpace(utf8[end - 1])) end--;
    var normalized = new ByteArrayOutputStream(end - start);
    for (int i = start; i < end;) {
      int ch = utf8[i++] & 0xff;
      if (isAsciiSpace((byte) ch)) {
        normalized.write(' ');
        while (i < end && isAsciiSpace(utf8[i])) i++;
      } else {
        normalized.write(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
      }
    }
    return derValue(0x0c, normalized.toByteArray());
  }

  private static boolean isAsciiSpace(byte value) {
    int ch = value & 0xff;
    return ch == ' ' || (ch >= '\t' && ch <= '\r');
  }

  private static byte[] derValue(int tag, byte[] contents) {
    var encoded = new ByteArrayOutputStream(contents.length + 6);
    encoded.write(tag);
    int length = contents.length;
    if (length < 0x80) {
      encoded.write(length);
    } else {
      int bytes = 0;
      for (int remaining = length; remaining != 0; remaining >>>= 8) bytes++;
      encoded.write(0x80 | bytes);
      for (int i = bytes - 1; i >= 0; i--) encoded.write((length >>> (i * 8)) & 0xff);
    }
    encoded.writeBytes(contents);
    return encoded.toByteArray();
  }

  private static byte[] concatenate(byte[] left, byte[] right) {
    var joined = new ByteArrayOutputStream(left.length + right.length);
    joined.writeBytes(left);
    joined.writeBytes(right);
    return joined.toByteArray();
  }

  public static synchronized void install() {
    if (installed) return;
    installed = true;
    Provider provider = new Provider("AndroidCAStore", "1.0", "Android system CA certificates") {};
    provider.put("KeyStore.AndroidCAStore", AndroidCAStore.class.getName());
    Security.addProvider(provider);
  }

  @Override
  public void engineLoad(InputStream stream, char[] password) throws IOException, CertificateException {
    roots.clear();
    KeyStore jdk;
    try {
      jdk = KeyStore.getInstance(Path.of(System.getProperty("java.home"), "lib", "security", "cacerts").toFile(),
          (char[]) null);
      for (String alias : Collections.list(jdk.aliases()))
        if (jdk.getCertificate(alias) instanceof X509Certificate cert) {
          String name = "system:" + subjectHash(cert.getSubjectX500Principal());
          int n = 0;
          while (roots.containsKey(name + "." + n)) n++;
          roots.put(name + "." + n, cert);
        }
    } catch (java.security.GeneralSecurityException e) {
      throw new IOException("System CA certificates unavailable", e);
    }
  }
  // OpenSSL X509_NAME_hash_old is MD5-based; any stable 8-hex-digit name works for callers.
  private static String subjectHash(X500Principal subject) {
    return String.format("%08x", subject.hashCode());
  }

  @Override public Enumeration<String> engineAliases() { return Collections.enumeration(roots.keySet()); }
  @Override public boolean engineContainsAlias(String alias) { return roots.containsKey(alias); }
  @Override public int engineSize() { return roots.size(); }
  @Override public Certificate engineGetCertificate(String alias) { return roots.get(alias); }
  @Override public Certificate[] engineGetCertificateChain(String alias) { return null; }
  @Override public Key engineGetKey(String alias, char[] password) { return null; }
  @Override public Date engineGetCreationDate(String alias) {
    X509Certificate cert = roots.get(alias);
    return cert == null ? null : cert.getNotBefore();
  }
  @Override public boolean engineIsKeyEntry(String alias) { return false; }
  @Override public boolean engineIsCertificateEntry(String alias) { return roots.containsKey(alias); }
  @Override public String engineGetCertificateAlias(Certificate cert) {
    for (var e : roots.entrySet())
      if (e.getValue().equals(cert)) return e.getKey();
    return null;
  }
  @Override public void engineSetKeyEntry(String alias, Key key, char[] password, Certificate[] chain) {
    throw new UnsupportedOperationException();
  }
  @Override public void engineSetKeyEntry(String alias, byte[] key, Certificate[] chain) {
    throw new UnsupportedOperationException();
  }
  @Override public void engineSetCertificateEntry(String alias, Certificate cert) {
    throw new UnsupportedOperationException();
  }
  @Override public void engineDeleteEntry(String alias) { throw new UnsupportedOperationException(); }
  @Override public void engineStore(OutputStream stream, char[] password) { throw new UnsupportedOperationException(); }
}
