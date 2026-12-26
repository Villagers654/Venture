// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.testgame.splash;

import android.app.Activity;
import android.app.Application;
import android.app.NativeActivity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.util.Log;

/** A game that opens its native renderer from a short-lived Java activity. */
public final class Splash extends Activity {
    public static final class Startup extends Application {
        @Override protected void attachBaseContext(Context base) {
            super.attachBaseContext(base);
            // This runs before any provider can mount another resource table.
            if (!"Venture splash test".equals(base.getString(R.string.title)))
                throw new AssertionError("Missing title during application startup");
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            ActivityInfo info = getPackageManager().getActivityInfo(getComponentName(), PackageManager.GET_META_DATA);
            if (info.theme != R.style.SplashTheme || info.metaData == null ||
                info.metaData.getInt("title_id") != R.string.title ||
                !getString(R.string.title).equals(info.metaData.getString("title_value")))
                throw new AssertionError("Missing game theme or metadata");
            if (getResources().getIdentifier("title", "string", getPackageName()) != R.string.title)
                throw new AssertionError("Installed resource ID changed");
            // Android assigns a separate ID to each package name. Resolve
            // the value for the original namespace as a game would.
            String original = Splash.class.getPackage().getName();
            int byName = getResources().getIdentifier("title", "string", original);
            if (byName == 0 || !getString(R.string.title).equals(getString(byName)))
                throw new AssertionError("Missing original title");
            Log.i("VentureTestGame", "startup resources and metadata loaded");
            startActivity(new Intent(this, NativeActivity.class));
            finish();
        } catch (PackageManager.NameNotFoundException e) {
            throw new AssertionError(e);
        }
    }
}
