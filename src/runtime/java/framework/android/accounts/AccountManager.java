package android.accounts;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import java.util.concurrent.TimeUnit;

/** A Quest has no system accounts and no account authenticators: every account list is
 * empty, and token or add-account requests fail as AOSP's do for a type with no
 * authenticator. Apps fall back to their own sign-in (YouTube VR's device code). */
public class AccountManager {
  public static final String KEY_ACCOUNT_NAME = "authAccount", KEY_ACCOUNT_TYPE = "accountType",
      KEY_AUTHTOKEN = "authtoken", KEY_INTENT = "intent", KEY_ERROR_CODE = "errorCode",
      KEY_ERROR_MESSAGE = "errorMessage", LOGIN_ACCOUNTS_CHANGED_ACTION = "android.accounts.LOGIN_ACCOUNTS_CHANGED";
  public static final int ERROR_CODE_BAD_ARGUMENTS = 7, ERROR_CODE_UNSUPPORTED_OPERATION = 6;
  private static final Account[] NONE = new Account[0];
  private final Context context;

  public AccountManager(Context context) { this.context = context; }
  public static AccountManager get(Context context) {
    if (context == null) throw new IllegalArgumentException("context is null");
    return (AccountManager) context.getSystemService(Context.ACCOUNT_SERVICE);
  }

  public Account[] getAccounts() { return NONE; }
  public Account[] getAccountsByType(String type) { return NONE; }
  public Account[] getAccountsByTypeForPackage(String type, String packageName) { return NONE; }
  public Account[] getAccountsAsUser(int userId) { return NONE; }
  public String peekAuthToken(Account account, String authTokenType) { return null; }
  public String getPassword(Account account) { return null; }
  public String getUserData(Account account, String key) { return null; }
  public void invalidateAuthToken(String accountType, String authToken) {}
  public void addOnAccountsUpdatedListener(OnAccountsUpdateListener listener, Handler handler, boolean updateImmediately) {
    addOnAccountsUpdatedListener(listener, handler, updateImmediately, null);
  }
  public void addOnAccountsUpdatedListener(OnAccountsUpdateListener listener, Handler handler, boolean updateImmediately, String[] accountTypes) {
    if (listener == null) throw new IllegalArgumentException("the listener is null");
    if (updateImmediately) post(handler, () -> listener.onAccountsUpdated(NONE));
  }
  public void removeOnAccountsUpdatedListener(OnAccountsUpdateListener listener) {
    if (listener == null) throw new IllegalArgumentException("listener is null");
  }

  public AccountManagerFuture<Account[]> getAccountsByTypeAndFeatures(String type, String[] features,
      AccountManagerCallback<Account[]> callback, Handler handler) {
    if (type == null) throw new IllegalArgumentException("type is null");
    return done(NONE, null, callback, handler);
  }
  public AccountManagerFuture<Boolean> hasFeatures(Account account, String[] features,
      AccountManagerCallback<Boolean> callback, Handler handler) {
    return done(null, noAuthenticator(account == null ? null : account.type), callback, handler);
  }
  public AccountManagerFuture<Bundle> getAuthToken(Account account, String authTokenType, Bundle options,
      Activity activity, AccountManagerCallback<Bundle> callback, Handler handler) {
    if (account == null) throw new IllegalArgumentException("account is null");
    return done(null, noAuthenticator(account.type), callback, handler);
  }
  public AccountManagerFuture<Bundle> getAuthToken(Account account, String authTokenType, Bundle options,
      boolean notifyAuthFailure, AccountManagerCallback<Bundle> callback, Handler handler) {
    if (account == null) throw new IllegalArgumentException("account is null");
    return done(null, noAuthenticator(account.type), callback, handler);
  }
  public AccountManagerFuture<Bundle> getAuthTokenByFeatures(String accountType, String authTokenType, String[] features,
      Activity activity, Bundle addAccountOptions, Bundle getAuthTokenOptions, AccountManagerCallback<Bundle> callback, Handler handler) {
    if (accountType == null) throw new IllegalArgumentException("account type is null");
    return done(null, noAuthenticator(accountType), callback, handler);
  }
  public AccountManagerFuture<Bundle> addAccount(String accountType, String authTokenType, String[] requiredFeatures,
      Bundle addAccountOptions, Activity activity, AccountManagerCallback<Bundle> callback, Handler handler) {
    if (accountType == null) throw new IllegalArgumentException("accountType is null");
    return done(null, noAuthenticator(accountType), callback, handler);
  }

  private static AuthenticatorException noAuthenticator(String type) {
    return new AuthenticatorException("no authenticator for account type " + type);
  }
  private void post(Handler handler, Runnable r) {
    (handler != null ? handler : new Handler(context.getMainLooper())).post(r);
  }
  private <V> AccountManagerFuture<V> done(V value, AuthenticatorException error, AccountManagerCallback<V> callback, Handler handler) {
    AccountManagerFuture<V> future = new AccountManagerFuture<>() {
      public boolean cancel(boolean mayInterruptIfRunning) { return false; }
      public boolean isCancelled() { return false; }
      public boolean isDone() { return true; }
      public V getResult() throws AuthenticatorException {
        if (error != null) throw error;
        return value;
      }
      public V getResult(long timeout, TimeUnit unit) throws AuthenticatorException { return getResult(); }
    };
    if (callback != null) post(handler, () -> callback.run(future));
    return future;
  }
}
