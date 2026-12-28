// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

public final class PlayerExitsTest {
    public static void main(String[] args) throws Exception {
        PlayerExits exits = new PlayerExits();
        assert exits.reason("unplayed", null) == null;
        FutureTask<String> first = new FutureTask<>(() -> "native crash");
        exits.launched("first", first);
        assert !first.isDone();
        assert exits.reason("first", null) == null;
        exits.onVisible();
        first.get(5, TimeUnit.SECONDS);
        CountDownLatch release = new CountDownLatch(1);
        FutureTask<String> late = new FutureTask<>(() -> {
            release.await(5, TimeUnit.SECONDS);
            return "previous exit";
        });
        exits.launched("second", late);
        exits.onVisible();
        assert exits.reason("second", null) == null;
        assert "native crash".equals(exits.reason("first", null));

        // Relaunch while Android is still answering the previous query.
        FutureTask<String> current = new FutureTask<>(() -> "low memory");
        exits.launched("second", current);
        release.countDown();
        late.get(5, TimeUnit.SECONDS);
        assert exits.reason("second", null) == null;
        exits.onVisible();
        current.get(5, TimeUnit.SECONDS);
        assert "low memory".equals(exits.reason("second", null));
        assert "native crash".equals(exits.reason("first", null));

        FutureTask<String> unavailable = new FutureTask<>(() -> null);
        exits.launched("first", unavailable);
        exits.onVisible();
        unavailable.get(5, TimeUnit.SECONDS);
        assert exits.reason("first", null) == null;
        assert "Java crash".equals(exits.reason("first", new FutureTask<>(() -> "Java crash")));
        assert new PlayerExits().reason("first", null) == null;

        // A selected report can race the lookup started by onResume. Keep
        // waiting off the other titles and never start a second binder call.
        CountDownLatch ready = new CountDownLatch(1);
        FutureTask<String> slow = new FutureTask<>(() -> {
            ready.await(10, TimeUnit.SECONDS);
            return "native crash (SIGSEGV)";
        });
        exits.launched("slow", slow);
        exits.onVisible();
        FutureTask<String> duplicate = new FutureTask<>(() -> "duplicate");
        try {
            assert exits.reason("slow", null) == null;
            assert "Android history still pending".equals(exits.reason("slow", duplicate));
            assert !duplicate.isDone();
        } finally {
            ready.countDown();
        }
        slow.get(5, TimeUnit.SECONDS);
        assert "native crash (SIGSEGV)".equals(exits.reason("slow", null));

        // After a cold start the report itself starts the lookup. A timeout
        // must not discard a result that arrives before the next report.
        CountDownLatch finish = new CountDownLatch(1);
        FutureTask<String> restarted = new FutureTask<>(() -> {
            finish.await(10, TimeUnit.SECONDS);
            return "native crash (SIGABRT)";
        });
        try {
            assert "Android history still pending".equals(exits.reason("cold", restarted));
            assert !restarted.isCancelled();
        } finally {
            finish.countDown();
        }
        restarted.get(5, TimeUnit.SECONDS);
        assert "native crash (SIGABRT)".equals(exits.reason("cold", null));
        exits.launched("cold", new FutureTask<>(() -> "updated"));
        assert exits.reason("cold", null) == null;
        assert "updated".equals(exits.reason("cold", duplicate));
        assert !duplicate.isDone();

        // A relaunch during the bounded wait invalidates the old report too.
        CountDownLatch reading = new CountDownLatch(1), resume = new CountDownLatch(1);
        FutureTask<String> previous = new FutureTask<>(() -> {
            reading.countDown();
            resume.await(5, TimeUnit.SECONDS);
            return "previous launch";
        });
        FutureTask<String> report = new FutureTask<>(() -> exits.reason("race", previous));
        new Thread(report).start();
        assert reading.await(5, TimeUnit.SECONDS);
        exits.launched("race", new FutureTask<>(() -> "new launch"));
        resume.countDown();
        assert report.get(5, TimeUnit.SECONDS) == null;
        assert "new launch".equals(exits.reason("race", duplicate));
    }
}
