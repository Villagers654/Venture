package com.venture.dex;

import com.googlecode.d2j.dex.DexExceptionHandler;
import com.googlecode.d2j.dex.ExDex2Asm;
import com.googlecode.dex2jar.ir.IrMethod;
import com.googlecode.dex2jar.ir.expr.*;
import com.googlecode.dex2jar.ir.stmt.*;
import com.googlecode.dex2jar.ir.ts.Cfg;
import java.util.*;

/** Keep dex2jar's dense liveness frames out of large methods (#263). */
final class ConvertRegisters extends ExDex2Asm {
    ConvertRegisters(DexExceptionHandler handler) {
        super(handler);
        // The tool classes must precede the pinned dependency on the classpath.
        if (!Value.VT.ARRAY.canThrow() || !Value.VT.REM.canThrow())
            throw new IllegalStateException("Missing Venture dex2jar expression classifications");
    }

    @Override public void optimize(IrMethod method) {
        // The pinned Dex2Asm 2.4 exposes the passes, but no hook for just the
        // final allocator. Keep its pass order, preserving simple lock cleanups.
        T_cleanLabel.transform(method);
        simplify(method);
        T_zero.transform(method);
        if (T_npe.transformReportChanged(method)) simplify(method);
        T_new.transform(method);
        foldExpressions(method);
        T_multiArray.transform(method);
        T_voidInvoke.transform(method);
        simplify(method);
        T_type.transform(method);
        T_unssa.transform(method);
        // ExceptionHandlerTrim clones and splits the intervals. Keep the
        // original boundaries for a proven monitor cleanup, including
        // constants between throwing expressions.
        var cleanup = ConvertMonitors.cleanup(method);
        T_trimEx.transform(method);
        normalizeZeroComparisons(method);

        if (cleanup != null) {
            method.traps.clear();
            method.traps.add(cleanup);
        }

        // Each dense cell costs a reference plus potentially a SimpleLiveValue
        // and a list entry. Bound this to about a million cells for small methods.
        if ((long) method.locals.size() * method.stmts.getSize() <= (1L << 20)) {
            T_ir2jRegAssign.transform(method);
        } else {
            System.out.printf(Locale.ROOT, "linear scan registers: %s->%s (%d locals, %d statements)%n",
                method.owner, method.name, method.locals.size(), method.stmts.getSize());
            assign(method);
        }
    }

    // dex2jar 2.4 emits a unary JVM jump for either zero operand, but keeps
    // the original predicate even when dropping the left operand. After constant
    // propagation, put zero on the right so e.g. 0 > last becomes last < 0.
    private static void normalizeZeroComparisons(IrMethod method) {
        for (Stmt stmt : method.stmts) {
            if (!(stmt instanceof IfStmt branch) || !(branch.getOp() instanceof BinopExpr test)
                    || !(test.op1 instanceof Constant c) || !Integer.valueOf(0).equals(c.value)) continue;
            Value.VT reversed = switch (test.vt) {
                case GT -> Value.VT.LT;
                case GE -> Value.VT.LE;
                case LT -> Value.VT.GT;
                case LE -> Value.VT.GE;
                default -> null;
            };
            if (reversed != null) {
                BinopExpr swapped = new BinopExpr(reversed, test.op2, test.op1, test.type);
                swapped.valueType = test.valueType;
                branch.setOp(swapped);
            }
        }
    }

    private static void simplify(IrMethod method) {
        T_deadCode.transform(method);
        T_removeLocal.transform(method);
        T_removeConst.transform(method);
    }

    // dex2jar 2.4 folds array literals and treats java.lang.*.valueOf(primitive)
    // as movable arithmetic. A sole use inside a loop would recreate a shared
    // object every iteration. Each pass works on a whole method, so gate them
    // independently. Most methods need neither map nor a second traversal.
    private static void foldExpressions(IrMethod method) {
        IdentityHashMap<Local, Stmt> arrays = null, boxes = null;
        boolean aggregate = true;
        Stmt block = method.stmts.getFirst();
        for (Stmt stmt : method.stmts) {
            if (stmt.st == Stmt.ST.LABEL) block = stmt;
            if (stmt.st != Stmt.ST.ASSIGN) continue;
            Value rhs = stmt.getOp2();
            // Aggregation can also move a throwing integer % past its handler
            // or discard an unused result before the zero divisor is checked.
            if (rhs instanceof BinopExpr op && op.vt == Value.VT.REM
                    && ("I".equals(op.type) || "J".equals(op.type))) aggregate = false;
            if (!(stmt.getOp1() instanceof Local local)) continue;
            if (rhs.vt == Value.VT.NEW_ARRAY && rhs.getOp().vt == Value.VT.CONSTANT) {
                if (arrays == null) arrays = new IdentityHashMap<>();
                arrays.put(local, block);
            } else if (aggregate && rhs.vt == Value.VT.INVOKE_STATIC && rhs instanceof InvokeExpr call
                    && "valueOf".equals(call.getName()) && call.getOwner().startsWith("Ljava/lang/")
                    && call.getArgs().length == 1 && call.getArgs()[0].length() == 1) {
                if (boxes == null) boxes = new IdentityHashMap<>();
                boxes.put(local, block);
            }
        }
        if (arrays != null && usesStayInBlock(method, arrays)) T_fillArray.transform(method);
        if (aggregate && (boxes == null || usesStayInBlock(method, boxes))) T_agg.transform(method);
    }

    // Every jump, switch and handler lands on a label. If no use crosses
    // a label, revisiting the use must also re-execute its allocation.
    private static boolean usesStayInBlock(IrMethod method, IdentityHashMap<Local, Stmt> definitions) {
        class Uses implements Cfg.TravelCallBack {
            Stmt current = method.stmts.getFirst();
            boolean crossed;
            public Value onAssign(Local local, AssignStmt assignment) { return local; }
            public Value onUse(Local local) {
                Stmt definition = definitions.get(local);
                if (definition != null && definition != current) crossed = true;
                return local;
            }
        }
        var uses = new Uses();
        for (Stmt stmt : method.stmts) {
            if (stmt.st == Stmt.ST.LABEL) uses.current = stmt;
            Cfg.travel(stmt, uses, false);
            if (uses.crossed) return false;
        }
        return true;
    }

    private static int width(String type) {
        return "J".equals(type) || "D".equals(type) ? 2 : 1;
    }

    private static final class Range {
        final Local local;
        final ArrayDeque<Stmt> uses = new ArrayDeque<>();
        int first = Integer.MAX_VALUE, last = -1;
        boolean parameter;

        Range(Local local) { this.local = local; }
        void include(int position) {
            first = Math.min(first, position);
            last = Math.max(last, position);
        }
    }

    // Compute a conservative interval for each local, walking predecessors
    // from uses to definitions. A single visited array serves every walk.
    // Storage is linear in the IR, even across loops and exception handlers.
    private static void assign(IrMethod method) {
        Cfg.createCFG(method);
        var positions = new IdentityHashMap<Stmt, Integer>();
        var ranges = new LinkedHashMap<Local, Range>();
        int[] parameters = new int[method.args.length];
        int next = method.isStatic ? 0 : 1;
        for (int i = 0; i < parameters.length; i++) {
            parameters[i] = next;
            next += width(method.args[i]);
        }
        for (Stmt stmt : method.stmts) {
            int position = positions.size();
            positions.put(stmt, position);
            Cfg.travel(stmt, new Cfg.TravelCallBack() {
                public Value onUse(Local local) {
                    ranges.computeIfAbsent(local, Range::new).uses.add(stmt);
                    return local;
                }
                public Value onAssign(Local local, AssignStmt assignment) {
                    Range range = ranges.computeIfAbsent(local, Range::new);
                    range.include(position);
                    Value rhs = assignment.getOp2();
                    if (rhs.vt == Value.VT.THIS_REF || rhs.vt == Value.VT.PARAMETER_REF) {
                        range.parameter = true;
                        local._ls_index = rhs.vt == Value.VT.THIS_REF ? 0 : parameters[((RefExpr) rhs).parameterIndex];
                    }
                    return local;
                }
            }, false);
        }

        Range[] seen = new Range[positions.size()];
        var intervals = new ArrayList<Range>();
        for (Range range : ranges.values()) {
            if (range.parameter) continue; // reserve incoming slots for the whole method
            while (!range.uses.isEmpty()) {
                Stmt stmt = range.uses.removeLast();
                int position = positions.get(stmt);
                if (seen[position] == range) continue;
                seen[position] = range;
                range.include(position);
                for (Stmt pred : stmt._cfg_froms) {
                    // A throwing assignment leaves the old value visible to the handler.
                    if (pred instanceof AssignStmt && pred.getOp1() == range.local
                            && (pred.exceptionHandlers == null || !pred.exceptionHandlers.contains(stmt))) continue;
                    range.uses.add(pred);
                }
            }
            intervals.add(range);
        }

        intervals.sort(Comparator.comparingInt(r -> r.first));
        var active = new PriorityQueue<Range>(Comparator.comparingInt(r -> r.last));
        var free = new BitSet();
        for (Range range : intervals) {
            while (!active.isEmpty() && active.peek().last < range.first) {
                Local expired = active.remove().local;
                free.set(expired._ls_index, expired._ls_index + width(expired.valueType));
            }
            int size = width(range.local.valueType);
            int slot = free.nextSetBit(0);
            while (slot >= 0 && size == 2 && !free.get(slot + 1)) slot = free.nextSetBit(slot + 1);
            if (slot < 0) {
                slot = next;
                next += size;
            } else {
                free.clear(slot, slot + size);
            }
            range.local._ls_index = slot;
            active.add(range);
        }
    }
}
