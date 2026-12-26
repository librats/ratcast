package ratcast.engine;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import java.util.ArrayList;
import java.util.List;

/**
 * A call as the system is told of it, made and left by the engine's
 * enter_call() (engine/src/android/in_call.cpp; ratcast/engine/in_call.h):
 * the audio mode a call's, its sound routed to the output chosen, or to a
 * headset or else the loudspeaker as headsets come and go, audio focus held,
 * and CallService keeping the process in the foreground. outputs() are those
 * to choose from, choose() the choice (engine/src/android/call_route.cpp).
 * Any thread.
 */
public final class InCall {
    private static final String TAG = "ratcast";

    /** Where a call's sound goes with no output chosen: the first of these there is. */
    private static final int[] ROUTES = {
        AudioDeviceInfo.TYPE_BLUETOOTH_SCO,
        AudioDeviceInfo.TYPE_BLE_HEADSET,
        AudioDeviceInfo.TYPE_HEARING_AID,
        AudioDeviceInfo.TYPE_USB_HEADSET,
        AudioDeviceInfo.TYPE_WIRED_HEADSET,
        AudioDeviceInfo.TYPE_WIRED_HEADPHONES,
        AudioDeviceInfo.TYPE_USB_DEVICE,
        AudioDeviceInfo.TYPE_BUILTIN_SPEAKER,
    };

    /** The output chosen, an id of outputs(); "" for none. Guarded by the class. */
    private static String chosen = "";
    /** The call on, or null. Guarded by the class. */
    private static InCall current;

    private final Context context;
    private final AudioManager audio;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final int mode;
    private final AudioFocusRequest focus;
    private final AudioDeviceCallback devices = new AudioDeviceCallback() {
        @Override
        public void onAudioDevicesAdded(AudioDeviceInfo[] added) {
            route();
        }

        @Override
        public void onAudioDevicesRemoved(AudioDeviceInfo[] removed) {
            route();
        }
    };

    public InCall(Context context) {
        this.context = context.getApplicationContext();
        audio = this.context.getSystemService(AudioManager.class);
        mode = audio.getMode();
        audio.setMode(AudioManager.MODE_IN_COMMUNICATION);
        focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                        .build())
                .setOnAudioFocusChangeListener(
                        change -> Log.i(TAG, "audio focus " + change), main)
                .build();
        audio.requestAudioFocus(focus);
        synchronized (InCall.class) {
            current = this;
        }
        // Called at once with the devices there are, and as they change.
        audio.registerAudioDeviceCallback(devices, main);
        update();
    }

    /** CallService held for the call, or told again what it does. */
    public void update() {
        CallService.hold(context, CallService.CALL, 0);
    }

    @SuppressWarnings("deprecation")  // setSpeakerphoneOn(), before Android 12
    public void leave() {
        CallService.release(context, CallService.CALL);
        audio.unregisterAudioDeviceCallback(devices);
        // Under the lock: a route() under way on the main thread is over, and
        // one still to come finds the call left.
        synchronized (InCall.class) {
            if (current == this) current = null;
            if (Build.VERSION.SDK_INT >= 31) audio.clearCommunicationDevice();
            else audio.setSpeakerphoneOn(false);
        }
        audio.abandonAudioFocusRequest(focus);
        audio.setMode(mode);
    }

    /**
     * The outputs a call's sound can go to now, three strings each: an id
     * that lasts from one run to the next, its kind (kind()) and the name the
     * system has for it, "" where it has none of its own.
     */
    public static String[] outputs(Context context) {
        AudioManager audio = context.getSystemService(AudioManager.class);
        List<String> ids = new ArrayList<>();
        List<String> listed = new ArrayList<>();
        for (AudioDeviceInfo device : available(audio)) {
            String id = id(device);
            if (id.isEmpty() || ids.contains(id)) continue;
            ids.add(id);
            listed.add(id);
            listed.add(kind(device));
            listed.add(name(device));
        }
        return listed.toArray(new String[0]);
    }

    /**
     * The sound of the call on, and of those to come, to the output of this
     * id; "", or while it is not there, to the first of ROUTES.
     */
    public static void choose(String id) {
        synchronized (InCall.class) {
            if (chosen.equals(id)) return;
            chosen = id;
            if (current != null) current.main.post(current::route);
        }
    }

    /** The call's sound to the output chosen, or the first of ROUTES there is. */
    @SuppressWarnings("deprecation")  // setSpeakerphoneOn(), before Android 12
    private void route() {
        synchronized (InCall.class) {
            if (current != this) return;
            List<AudioDeviceInfo> there = available(audio);
            AudioDeviceInfo to = null;
            for (AudioDeviceInfo device : there) {
                if (!chosen.isEmpty() && id(device).equals(chosen)) {
                    to = device;
                    break;
                }
            }
            for (int i = 0; to == null && i < ROUTES.length; ++i) {
                for (AudioDeviceInfo device : there) {
                    if (device.getType() == ROUTES[i]) {
                        to = device;
                        break;
                    }
                }
            }
            if (to == null) return;
            if (Build.VERSION.SDK_INT < 31) {
                // The loudspeaker, or what the system prefers to it.
                audio.setSpeakerphoneOn(to.getType() == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER);
                return;
            }
            if (to.equals(audio.getCommunicationDevice())) return;
            boolean taken = audio.setCommunicationDevice(to);
            Log.i(TAG, "the call's sound to " + id(to) + " (" + to.getType() + ")"
                    + (taken ? "" : ": refused"));
        }
    }

    /**
     * What a call's sound can be sent to. Before Android 12 there is only the
     * loudspeaker or not: what is plugged in, or else the earpiece
     * (Bluetooth's headsets would need SCO started, left to the system).
     */
    private static List<AudioDeviceInfo> available(AudioManager audio) {
        if (Build.VERSION.SDK_INT >= 31) return audio.getAvailableCommunicationDevices();
        List<AudioDeviceInfo> there = new ArrayList<>();
        AudioDeviceInfo earpiece = null;
        boolean plugged = false;
        for (AudioDeviceInfo device : audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS)) {
            switch (device.getType()) {
                case AudioDeviceInfo.TYPE_WIRED_HEADSET:
                case AudioDeviceInfo.TYPE_WIRED_HEADPHONES:
                case AudioDeviceInfo.TYPE_USB_HEADSET:
                    plugged = true;
                    there.add(device);
                    break;
                case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER:
                    there.add(device);
                    break;
                case AudioDeviceInfo.TYPE_BUILTIN_EARPIECE:
                    earpiece = device;
                    break;
                default:
                    break;
            }
        }
        if (earpiece != null && !plugged) there.add(earpiece);
        return there;
    }

    /** What the device is, as call_route.cpp reads it; "" for what no call uses. */
    private static String kind(AudioDeviceInfo device) {
        switch (device.getType()) {
            case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER:
                return "speaker";
            case AudioDeviceInfo.TYPE_BUILTIN_EARPIECE:
                return "earpiece";
            case AudioDeviceInfo.TYPE_WIRED_HEADSET:
            case AudioDeviceInfo.TYPE_WIRED_HEADPHONES:
                return "wired";
            case AudioDeviceInfo.TYPE_USB_HEADSET:
            case AudioDeviceInfo.TYPE_USB_DEVICE:
                return "usb";
            case AudioDeviceInfo.TYPE_BLUETOOTH_SCO:
            case AudioDeviceInfo.TYPE_BLE_HEADSET:
            case AudioDeviceInfo.TYPE_BLE_SPEAKER:
            case AudioDeviceInfo.TYPE_HEARING_AID:
                return "bluetooth";
            default:
                return "";
        }
    }

    /**
     * The device's own name. The system gives the phone's for what is built
     * in, and for a Bluetooth headset too without BLUETOOTH_CONNECT: "" then.
     */
    private static String name(AudioDeviceInfo device) {
        String name = String.valueOf(device.getProductName()).trim();
        return name.equals(Build.MODEL) || name.equals("null") ? "" : name;
    }

    /** Its kind and name: AudioDeviceInfo's own id changes each time it comes. */
    private static String id(AudioDeviceInfo device) {
        String kind = kind(device);
        String name = name(device);
        return kind.isEmpty() || name.isEmpty() ? kind : kind + ":" + name;
    }
}
