package android.app;

import android.content.Context;
import com.android.internal.app.IAppOpsService;
import java.lang.reflect.Proxy;
import java.util.Collections;
import java.util.List;

/**
 * AOSP's AppOpsManager over an app-ops service that allows every operation, as a
 * Quest grants a PC app's ops: checks and notes answer MODE_ALLOWED, watchers are
 * accepted and never called back, and queries list nothing. AppOpsManager's
 * constructor is package-private, hence this class's package.
 */
public final class VentureAppOps {
  private VentureAppOps() {}

  public static AppOpsManager create(Context context) {
    IAppOpsService service = (IAppOpsService) Proxy.newProxyInstance(IAppOpsService.class.getClassLoader(),
        new Class<?>[] {IAppOpsService.class}, (proxy, method, args) -> {
          Class<?> type = method.getReturnType();
          switch (method.getName()) {
            case "hashCode": return System.identityHashCode(proxy);
            case "equals": return proxy == args[0];
            case "toString": return "VentureAppOps";
            default: break;
          }
          if (type == int.class) return AppOpsManager.MODE_ALLOWED;
          if (type == long.class) return 0L;
          if (type == boolean.class) return false;
          if (type == SyncNotedAppOp.class) {
            int op = args != null && args.length > 0 && args[0] instanceof Integer code ? code : 0;
            return new SyncNotedAppOp(AppOpsManager.MODE_ALLOWED, op, null, context.getPackageName());
          }
          if (type == List.class) return Collections.emptyList();
          return null;
        });
    return new AppOpsManager(context, service);
  }
}
