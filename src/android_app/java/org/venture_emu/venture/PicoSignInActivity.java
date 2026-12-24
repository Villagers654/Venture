// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.view.View;
import android.view.WindowManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.LinearLayout;

/** Meta owns the login page. Only its final navigation goes to the native
 * sign-in flow, which checks the pending challenge before accepting it. */
public final class PicoSignInActivity extends Activity {
    private WebView page;
    private Uri start;
    private boolean finished;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        start = getIntent().getData();
        if (Native.appContext == null || start == null ||
                !start.toString().startsWith("https://auth.meta.com/native_sso/confirm?")) {
            finish();
            return;
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        try {
            LinearLayout layout = new LinearLayout(this);
            layout.setOrientation(LinearLayout.VERTICAL);
            Button browser = new Button(this);
            browser.setText(R.string.open_browser);
            browser.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) { openBrowser(); }
            });
            layout.addView(browser);
            page = new WebView(this);
            WebSettings settings = page.getSettings();
            settings.setAllowFileAccess(false);
            settings.setAllowContentAccess(false);
            settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
            settings.setDomStorageEnabled(true);
            settings.setJavaScriptEnabled(true);
            page.setWebViewClient(new WebViewClient() {
                @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                    Uri uri = request.getUrl();
                    if (!request.isForMainFrame()) return !"https".equals(uri.getScheme());
                    if (Native.isCallback(uri.toString())) {
                        if (!finished && !isFinishing()) {
                            finished = true;
                            Native.signInLink(uri.toString());
                            finish();
                        }
                        return true;
                    }
                    return !SignInOrigin.allowed(uri.toString());
                }

                @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
                    // Android also terminates the launcher if a dead renderer is
                    // left unhandled. Never reuse that WebView or its last URL.
                    if (page == view) {
                        destroyPage();
                        openBrowser();
                    }
                    return true;
                }
            });
            layout.addView(page, new LinearLayout.LayoutParams(-1, 0, 1));
            setContentView(layout);
            page.loadUrl(start.toString());
        } catch (RuntimeException unavailable) {
            openBrowser();
        }
    }

    private void openBrowser() {
        if (finished || isFinishing()) return;
        finished = true;
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, start).addCategory(Intent.CATEGORY_BROWSABLE));
        } catch (android.content.ActivityNotFoundException | SecurityException unavailable) {
            // The launcher still offers manual sign-in.
        }
        finish();
    }

    private void destroyPage() {
        if (page != null) {
            if (page.getParent() instanceof LinearLayout) ((LinearLayout) page.getParent()).removeView(page);
            page.destroy();
            page = null;
        }
    }

    @Override protected void onDestroy() {
        destroyPage();
        super.onDestroy();
    }
}
