package com.venture.runtime;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.os.Bundle;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

/**
 * One process-local activity task, shared by the two Android frameworks.
 * All transitions run on the main thread. An entry survives recreation, so
 * an already-issued launch and a pending answer still name the same caller.
 */
final class ActivityTask {
  private static final class Entry {
    final ActivityInfo info;
    final ComponentName component;
    Intent intent;
    Activity current;
    Target target;
    ArrayDeque<Result> results;
    boolean covers, stopped;

    Entry(Activity activity, Intent intent, ActivityInfo info, Target target) {
      this.current = activity;
      this.component = intent.getComponent();
      this.intent = intent;
      this.info = info;
      this.target = target;
    }
    void clear() {
      current = null;
      intent = null;
      results = null;
      target = null;
    }
  }
  record Target(Entry caller, String who, int request) {}
  private record Result(String who, int request, int code, Intent data) {}

  // Bottom to top. Compare by identity even for Activity subclasses that
  // make every instance of a screen compare equal.
  private final ArrayList<Entry> stack = new ArrayList<>();
  private int index(Activity activity) {
    for (int i = stack.size() - 1; i >= 0; --i)
      if (stack.get(i).current == activity) return i;
    return -1;
  }
  private Entry entry(Activity activity) {
    int i = index(activity);
    return i < 0 ? null : stack.get(i);
  }
  boolean above(Activity first, Activity second) {
    int i = index(first), j = index(second);
    return j >= 0 && i > j;
  }
  List<Activity> snapshot() {
    var all = new ArrayList<Activity>(stack.size());
    for (int i = stack.size() - 1; i >= 0; --i) all.add(stack.get(i).current);
    return all;
  }
  boolean isEmpty() { return stack.isEmpty(); }
  synchronized void clear() {
    for (Entry record : stack) record.clear();
    stack.clear();
  }

  // Like ActivityStarter, move the whole target (including a fragment's
  // identity) on a forwarded launch. Only the final recipient can reply.
  synchronized Target target(Activity caller, String who, int request, int flags) {
    if (caller == null) return null;
    Entry source = entry(caller);
    if (source == null) return null;
    if ((flags & Intent.FLAG_ACTIVITY_FORWARD_RESULT) != 0) {
      Target target = source.target;
      source.target = null;
      return target;
    }
    return request < 0 ? null : new Target(source, who, request);
  }
  void cancel(Target target) {
    // ActivityRecord.finishIfSubActivity matches all three fields. Collect
    // every match before finishing any of them, from the top down.
    var matches = new ArrayList<Activity>();
    synchronized (this) {
      for (int i = stack.size() - 1; i >= 0; --i) {
        Entry record = stack.get(i);
        if (target.equals(record.target)) matches.add(record.current);
      }
    }
    for (Activity activity : matches) Components.cancel(activity);
  }
  synchronized ComponentName callingActivity(Activity activity) {
    Entry record = entry(activity);
    if (record == null || record.target == null) return null;
    Entry caller = record.target.caller;
    return caller.current == null ? null : caller.component;
  }

  private static void enqueue(Target target, int code, Intent data) {
    if (target == null) return;
    Entry recipient = target.caller;
    if (recipient.current == null || recipient.current.isFinishing()) return;
    if (recipient.results == null) recipient.results = new ArrayDeque<>(1);
    recipient.results.addLast(new Result(target.who, target.request, code, data));
  }
  private static void resume(Entry record) {
    Activity activity = record.current;
    // ActivityThread.performResumeActivity delivers results after start
    // and instance-state restoration, immediately before resume.
    while (record.results != null && !activity.isFinishing()) {
      Result result = record.results.removeFirst();
      if (record.results.isEmpty()) record.results = null;
      Components.result(activity, result.who, result.request, result.code, result.data);
    }
    if (!activity.isFinishing()) Components.resume(activity);
  }

  Activity start(Intent intent, ActivityInfo info, Target target)
      throws ReflectiveOperationException {
    Activity next = Components.createActivity(intent, info, null);
    Entry previous = stack.isEmpty() ? null : stack.getLast();
    if (previous != null) Components.pause(previous.current);
    // ActivityStarter cancels requests for a new task. Even in our one
    // hosted task, the new activity must not inherit a result target.
    if (target != null && (intent.getFlags() & Intent.FLAG_ACTIVITY_NEW_TASK) != 0) {
      enqueue(target, Activity.RESULT_CANCELED, null);
      target = null;
    }
    Entry record = new Entry(next, intent, info, target);
    // A worker may ask about the caller or issue another launch. Publish
    // a coherent entry, but never hold the task lock across app callbacks.
    synchronized (this) { stack.add(record); }
    try {
      launch(record, null, previous != null);
      if (!next.isFinishing()) reconcile(true, previous);
    } catch (RuntimeException | Error failure) {
      if (AppMain.isThreadExit(failure)) throw failure;
      synchronized (this) {
        stack.remove(record);
        record.clear();
      }
      try { next.finish(); }
      catch (RuntimeException | Error cleanup) { failure.addSuppressed(cleanup); }
      if (previous != null) reconcile(true, null);
      throw failure;
    }
    return next;
  }

  boolean finished(Activity activity, int code, Intent data, boolean shuttingDown) {
    int i = index(activity);
    if (i < 0) return false;
    Target target;
    synchronized (this) {
      Entry record = stack.remove(i);
      target = record.target;
      record.clear();
    }
    if (!shuttingDown) enqueue(target, code, data);
    if (!shuttingDown && !stack.isEmpty()) reconcile(i == stack.size(), null);
    return true;
  }

  void recreate(Activity old) throws ReflectiveOperationException {
    Entry record = entry(old);
    if (record == null || old.isFinishing()) return;
    Bundle state = new Bundle();
    Intent current = old.getIntent();
    Object retained = Components.retain(old, state);
    if (old.isFinishing()) return;
    // The application can change its current intent, including the
    // component. Relaunch the original component with the current intent.
    Intent original = new Intent(record.intent).setComponent(record.component);
    Activity next = Components.createActivity(original, record.info, retained);
    if (current != null) next.setIntent(current);
    synchronized (this) { record.current = next; }
    launch(record, state, stack.getFirst() != record);
    if (next.isFinishing()) return;
    if (record.stopped) Components.stop(next);
    else reconcile(stack.getLast() == record, record);
  }

  private static void launch(Entry record, Bundle state, boolean hasBelow) {
    // The manifest and a style selected by onCreate can each make a
    // window translucent. The first activity has nothing to cover.
    Activity activity = record.current;
    boolean opaque = hasBelow && (record.info.theme == 0 || opaqueTheme(activity));
    Components.launch(activity, state);
    record.covers = opaque && !activity.isFinishing() && opaqueTheme(activity);
  }
  private static final int[] WINDOW = {android.R.attr.windowIsFloating,
      android.R.attr.windowIsTranslucent, android.R.attr.windowNoDisplay};
  private static boolean opaqueTheme(Activity activity) {
    // ActivityInfo.isTranslucentOrFloating. Resolve just these attributes
    // without copying all of a classic application's theme into a TypedArray.
    var theme = activity.getTheme();
    var value = new android.util.TypedValue();
    for (int attr : WINDOW)
      if (theme.resolveAttribute(attr, value, true) && value.data != 0) return false;
    return true;
  }

  void visibilityChanged(Activity activity) {
    Entry record = entry(activity);
    if (record != null && !record.stopped) reconcile(false, null);
  }

  // A translucent top can reveal a previously covered window when a
  // middle activity finishes. Only the top gets results, resume and focus.
  // Everything below the first already-stopped activity is stopped too.
  private void reconcile(boolean activate, Entry paused) {
    boolean visible = true;
    for (int i = stack.size() - 1; i >= 0; --i) {
      Entry record = stack.get(i);
      Activity activity = record.current;
      if (activity.isFinishing()) {
        if (i == stack.size() - 1) return;
        continue;
      }
      if (!visible) {
        if (record.stopped) break;
        record.stopped = true;
        Components.stop(activity);
        continue;
      }
      boolean restart = record.stopped;
      if (restart) {
        record.stopped = false;
        Components.restart(activity);
      }
      if (i == stack.size() - 1) {
        if (activate) resume(record);
      } else if (restart || record == paused) {
        Components.showPaused(activity);
      }
      if (activity.isFinishing() && i == stack.size() - 1) return;
      visible = !record.covers || activity.isFinishing() || !Components.visible(activity);
    }
  }
}
