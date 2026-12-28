import android.database.Cursor;
import android.database.sqlite.*;
import java.io.File;
import java.util.Arrays;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicBoolean;

/** android.database.sqlite over the host's system SQLite; run by framework_sqlite_test.cpp through JNI. */
public final class SQLiteTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }
  private static void checkpoint(SQLiteDatabase db) {
    try (Cursor c = db.rawQuery("PRAGMA wal_checkpoint(TRUNCATE)", null)) {
      check(c.moveToFirst() && c.getInt(0) == 0, "WAL checkpoint");
    }
  }
  private static void scatteredReads(String directory, boolean wal) {
    var file = new File(directory, wal ? "scatter-wal.db" : "scatter.db");
    try (var db = SQLiteDatabase.openOrCreateDatabase(file.getPath(), null)) {
      if (wal) check(db.enableWriteAheadLogging(), "enable WAL for scattered reads");
      db.execSQL("CREATE TABLE messages(id INTEGER PRIMARY KEY, sent INTEGER, data BLOB)");
      db.execSQL("WITH RECURSIVE n(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM n WHERE x<8192) "
          + "INSERT INTO messages SELECT x, (x*7919)%8192, zeroblob(960) FROM n");
      db.execSQL("CREATE INDEX by_date ON messages(sent)");
      if (wal) checkpoint(db);
      long large = file.length();
      check(large > 2 * 1024 * 1024, "database exceeds the read threshold");
      try (var other = SQLiteDatabase.openDatabase(file.getPath(), null, SQLiteDatabase.OPEN_READONLY);
           var sum = other.compileStatement("SELECT sum(length(data)) FROM messages INDEXED BY by_date")) {
        check(sum.simpleQueryForLong() == 8192L * 960, "scattered index reads");
        // An idle second connection must not pin a Windows file view across transactions.
        db.execSQL("DELETE FROM messages WHERE id>16");
        db.execSQL("VACUUM");
        if (wal) checkpoint(db);
        check(file.length() < large, "vacuum can shrink an open database");
        check(sum.simpleQueryForLong() == 16L * 960, "reader sees the vacuumed database");
        db.execSQL("UPDATE messages SET data = zeroblob(2048)");
        check(sum.simpleQueryForLong() == 16L * 2048, "reader sees new pages");
        check(other.isDatabaseIntegrityOk(), "database intact after resize");
      }
    }
  }
  private interface Action { void run() throws Exception; }
  private static <T extends Throwable> T expect(Class<T> type, Action action, String message) {
    try {
      action.run();
    } catch (Throwable thrown) {
      if (type.isInstance(thrown)) return type.cast(thrown);
      throw new AssertionError(message + ": unexpected " + thrown, thrown);
    }
    throw new AssertionError(message + ": nothing thrown");
  }
  private static void resultRows(SQLiteDatabase db) {
    // Exercise full and partial integer batches and a storage-class change in
    // the middle of a row. No row may be skipped, repeated or narrowed to int.
    String series = "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<1100) ";
    try (Cursor c = db.rawQuery(series + "SELECT i, -5000000000-i, CASE i WHEN 725 THEN 'text' "
        + "WHEN 726 THEN NULL WHEN 727 THEN 0.5 WHEN 728 THEN x'FF' ELSE i*2 END FROM n", null)) {
      check(c.getCount() == 1100, "batched row count");
      for (int i = 1; i <= 1100; ++i) {
        check(c.moveToNext() && c.getLong(0) == i && c.getLong(1) == -5000000000L - i, "batched integers");
        switch (i) {
          case 725 -> check("text".equals(c.getString(2)), "text after integers");
          case 726 -> check(c.isNull(2), "NULL after integers");
          case 727 -> check(c.getDouble(2) == 0.5, "double after integers");
          case 728 -> check(c.getBlob(2)[0] == -1, "blob after integers");
          default -> check(c.getLong(2) == i * 2L, "integer after mixed rows");
        }
      }
    }
    try (Cursor c = db.rawQuery(series + "SELECT CASE WHEN i=900 THEN abs(-9223372036854775808) ELSE i END FROM n", null)) {
      expect(SQLiteException.class, c::getCount, "an error after a batch still reaches the cursor");
    }
    // A scalar consumes the first row only. The second row would raise integer overflow.
    String sql = "SELECT 7, 'unused' UNION ALL SELECT abs(-9223372036854775808), 'later'";
    try (var statement = db.compileStatement(sql)) {
      check(statement.simpleQueryForLong() == 7 && "7".equals(statement.simpleQueryForString()),
          "scalar reads just the first cell and releases the statement");
    }
    try (Cursor c = db.rawQuery(sql, null)) {
      expect(SQLiteException.class, c::getCount, "cursors still evaluate every row");
    }
    try (var statement = db.compileStatement("SELECT NULL UNION ALL SELECT 1")) {
      check(statement.simpleQueryForString() == null && statement.simpleQueryForLong() == 0, "scalar NULL");
    }
    // RETURNING is available from SQLite 3.35. Some older Windows hosts lack it.
    try (var version = db.compileStatement("SELECT sqlite_version()")) {
      String[] parts = version.simpleQueryForString().split("\\.");
      if (Integer.parseInt(parts[0]) > 3 || Integer.parseInt(parts[1]) >= 35) {
        db.setForeignKeyConstraintsEnabled(true);
        db.execSQL("CREATE TABLE child(pid INTEGER REFERENCES t(id) DEFERRABLE INITIALLY DEFERRED)");
        try (var insert = db.compileStatement("INSERT INTO child VALUES(1),(999) RETURNING pid")) {
          expect(SQLiteConstraintException.class, insert::simpleQueryForLong, "scalar propagates a late commit error");
        }
        check(count(db, "child") == 0, "failed scalar write rolls back");
        try (var insert = db.compileStatement("INSERT INTO child VALUES(1),(2) RETURNING pid")) {
          check(insert.simpleQueryForLong() == 1 && count(db, "child") == 2, "all rows of a scalar write commit");
        }
        db.execSQL("DROP TABLE child");
        db.setForeignKeyConstraintsEnabled(false);
      }
    }
    try (var c = (SQLiteCursor) db.rawQuery("SELECT data, name FROM t WHERE id >= ? ORDER BY id",
                                            new String[]{"1"})) {
      check(c.getCount() == 2 && c.moveToFirst(), "both rows copied from SQLite");
      var window = c.getWindow();
      byte[] blob = c.getBlob(0);
      blob[0] = 42;
      check(c.getBlob(0)[0] == 1, "reading a BLOB does not expose the backing bytes");
      c.setSelectionArguments(new String[]{"9"});
      check(c.requery() && c.getCount() == 0 && c.getWindow() == window && window.getNumRows() == 0,
          "empty requery clears the same window");
      c.setSelectionArguments(new String[]{"2"});
      check(c.requery() && c.moveToFirst() && c.isNull(0) && "beta".equals(c.getString(1)), "requery refills window");
      var custom = new android.database.CursorWindow("custom") {
        boolean wrote;
        @Override public boolean putString(String value, int row, int col) {
          wrote = true;
          return super.putString(value, row, col);
        }
      };
      c.setWindow(custom);
      check(c.getCount() == 1 && custom.wrote && "beta".equals(custom.getString(0, 1)), "custom window callbacks");
    }
  }

  private static long count(SQLiteDatabase db, String table) {
    try (Cursor c = db.rawQuery("SELECT COUNT(*) FROM " + table, null)) {
      check(c.moveToNext(), "count row");
      return c.getLong(0);
    }
  }

  // A writer may wait for a UI read before it decides whether to commit.
  // Always release the transaction on timeout so a regression cannot hang the suite.
  private static void checkSnapshot(SQLiteDatabase db, boolean commit, long expected) throws Exception {
    if (commit) db.beginTransaction();
    else db.beginTransactionNonExclusive();
    var result = new FutureTask<Long>(() -> {
      check(db.isOpen() && !db.inTransaction(), "reader has no transaction");
      try (var statement = db.compileStatement("select count(*) from items where id >= ?")) {
        statement.bindLong(1, 1);
        check(statement.simpleQueryForLong() == expected, "statement reads the last commit");
      }
      return count(db, "items");
    });
    var other = new Thread(result);
    try {
      db.execSQL("INSERT INTO items DEFAULT VALUES");
      check(count(db, "items") == expected + 1, "writer sees its own row");
      db.beginTransaction();
      try { db.setTransactionSuccessful(); } finally { db.endTransaction(); }
      other.start();
      check(result.get(5, TimeUnit.SECONDS) == expected, "cursor reads before writer ends");
      if (commit) db.setTransactionSuccessful();
    } finally {
      db.endTransaction();
      other.join(5000);
    }
    check(count(db, "items") == expected + (commit ? 1 : 0), "commit or rollback visible");
  }

  private static void checkPrimary(SQLiteDatabase db, String sql, long expected) throws Exception {
    var started = new CountDownLatch(1);
    var result = new FutureTask<Long>(() -> {
      started.countDown();
      try (var statement = db.compileStatement(sql)) {
        return statement.simpleQueryForLong();
      }
    });
    var other = new Thread(result);
    db.beginTransaction();
    try {
      other.start();
      check(started.await(5, TimeUnit.SECONDS), "worker started");
      expect(TimeoutException.class, () -> result.get(150, TimeUnit.MILLISECONDS), "must wait for primary");
    } finally {
      db.endTransaction();
      other.join(5000);
    }
    check(result.get(5, TimeUnit.SECONDS) == expected, "reader used primary for " + sql);
  }

  private static void checkReaderTurn() throws Exception {
    try (var db = SQLiteDatabase.create(null)) {
      db.execSQL("CREATE TABLE turns (id INTEGER PRIMARY KEY)");
      try (var query = db.compileStatement("SELECT count(*) FROM turns")) {
        for (int i = 0; i < 8; ++i) {
          var result = new FutureTask<Long>(query::simpleQueryForLong);
          var reader = new Thread(result);
          db.beginTransaction();
          try {
            db.execSQL("INSERT INTO turns DEFAULT VALUES");
            reader.start();
            // A prepared query needs just one turn on this non-WAL database.
            long start = System.nanoTime();
            while (reader.getState() != Thread.State.WAITING && !result.isDone()
                && System.nanoTime() - start < TimeUnit.SECONDS.toNanos(5)) Thread.sleep(1);
            check(reader.getState() == Thread.State.WAITING, "reader queued behind writer");
            db.setTransactionSuccessful();
          } finally { db.endTransaction(); }
          db.beginTransactionNonExclusive();
          try {
            db.execSQL("INSERT INTO turns DEFAULT VALUES");
            db.setTransactionSuccessful();
          } finally { db.endTransaction(); }
          check(result.get(5, TimeUnit.SECONDS) == i * 2 + 1, "queued reader runs between transactions");
        }
      }
    }
  }

  private static void wal(String directory) throws Exception {
    File file = new File(directory, "wal ü.sqlite3");
    int flags = SQLiteDatabase.CREATE_IF_NECESSARY | SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING;
    try (var db = SQLiteDatabase.openDatabase(file.getPath(), null, flags)) {
      check(db.isWriteAheadLoggingEnabled(), "open flag enabled WAL");
      try (Cursor c = db.rawQuery("PRAGMA journal_mode;", null)) {
        check(c.moveToFirst() && "wal".equalsIgnoreCase(c.getString(0)), "host confirmed WAL");
      }
      db.execSQL("CREATE TABLE items (id INTEGER PRIMARY KEY)");
      db.execSQL("INSERT INTO items DEFAULT VALUES");
      checkSnapshot(db, true, 1);
      checkPrimary(db, "SELECT last_insert_rowid()", 2);
      // A column named like a connection-local function must not disable
      // snapshots for every subsequent transaction on this database.
      db.execSQL("CREATE TABLE audit (changes INTEGER, temp REAL)");
      db.execSQL("INSERT INTO audit VALUES (7, 1.5)");
      checkPrimary(db, "SELECT changes()", 1);
      checkPrimary(db, "SELECT [changes] /* local */ ()", 1);
      checkSnapshot(db, false, 2);
      var readColumn = new FutureTask<Long>(() -> {
        try (var query = db.compileStatement("SELECT changes FROM audit")) {
          return query.simpleQueryForLong();
        }
      });
      db.beginTransaction();
      try {
        db.execSQL("UPDATE audit SET changes = 8");
        new Thread(readColumn).start();
        check(readColumn.get(5, TimeUnit.SECONDS) == 7, "ordinary column reads the last commit");
      } finally { db.endTransaction(); }
      db.execSQL("ALTER TABLE items ADD COLUMN label TEXT");
      checkSnapshot(db, true, 2);
      db.disableWriteAheadLogging();
      check(!db.isWriteAheadLoggingEnabled(), "secondary closed before disabling WAL");
      checkPrimary(db, "SELECT count(*) FROM items", 3);
      check(db.enableWriteAheadLogging(), "WAL re-enabled");
      checkSnapshot(db, false, 3);
      try (Cursor c = db.rawQuery("PRAGMA wal_checkpoint(TRUNCATE)", null)) {
        check(c.moveToFirst() && c.getInt(0) == 0, "checkpoint finished");
      }
      checkSnapshot(db, false, 3);
      db.execSQL("VACUUM");
      checkSnapshot(db, false, 3);
      // Refresh planner statistics with an existing reader. The following
      // writer can still wait for a concurrent read of the last commit.
      db.execSQL("ANALYZE main.items");
      checkSnapshot(db, false, 3);
      try (Cursor c = db.rawQuery("PRAGMA analysis_limit=100", null)) { c.getCount(); }
      checkSnapshot(db, false, 3);
      try (Cursor c = db.rawQuery("PRAGMA main.optimize", null)) { c.getCount(); }
      checkSnapshot(db, false, 3);
      try (Cursor c = db.rawQuery("PRAGMA main.incremental_vacuum(1)", null)) { c.getCount(); }
      checkSnapshot(db, false, 3);
      for (String sql : new String[]{"PRAGMA auto_vacuum", "PRAGMA main.freelist_count", "PRAGMA mmap_size",
                                     "PRAGMA quick_check(1)"}) {
        try (Cursor c = db.rawQuery(sql, null)) { c.getCount(); }
      }
      checkSnapshot(db, false, 3);
      try (Cursor c = db.rawQuery("PRAGMA main.journal_mode=DELETE", null)) {
        check(c.moveToFirst() && !db.isWriteAheadLoggingEnabled(), "direct journal mode change");
      }
      try (Cursor c = db.rawQuery("PRAGMA journal_mode(WAL)", null)) {
        check(c.moveToFirst() && db.isWriteAheadLoggingEnabled(), "direct WAL request");
      }
      checkSnapshot(db, false, 3);

      // An unqualified name may now resolve to a different table on the primary.
      db.execSQL("CREATE TEMP TABLE items (id INTEGER PRIMARY KEY)");
      db.execSQL("ANALYZE main");
      db.execSQL("VACUUM");
      checkPrimary(db, "SELECT count(*) FROM items", 0);
    }
    try (var db = SQLiteDatabase.openDatabase(file.getPath(), null, flags)) {
      db.execSQL("CREATE TABLE [temp].items (id INTEGER PRIMARY KEY)");
      checkPrimary(db, "SELECT count(*) FROM items", 0);
    }
    try (var db = SQLiteDatabase.openDatabase(file.getPath(), null, flags)) {
      db.execSQL("ATTACH DATABASE ':memory:' AS aux");
      db.execSQL("CREATE TABLE aux.attached (id INTEGER PRIMARY KEY)");
      checkPrimary(db, "SELECT count(*) FROM aux.attached", 0);
    }
    try (var db = SQLiteDatabase.openDatabase(file.getPath(), null, flags)) {
      db.execSQL("PRAGMA reverse_unordered_selects = ON");
      checkPrimary(db, "SELECT count(*) FROM items", 3);
    }
    try (var db = SQLiteDatabase.openDatabase(file.getPath(), null, SQLiteDatabase.OPEN_READONLY)) {
      check(!db.enableWriteAheadLogging(), "read-only database refuses WAL");
      check(count(db, "items") == 3, "only committed rows survive reopen");
    }
    try (var db = SQLiteDatabase.openDatabase("", null, flags)) {
      check(!db.isWriteAheadLoggingEnabled(), "SQLite declines WAL on a temporary database");
    }
  }

  private static void transactionListeners(SQLiteDatabase db) {
    class Listener implements SQLiteTransactionListener {
      String events = "";
      String fail;
      private void record(String event) {
        events += event;
        if (event.equals(fail)) throw new IllegalArgumentException(event);
      }
      public void onBegin() { record("B"); }
      public void onCommit() { record("C"); }
      public void onRollback() { record("R"); }
    }
    var listener = new Listener();
    db.beginTransactionWithListener(listener);
    db.beginTransactionWithListenerNonExclusive(listener);
    db.execSQL("DELETE FROM t");
    db.endTransaction();
    db.setTransactionSuccessful();
    db.endTransaction();
    check(listener.events.equals("BBRR") && count(db, "t") == 3, "nested failure rolls back both listeners");

    for (String event : new String[]{"B", "C", "R"}) {
      listener.fail = event;
      listener.events = "";
      expect(IllegalArgumentException.class, () -> {
        db.beginTransactionWithListener(listener);
        db.execSQL("DELETE FROM t");
        if (event.equals("C")) db.setTransactionSuccessful();
        db.endTransaction();
      }, "listener exception propagates");
      check(!db.inTransaction() && count(db, "t") == 3, "listener failure releases transaction and rolls back");
    }
    listener.fail = null;
    listener.events = "";
    db.beginTransactionWithListenerNonExclusive(listener);
    db.setTransactionSuccessful();
    db.endTransaction();
    check(listener.events.equals("BC"), "commit listener after recovery");
  }

  public static void run(String directory) throws Exception {
    var db = SQLiteDatabase.create(null);
    check(!db.enableWriteAheadLogging(), "in-memory database refuses WAL");
    db.execSQL("CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, score REAL, data BLOB, note TEXT, v, w);");
    db.execSQL("INSERT INTO t(name, score, data, note) VALUES(?, ?, ?, ?)",
               new Object[]{"alpha", 1.5f, new byte[]{1, 2, 3}, null});
    db.execSQL("INSERT INTO t(name, v, w) VALUES(?, ?, ?)", new Object[]{"beta", 7, true});
    try (Cursor c = db.rawQuery("SELECT id, name, score, data, note FROM t WHERE name = ?", new String[]{"alpha"})) {
      check(c instanceof SQLiteCursor && c.getColumnCount() == 5 && c.getColumnName(2).equals("score"), "query columns");
      check(c.getCount() == 1 && c.moveToNext() && c.getPosition() == 0, "one matching row");
      var window = ((SQLiteCursor) c).getWindow();
      int[] types = new int[5];
      for (int i = 0; i < 5; ++i) types[i] = window.getType(c.getPosition(), i);
      check(Arrays.equals(types, new int[]{Cursor.FIELD_TYPE_INTEGER, Cursor.FIELD_TYPE_STRING, Cursor.FIELD_TYPE_FLOAT,
                                           Cursor.FIELD_TYPE_BLOB, Cursor.FIELD_TYPE_NULL}), "SQLite storage classes");
      check(c.getInt(0) == 1 && c.getString(1).equals("alpha") && c.getDouble(2) == 1.5 && c.getString(2).equals("1.5")
          && Arrays.equals(c.getBlob(3), new byte[]{1, 2, 3}) && c.isNull(4), "row values");
      check(c.getColumnIndex("t.name") == 1 && c.getColumnIndex("NAME") == -1, "SQLiteCursor column names are exact");
      check(!c.moveToNext() && c.isAfterLast(), "rows end");
    }
    resultRows(db);
    try (Cursor c = db.rawQuery("SELECT v, w FROM t WHERE name = 'beta'", null)) {
      check(c.moveToNext() && c.getType(0) == Cursor.FIELD_TYPE_INTEGER && c.getLong(0) == 7
          && c.getType(1) == Cursor.FIELD_TYPE_INTEGER && c.getLong(1) == 1, "Integer and Boolean bind as integers");
    }

    // ContentValues helpers (ExoPlayer's cache index and version table).
    db.execSQL("CREATE TABLE kv(k TEXT PRIMARY KEY, v INTEGER, b BLOB)");
    var values = new android.content.ContentValues();
    values.put("k", "one"); values.put("v", 1); values.put("b", new byte[]{9});
    check(db.insert("kv", null, values) > 0, "insert returns the row id");
    expect(SQLiteConstraintException.class, () -> db.insertOrThrow("kv", null, values), "insertOrThrow throws");
    values.put("v", 2);
    check(db.replaceOrThrow("kv", null, values) > 0 && android.database.DatabaseUtils.queryNumEntries(db, "kv") == 1, "replace");
    var changed = new android.content.ContentValues();
    changed.put("v", 5);
    check(db.update("kv", changed, "k = ?", new String[]{"one"}) == 1, "update counts rows");
    try (Cursor c = db.query("kv", new String[]{"k", "v"}, "v > ?", new String[]{"4"}, null, null, "k")) {
      check(c.moveToNext() && c.getString(0).equals("one") && c.getLong(1) == 5 && !c.moveToNext(), "query builds SELECT");
    }
    check(android.database.DatabaseUtils.longForQuery(db, "SELECT v FROM kv WHERE k = ?", new String[]{"one"}) == 5, "longForQuery");
    expect(SQLiteDoneException.class, () -> android.database.DatabaseUtils.stringForQuery(db, "SELECT k FROM kv WHERE v = 0", null),
        "a simple query without rows throws SQLiteDoneException");
    check(db.delete("kv", "k = ?", new String[]{"one"}) == 1 && android.database.DatabaseUtils.queryNumEntries(db, "kv") == 0,
        "delete counts rows");

    // GameAnalytics runs DDL and writes through rawQuery; AOSP executes them on the first move.
    Cursor lazy = db.rawQuery("INSERT OR REPLACE INTO t(name) VALUES(?);", new String[]{"lazy"});
    check(count(db, "t") == 2, "rawQuery compiles without executing");
    check(!lazy.moveToNext() && lazy.getCount() == 0 && count(db, "t") == 3, "the first move runs the statement");
    lazy.close();

    var constraint = expect(SQLiteConstraintException.class,
        () -> db.execSQL("INSERT INTO t(name) VALUES('alpha')"), "unique names");
    check(constraint.getMessage().equals("UNIQUE constraint failed: t.name (code 2067 SQLITE_CONSTRAINT)"),
          "AOSP error text: " + constraint.getMessage());
    var compile = expect(SQLiteException.class, () -> db.rawQuery("SELECT * FROM missing", null), "missing table");
    check(compile.getMessage().equals("no such table: missing (code 1 SQLITE_ERROR): , while compiling: SELECT * FROM missing"),
          "compile errors name the SQL: " + compile.getMessage());
    var rows = expect(SQLiteException.class, () -> db.execSQL("SELECT 1"), "execSQL rows");
    check(rows.getMessage().endsWith("Queries can be performed using SQLiteDatabase query or rawQuery methods only."),
          "execSQL refuses queries");
    expect(IllegalArgumentException.class, () -> db.rawQuery("SELECT ?", new String[]{null}), "null selection args");
    expect(IllegalArgumentException.class, () -> db.execSQL("SELECT 1 WHERE 1 = ?", new Object[]{1, 2}), "extra args");

    db.execSQL("BEGIN;");
    check(db.inTransaction(), "BEGIN starts the session transaction");
    db.execSQL("DELETE FROM t");
    db.execSQL("ROLLBACK");
    check(!db.inTransaction() && count(db, "t") == 3, "ROLLBACK restores rows");
    transactionListeners(db);
    db.beginTransaction();
    db.beginTransaction();
    db.execSQL("DELETE FROM t WHERE name = 'beta'");
    db.endTransaction();
    db.setTransactionSuccessful();
    db.endTransaction();
    check(count(db, "t") == 3, "an unsuccessful nested transaction rolls back the outer one");
    db.execSQL("BEGIN;");
    db.execSQL("DELETE FROM t WHERE name = 'lazy'");
    db.execSQL("COMMIT");
    check(count(db, "t") == 2, "COMMIT keeps changes");
    // DatabaseUtils (API 28+): a ROLLBACK ... TO savepoint is an ordinary statement.
    db.beginTransaction();
    db.execSQL("SAVEPOINT sp");
    db.execSQL("DELETE FROM t");
    db.execSQL("ROLLBACK TO sp");
    check(db.inTransaction() && count(db, "t") == 2, "ROLLBACK TO a savepoint keeps the session transaction");
    db.setTransactionSuccessful();
    db.endTransaction();
    check(!db.inTransaction() && count(db, "t") == 2, "the outer transaction still commits");
    expect(IllegalStateException.class, () -> db.execSQL("COMMIT"), "COMMIT without a transaction");

    // One connection: another thread waits while a transaction holds it.
    db.beginTransaction();
    var started = new CountDownLatch(1);
    var finished = new AtomicBoolean();
    var other = new Thread(() -> {
      started.countDown();
      count(db, "t");
      finished.set(true);
    });
    other.start();
    check(started.await(5, TimeUnit.SECONDS), "reader started");
    Thread.sleep(100);
    check(!finished.get(), "readers wait for the open transaction");
    db.setTransactionSuccessful();
    db.endTransaction();
    other.join(5000);
    check(finished.get(), "the reader proceeds after the transaction");

    var insert = db.compileStatement("INSERT INTO t(name) VALUES(?)");
    insert.bindString(1, "gamma");
    check(insert.executeInsert() == 3, "executeInsert returns the row id");
    var update = db.compileStatement("UPDATE t SET note = ? WHERE id > ?");
    update.bindString(1, "n");
    update.bindLong(2, 0);
    check(update.executeUpdateDelete() == 3, "executeUpdateDelete counts rows");
    db.close();
    check(!db.isOpen(), "closed");
    expect(IllegalStateException.class, () -> db.rawQuery("SELECT 1", null), "closed databases refuse work");

    scatteredReads(directory, false);
    scatteredReads(directory, true);
    var file = new File(directory, "ga ü.sqlite3");
    var disk = SQLiteDatabase.openOrCreateDatabase(file.getPath(), null);
    check(disk.getPath().equals(file.getPath()) && !disk.isReadOnly(), "file database path");
    disk.execSQL("CREATE TABLE IF NOT EXISTS ga_state(key CHAR(255) PRIMARY KEY NOT NULL, value TEXT);");
    disk.execSQL("INSERT OR REPLACE INTO ga_state (key, value) VALUES(?, ?);", new Object[]{"k", "ü😀"});
    disk.close();
    check(file.isFile() && file.length() > 0, "database file written");
    var readOnly = SQLiteDatabase.openDatabase(file.getPath(), null, SQLiteDatabase.OPEN_READONLY);
    try (Cursor c = readOnly.rawQuery("SELECT value FROM ga_state WHERE key = ?", new String[]{"k"})) {
      check(c.moveToNext() && c.getString(0).equals("ü😀"), "UTF-16 text round-trips through the file");
    }
    expect(SQLiteException.class, () -> readOnly.execSQL("DELETE FROM ga_state"), "read-only writes");
    readOnly.close();
    expect(SQLiteCantOpenDatabaseException.class,
        () -> SQLiteDatabase.openDatabase(new File(directory, "missing/x.db").getPath(), null, SQLiteDatabase.OPEN_READWRITE),
        "missing directories cannot open");
    // SQLiteConnection.nativeOpen: CREATE_IF_NECESSARY opens read-write and creates, even with OPEN_READONLY.
    var created = new File(directory, "readonly-create.db");
    var both = SQLiteDatabase.openDatabase(created.getPath(), null,
        SQLiteDatabase.OPEN_READONLY | SQLiteDatabase.CREATE_IF_NECESSARY);
    check(both.isReadOnly() && created.isFile(), "OPEN_READONLY | CREATE_IF_NECESSARY creates the database");
    both.close();
    wal(directory);
    checkReaderTurn();
  }
}
