// SPDX-License-Identifier: GPL-3.0-or-later
// The Android browser or PicoSignInActivity returns Meta's callback to
// the waiting sign-in, which verifies it against the pending challenge.
#include <jni.h>

#include "common/platform/android/jni.h"
#include "launcher/platform/android/sign_in.h"

using namespace venture;

extern "C" {
JNIEXPORT jboolean JNICALL Java_org_venture_1emu_venture_Native_signInLink(JNIEnv* env, jclass, jstring url) {
  return launcher::android_sign_in::pending.offer(android::utf8(env, url));
}
}
