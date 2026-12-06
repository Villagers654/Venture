package horizonos.app.container;

import android.content.ComponentName;
import android.content.Intent;
import android.view.MotionEvent;
import android.view.Surface;

/**
 * Horizon OS task container: another app's activity shown in this app's panel. Venture has no
 * task container service (Context.getSystemService(TaskContainerManager.class) is null, as on an
 * OS without the feature), so none is ever made; the class exists for code that names it
 * (Meta Spatial SDK's PanelDisplayBase.dispatchEvent, Lumenoir #196).
 */
public class TaskContainer {
    TaskContainer() {}
    public boolean startActivity(Intent intent) { return false; }
    public ComponentName getTopActivity() { return null; }
    public void injectMotionEvent(MotionEvent event) {}
    public void resize(int width, int height, int densityDpi) {}
    public void setSurface(Surface surface) {}
    public void close() {}
}
