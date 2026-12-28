package com.venture.dex;

import com.googlecode.d2j.DexType;
import com.googlecode.dex2jar.ir.IrMethod;
import com.googlecode.dex2jar.ir.Trap;
import com.googlecode.dex2jar.ir.expr.*;
import com.googlecode.dex2jar.ir.stmt.*;

/** Preserve a provable monitor cleanup through dex2jar's exception range trimming. */
final class ConvertMonitors {
    private ConvertMonitors() {}

    private static Stmt next(Stmt stmt) {
        while (stmt != null && stmt.st == Stmt.ST.LABEL) stmt = stmt.getNext();
        return stmt;
    }

    // Return the lock only for the canonical catch-all: save the exception,
    // release the lock and rethrow that same exception. User catch/finally
    // logic and methods with multiple protected regions retain normal trimming.
    private static Value cleanupLock(Trap trap) {
        if (trap.types.length != 1 || trap.types[0] != null) return null;
        Stmt save = next(trap.handlers[0]);
        if (save == null || save.st != Stmt.ST.IDENTITY || save.getOp2().vt != Value.VT.EXCEPTION_REF) return null;
        Stmt release = next(save.getNext());
        if (release == null || release.st != Stmt.ST.UNLOCK) return null;
        Stmt rethrow = next(release.getNext());
        if (rethrow == null || rethrow.st != Stmt.ST.THROW || rethrow.getOp() != save.getOp1()) return null;
        return release.getOp();
    }

    private static boolean arithmetic(Value v, int depth) {
        if (depth == 0) return false;
        return switch (v.vt) {
            case LOCAL -> true;
            case CONSTANT -> ((Constant) v).value instanceof Number;
            case ADD, SUB, MUL, SHL, SHR, USHR, AND, OR, XOR ->
                arithmetic(v.getOp1(), depth - 1) && arithmetic(v.getOp2(), depth - 1);
            default -> false;
        };
    }

    private static boolean sameLiteral(Value value, DexType expected) {
        return value instanceof Constant c && c.value instanceof DexType type && type.desc.equals(expected.desc);
    }

    // DEX can start a protected range at the first throwing instruction.
    // Include preceding straight-line local arithmetic so the JVM also sees
    // a cleanup edge from a constant load. Never cross a label or another
    // control transfer, side effect, resolution or throwing expression.
    static Trap cleanup(IrMethod method) {
        if (method.traps.size() != 1) return null;
        Trap trap = method.traps.get(0);
        Value lock = cleanupLock(trap);
        if (lock == null) return null;
        // A shared return after monitor-exit can also be reached from a
        // branch that never acquired the lock. The JVM merges locals from
        // every protected instruction, even a nonthrowing return. Let the
        // normal trimmer split the range around that unlocked path.
        for (Stmt p = trap.start; p != trap.end; p = p.getNext()) {
            if (p.st != Stmt.ST.RETURN_VOID || !(p.getPre() instanceof LabelStmt)) continue;
            Stmt previous = p.getPre();
            while (previous instanceof LabelStmt) previous = previous.getPre();
            if (previous != null && previous.st == Stmt.ST.UNLOCK) return null;
        }
        Stmt enter = trap.start.getPre();
        while (enter != null && enter.st == Stmt.ST.ASSIGN && enter.getOp1() instanceof Local
                && enter.getOp1() != lock && arithmetic(enter.getOp2(), 8)) enter = enter.getPre();
        if (enter == null || enter.st != Stmt.ST.LOCK) return null;
        if (lock instanceof Constant c && c.value instanceof DexType type) {
            if (!sameLiteral(enter.getOp(), type)) return null;
            // Store the class once, at the original evaluation point. Both
            // normal and exceptional exits must use that exact reference.
            // Limit this to a single entry, before any branch or other code.
            for (Stmt p : method.stmts) {
                if (p == enter) break;
                if (p.st != Stmt.ST.LABEL && p.st != Stmt.ST.IDENTITY) return null;
            }
            for (Stmt p = enter.getNext(); p != null; p = p.getNext())
                if (p.st == Stmt.ST.LOCK || (p.st == Stmt.ST.UNLOCK && !sameLiteral(p.getOp(), type))) return null;
            var saved = Exprs.nLocal("classLock");
            saved.valueType = "Ljava/lang/Class;";
            method.locals.add(saved);
            method.stmts.insertBefore(enter, Stmts.nAssign(saved, enter.getOp()));
            enter.setOp(saved);
            for (Stmt p = enter.getNext(); p != null; p = p.getNext())
                if (p.st == Stmt.ST.UNLOCK) p.setOp(saved);
        } else if (!(lock instanceof Local) || enter.getOp() != lock) return null;

        if (enter.getNext() != trap.start) {
            trap.start = Stmts.nLabel();
            method.stmts.insertBefore(enter.getNext(), trap.start);
        }
        return trap;
    }
}
