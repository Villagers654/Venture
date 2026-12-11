// SPDX-License-Identifier: GPL-3.0-or-later
// Meta sign-in on Android happens in the device's browser; Venture's intent
// filter receives the oculus:// address Meta's Continue button opens
// (SignIn.deliverIntent) and hands it to the waiting sign-in here.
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
