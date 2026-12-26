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
    }
}
