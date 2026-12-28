package android.speech;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;

/** Android speech recognition on a device with no recognition service installed. */
public class SpeechRecognizer {
  public static final String RESULTS_RECOGNITION = "results_recognition";
  public static final String CONFIDENCE_SCORES = "confidence_scores";
  public static final int ERROR_NETWORK_TIMEOUT = 1, ERROR_NETWORK = 2, ERROR_AUDIO = 3,
      ERROR_SERVER = 4, ERROR_CLIENT = 5, ERROR_SPEECH_TIMEOUT = 6, ERROR_NO_MATCH = 7,
      ERROR_RECOGNIZER_BUSY = 8, ERROR_INSUFFICIENT_PERMISSIONS = 9, ERROR_TOO_MANY_REQUESTS = 10,
      ERROR_SERVER_DISCONNECTED = 11, ERROR_LANGUAGE_NOT_SUPPORTED = 12, ERROR_LANGUAGE_UNAVAILABLE = 13;

  private RecognitionListener listener;

  private SpeechRecognizer() {}

  public static boolean isRecognitionAvailable(Context context) { return false; }
  public static boolean isOnDeviceRecognitionAvailable(Context context) { return false; }

  public static SpeechRecognizer createSpeechRecognizer(Context context) {
    return createSpeechRecognizer(context, null);
  }

  public static SpeechRecognizer createSpeechRecognizer(Context context, ComponentName serviceComponent) {
    if (context == null) throw new IllegalArgumentException("Context must not be null");
    return new SpeechRecognizer();
  }

  public static SpeechRecognizer createOnDeviceSpeechRecognizer(Context context) {
    throw new UnsupportedOperationException("On-device speech recognition is unavailable");
  }

  public void setRecognitionListener(RecognitionListener listener) { this.listener = listener; }

  public void startListening(Intent recognizerIntent) {
    if (recognizerIntent == null) throw new IllegalArgumentException("Recognizer intent must not be null");
    RecognitionListener target = listener;
    if (target == null) return;
    // Android reports ERROR_CLIENT when it cannot bind a recognition service.
    Looper main = Looper.getMainLooper();
    if (main == null) target.onError(ERROR_CLIENT);
    else new Handler(main).post(() -> {
      if (listener == target) target.onError(ERROR_CLIENT);
    });
  }

  public void stopListening() {}
  public void cancel() {}
  public void destroy() { listener = null; }
}
