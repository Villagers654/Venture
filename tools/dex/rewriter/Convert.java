package com.venture.dex;

import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.jar.*;
import com.googlecode.d2j.Method;
import com.googlecode.d2j.dex.*;
import com.googlecode.d2j.node.*;
import com.googlecode.d2j.reader.DexFileReader;
import org.objectweb.asm.*;
import org.objectweb.asm.tree.*;

/** Pinned dex2jar 2.4 API, with an output visitor suitable for execution.
 * The stock command uses LambadaNameSafeClassAdapter, renaming '-' to '_'.
 * '-' is a legal JVM unqualified-name character (JVMS 4.2.2); keep DEX names.
 */
public final class Convert {
    public static void main(String[] args) throws Exception {
        if (args.length == 0 || args.length % 3 != 0) throw new IllegalArgumentException("expected DEX/JAR/errors triples");
        // Multidex shares one JVM and its warmed translator, without keeping
        // all DEX ASTs alive together or racing dex2jar's shared transformers.
        long started = System.nanoTime();
        List<Path> dexes = new ArrayList<>();
        for (int i = 0; i < args.length; i += 3) dexes.add(Path.of(args[i]));
        ConvertSuperInit superInit = ConvertSuperInit.plan(dexes);
        System.out.printf(Locale.ROOT, "superclass constructor calls retargeted=%d synthetic constructors=%d unresolved=%d%n",
            superInit.retargeted, superInit.synthetics.values().stream().mapToInt(List::size).sum(), superInit.unresolved.size());
        for (String u : superInit.unresolved) System.out.println("superclass constructor call left as is\t" + u);
        System.out.printf(Locale.ROOT, "phases superinit=%.6f%n", (System.nanoTime()-started)/1e9);
        for (int i = 0; i < args.length; i += 3) convert(Arrays.copyOfRange(args, i, i + 3), superInit);
    }
    private static void convert(String[] args, ConvertSuperInit superInit) throws Exception {
        long started = System.nanoTime();
        DexFileNode dex = new DexFileNode();
        new DexFileReader(Path.of(args[0])).accept(dex, DexFileReader.KEEP_ALL_METHODS);
        superInit.apply(dex);
        long parsed = System.nanoTime();
        long[] writing = {0};
        Map<String,Integer> flags = new HashMap<>();
        for (DexClassNode cls : dex.clzs) flags.put(cls.className.substring(1, cls.className.length()-1), cls.access);
        try (JarOutputStream jar = new JarOutputStream(new BufferedOutputStream(Files.newOutputStream(Path.of(args[1]))));
             PrintWriter errors = new PrintWriter(args[2], "UTF-8")) {
            var handler = new BaseDexExceptionHandler() {
                @Override public void handleFileException(Exception e) {
                    throw new IllegalStateException("dex2jar file translation failed", e);
                }
                @Override public void handleMethodTranslateException(Method m, DexMethodNode node, MethodVisitor visitor, Exception e) {
                    errors.println(m + "\t" + e.toString().replace('\n', ' '));
                    // Preserve diagnostic output only; the Python gate rejects every such method.
                    super.handleMethodTranslateException(m, node, visitor, e);
                }
            };
            new ConvertRegisters(handler).convertDex(dex, name -> {
                ClassWriter writer = new ClassWriter(ClassWriter.COMPUTE_MAXS);
                return new ClassVisitor(Opcodes.ASM9, writer) {
                    String owner;
                    @Override public void visit(int version, int access, String n, String sig, String parent, String[] interfaces) {
                        owner = n;
                        // dex2jar merges dalvik.annotation.InnerClass flags into
                        // the class header. R8's stale annotations in Bait/Gorilla
                        // make abstract classes final/static. DEX class_def flags
                        // are authoritative; JVM header permits no static/private.
                        int original = flags.getOrDefault(n, access);
                        int clean = original & (Opcodes.ACC_PUBLIC | Opcodes.ACC_FINAL | Opcodes.ACC_INTERFACE |
                            Opcodes.ACC_ABSTRACT | Opcodes.ACC_SYNTHETIC | Opcodes.ACC_ANNOTATION | Opcodes.ACC_ENUM);
                        if ((clean & Opcodes.ACC_INTERFACE) == 0) clean |= Opcodes.ACC_SUPER;
                        super.visit(version, clean, n, sig, parent, interfaces);
                    }
                    @Override public void visitEnd() {
                        super.visitEnd();
                        try {
                            long start = System.nanoTime();
                            JarEntry entry = new JarEntry(owner + ".class"); entry.setTime(0);
                            jar.putNextEntry(entry); jar.write(writer.toByteArray()); jar.closeEntry();
                            writing[0] += System.nanoTime() - start;
                        } catch (IOException e) { throw new UncheckedIOException(e); }
                    }
                    @Override public MethodVisitor visitMethod(int access, String n, String desc, String sig, String[] exceptions) {
                        return new LongStrings(new SuperReceivers(owner, access, n, desc, sig, exceptions,
                            super.visitMethod(access, n, desc, sig, exceptions)));
                    }
                    @Override public void visitInnerClass(String n, String outer, String inner, int access) {
                        Integer original = flags.get(n);
                        if (original != null) {
                            // The same stale annotation also contaminates InnerClasses.
                            // Preserve nesting visibility/staticness, but take kind,
                            // final/abstract and synthetic flags from the real class_def.
                            access = (access & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PRIVATE | Opcodes.ACC_PROTECTED | Opcodes.ACC_STATIC))
                                | (original & (Opcodes.ACC_FINAL | Opcodes.ACC_INTERFACE | Opcodes.ACC_ABSTRACT | Opcodes.ACC_SYNTHETIC | Opcodes.ACC_ANNOTATION | Opcodes.ACC_ENUM));
                        }
                        super.visitInnerClass(n, outer, inner, access);
                    }
                };
            });
        }
        System.out.printf(Locale.ROOT, "phases parse=%.6f translate=%.6f write=%.6f%n",
            (parsed-started)/1e9, (System.nanoTime()-parsed-writing[0])/1e9, writing[0]/1e9);
    }

    /** DEX invoke-super takes any register holding the object, and R8 passes `this` through
     * fields and locals typed as a superclass (YouTube VR's AppCompatEditText). The JVM
     * requires invokespecial's receiver to be typed as the current class (JVMS 4.10.1.9), so
     * each super call casts its receiver, its arguments spilled to locals past the method's. */
    static final class SuperReceivers extends MethodNode {
        final String owner;
        final MethodVisitor next;
        SuperReceivers(String owner, int access, String name, String desc, String sig, String[] exceptions, MethodVisitor next) {
            super(Opcodes.ASM9, access, name, desc, sig, exceptions);
            this.owner = owner;
            this.next = next;
        }
        boolean written;
        @Override public void visitEnd() {
            // dex2jar ends a method with code twice (ExDex2Asm.convertCode's
            // MethodNode.accept, then Dex2Asm.convertMethod): write it once, or
            // the class file gets its annotations twice.
            if (written) return;
            written = true;
            int base = -1;
            for (AbstractInsnNode insn = instructions.getFirst(); insn != null; insn = insn.getNext()) {
                if (!(insn instanceof MethodInsnNode call) || call.getOpcode() != Opcodes.INVOKESPECIAL
                        || call.name.equals("<init>") || call.owner.equals(owner)) continue;
                if (base < 0) base = maxLocals();
                Type[] args = Type.getArgumentTypes(call.desc);
                InsnList cast = new InsnList();
                int[] slots = new int[args.length];
                int local = base;
                for (int i = 0; i < args.length; i++) { slots[i] = local; local += args[i].getSize(); }
                for (int i = args.length - 1; i >= 0; i--) cast.add(new VarInsnNode(args[i].getOpcode(Opcodes.ISTORE), slots[i]));
                cast.add(new TypeInsnNode(Opcodes.CHECKCAST, owner));
                for (int i = 0; i < args.length; i++) cast.add(new VarInsnNode(args[i].getOpcode(Opcodes.ILOAD), slots[i]));
                instructions.insertBefore(call, cast);
            }
            super.visitEnd();
            if (next != null) accept(next);
        }
        int maxLocals() {
            int max = Type.getArgumentsAndReturnSizes(desc) >> 2;
            if ((access & Opcodes.ACC_STATIC) != 0) max--;
            for (AbstractInsnNode insn = instructions.getFirst(); insn != null; insn = insn.getNext()) {
                if (insn instanceof VarInsnNode v) {
                    int size = switch (v.getOpcode()) { case Opcodes.LLOAD, Opcodes.DLOAD, Opcodes.LSTORE, Opcodes.DSTORE -> 2; default -> 1; };
                    max = Math.max(max, v.var + size);
                } else if (insn instanceof IincInsnNode inc) max = Math.max(max, inc.var + 1);
            }
            return max;
        }
    }

    /** A DEX string constant has no length limit; a class file's CONSTANT_Utf8 holds at most 65535
     * bytes of modified UTF-8 (Brotli's DictionaryData in YouTube VR). Such a constant is built
     * from pieces at run time and interned, so it is still the same String as the literal. */
    static final class LongStrings extends MethodVisitor {
        static final int LIMIT = 65535, PIECE = 60000;
        LongStrings(MethodVisitor next) { super(Opcodes.ASM9, next); }
        static int utf8Length(char c) { return c != 0 && c < 0x80 ? 1 : c < 0x800 ? 2 : 3; }
        static int utf8Length(String s) {
            int length = 0;
            for (int i = 0; i < s.length() && length <= LIMIT; i++) length += utf8Length(s.charAt(i));
            return length;
        }
        @Override public void visitLdcInsn(Object value) {
            if (!(value instanceof String text) || utf8Length(text) <= LIMIT) { super.visitLdcInsn(value); return; }
            super.visitTypeInsn(Opcodes.NEW, "java/lang/StringBuilder");
            super.visitInsn(Opcodes.DUP);
            super.visitMethodInsn(Opcodes.INVOKESPECIAL, "java/lang/StringBuilder", "<init>", "()V", false);
            for (int start = 0; start < text.length();) {
                int end = start, bytes = 0;
                while (end < text.length() && bytes + utf8Length(text.charAt(end)) <= PIECE) bytes += utf8Length(text.charAt(end++));
                super.visitLdcInsn(text.substring(start, end));
                super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/StringBuilder", "append",
                    "(Ljava/lang/String;)Ljava/lang/StringBuilder;", false);
                start = end;
            }
            super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/StringBuilder", "toString", "()Ljava/lang/String;", false);
            super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/String", "intern", "()Ljava/lang/String;", false);
        }
    }
}
