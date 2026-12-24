// Venture: prepares layoutlib.jar for Venture's hosted framework (desktop only).
//
// Usage: java -cp asm.jar ProcessLayoutlib.java <layoutlib.jar or its extracted
//        directory> <out.jar> <delegates.txt> <rules.txt>...
//
// Each rules file (src/runtime/layoutlib/layoutlib-rules.txt, and the classes
// tools/layoutlib/select_sources.py takes from Venture) holds one rule per line:
//   exclude <class or package.**>  Venture supplies the class (or the package), so
//                                   layoutlib's copy is left out of the output.
//                                   Its anonymous and local classes go with it;
//                                   its member classes stay for framework code
//                                   that names one Venture's class lacks; once
//                                   Venture's jar is compiled, --prune leaves
//                                   out the ones it has.
//   native <class>                 layoutlib's build turned the class's native
//                                   methods into stubs that return 0 or null
//                                   (com.android.tools.layoutlib.create
//                                   .OverrideMethod) or into calls to a delegate;
//                                   its natives ship in libandroid_runtime all the
//                                   same. Each such method becomes a native
//                                   method again, so that library registers the
//                                   real implementation.
//   undelegate <class or package.**>
//                                  layoutlib's build moved some methods' AOSP
//                                  bodies to <name>_Original and made <name> call
//                                  a <Class>_Delegate written for Android
//                                  Studio's preview (frozen time, resources from
//                                  the IDE, edit mode). Each such method gets its
//                                  AOSP body back under its own name.
//   keep-delegate <class>.<method> a method the undelegate rule leaves alone.
//   delegate-natives <class>       the class's natives, which layoutlib's build
//                                  turned into OverrideMethod stubs, call a static
//                                  method of the same name in <class>_Delegate
//                                  instead (the instance first for an instance
//                                  method), which Venture's src/runtime/layoutlib
//                                  java implements (MessageQueue's looper).
//   delegate-native <class>.<method>
//                                  the same for one method's stubs.
//   ravenwood <class>.<method>     the method runs its Ravenwood version
//                                  (<method>$ravenwood, AOSP's host JVM runtime).
//   forward <class>.<method>:<other>
//                                  an instance method layoutlib added for the
//                                  preview returns this.<other>(same arguments),
//                                  the call AOSP makes in its place.
//   window-handle <class>          the class (android.view.Surface) also carries
//                                  a Venture native window: a long field
//                                  ventureWindow, ventureNativeWindow() and a
//                                  static ventureAdopt(long), which Venture's
//                                  natives and host services use as on the
//                                  classic framework's Surface.
// A line's text after '#' is a comment.
//
// delegates.txt lists every call into a *_Delegate class left in the output:
// Venture's own delegates (src/runtime/layoutlib/java) implement those.
import java.io.FileOutputStream;
import java.io.PrintWriter;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;
import org.objectweb.asm.AnnotationVisitor;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

public class ProcessLayoutlib {
  static final String ORIGINAL = "_Original";

  public static void main(String[] args) throws Exception {
    if (args.length == 4 && args[0].equals("--prune")) {
      prune(Path.of(args[1]), Path.of(args[2]), Path.of(args[3]));
      return;
    }
    if (args.length < 4) throw new IllegalArgumentException("layoutlib.jar out.jar delegates.txt rules.txt...");
    List<String> excluded = new ArrayList<>(), undelegated = new ArrayList<>();
    Set<String> nativized = new HashSet<>(), kept = new HashSet<>(), windowHandles = new HashSet<>(),
        delegatedNatives = new HashSet<>();
    // delegate-native and ravenwood: class -> method names
    Map<String, Set<String>> delegatedMethods = new HashMap<>(), ravenwood = new HashMap<>();
    // forward: class -> method name -> the method it returns instead
    Map<String, Map<String, String>> forwards = new HashMap<>();
    List<String> lines = new ArrayList<>();
    for (int i = 3; i < args.length; ++i) lines.addAll(Files.readAllLines(Path.of(args[i])));
    for (String raw : lines) {
      String line = raw.replaceAll("#.*", "").trim();
      if (line.isEmpty()) continue;
      String[] parts = line.split("\\s+");
      if (parts.length != 2) throw new IllegalArgumentException("bad rule: " + raw);
      String name = parts[1].replace('.', '/');
      switch (parts[0]) {
        case "exclude" -> excluded.add(name);
        case "native" -> nativized.add(name);
        case "undelegate" -> undelegated.add(name);
        case "keep-delegate" -> kept.add(name);
        case "window-handle" -> windowHandles.add(name);
        case "delegate-natives" -> delegatedNatives.add(name);
        case "delegate-native" -> delegatedMethods.computeIfAbsent(name.substring(0, name.lastIndexOf('/')), k -> new HashSet<>())
            .add(name.substring(name.lastIndexOf('/') + 1));
        case "ravenwood" -> ravenwood.computeIfAbsent(name.substring(0, name.lastIndexOf('/')), k -> new HashSet<>())
            .add(name.substring(name.lastIndexOf('/') + 1));
        case "forward" -> {
          int colon = name.indexOf(':');
          if (colon < 0) throw new IllegalArgumentException("bad rule: " + raw);
          String method = name.substring(0, colon);
          forwards.computeIfAbsent(method.substring(0, method.lastIndexOf('/')), k -> new HashMap<>())
              .put(method.substring(method.lastIndexOf('/') + 1), name.substring(colon + 1));
        }
        default -> throw new IllegalArgumentException("bad rule: " + raw);
      }
    }
    int dropped = 0, opened = 0;
    int[] restored = {0}, original = {0};
    Set<String> undelegatedMethods = new TreeSet<>();
    Set<String> seenNative = new HashSet<>();
    Set<String> delegateCalls = new TreeSet<>();
    Path temporary = Path.of(args[1] + ".tmp");
    try (Input in = Input.open(Path.of(args[0]));
         ZipOutputStream out = new ZipOutputStream(new FileOutputStream(temporary.toFile()))) {
      for (String name : in.names()) {
        if (name.startsWith("META-INF/")) continue;
        byte[] data = in.read(name);
        if (name.endsWith(".class")) {
          String cls = name.substring(0, name.length() - 6);
          if (matches(excluded, enclosingNamed(cls))) { ++dropped; continue; }
          boolean nat = nativized.contains(cls);
          if (nat) seenNative.add(cls);
          data = transform(data, cls, nat, matches(undelegated, cls), kept, restored, original, undelegatedMethods);
          String host = nestHost(data);
          if (host != null && matches(excluded, host)) { data = openNest(data); ++opened; }
          if (windowHandles.remove(cls)) data = addWindowHandle(data, cls);
          if (cls.equals("android/media/Image$Plane") || cls.equals("android/media/ImageReader$SurfaceImage$SurfacePlane") ||
              cls.equals("android/view/LayoutlibRenderer")) data = imagePlaneBuffers(data, cls);
          if (cls.equals("android/graphics/Bitmap")) data = bitmapBuffers(data);
          if (cls.equals("android/graphics/HardwareRenderer")) data = guardWindowCopy(data);
          if (cls.equals("android/graphics/BaseRecordingCanvas")) data = guardPanelFills(data);
          if (cls.equals("android/graphics/RenderNode") || cls.equals("android/graphics/RecordingCanvas") ||
              cls.equals("android/view/ThreadedRenderer")) data = panelLayers(data, cls);
          if (delegatedNatives.remove(cls)) data = delegateNatives(data, cls, null);
          Set<String> methods = delegatedMethods.remove(cls);
          if (methods != null) data = delegateNatives(data, cls, methods);
          methods = ravenwood.remove(cls);
          if (methods != null) data = useRavenwood(data, cls, methods);
          Map<String, String> forwarded = forwards.remove(cls);
          if (forwarded != null) data = forward(data, cls, forwarded);
          collectDelegateCalls(data, cls, delegateCalls);
        }
        ZipEntry copy = new ZipEntry(name);
        copy.setTime(FIXED_TIME);
        out.putNextEntry(copy);
        out.write(data);
        out.closeEntry();
      }
    }
    if (!delegatedMethods.isEmpty()) throw new IllegalStateException("delegate-native rule names a missing class: " + delegatedMethods.keySet());
    if (!ravenwood.isEmpty()) throw new IllegalStateException("ravenwood rule names a missing class: " + ravenwood.keySet());
    if (!forwards.isEmpty()) throw new IllegalStateException("forward rule names a missing class: " + forwards.keySet());
    if (!delegatedNatives.isEmpty()) throw new IllegalStateException("delegate-natives rule names a missing class: " + delegatedNatives);
    if (!windowHandles.isEmpty()) throw new IllegalStateException("window-handle rule names a missing class: " + windowHandles);
    for (String cls : nativized)
      if (!seenNative.contains(cls)) throw new IllegalStateException("native rule names a missing class: " + cls);
    Files.move(temporary, Path.of(args[1]), StandardCopyOption.REPLACE_EXISTING);
    try (PrintWriter writer = new PrintWriter(args[2], "UTF-8")) {
      writer.println("# Calls into *_Delegate classes left in the processed layoutlib.jar (tools/layoutlib/ProcessLayoutlib.java)");
      delegateCalls.forEach(writer::println);
      writer.println("# AOSP bodies restored (undelegate)");
      undelegatedMethods.forEach(m -> writer.println("# " + m));
    }
    System.out.printf("layoutlib: %d classes left out, %d member classes opened, %d native methods restored, %d AOSP bodies restored, %d delegate calls left%n",
        dropped, opened, restored[0], original[0], delegateCalls.size());
  }

  // The class's nest host (NestHost attribute), or null for a class that is its own.
  static String nestHost(byte[] data) {
    String[] host = {null};
    new ClassReader(data).accept(new ClassVisitor(Opcodes.ASM9) {
      @Override
      public void visitNestHost(String nest) { host[0] = nest; }
    }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
    return host[0];
  }

  // A member class whose outer class Venture supplies has lost its nest: Venture's
  // outer class does not name it as a nest member, so the JVM refuses the private
  // access nestmates share (Settings$Config constructing Settings$NameValueCache).
  // The class leaves the nest and its private members become package-private, the
  // access javac gave nestmates before Java 11 (an interface's become public).
  static byte[] openNest(byte[] data) {
    ClassReader reader = new ClassReader(data);
    ClassWriter writer = new ClassWriter(reader, 0);
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      boolean isInterface;
      @Override
      public void visit(int version, int access, String name, String signature, String superName, String[] interfaces) {
        isInterface = (access & Opcodes.ACC_INTERFACE) != 0;
        super.visit(version, access, name, signature, superName, interfaces);
      }
      @Override
      public void visitNestHost(String nestHost) {}
      @Override
      public void visitNestMember(String nestMember) {}
      @Override
      public org.objectweb.asm.FieldVisitor visitField(int access, String name, String descriptor, String signature, Object value) {
        return super.visitField(access & ~Opcodes.ACC_PRIVATE, name, descriptor, signature, value);
      }
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        if ((access & Opcodes.ACC_PRIVATE) != 0)
          access = (access & ~Opcodes.ACC_PRIVATE) | (isInterface ? Opcodes.ACC_PUBLIC : 0);
        return super.visitMethod(access, name, descriptor, signature, exceptions);
      }
    }, 0);
    return writer.toByteArray();
  }

  // --prune <processed.jar> <venture-framework-2d.jar> <out.jar>: leaves out the
  // classes Venture's jar has (member classes of the classes it replaces), with
  // their anonymous and local classes, once that jar is compiled.
  static void prune(Path input, Path venture, Path output) throws Exception {
    Set<String> shadowed = new HashSet<>();
    try (Input classes = Input.open(venture)) {
      for (String name : classes.names())
        if (name.endsWith(".class")) shadowed.add(name.substring(0, name.length() - 6));
    }
    int dropped = 0;
    Path temporary = Path.of(output + ".tmp");
    try (Input in = Input.open(input);
         ZipOutputStream out = new ZipOutputStream(new FileOutputStream(temporary.toFile()))) {
      for (String name : in.names()) {
        if (name.endsWith(".class") && shadowed.contains(enclosingNamed(name.substring(0, name.length() - 6)))) {
          ++dropped;
          continue;
        }
        ZipEntry copy = new ZipEntry(name);
        copy.setTime(FIXED_TIME);
        out.putNextEntry(copy);
        out.write(in.read(name));
        out.closeEntry();
      }
    }
    Files.move(temporary, output, StandardCopyOption.REPLACE_EXISTING);
    System.out.printf("layoutlib: %d member classes Venture supplies left out%n", dropped);
  }

  // 1980-01-01 local time, so the output depends only on its input.
  static final long FIXED_TIME = 315532800000L;

  /** The input layoutlib.jar, or the directory it was extracted into. */
  interface Input extends AutoCloseable {
    List<String> names() throws java.io.IOException;
    byte[] read(String name) throws java.io.IOException;
    @Override void close() throws java.io.IOException;
    static Input open(Path path) throws java.io.IOException {
      if (Files.isDirectory(path)) {
        return new Input() {
          public List<String> names() throws java.io.IOException {
            try (var files = Files.walk(path)) {
              return files.filter(Files::isRegularFile)
                  .map(file -> path.relativize(file).toString().replace(java.io.File.separatorChar, '/')).sorted().toList();
            }
          }
          public byte[] read(String name) throws java.io.IOException { return Files.readAllBytes(path.resolve(name)); }
          public void close() {}
        };
      }
      ZipFile zip = new ZipFile(path.toFile());
      return new Input() {
        public List<String> names() {
          List<String> names = new ArrayList<>();
          for (var entries = zip.entries(); entries.hasMoreElements();) {
            ZipEntry entry = entries.nextElement();
            if (!entry.isDirectory()) names.add(entry.getName());
          }
          return names;
        }
        public byte[] read(String name) throws java.io.IOException {
          return zip.getInputStream(zip.getEntry(name)).readAllBytes();
        }
        public void close() throws java.io.IOException { zip.close(); }
      };
    }
  }

  // The named class an anonymous or local class belongs to (Outer for Outer$1 and
  // Outer$1Local, Outer$Member for Outer$Member$2); a named class itself.
  static String enclosingNamed(String cls) {
    for (;;) {
      int split = cls.lastIndexOf('$');
      if (split < 0 || split + 1 == cls.length() || !Character.isDigit(cls.charAt(split + 1))) return cls;
      cls = cls.substring(0, split);
    }
  }

  static boolean matches(List<String> rules, String cls) {
    for (String rule : rules) {
      if (rule.endsWith("/**") ? cls.startsWith(rule.substring(0, rule.length() - 2)) : cls.equals(rule)) return true;
    }
    return false;
  }

  static byte[] transform(byte[] data, String cls, boolean nativize, boolean undelegate, Set<String> kept,
                          int[] restored, int[] original, Set<String> undelegatedMethods) {
    if (!nativize && !undelegate) return data;
    ClassReader reader = new ClassReader(data);
    // name+descriptor -> access of the delegating method an _Original replaces
    Map<String, Integer> replaced = new HashMap<>();
    Set<String> methods = new HashSet<>();
    reader.accept(new ClassVisitor(Opcodes.ASM9) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        methods.add(name + descriptor);
        return null;
      }
    }, ClassReader.SKIP_CODE);
    if (undelegate) {
      reader.accept(new ClassVisitor(Opcodes.ASM9) {
        @Override
        public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
          if (methods.contains(name + ORIGINAL + descriptor) && !kept.contains(cls + "/" + name)) replaced.put(name + descriptor, access);
          return null;
        }
      }, ClassReader.SKIP_CODE);
    }
    if (replaced.isEmpty() && !nativize) return data;
    // The class's former natives: stubs calling OverrideMethod, or calls into the
    // class's delegate that have no AOSP body to go back to.
    Set<String> natives = new HashSet<>();
    if (nativize) {
      reader.accept(new ClassVisitor(Opcodes.ASM9) {
        @Override
        public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
          if (methods.contains(name + ORIGINAL + descriptor) || name.endsWith(ORIGINAL)) return null;
          return new MethodVisitor(Opcodes.ASM9) {
            @Override
            public void visitMethodInsn(int opcode, String owner, String method, String desc, boolean itf) {
              if (owner.equals("com/android/tools/layoutlib/create/OverrideMethod") || owner.equals(cls + "_Delegate"))
                natives.add(name + descriptor);
            }
          };
        }
      }, 0);
    }
    ClassWriter writer = new ClassWriter(0);
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        if (replaced.containsKey(name + descriptor)) return null;  // the delegating stub
        if (name.endsWith(ORIGINAL)) {
          String base = name.substring(0, name.length() - ORIGINAL.length());
          Integer stubAccess = replaced.get(base + descriptor);
          if (stubAccess != null) {
            ++original[0];
            undelegatedMethods.add(cls.replace('/', '.') + "." + base);
            int visibility = Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED | Opcodes.ACC_PRIVATE;
            return super.visitMethod((access & ~visibility) | (stubAccess & visibility), base, descriptor, signature, exceptions);
          }
        }
        if (!natives.contains(name + descriptor))
          return super.visitMethod(access, name, descriptor, signature, exceptions);
        ++restored[0];
        // A native method has no code: annotations stay, the body is dropped.
        MethodVisitor target = super.visitMethod(access | Opcodes.ACC_NATIVE, name, descriptor, signature, exceptions);
        return new MethodVisitor(Opcodes.ASM9, null) {
          @Override
          public AnnotationVisitor visitAnnotation(String desc, boolean visible) {
            return target.visitAnnotation(desc, visible);
          }
          @Override
          public void visitEnd() { target.visitEnd(); }
        };
      }
    }, 0);
    return writer.toByteArray();
  }

  static byte[] delegateNatives(byte[] data, String cls, Set<String> only) {
    ClassReader reader = new ClassReader(data);
    Set<String> stubs = new HashSet<>();
    reader.accept(new ClassVisitor(Opcodes.ASM9) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        return new MethodVisitor(Opcodes.ASM9) {
          @Override
          public void visitMethodInsn(int opcode, String owner, String method, String desc, boolean itf) {
            if (owner.equals("com/android/tools/layoutlib/create/OverrideMethod") && (only == null || only.contains(name)))
              stubs.add(name + descriptor);
          }
        };
      }
    }, 0);
    if (stubs.isEmpty()) throw new IllegalStateException("delegate-natives: no native stubs in " + cls);
    if (only != null) for (String method : only)
      if (stubs.stream().noneMatch(stub -> stub.startsWith(method + "(")))
        throw new IllegalStateException("delegate-native: no stub " + cls + "." + method);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        MethodVisitor target = super.visitMethod(access, name, descriptor, signature, exceptions);
        if (!stubs.contains(name + descriptor)) return target;
        boolean isStatic = (access & Opcodes.ACC_STATIC) != 0;
        org.objectweb.asm.Type type = org.objectweb.asm.Type.getMethodType(descriptor);
        String delegateDescriptor = isStatic ? descriptor : "(L" + cls + ";" + descriptor.substring(1);
        target.visitCode();
        int slot = 0;
        if (!isStatic) target.visitVarInsn(Opcodes.ALOAD, slot++);
        for (org.objectweb.asm.Type argument : type.getArgumentTypes()) {
          target.visitVarInsn(argument.getOpcode(Opcodes.ILOAD), slot);
          slot += argument.getSize();
        }
        target.visitMethodInsn(Opcodes.INVOKESTATIC, cls + "_Delegate", name, delegateDescriptor, false);
        target.visitInsn(type.getReturnType().getOpcode(Opcodes.IRETURN));
        target.visitMaxs(0, 0);
        target.visitEnd();
        return null;  // the stub's own code is dropped
      }
    }, 0);
    return writer.toByteArray();
  }

  // ravenwood <class>.<method>: AOSP's host-JVM test runtime (Ravenwood) has its
  // own versions of some methods, named <method>$ravenwood, for a JVM where
  // Java arrays have no stable native address. Each overload of the method gets
  // a body that calls its Ravenwood version.
  static byte[] useRavenwood(byte[] data, String cls, Set<String> methods) {
    ClassReader reader = new ClassReader(data);
    Set<String> versions = new HashSet<>();
    reader.accept(new ClassVisitor(Opcodes.ASM9) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        if (name.endsWith("$ravenwood")) versions.add(name.substring(0, name.length() - 10) + descriptor);
        return null;
      }
    }, 0);
    Set<String> unused = new HashSet<>(methods);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        MethodVisitor target = super.visitMethod(access, name, descriptor, signature, exceptions);
        if (!methods.contains(name) || !versions.contains(name + descriptor)) return target;
        unused.remove(name);
        boolean isStatic = (access & Opcodes.ACC_STATIC) != 0;
        org.objectweb.asm.Type type = org.objectweb.asm.Type.getMethodType(descriptor);
        target.visitCode();
        int slot = 0;
        if (!isStatic) target.visitVarInsn(Opcodes.ALOAD, slot++);
        for (org.objectweb.asm.Type argument : type.getArgumentTypes()) {
          target.visitVarInsn(argument.getOpcode(Opcodes.ILOAD), slot);
          slot += argument.getSize();
        }
        target.visitMethodInsn(isStatic ? Opcodes.INVOKESTATIC : Opcodes.INVOKESPECIAL, cls, name + "$ravenwood",
            descriptor, false);
        target.visitInsn(type.getReturnType().getOpcode(Opcodes.IRETURN));
        target.visitMaxs(0, 0);
        target.visitEnd();
        return null;
      }
    }, 0);
    if (!unused.isEmpty()) throw new IllegalStateException("ravenwood: no Ravenwood version of " + cls + "." + unused);
    return writer.toByteArray();
  }

  static byte[] forward(byte[] data, String cls, Map<String, String> forwards) {
    ClassReader reader = new ClassReader(data);
    Set<String> unused = new HashSet<>(forwards.keySet());
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        MethodVisitor target = super.visitMethod(access, name, descriptor, signature, exceptions);
        String other = forwards.get(name);
        if (other == null || (access & (Opcodes.ACC_STATIC | Opcodes.ACC_ABSTRACT)) != 0) return target;
        unused.remove(name);
        org.objectweb.asm.Type type = org.objectweb.asm.Type.getMethodType(descriptor);
        target.visitCode();
        target.visitVarInsn(Opcodes.ALOAD, 0);
        int slot = 1;
        for (org.objectweb.asm.Type argument : type.getArgumentTypes()) {
          target.visitVarInsn(argument.getOpcode(Opcodes.ILOAD), slot);
          slot += argument.getSize();
        }
        target.visitMethodInsn(Opcodes.INVOKEVIRTUAL, cls, other, descriptor, false);
        target.visitInsn(type.getReturnType().getOpcode(Opcodes.IRETURN));
        target.visitMaxs(0, 0);
        target.visitEnd();
        return null;
      }
    }, 0);
    if (!unused.isEmpty()) throw new IllegalStateException("forward: no instance method " + cls + "." + unused);
    return writer.toByteArray();
  }

  static byte[] addWindowHandle(byte[] data, String cls) {
    ClassReader reader = new ClassReader(data);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    boolean[] replacedTextureConstructor = {false};
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      // A Surface holding a Venture window is valid while it holds it, and
      // release() gives the window back (com.venture.runtime.layoutlib.Layoutlib.releaseWindow).
      // AOSP's body runs after, for a Surface without one.
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        MethodVisitor mv = super.visitMethod(access, name, descriptor, signature, exceptions);
        // Surface(SurfaceTexture) holds the texture's Venture window (Venture's
        // SurfaceTexture, venture-keeps.txt) in place of the native AOSP creates
        // from a BufferQueue: ventureWindow = texture.ventureAcquireWindow(), and
        // AOSP's native object stays 0, as for Surface().
        if (name.equals("<init>") && descriptor.equals("(Landroid/graphics/SurfaceTexture;)V")) {
          return new MethodVisitor(Opcodes.ASM9, mv) {
            @Override
            public void visitMethodInsn(int opcode, String owner, String method, String desc, boolean itf) {
              if (opcode != Opcodes.INVOKESTATIC || !owner.equals(cls) || !method.equals("nativeCreateFromSurfaceTexture")) {
                super.visitMethodInsn(opcode, owner, method, desc, itf);
                return;
              }
              // Under setNativeObjectLocked's receiver: [texture] -> [window] -> [window, this]
              // -> [this, window, this] -> [this, window] -> [] -> [0L]
              super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "android/graphics/SurfaceTexture", "ventureAcquireWindow", "()J", false);
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitInsn(Opcodes.DUP_X2);
              super.visitInsn(Opcodes.POP);
              super.visitFieldInsn(Opcodes.PUTFIELD, cls, "ventureWindow", "J");
              super.visitInsn(Opcodes.LCONST_0);
              replacedTextureConstructor[0] = true;
            }
          };
        }
        boolean valid = name.equals("isValid") && descriptor.equals("()Z");
        boolean release = name.equals("release") && descriptor.equals("()V");
        // A software canvas on a Venture window draws into a bitmap that unlockCanvasAndPost
        // publishes to the window (Layoutlib.lockWindowCanvas), where AOSP locks a buffer of
        // its native object, which is 0 here.
        boolean lock = (name.equals("lockCanvas") && descriptor.equals("(Landroid/graphics/Rect;)Landroid/graphics/Canvas;"))
            || (name.equals("lockHardwareCanvas") && descriptor.equals("()Landroid/graphics/Canvas;"));
        boolean post = name.equals("unlockCanvasAndPost") && descriptor.equals("(Landroid/graphics/Canvas;)V");
        if (lock || post) {
          return new MethodVisitor(Opcodes.ASM9, mv) {
            @Override
            public void visitCode() {
              super.visitCode();
              org.objectweb.asm.Label aosp = new org.objectweb.asm.Label();
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitFieldInsn(Opcodes.GETFIELD, cls, "ventureWindow", "J");
              super.visitInsn(Opcodes.LCONST_0);
              super.visitInsn(Opcodes.LCMP);
              super.visitJumpInsn(Opcodes.IFEQ, aosp);
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitFieldInsn(Opcodes.GETFIELD, cls, "ventureWindow", "J");
              if (lock) {
                super.visitMethodInsn(Opcodes.INVOKESTATIC, "com/venture/runtime/layoutlib/Layoutlib", "lockWindowCanvas",
                    "(J)Landroid/graphics/Canvas;", false);
                super.visitInsn(Opcodes.ARETURN);
              } else {
                super.visitVarInsn(Opcodes.ALOAD, 1);
                super.visitMethodInsn(Opcodes.INVOKESTATIC, "com/venture/runtime/layoutlib/Layoutlib", "postWindowCanvas",
                    "(JLandroid/graphics/Canvas;)V", false);
                super.visitInsn(Opcodes.RETURN);
              }
              super.visitLabel(aosp);
              super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
              super.visitInsn(Opcodes.NOP);
            }
          };
        }
        // Media3 sets the frame rate on SurfaceTexture windows. AOSP's two-argument
        // overload delegates here, where checking mNativeObject would reject a live window.
        boolean rate = name.equals("setFrameRate") && descriptor.equals("(FII)V");
        if (!valid && !release && !rate) return mv;
        return new MethodVisitor(Opcodes.ASM9, mv) {
          @Override
          public void visitCode() {
            super.visitCode();
            org.objectweb.asm.Label aosp = new org.objectweb.asm.Label();
            super.visitVarInsn(Opcodes.ALOAD, 0);
            super.visitFieldInsn(Opcodes.GETFIELD, cls, "ventureWindow", "J");
            super.visitInsn(Opcodes.LCONST_0);
            super.visitInsn(Opcodes.LCMP);
            super.visitJumpInsn(Opcodes.IFEQ, aosp);
            if (rate) {
              super.visitVarInsn(Opcodes.FLOAD, 1);
              super.visitVarInsn(Opcodes.ILOAD, 2);
              super.visitVarInsn(Opcodes.ILOAD, 3);
              super.visitMethodInsn(Opcodes.INVOKESTATIC, "com/venture/runtime/SurfaceHints", "checkFrameRate", "(FII)V", false);
              super.visitInsn(Opcodes.RETURN);
            } else if (valid) {
              super.visitInsn(Opcodes.ICONST_1);
              super.visitInsn(Opcodes.IRETURN);
            } else {
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitFieldInsn(Opcodes.GETFIELD, cls, "ventureWindow", "J");
              super.visitMethodInsn(Opcodes.INVOKESTATIC, "com/venture/runtime/layoutlib/Layoutlib", "releaseWindow", "(J)V", false);
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitInsn(Opcodes.LCONST_0);
              super.visitFieldInsn(Opcodes.PUTFIELD, cls, "ventureWindow", "J");
            }
            super.visitLabel(aosp);
            super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
            // Keeps a frame the method starts with at its own offset.
            super.visitInsn(Opcodes.NOP);
          }
        };
      }

      @Override
      public void visitEnd() {
        visitField(Opcodes.ACC_PRIVATE, "ventureWindow", "J", null, null).visitEnd();
        MethodVisitor get = visitMethod(Opcodes.ACC_PUBLIC | Opcodes.ACC_SYNCHRONIZED, "ventureNativeWindow", "()J", null, null);
        get.visitCode();
        get.visitVarInsn(Opcodes.ALOAD, 0);
        get.visitFieldInsn(Opcodes.GETFIELD, cls, "ventureWindow", "J");
        get.visitInsn(Opcodes.LRETURN);
        get.visitMaxs(0, 0);
        get.visitEnd();
        MethodVisitor adopt = visitMethod(Opcodes.ACC_PUBLIC | Opcodes.ACC_STATIC, "ventureAdopt", "(J)L" + cls + ";", null, null);
        adopt.visitCode();
        adopt.visitTypeInsn(Opcodes.NEW, cls);
        adopt.visitInsn(Opcodes.DUP);
        adopt.visitMethodInsn(Opcodes.INVOKESPECIAL, cls, "<init>", "()V", false);
        adopt.visitInsn(Opcodes.DUP);
        adopt.visitVarInsn(Opcodes.LLOAD, 0);
        adopt.visitFieldInsn(Opcodes.PUTFIELD, cls, "ventureWindow", "J");
        adopt.visitInsn(Opcodes.ARETURN);
        adopt.visitMaxs(0, 0);
        adopt.visitEnd();
        super.visitEnd();
      }
    }, 0);
    if (!replacedTextureConstructor[0]) throw new IllegalStateException("window-handle: " + cls + "(SurfaceTexture) no longer calls nativeCreateFromSurfaceTexture");
    return writer.toByteArray();
  }

  // Layoutlib's renderer and panel snapshots need the borrowed HWUI plane.
  // Apps see the Android pixel order instead. Leave the native buffer under
  // ImageReader's ownership and cache the converted view on this plane only.
  static byte[] imagePlaneBuffers(byte[] data, String cls) {
    String plane = "android/media/Image$Plane";
    String surface = "android/media/ImageReader$SurfaceImage";
    String bytes = "Ljava/nio/ByteBuffer;";
    ClassReader reader = new ClassReader(data);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    int[] patched = {0};
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        if (!name.equals("getBuffer") || !desc.equals("()" + bytes))
          return super.visitMethod(access, name, desc, signature, exceptions);
        if (cls.equals("android/view/LayoutlibRenderer")) {
          return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, desc, signature, exceptions)) {
            @Override public void visitMethodInsn(int opcode, String owner, String method, String type, boolean itf) {
              if (owner.equals(plane) && method.equals("getBuffer") && type.equals(desc)) {
                method = "ventureRawBuffer";
                ++patched[0];
              }
              super.visitMethodInsn(opcode, owner, method, type, itf);
            }
          };
        }
        ++patched[0];
        MethodVisitor original = super.visitMethod(access, name, desc, signature, exceptions);
        if (cls.equals(plane)) {
          MethodVisitor raw = super.visitMethod(Opcodes.ACC_PUBLIC, "ventureRawBuffer", desc, null, null);
          raw.visitCode();
          raw.visitVarInsn(Opcodes.ALOAD, 0);
          raw.visitMethodInsn(Opcodes.INVOKEVIRTUAL, cls, name, desc, false);
          raw.visitInsn(Opcodes.ARETURN);
          raw.visitMaxs(0, 0);
          raw.visitEnd();
          return original;
        }
        super.visitField(Opcodes.ACC_PRIVATE, "venturePixels", bytes, null, null).visitEnd();
        original.visitCode();
        original.visitVarInsn(Opcodes.ALOAD, 0);
        original.visitVarInsn(Opcodes.ALOAD, 0);
        // Always call the original getter for its image lifetime check.
        original.visitMethodInsn(Opcodes.INVOKEVIRTUAL, cls, "ventureRawBuffer", desc, false);
        original.visitVarInsn(Opcodes.ALOAD, 0);
        original.visitFieldInsn(Opcodes.GETFIELD, cls, "venturePixels", bytes);
        original.visitVarInsn(Opcodes.ALOAD, 0);
        original.visitFieldInsn(Opcodes.GETFIELD, cls, "this$1", "L" + surface + ";");
        original.visitVarInsn(Opcodes.ALOAD, 0);
        original.visitMethodInsn(Opcodes.INVOKESTATIC, "android/graphics/VentureBitmapBuffers", "planePixels",
            "(" + bytes + bytes + "Landroid/media/Image;L" + plane + ";)" + bytes, false);
        original.visitInsn(Opcodes.DUP_X1);
        original.visitFieldInsn(Opcodes.PUTFIELD, cls, "venturePixels", bytes);
        original.visitInsn(Opcodes.ARETURN);
        original.visitMaxs(0, 0);
        original.visitEnd();
        return super.visitMethod(access, "ventureRawBuffer", desc, signature, exceptions);
      }
    }, 0);
    if (patched[0] != 1) throw new IllegalStateException("Unexpected image plane access in " + cls);
    return writer.toByteArray();
  }

  // Keep Layoutlib's native-order copies for panel composition. Android apps
  // exchange RGBA with GL and codecs through the public Bitmap methods.
  static byte[] bitmapBuffers(byte[] data) {
    ClassReader reader = new ClassReader(data);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    Set<String> copies = new HashSet<>(List.of("copyPixelsFromBuffer", "copyPixelsToBuffer"));
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        if (!desc.equals("(Ljava/nio/Buffer;)V") || !copies.remove(name))
          return super.visitMethod(access, name, desc, signature, exceptions);
        MethodVisitor mv = super.visitMethod(access, name, desc, signature, exceptions);
        mv.visitCode();
        mv.visitVarInsn(Opcodes.ALOAD, 0);
        mv.visitVarInsn(Opcodes.ALOAD, 1);
        mv.visitMethodInsn(Opcodes.INVOKESTATIC, "android/graphics/VentureBitmapBuffers", name,
            "(Landroid/graphics/Bitmap;Ljava/nio/Buffer;)V", false);
        mv.visitInsn(Opcodes.RETURN);
        mv.visitMaxs(0, 0);
        mv.visitEnd();
        return super.visitMethod(access, "ventureRaw" + name.substring(4), desc, signature, exceptions);
      }
    }, 0);
    if (!copies.isEmpty()) throw new IllegalStateException("Missing Bitmap copies: " + copies);
    return writer.toByteArray();
  }

  // Only Venture's virtual displays substitute panel layers. Track recorded
  // commands and changes to live children separately: setAlpha, position
  // changes etc. don't re-record a display list. Prepare the layers after
  // recording and before the RenderThread sync.
  static byte[] panelLayers(byte[] data, String cls) {
    String raster = "android/graphics/VenturePanelRaster";
    String node = "Landroid/graphics/RenderNode;";
    String canvas = "Landroid/graphics/RecordingCanvas;";
    boolean renderNode = cls.equals("android/graphics/RenderNode");
    ClassReader reader = new ClassReader(data);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    int[] patched = {0};
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override public void visitEnd() {
        if (renderNode)
          super.visitField(0, "ventureContent", "L" + raster + "$Content;", null, null).visitEnd();
        super.visitEnd();
      }
      @Override
      public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        MethodVisitor mv = super.visitMethod(access, name, desc, signature, exceptions);
        boolean outline = name.equals("setOutline") && desc.equals("(Landroid/graphics/Outline;)Z");
        boolean draw = name.equals("drawRenderNode") && desc.equals("(" + node + ")V");
        boolean begin = renderNode && name.equals("beginRecording") && desc.equals("(II)" + canvas);
        boolean property = renderNode && (access & Opcodes.ACC_STATIC) == 0 && desc.endsWith(")Z")
            && (name.startsWith("set") || name.startsWith("offset") || name.equals("resetPivot"));
        boolean invalidate = renderNode && (name.equals("discardDisplayList") || name.equals("addAnimator")
            || name.equals("registerVectorDrawableAnimator") || name.equals("setIsTextureView"));
        boolean live = cls.equals("android/graphics/RecordingCanvas") && name.startsWith("draw") && !draw;
        if (!outline && !draw && !name.equals("draw") && !begin && !property && !invalidate && !live)
          return mv;
        return new MethodVisitor(Opcodes.ASM9, mv) {
          @Override public void visitCode() {
            super.visitCode();
            if (outline) {
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitVarInsn(Opcodes.ALOAD, 1);
              super.visitMethodInsn(Opcodes.INVOKESTATIC, raster, "noteOutline",
                  "(" + node + "Landroid/graphics/Outline;)V", false);
              ++patched[0];
            } else if (draw) {
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitVarInsn(Opcodes.ALOAD, 1);
              super.visitMethodInsn(Opcodes.INVOKESTATIC, raster, "panelLayer", "(" + canvas + node + ")" + node, false);
              super.visitVarInsn(Opcodes.ASTORE, 1);
              ++patched[0];
            } else if (invalidate || live) {
              super.visitVarInsn(Opcodes.ALOAD, 0);
              if (live) super.visitFieldInsn(Opcodes.GETFIELD, cls, "mNode", node);
              super.visitMethodInsn(Opcodes.INVOKESTATIC, raster, "uncacheable", "(" + node + ")V", false);
            }
          }
          @Override public void visitInsn(int op) {
            if (begin && op == Opcodes.ARETURN) {
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitMethodInsn(Opcodes.INVOKESTATIC, raster, "begin", "(" + node + ")V", false);
            } else if (property && op == Opcodes.IRETURN) {
              super.visitInsn(Opcodes.DUP);
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitInsn(name.equals("setAlpha") ? Opcodes.ICONST_1 : Opcodes.ICONST_0);
              super.visitMethodInsn(Opcodes.INVOKESTATIC, raster, "changed", "(Z" + node + "Z)V", false);
            }
            super.visitInsn(op);
          }
          @Override public void visitMethodInsn(int op, String owner, String method, String type, boolean itf) {
            if (method.equals("syncAndDrawFrame") && type.equals("(Landroid/graphics/FrameInfo;)I")) {
              super.visitMethodInsn(Opcodes.INVOKESTATIC, raster, "prepareLayers", "()V", false);
              ++patched[0];
            }
            super.visitMethodInsn(op, owner, method, type, itf);
          }
        };
      }
    }, 0);
    if (patched[0] != 1) throw new IllegalStateException("Unexpected panel hooks for " + cls);
    return writer.toByteArray();
  }

  // Let the CPU panel renderer replace a full-size, static fill. Preserve
  // AOSP's argument checks and recording for all other Canvas operations.
  static byte[] guardPanelFills(byte[] data) {
    ClassReader reader = new ClassReader(data);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    int[] patched = {0};
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        MethodVisitor mv = super.visitMethod(access, name, desc, signature, exceptions);
        boolean fill = (name.equals("drawBitmap") && desc.equals(
            "(Landroid/graphics/Bitmap;Landroid/graphics/Rect;Landroid/graphics/Rect;Landroid/graphics/Paint;)V"))
            || (name.equals("drawRect") && desc.equals("(FFFFLandroid/graphics/Paint;)V"));
        // Matrix and mesh draws bypass RecordingCanvas.throwIfCannotDraw.
        boolean bitmap = name.startsWith("drawBitmap") && desc.startsWith("(Landroid/graphics/Bitmap;");
        boolean patch = name.equals("drawPatch") && desc.startsWith("(Landroid/graphics/NinePatch;");
        if (!fill && !bitmap && !patch) return mv;
        if (fill) ++patched[0];
        return new MethodVisitor(Opcodes.ASM9, mv) {
          @Override public void visitCode() {
            super.visitCode();
            if (bitmap || patch) {
              super.visitVarInsn(Opcodes.ALOAD, 0);
              super.visitVarInsn(Opcodes.ALOAD, 1);
              if (patch) super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "android/graphics/NinePatch",
                  "getBitmap", "()Landroid/graphics/Bitmap;", false);
              super.visitMethodInsn(Opcodes.INVOKESTATIC, "android/graphics/VenturePanelRaster", "noteBitmap",
                  "(Landroid/graphics/Canvas;Landroid/graphics/Bitmap;)V", false);
            }
            if (!fill) return;
            org.objectweb.asm.Label aosp = new org.objectweb.asm.Label();
            super.visitVarInsn(Opcodes.ALOAD, 0);
            int index = 1;
            for (org.objectweb.asm.Type t : org.objectweb.asm.Type.getArgumentTypes(desc))
              super.visitVarInsn(t.getOpcode(Opcodes.ILOAD), index++);
            super.visitMethodInsn(Opcodes.INVOKESTATIC, "android/graphics/VenturePanelRaster", name,
                "(Landroid/graphics/Canvas;" + desc.substring(1, desc.length() - 1) + "Z", false);
            super.visitJumpInsn(Opcodes.IFEQ, aosp);
            super.visitInsn(Opcodes.RETURN);
            super.visitLabel(aosp);
            super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
          }
        };
      }
    }, 0);
    if (patched[0] != 2) throw new IllegalStateException("Missing BaseRecordingCanvas fill methods");
    return writer.toByteArray();
  }

  // Venture surfaces have no Android native Surface pointer. Keep the JNI
  // registration intact and use the original method only for Android surfaces.
  static byte[] guardWindowCopy(byte[] data) {
    ClassReader reader = new ClassReader(data);
    ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
    boolean[] patched = {false};
    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        MethodVisitor mv = super.visitMethod(access, name, desc, signature, exceptions);
        if (!name.equals("copySurfaceInto") ||
            !desc.equals("(Landroid/view/Surface;Landroid/graphics/HardwareRenderer$CopyRequest;)V")) return mv;
        patched[0] = true;
        return new MethodVisitor(Opcodes.ASM9, mv) {
          @Override public void visitCode() {
            super.visitCode();
            org.objectweb.asm.Label aosp = new org.objectweb.asm.Label();
            super.visitVarInsn(Opcodes.ALOAD, 0);
            super.visitVarInsn(Opcodes.ALOAD, 1);
            super.visitMethodInsn(Opcodes.INVOKESTATIC, "android/graphics/VenturePixelCopy", "tryCopy",
                desc.substring(0, desc.length() - 1) + "Z", false);
            super.visitJumpInsn(Opcodes.IFEQ, aosp);
            super.visitInsn(Opcodes.RETURN);
            super.visitLabel(aosp);
            super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
          }
        };
      }
    }, 0);
    if (!patched[0]) throw new IllegalStateException("Missing HardwareRenderer.copySurfaceInto");
    return writer.toByteArray();
  }

  static void collectDelegateCalls(byte[] data, String cls, Set<String> calls) {
    if (cls.endsWith("_Delegate") || cls.contains("_Delegate$")) return;
    new ClassReader(data).accept(new ClassVisitor(Opcodes.ASM9) {
      @Override
      public MethodVisitor visitMethod(int access, String name, String descriptor, String signature, String[] exceptions) {
        return new MethodVisitor(Opcodes.ASM9) {
          @Override
          public void visitMethodInsn(int opcode, String owner, String method, String desc, boolean itf) {
            if (owner.endsWith("_Delegate")) calls.add(owner.replace('/', '.') + "." + method + desc);
          }
        };
      }
    }, 0);
  }
}
