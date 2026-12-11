package android.media;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.os.Handler;
import android.os.Looper;
import java.io.ByteArrayOutputStream;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;

/** Short sounds kept in memory, each play a MediaPlayer on Venture's audio output. Loads
 * complete asynchronously as on Android; a sound that fails to load reports status 1. */
public class SoundPool {
  public interface OnLoadCompleteListener { void onLoadComplete(SoundPool soundPool, int sampleId, int status); }

  public static class Builder {
    private int maxStreams = 1;
    private AudioAttributes attributes;
    public Builder() {}
    public Builder setMaxStreams(int maxStreams) {
      if (maxStreams <= 0) throw new IllegalArgumentException("Strictly positive value required for the maximum number of streams");
      this.maxStreams = maxStreams;
      return this;
    }
    public Builder setAudioAttributes(AudioAttributes attributes) {
      if (attributes == null) throw new IllegalArgumentException("Invalid null AudioAttributes");
      this.attributes = attributes;
      return this;
    }
    public SoundPool build() { return new SoundPool(maxStreams, attributes); }
  }

  private final int maxStreams;
  private final AudioAttributes attributes;
  private final Map<Integer, byte[]> samples = new HashMap<>();
  private final Map<Integer, MediaPlayer> streams = new HashMap<>();
  private final java.util.ArrayDeque<Integer> order = new java.util.ArrayDeque<>();
  private final Handler handler;
  private OnLoadCompleteListener listener;
  private int nextSample = 1, nextStream = 1;
  private boolean released;

  @Deprecated public SoundPool(int maxStreams, int streamType, int srcQuality) { this(maxStreams, null); }
  private SoundPool(int maxStreams, AudioAttributes attributes) {
    this.maxStreams = Math.max(1, maxStreams);
    this.attributes = attributes;
    Looper looper = Looper.myLooper();
    handler = new Handler(looper != null ? looper : Looper.getMainLooper());
  }

  public synchronized void setOnLoadCompleteListener(OnLoadCompleteListener listener) { this.listener = listener; }

  public int load(Context context, int resId, int priority) {
    return load(() -> context.getResources().openRawResource(resId));
  }
  public int load(String path, int priority) {
    return load(() -> new FileInputStream(com.venture.runtime.RuntimeEnvironment.toHostPath(path)));
  }
  public int load(AssetFileDescriptor afd, int priority) {
    return load(() -> afd.createInputStream());
  }
  public int load(java.io.FileDescriptor fd, long offset, long length, int priority) {
    return load(() -> {
      FileInputStream in = new FileInputStream(fd);
      in.getChannel().position(offset);
      return new java.io.FilterInputStream(in) {
        long left = length;
        @Override public int read() throws IOException { if (left <= 0) return -1; int b = super.read(); if (b >= 0) left--; return b; }
        @Override public int read(byte[] b, int off, int len) throws IOException {
          if (left <= 0) return -1;
          int n = super.read(b, off, (int) Math.min(len, left));
          if (n > 0) left -= n;
          return n;
        }
        @Override public void close() {}
      };
    });
  }

  private interface Source { InputStream open() throws IOException; }
  private int load(Source source) {
    int id;
    synchronized (this) { id = nextSample++; }
    int status = 0;
    try (InputStream in = source.open()) {
      ByteArrayOutputStream out = new ByteArrayOutputStream();
      in.transferTo(out);
      synchronized (this) { samples.put(id, out.toByteArray()); }
    } catch (IOException | RuntimeException e) {
      status = 1;
    }
    final int result = status;
    handler.post(() -> {
      OnLoadCompleteListener l;
      synchronized (this) { l = released ? null : listener; }
      if (l != null) l.onLoadComplete(this, id, result);
    });
    return id;
  }

  public synchronized boolean unload(int soundID) { return samples.remove(soundID) != null; }

  public int play(int soundID, float leftVolume, float rightVolume, int priority, int loop, float rate) {
    byte[] data;
    int id;
    synchronized (this) {
      if (released || (data = samples.get(soundID)) == null) return 0;
      while (streams.size() >= maxStreams && !order.isEmpty()) stopStream(order.pollFirst());
      id = nextStream++;
    }
    MediaPlayer player = new MediaPlayer();
    try {
      if (attributes != null) player.setAudioAttributes(attributes);
      player.setDataSource(new MediaDataSource() {
        public int readAt(long position, byte[] buffer, int offset, int size) {
          if (position >= data.length) return -1;
          int n = (int) Math.min(size, data.length - position);
          System.arraycopy(data, (int) position, buffer, offset, n);
          return n;
        }
        public long getSize() { return data.length; }
        public void close() {}
      });
      player.prepare();
      player.setVolume(clamp(leftVolume), clamp(rightVolume));
      player.setLooping(loop != 0);
      player.setOnCompletionListener(p -> finished(id, p));
      synchronized (this) {
        if (released) { player.release(); return 0; }
        streams.put(id, player);
        order.addLast(id);
      }
      player.start();
      return id;
    } catch (IOException | RuntimeException e) {
      player.release();
      return 0;
    }
  }
  private static float clamp(float v) { return Math.max(0f, Math.min(1f, v)); }
  private synchronized void finished(int id, MediaPlayer player) {
    if (streams.remove(id) != null) order.remove(id);
    player.release();
  }
  private void stopStream(Integer id) {
    MediaPlayer p = id == null ? null : streams.remove(id);
    if (p == null) return;
    order.remove(id);
    try { p.stop(); } catch (RuntimeException ignored) {}
    p.release();
  }

  public synchronized void pause(int streamID) { MediaPlayer p = streams.get(streamID); if (p != null) p.pause(); }
  public synchronized void resume(int streamID) { MediaPlayer p = streams.get(streamID); if (p != null) p.start(); }
  public synchronized void autoPause() { for (MediaPlayer p : streams.values()) if (p.isPlaying()) p.pause(); }
  public synchronized void autoResume() { for (MediaPlayer p : streams.values()) p.start(); }
  public synchronized void stop(int streamID) { stopStream(streamID); }
  public synchronized void setVolume(int streamID, float leftVolume, float rightVolume) {
    MediaPlayer p = streams.get(streamID);
    if (p != null) p.setVolume(clamp(leftVolume), clamp(rightVolume));
  }
  public void setVolume(int streamID, float volume) { setVolume(streamID, volume, volume); }
  public void setPriority(int streamID, int priority) {}
  public synchronized void setLoop(int streamID, int loop) { MediaPlayer p = streams.get(streamID); if (p != null) p.setLooping(loop != 0); }
  public void setRate(int streamID, float rate) {}
  public synchronized void release() {
    released = true;
    for (Integer id : new java.util.ArrayList<>(streams.keySet())) stopStream(id);
    samples.clear();
  }
}
