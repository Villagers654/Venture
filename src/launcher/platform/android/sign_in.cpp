// SPDX-License-Identifier: GPL-3.0-or-later
// The Android browser or PicoSignInActivity returns Meta's callback to
// the waiting sign-in, which verifies it against the pending challenge.
#include <jni.h>

#include "common/meta/auth.h"
#include "common/paths.h"
#include "common/platform/android/jni.h"
#include "launcher/sign_in_link.h"

using namespace venture;

extern "C" {
JNIEXPORT jboolean JNICALL Java_org_venture_1emu_venture_Native_isCallback(JNIEnv* env, jclass, jstring url) {
  return meta::is_callback(android::utf8(env, url));
}
JNIEXPORT void JNICALL Java_org_venture_1emu_venture_Native_signInLink(JNIEnv* env, jclass, jstring url) {
  launcher::sign_in_link::deliver(paths::data_dir(), android::utf8(env, url));
}
}
