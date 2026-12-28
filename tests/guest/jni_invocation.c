// Freestanding guest fixture: JNI invocation ABI from jni.h, on both ARM ABIs.
// No host JNI table or host function pointer may be returned to this code.
typedef int jint;
struct Invoke;
typedef const struct Invoke* JavaVM;
struct Invoke {
  void *reserved0, *reserved1, *reserved2;
  jint (*destroy)(JavaVM*);
  jint (*attach)(JavaVM*, void**, void*);
  jint (*detach)(JavaVM*);
  jint (*get_env)(JavaVM*, void**, jint);
  jint (*attach_daemon)(JavaVM*, void**, void*);
};
extern void* dlopen(const char*, int);
extern int dlclose(void*);
extern void* dlsym(void*, const char*);
extern char* dlerror(void);
#define REQUIRE(value, code) do { if (!(value)) return code; } while (0)
int vtest_jni_invocation(void) {
#if __SIZEOF_POINTER__ == 4
  void* scope = (void*)-1; // bionic ARM RTLD_DEFAULT
#else
  void* scope = (void*)0;
#endif
  jint (*enumerate)(JavaVM**, jint, jint*) = dlsym(scope, "JNI_GetCreatedJavaVMs");
  void* (*get_namespace)(const char*) = dlsym(scope, "android_get_exported_namespace");
  REQUIRE(enumerate && get_namespace, 1);
  // OVR Metrics Tool discovers the VM through a libandroid handle (#237).
  void* android = dlopen("libandroid.so", 1);
  REQUIRE(android, 19);
  REQUIRE(dlsym(android, "JNI_GetCreatedJavaVMs") == (void*)enumerate, 20);
  REQUIRE(dlclose(android) == 0, 21);
  JavaVM* vms[2] = {(JavaVM*)0x11111111, (JavaVM*)0x22222222};
  struct { jint before, count, after; } counts = {17, -1, 23};
  REQUIRE(enumerate(vms, 0, &counts.count) == 0, 2);
  REQUIRE(counts.count == 1 && counts.before == 17 && counts.after == 23, 3);
  REQUIRE(vms[0] == (JavaVM*)0x11111111 && vms[1] == (JavaVM*)0x22222222, 4);
  REQUIRE(enumerate(vms, 1, &counts.count) == 0, 5);
  REQUIRE(counts.count == 1 && vms[0] && vms[1] == (JavaVM*)0x22222222, 6);
  JavaVM* vm = vms[0];
  REQUIRE(enumerate(vms, 1, (jint*)0) == 0 && vms[0] == vm, 7);
  struct { void* env; void* guard; } out = {(void*)1, (void*)0x33333333};
  jint initial = (*vm)->get_env(vm, &out.env, 0x00010006);
  REQUIRE(initial == 0 || initial == -2, 8);
  REQUIRE((initial == 0) == (out.env != 0), 9);
  REQUIRE((*vm)->attach(vm, &out.env, (void*)0) == 0 && out.env, 10);
  void* attached = out.env;
  REQUIRE((*vm)->get_env(vm, &out.env, 0x00010006) == 0 && out.env == attached, 11);
  REQUIRE(out.guard == (void*)0x33333333, 12);
  if (initial == -2) REQUIRE((*vm)->detach(vm) == 0, 13);
  dlerror();
  REQUIRE(!get_namespace((const char*)0), 14);
  REQUIRE(!get_namespace(""), 15);
  REQUIRE(!get_namespace("default") && !get_namespace("vtest_absent_namespace"), 16);
  REQUIRE(!dlerror(), 17);
  dlsym(scope, "vtest_absent_symbol");
  get_namespace("vtest_absent_namespace");
  REQUIRE(dlerror() != 0, 18); // namespace lookup must preserve pending dlerror
  return 0;
}

// Use the standard JNIEnv function indices without a sysroot or host JNI
// types. All the references and method IDs here belong to the guest ABI.
typedef void* const* JniEnv;
int vtest_jni_calls(JniEnv* env, unsigned mode, unsigned iterations) {
  void (*release)(JniEnv*, void*) = (*env)[23];
  unsigned char (*same)(JniEnv*, void*, void*) = (*env)[24];
  void* (*class_of)(JniEnv*, void*) = (*env)[31];
  void* (*method)(JniEnv*, void*, const char*, const char*) = (*env)[33];
  void* (*object_call)(JniEnv*, void*, void*, const void*) = (*env)[36];
  int (*int_call)(JniEnv*, void*, void*, const void*) = (*env)[51];
  int (*length)(JniEnv*, void*) = (*env)[164];
  void* (*new_string)(JniEnv*, const char*) = (*env)[167];
  void* value = new_string(env, "Venture");
  REQUIRE(value, 1);
  void* cls = class_of(env, value);
  REQUIRE(cls, 2);
  void* size = method(env, cls, "length", "()I");
  REQUIRE(size, 3);
  void* text = method(env, cls, "toString", "()Ljava/lang/String;");
  REQUIRE(text, 4);
  void* index = method(env, cls, "indexOf", "(I)I");
  REQUIRE(index, 9);
  void* (*static_field)(JniEnv*, void*, const char*, const char*) = (*env)[144];
  void* number = 0;
  void* maximum = 0;
  if (mode == 5) {
    void* (*find)(JniEnv*, const char*) = (*env)[6];
    int (*get_int)(JniEnv*, void*, void*) = (*env)[150];
    number = find(env, "java/lang/Integer");
    REQUIRE(number, 12);
    maximum = static_field(env, number, "MAX_VALUE", "I");
    REQUIRE(maximum && get_int(env, number, maximum) == 2147483647, 13);
  }
  union { jint i; long long j; } argument = {.i = 't'};
  for (unsigned i = 0; i < iterations; ++i) {
    if (mode == 0) {
      REQUIRE(length(env, value) == 7, 5);
    } else if (mode == 1) {
      REQUIRE(int_call(env, value, size, 0) == 7, 6);
    } else if (mode == 2) {
      void* result = object_call(env, value, text, 0);
      REQUIRE(result, 7);
      if (i == 0) REQUIRE(same(env, value, result), 8);
      release(env, result);
    } else if (mode == 3) {
      REQUIRE(int_call(env, value, index, &argument) == 3, 10);
    } else if (mode == 4) {
      REQUIRE(method(env, cls, "length", "()I") == size, 11);
    } else {
      REQUIRE(static_field(env, number, "MAX_VALUE", "I") == maximum, 14);
    }
  }
  if (number) release(env, number);
  release(env, cls);
  release(env, value);
  return 0;
}

// Push and pop real guest frames. Delete one local early and transfer
// another to the parent to exercise both explicit and implicit retirement.
int vtest_jni_frames(JniEnv* env, unsigned locals, unsigned iterations) {
  int (*push)(JniEnv*, int) = (*env)[19];
  void* (*pop)(JniEnv*, void*) = (*env)[20];
  void (*release)(JniEnv*, void*) = (*env)[23];
  unsigned char (*same)(JniEnv*, void*, void*) = (*env)[24];
  void* (*local)(JniEnv*, void*) = (*env)[25];
  void* (*new_string)(JniEnv*, const char*) = (*env)[167];
  void* value = new_string(env, "Venture");
  REQUIRE(value, 1);
  REQUIRE(locals == 0 || locals == 4, 6);
  for (unsigned i = 0; i < iterations; ++i) {
    REQUIRE(push(env, 8) == 0, 2);
    void* last = 0;
    for (unsigned j = 0; j < locals; ++j) {
      last = local(env, value);
      REQUIRE(last, 3);
      if (j == 1) release(env, last);
    }
    void* result = pop(env, last);
    if (locals) {
      REQUIRE(result && same(env, value, result), 4);
      release(env, result);
    } else {
      REQUIRE(!result, 5);
    }
  }
  release(env, value);
  return 0;
}

// Exercise copied string and array buffers across the ARM32 guest boundary.
// Zero and one select the string cases. Larger arguments are jint counts.
int vtest_jni_copies(JniEnv* env, unsigned n, unsigned iterations) {
  void (*release)(JniEnv*, void*) = (*env)[23];
  const unsigned short* (*wide)(JniEnv*, void*, unsigned char*) = (*env)[165];
  void (*release_wide)(JniEnv*, void*, const unsigned short*) = (*env)[166];
  void* (*new_string)(JniEnv*, const char*) = (*env)[167];
  const char* (*utf)(JniEnv*, void*, unsigned char*) = (*env)[169];
  void (*release_utf)(JniEnv*, void*, const char*) = (*env)[170];
  void* (*ints)(JniEnv*, jint) = (*env)[179];
  jint* (*get)(JniEnv*, void*, unsigned char*) = (*env)[187];
  void (*put)(JniEnv*, void*, jint*, jint) = (*env)[195];
  void* value = n < 2 ? new_string(env, "Venture") : ints(env, n);
  REQUIRE(value, 1);
  for (unsigned i = 0; i < iterations; ++i) {
    unsigned char copy = 0;
    if (n == 0) {
      const char* s = utf(env, value, &copy);
      REQUIRE(copy && s && s[0] == 'V' && s[6] == 'e' && !s[7], 2);
      release_utf(env, value, s);
    } else if (n == 1) {
      const unsigned short* s = wide(env, value, &copy);
      REQUIRE(copy && s && s[0] == 'V' && s[6] == 'e', 3);
      release_wide(env, value, s);
    } else {
      jint* a = get(env, value, &copy);
      REQUIRE(copy && a && a[0] == (jint)i && a[n - 1] == -(jint)i, 4);
      a[0] = (jint)i + 1;
      a[n - 1] = -(jint)i - 1;
      put(env, value, a, 0);
    }
  }
  release(env, value);
  return 0;
}
