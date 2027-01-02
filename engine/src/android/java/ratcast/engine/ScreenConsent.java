package ratcast.engine;

import android.app.Activity;
import android.content.Intent;
import android.media.projection.MediaProjectionManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

/**
 * An activity of nothing but the system's dialog that asks whether the
 * screen may be shared, its answer handed to the ScreenShare asking. The
 * manifest declares it translucent, so the app stays seen behind the
 * dialog, and keeps it through a turn of the screen.
 */
public final class ScreenConsent extends Activity {
    private static final int REQUEST = 1;

    private ScreenShare share;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        share = ScreenShare.consenting(this);
        if (share == null) {
            finish();
            return;
        }
        if (saved != null) return;  // made again: the dialog is there already
        MediaProjectionManager manager = getSystemService(MediaProjectionManager.class);
        startActivityForResult(manager.createScreenCaptureIntent(), REQUEST);
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        if (request != REQUEST) return;
        if (share != null) share.answered(result, data);
        share = null;
        // Finished by a message of its own, never in here: Android 14 and
        // later may crash the process otherwise. Once the user has picked one
        // application to share rather than the whole screen, the system
        // brings the answer at once even to an activity that is started but
        // not resumed (the one picked is coming to the front), in one
        // transaction with a StartActivityItem meant to put it back as it
        // was: the answer is to resume it, the start to take it from there
        // through a stop to started again. An activity finished in
        // onActivityResult() is not resumed, so it is still started when the
        // start comes, and ActivityThread.handleStartActivity() throws
        // "Can't start activity that is not stopped" before it looks whether
        // the activity is finished. The transaction is one message of this
        // thread's, so what is posted here runs once it is over.
        new Handler(Looper.getMainLooper()).post(this::finish);
    }

    /** Asking given up: the dialog closed, nothing answered. */
    void close() {
        share = null;
        finishActivity(REQUEST);
        finish();
    }

    @Override
    protected void onDestroy() {
        // Gone unanswered (the system closed it): as refused.
        if (share != null) share.answered(RESULT_CANCELED, null);
        super.onDestroy();
    }
}
