// SPDX-License-Identifier: GPL-3.0-or-later
package org.venture_emu.venture;

import android.app.Activity;
import android.app.Dialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Bundle;
import android.os.Message;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.webkit.ConsoleMessage;
import android.webkit.CookieManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.LinearLayout;

/** Meta owns the sign-in pages. Only a return matched to the pending native
 * challenge can finish the flow, including returns sent from a login frame. */
public final class PicoSignInActivity extends Activity {
    private WebView page, child;
    private Dialog popup;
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
            page = loginView();
            layout.addView(page, new LinearLayout.LayoutParams(-1, 0, 1));
            setContentView(layout);
            page.loadUrl(start.toString());
        } catch (RuntimeException unavailable) {
            openBrowser();
        }
    }

    private WebView loginView() {
        WebView view = new WebView(this);
        // Meta, Facebook and Instagram are separate sites. Enable cross-site
        // cookies only on these sign-in views, never for the app as a whole.
        CookieManager.getInstance().setAcceptThirdPartyCookies(view, true);
        WebSettings settings = view.getSettings();
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        settings.setGeolocationEnabled(false);
        settings.setDomStorageEnabled(true);
        settings.setJavaScriptEnabled(true);
        settings.setUseWideViewPort(true);
        settings.setLoadWithOverviewMode(true);
        settings.setSupportMultipleWindows(true);
        settings.setJavaScriptCanOpenWindowsAutomatically(true);
        view.setWebChromeClient(windows);
        view.setWebViewClient(navigation);
        return view;
    }

    private boolean active(WebView view) {
        return !finished && !isFinishing() && (view == page || view == child);
    }

    private boolean intercept(WebView view, String url, boolean mainFrame) {
        if (!active(view)) return true;
        boolean newPopup = view == child && !popup.isShowing();
        SignInOrigin.Navigation action = SignInOrigin.navigation(url, mainFrame, newPopup);
        if (action == SignInOrigin.Navigation.LOAD) return false;
        if (action == SignInOrigin.Navigation.CHECK_RETURN && SignIn.deliver(url)) {
            finished = true;
            finish();
        } else if (newPopup && mainFrame) {
            discardHiddenPopup(view);
        }
        return true;
    }

    private final WebViewClient navigation = new WebViewClient() {
        @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
            return intercept(view, request.getUrl().toString(), request.isForMainFrame());
        }

        @Override public void onPageStarted(WebView view, String url, Bitmap icon) {
            // Programmatic loads and some redirects skip shouldOverrideUrlLoading.
            if (active(view) && intercept(view, url, true)) view.stopLoading();
        }

        @Override public void onReceivedError(WebView view, WebResourceRequest request, WebResourceError error) {
            if (error.getErrorCode() == ERROR_UNSUPPORTED_SCHEME)
                intercept(view, request.getUrl().toString(), request.isForMainFrame());
            else if (active(view) && request.isForMainFrame()) {
                Log.w("Venture", "PICO sign-in page failed to load (WebView error " + error.getErrorCode() + ")");
                if (view == child) discardHiddenPopup(view);
            }
        }

        @Override public void doUpdateVisitedHistory(WebView view, String url, boolean reload) {
            // Chromium reports the committed navigation here. Waiting for a
            // visual commit can stall a child that isn't on screen yet.
            if (intercept(view, url, true) || view != child || "about:blank".equals(url)) return;
            popup.setTitle(Uri.parse(url).getHost());
            if (popup.isShowing()) return;
            popup.show();
            popup.getWindow().setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        }

        @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
            if (view == child) closePopup();
            else if (view == page) {
                Log.w("Venture", "PICO sign-in renderer stopped. Opening browser sign-in.");
                destroyPage();
                openBrowser();
            }
            return true;
        }
    };

    private final WebChromeClient windows = new WebChromeClient() {
        @Override public boolean onCreateWindow(WebView view, boolean dialog, boolean gesture, Message result) {
            if (!active(view) || view != page) return false;
            if (child != null) {
                // A user retry can replace an abandoned blank window.
                if (!gesture || popup.isShowing()) return false;
                closePopup();
            }
            // Keep the original page and window.opener alive for the provider.
            // A delayed return can also target a new window. Both views use
            // the same navigation checks and only one child can exist.
            try {
                child = loginView();
                popup = new Dialog(PicoSignInActivity.this);
                popup.getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
                popup.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
                popup.setContentView(child);
                popup.setOnDismissListener(new DialogInterface.OnDismissListener() {
                    @Override public void onDismiss(DialogInterface window) {
                        if (window == popup) closePopup();
                    }
                });
            } catch (RuntimeException unavailable) {
                closePopup();
                return false;
            }
            ((WebView.WebViewTransport) result.obj).setWebView(child);
            result.sendToTarget();
            return true;
        }

        @Override public void onCloseWindow(WebView view) {
            if (view == child) closePopup();
        }

        @Override public boolean onConsoleMessage(ConsoleMessage message) {
            return true; // Provider console messages can contain private URLs.
        }
    };

    private void openBrowser() {
        if (finished || isFinishing()) return;
        finished = true;
        try {
            SignIn.openBrowser(this, new Intent(Intent.ACTION_VIEW, start));
        } catch (android.content.ActivityNotFoundException | SecurityException unavailable) {
            // The launcher still offers manual sign-in.
            finish();
        }
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        if (SignIn.onResult(request, result, data)) finish();
        else super.onActivityResult(request, result, data);
    }

    private static void destroy(WebView view) {
        if (view.getParent() instanceof ViewGroup) ((ViewGroup) view.getParent()).removeView(view);
        view.destroy();
    }

    private void discardHiddenPopup(final WebView view) {
        // A rejected navigation mustn't leave an invisible child blocking
        // the next attempt. Destroy it after WebView's callback returns.
        page.post(new Runnable() {
            @Override public void run() {
                if (view == child && !popup.isShowing()) closePopup();
            }
        });
    }

    private void closePopup() {
        if (popup != null) {
            popup.setOnDismissListener(null);
            popup.dismiss();
            popup = null;
        }
        if (child != null) {
            WebView view = child;
            child = null;
            destroy(view);
        }
    }

    private void destroyPage() {
        closePopup();
        if (page != null) {
            destroy(page);
            page = null;
        }
    }

    @Override protected void onDestroy() {
        destroyPage();
        super.onDestroy();
    }
}
