// Venture: lists the Android API a process with AOSP's views (layoutlib,
// docs/design/layoutlib.md) has and Venture's own framework does not.
//
// Usage: java -cp asm.jar Android2dIndex.java <out.txt> <venture-framework.jar> <venture-framework-2d.jar> <layoutlib.jar>
//
// The runtime reads it when a game's Android main thread dies on a missing class,
// method or field (java/android_views.cpp): when the 2D class path has what is
// missing, the game needs Android 2D support, which the launcher then offers.
// It ships beside the runtime, so it answers before layoutlib is downloaded.
// One line per entry, sorted:
//   android/widget/Switch                          a public class the 2D side has
//   android/view/View.animate()Landroid/view/ViewPropertyAnimator;   a public or protected method
//   android/graphics/BitmapFactory$Options.inPremultiplied:Z         a public or protected field
//   android/widget/TextView>android/view/View      a class's superclass on the 2D side
// Members are listed where the 2D side declares them, only for classes both
// sides have, and only when Venture's class (or its superclasses there) lacks
// them; a reader walks the superclass lines, as the JVM resolves a member.
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.FieldVisitor;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

public class Android2dIndex {
  record Info(String superName, boolean visible, Set<String> members) {}

  static Map<String, Info> read(Path jar, Map<String, Info> into) throws Exception {
    try (ZipFile zip = new ZipFile(jar.toFile())) {
      for (var entries = zip.entries(); entries.hasMoreElements();) {
        ZipEntry entry = entries.nextElement();
        if (!entry.getName().endsWith(".class")) continue;
        byte[] bytes = zip.getInputStream(entry).readAllBytes();
        new ClassReader(bytes).accept(new ClassVisitor(Opcodes.ASM9) {
          String name;
          Info info;
          @Override
          public void visit(int version, int access, String name, String signature, String superName, String[] interfaces) {
            this.name = name;
            info = new Info(superName, (access & Opcodes.ACC_PUBLIC) != 0, new HashSet<>());
          }
          @Override
          public void visitInnerClass(String inner, String outer, String simple, int access) {
            // A member class's own flags say whether apps can name it.
            if (inner.equals(name)) info = new Info(info.superName(), (access & Opcodes.ACC_PUBLIC) != 0, info.members());
          }
          @Override
          public FieldVisitor visitField(int access, String field, String descriptor, String signature, Object value) {
            if ((access & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED)) != 0) info.members().add(field + ":" + descriptor);
            return null;
          }
          @Override
          public MethodVisitor visitMethod(int access, String method, String descriptor, String signature, String[] exceptions) {
            if ((access & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED)) != 0 && !method.equals("<clinit>"))
              info.members().add(method + descriptor);
            return null;
          }
          @Override
          public void visitEnd() {
            into.putIfAbsent(name, info);
          }
        }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
      }
    }
    return into;
  }

  static boolean has(Map<String, Info> classes, String name, String member) {
    for (int depth = 0; name != null && depth < 64; ++depth) {
      Info info = classes.get(name);
      if (info == null) return false;
      if (info.members().contains(member)) return true;
      name = info.superName();
    }
    return false;
  }

  public static void main(String[] args) throws Exception {
    Map<String, Info> venture = read(Path.of(args[1]), new HashMap<>());
    // The 2D process resolves Venture's 2D classes first, then layoutlib's.
    Map<String, Info> twoD = read(Path.of(args[3]), read(Path.of(args[2]), new HashMap<>()));
    TreeSet<String> out = new TreeSet<>();
    for (var entry : twoD.entrySet()) {
      String name = entry.getKey();
      Info info = entry.getValue();
      if (!name.startsWith("android/")) continue;
      if (info.superName() != null && info.superName().startsWith("android/")) out.add(name + ">" + info.superName());
      if (!info.visible()) continue;
      if (!venture.containsKey(name)) {
        out.add(name);
        continue;
      }
      for (String member : info.members())
        if (!has(venture, name, member)) out.add(name + "." + member);
    }
    Files.write(Path.of(args[0]), out, StandardCharsets.UTF_8);
  }
}
