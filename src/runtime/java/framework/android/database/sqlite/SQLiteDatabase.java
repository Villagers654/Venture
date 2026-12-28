package android.database.sqlite;

import android.database.Cursor;
import android.os.CancellationSignal;
import android.util.Pair;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.locks.ReentrantLock;
import java.util.regex.Pattern;

/**
 * AOSP android.database.sqlite.SQLiteDatabase over the host's system SQLite.
 * A transaction holds the primary connection until it ends. With write-ahead
 * logging, other threads can read the last commit on a read-only connection. BEGIN,
 * COMMIT/END and ROLLBACK statements drive the same transaction stack as
 * beginTransaction()/endTransaction() (SQLiteSession.executeSpecial). The
 * LOCALIZED and UNICODE collations are not registered.
 */
public final class SQLiteDatabase extends SQLiteClosable {
  public static final int OPEN_READWRITE = 0x00000000;
  public static final int OPEN_READONLY = 0x00000001;
  public static final int NO_LOCALIZED_COLLATORS = 0x00000010;
  public static final int CREATE_IF_NECESSARY = 0x10000000;
  public static final int ENABLE_WRITE_AHEAD_LOGGING = 0x20000000;
  public static final String MEMORY_DB_PATH = ":memory:";

  public interface CursorFactory {
    Cursor newCursor(SQLiteDatabase db, SQLiteCursorDriver masterQuery, String editTable, SQLiteQuery query);
  }

  private static final class Transaction {
    final Transaction parent;
    boolean marked, childFailed;
    final SQLiteTransactionListener listener;
    Transaction(Transaction parent, SQLiteTransactionListener listener) {
      this.parent = parent;
      this.listener = listener;
    }
  }

  private final String path;
  private final int flags;
  private final CursorFactory factory;
  private final ReentrantLock connection = new ReentrantLock(true);
  private final AtomicInteger waitingStatements = new AtomicInteger();
  private volatile long handle;
  private Transaction transaction;
  private volatile boolean writeAheadLogging;
  // A reader never waits for the primary while holding this monitor,
  // including when the extra connection cannot be opened.
  private final Object readerLock = new Object();
  private long reader;
  // Published after a successful outer BEGIN and cleared before COMMIT or ROLLBACK.
  private volatile boolean allowSnapshot;
  // Once the primary has private schema or settings, keep using it until reopen.
  private boolean primaryOnly;

  private SQLiteDatabase(String path, int flags, CursorFactory factory) {
    this.path = path;
    this.flags = flags;
    this.factory = factory;
  }

  public static SQLiteDatabase openDatabase(String path, CursorFactory factory, int flags) {
    var db = new SQLiteDatabase(path, flags, factory);
    // SQLiteConnection.nativeOpen: SQLite accepts READONLY, READWRITE or
    // READWRITE|CREATE, and CREATE_IF_NECESSARY takes precedence.
    int sqliteFlags = (flags & CREATE_IF_NECESSARY) != 0 ? SQLiteNative.OPEN_READWRITE | SQLiteNative.OPEN_CREATE
        : (flags & OPEN_READONLY) != 0 ? SQLiteNative.OPEN_READONLY : SQLiteNative.OPEN_READWRITE;
    db.handle = db.openConnection(sqliteFlags);
    if ((flags & ENABLE_WRITE_AHEAD_LOGGING) != 0) {
      try { db.enableWriteAheadLogging(); }
      catch (RuntimeException failure) { db.close(); throw failure; }
    }
    return db;
  }
  private long openConnection(int sqliteFlags) {
    byte[] utf8 = path.getBytes(StandardCharsets.UTF_8);
    return SQLiteNative.open(Arrays.copyOf(utf8, utf8.length + 1), sqliteFlags);
  }
  public static SQLiteDatabase openOrCreateDatabase(File file, CursorFactory factory) {
    return openOrCreateDatabase(file.getPath(), factory);
  }
  public static SQLiteDatabase openOrCreateDatabase(String path, CursorFactory factory) {
    return openDatabase(path, factory, CREATE_IF_NECESSARY);
  }
  /** An in-memory database, deleted when closed. */
  public static SQLiteDatabase create(CursorFactory factory) {
    return openDatabase(MEMORY_DB_PATH, factory, CREATE_IF_NECESSARY);
  }

  /** The database file and its journal, WAL and super-journal files. */
  public static boolean deleteDatabase(File file) {
    if (file == null) throw new IllegalArgumentException("file must not be null");
    boolean deleted = file.delete();
    deleted |= new File(file.getPath() + "-journal").delete();
    deleted |= new File(file.getPath() + "-shm").delete();
    deleted |= new File(file.getPath() + "-wal").delete();
    File dir = file.getParentFile();
    if (dir != null) {
      String prefix = file.getName() + "-mj";
      File[] files = dir.listFiles((d, n) -> n.startsWith(prefix));
      if (files != null)
        for (File f : files) deleted |= f.delete();
    }
    return deleted;
  }

  public String getPath() { return path; }
  public int getVersion() {
    try (Cursor c = rawQuery("PRAGMA user_version;", null)) {
      return c.moveToFirst() ? c.getInt(0) : 0;
    }
  }
  public void setVersion(int version) { execSQL("PRAGMA user_version = " + version); }
  public boolean needUpgrade(int newVersion) { return newVersion > getVersion(); }
  private long pragmaLong(String sql) {
    try (Cursor c = rawQuery(sql, null)) {
      return c.moveToFirst() ? c.getLong(0) : 0;
    }
  }
  /** AOSP: max_page_count times page_size; the size is rounded up to whole pages. */
  public long getMaximumSize() { return pragmaLong("PRAGMA max_page_count;") * getPageSize(); }
  public long setMaximumSize(long numBytes) {
    long pageSize = getPageSize();
    long numPages = numBytes / pageSize;
    if ((numBytes % pageSize) != 0) numPages++;
    return pragmaLong("PRAGMA max_page_count = " + numPages + ";") * pageSize;
  }
  public long getPageSize() { return pragmaLong("PRAGMA page_size;"); }
  public void setPageSize(long numBytes) { execSQL("PRAGMA page_size = " + numBytes); }
  public void setForeignKeyConstraintsEnabled(boolean enable) {
    execSQL("PRAGMA foreign_keys = " + (enable ? "ON" : "OFF"));
  }
  /** Android collation locales are an ICU table here SQLite has none of; the default collation stays. */
  public void setLocale(java.util.Locale locale) {
    if (locale == null) throw new IllegalArgumentException("locale must not be null.");
  }
  public boolean isDatabaseIntegrityOk() {
    try (Cursor c = rawQuery("PRAGMA integrity_check(1);", null)) {
      return c.moveToFirst() && "ok".equalsIgnoreCase(c.getString(0));
    }
  }
  public static final int MAX_SQL_CACHE_SIZE = 100;
  /** Android's prepared-statement cache bound; SQLite here prepares each statement on use. */
  public void setMaxSqlCacheSize(int cacheSize) {
    if (cacheSize > MAX_SQL_CACHE_SIZE || cacheSize < 0)
      throw new IllegalStateException("expected value between 0 and " + MAX_SQL_CACHE_SIZE);
  }
  /** AOSP refuses write-ahead logging for read-only and in-memory databases. */
  public boolean enableWriteAheadLogging() {
    if (isReadOnly() || MEMORY_DB_PATH.equals(path)) return false;
    if (writeAheadLogging) return true;
    connection.lock();
    try {
      if (!writeAheadLogging) setJournalMode("WAL");
      return writeAheadLogging;
    } finally { connection.unlock(); }
  }
  public void disableWriteAheadLogging() {
    if (!writeAheadLogging) return;
    connection.lock();
    try {
      if (writeAheadLogging) setJournalMode("DELETE");
    } finally { connection.unlock(); }
  }
  private void setJournalMode(String mode) {
    retireReader();
    var rows = new ArrayList<Object[]>();
    SQLiteNative.query(open(), "PRAGMA journal_mode=" + mode, null, rows);
    recordJournalMode(rows);
  }
  private void recordJournalMode(List<Object[]> rows) {
    // SQLite can return the previous mode when it cannot switch.
    writeAheadLogging = !isReadOnly() && !rows.isEmpty() && "wal".equalsIgnoreCase((String) rows.get(0)[0]);
  }
  public boolean isWriteAheadLoggingEnabled() { return writeAheadLogging; }
  /** PRAGMA database_list as (name, file) pairs, main first. */
  public List<Pair<String, String>> getAttachedDbs() {
    var out = new ArrayList<Pair<String, String>>();
    try (Cursor c = rawQuery("PRAGMA database_list;", null)) {
      while (c.moveToNext()) out.add(new Pair<>(c.getString(1), c.getString(2)));
    }
    return out;
  }
  public boolean isReadOnly() { return (flags & OPEN_READONLY) != 0; }
  // SQLiteOpenHelper checks this before handing the same database to a reader.
  public boolean isOpen() { return handle != 0; }
  @Override public void close() {
    connection.lock();
    try {
      retireReader();
      if (handle != 0) SQLiteNative.close(handle);
      handle = 0;
      writeAheadLogging = false;
    } finally { connection.unlock(); }
  }

  public void execSQL(String sql) { execSQL(sql, null); }
  public void execSQL(String sql, Object[] bindArgs) {
    Object[] values = null;
    if (bindArgs != null) {
      values = new Object[bindArgs.length];
      for (int i = 0; i < bindArgs.length; ++i) values[i] = bindValue(bindArgs[i]);
    }
    try (var statement = new SQLiteStatement(this, sql, values)) {
      statement.executeUpdateDelete();
    }
  }
  public static final int CONFLICT_NONE = 0, CONFLICT_ROLLBACK = 1, CONFLICT_ABORT = 2, CONFLICT_FAIL = 3,
      CONFLICT_IGNORE = 4, CONFLICT_REPLACE = 5;
  private static final String[] CONFLICT_VALUES = {"", " OR ROLLBACK ", " OR ABORT ", " OR FAIL ", " OR IGNORE ", " OR REPLACE "};
  // AOSP SQLiteDatabase.insert/replace log and return -1 on SQLException; the OrThrow forms throw.
  public long insert(String table, String nullColumnHack, android.content.ContentValues values) {
    try { return insertWithOnConflict(table, nullColumnHack, values, CONFLICT_NONE); }
    catch (android.database.SQLException e) { android.util.Log.e("SQLiteDatabase", "Error inserting " + values, e); return -1; }
  }
  public long insertOrThrow(String table, String nullColumnHack, android.content.ContentValues values) {
    return insertWithOnConflict(table, nullColumnHack, values, CONFLICT_NONE);
  }
  public long replace(String table, String nullColumnHack, android.content.ContentValues values) {
    try { return insertWithOnConflict(table, nullColumnHack, values, CONFLICT_REPLACE); }
    catch (android.database.SQLException e) { android.util.Log.e("SQLiteDatabase", "Error inserting " + values, e); return -1; }
  }
  public long replaceOrThrow(String table, String nullColumnHack, android.content.ContentValues values) {
    return insertWithOnConflict(table, nullColumnHack, values, CONFLICT_REPLACE);
  }
  public long insertWithOnConflict(String table, String nullColumnHack, android.content.ContentValues initialValues,
                                   int conflictAlgorithm) {
    var sql = new StringBuilder("INSERT").append(CONFLICT_VALUES[conflictAlgorithm]).append(" INTO ").append(table).append('(');
    int size = initialValues != null ? initialValues.size() : 0;
    Object[] args = null;
    if (size > 0) {
      args = new Object[size];
      int i = 0;
      for (String column : initialValues.keySet()) {
        sql.append(i > 0 ? "," : "").append(column);
        args[i++] = bindValue(initialValues.get(column));
      }
      sql.append(") VALUES (");
      for (i = 0; i < size; i++) sql.append(i > 0 ? ",?" : "?");
    } else {
      sql.append(nullColumnHack).append(") VALUES (NULL");
    }
    sql.append(')');
    try (var statement = new SQLiteStatement(this, sql.toString(), args)) { return statement.executeInsert(); }
  }
  public int update(String table, android.content.ContentValues values, String whereClause, String[] whereArgs) {
    return updateWithOnConflict(table, values, whereClause, whereArgs, CONFLICT_NONE);
  }
  public int updateWithOnConflict(String table, android.content.ContentValues values, String whereClause,
                                  String[] whereArgs, int conflictAlgorithm) {
    if (values == null || values.isEmpty()) throw new IllegalArgumentException("Empty values");
    var sql = new StringBuilder("UPDATE ").append(CONFLICT_VALUES[conflictAlgorithm]).append(table).append(" SET ");
    int setValuesSize = values.size(), whereSize = whereArgs != null ? whereArgs.length : 0;
    Object[] args = new Object[setValuesSize + whereSize];
    int i = 0;
    for (String column : values.keySet()) {
      sql.append(i > 0 ? "," : "").append(column).append("=?");
      args[i++] = bindValue(values.get(column));
    }
    for (int j = 0; j < whereSize; j++) args[i++] = whereArgs[j];
    if (whereClause != null && !whereClause.isEmpty()) sql.append(" WHERE ").append(whereClause);
    try (var statement = new SQLiteStatement(this, sql.toString(), args)) { return statement.executeUpdateDelete(); }
  }
  public int delete(String table, String whereClause, String[] whereArgs) {
    String sql = "DELETE FROM " + table + (whereClause != null && !whereClause.isEmpty() ? " WHERE " + whereClause : "");
    try (var statement = new SQLiteStatement(this, sql, whereArgs)) { return statement.executeUpdateDelete(); }
  }
  public Cursor query(String table, String[] columns, String selection, String[] selectionArgs, String groupBy,
                      String having, String orderBy) {
    return query(false, table, columns, selection, selectionArgs, groupBy, having, orderBy, null);
  }
  public Cursor query(String table, String[] columns, String selection, String[] selectionArgs, String groupBy,
                      String having, String orderBy, String limit) {
    return query(false, table, columns, selection, selectionArgs, groupBy, having, orderBy, limit);
  }
  public Cursor query(boolean distinct, String table, String[] columns, String selection, String[] selectionArgs,
                      String groupBy, String having, String orderBy, String limit) {
    return queryWithFactory(null, distinct, table, columns, selection, selectionArgs, groupBy, having, orderBy, limit);
  }
  public Cursor query(boolean distinct, String table, String[] columns, String selection, String[] selectionArgs,
                      String groupBy, String having, String orderBy, String limit, CancellationSignal cancellationSignal) {
    if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
    return query(distinct, table, columns, selection, selectionArgs, groupBy, having, orderBy, limit);
  }
  public Cursor queryWithFactory(CursorFactory cursorFactory, boolean distinct, String table, String[] columns,
                                 String selection, String[] selectionArgs, String groupBy, String having,
                                 String orderBy, String limit) {
    return rawQueryWithFactory(cursorFactory,
        buildQueryString(distinct, table, columns, selection, groupBy, having, orderBy, limit), selectionArgs, table);
  }
  /** AOSP: the first table of a join or table list. */
  public static String findEditTable(String tables) {
    if (tables == null || tables.isEmpty()) throw new IllegalStateException("Invalid tables");
    int spacepos = tables.indexOf(' ');
    int commapos = tables.indexOf(',');
    if (spacepos > 0 && (spacepos < commapos || commapos < 0)) return tables.substring(0, spacepos);
    if (commapos > 0 && (commapos < spacepos || spacepos < 0)) return tables.substring(0, commapos);
    return tables;
  }
  // AOSP SQLiteQueryBuilder.buildQueryString.
  static String buildQueryString(boolean distinct, String tables, String[] columns, String where, String groupBy,
                                 String having, String orderBy, String limit) {
    if ((groupBy == null || groupBy.isEmpty()) && having != null && !having.isEmpty())
      throw new IllegalArgumentException("HAVING clauses are only permitted when using a groupBy clause");
    var query = new StringBuilder(120).append("SELECT ");
    if (distinct) query.append("DISTINCT ");
    if (columns != null && columns.length != 0) query.append(String.join(", ", columns)).append(' ');
    else query.append("* ");
    query.append("FROM ").append(tables);
    appendClause(query, " WHERE ", where);
    appendClause(query, " GROUP BY ", groupBy);
    appendClause(query, " HAVING ", having);
    appendClause(query, " ORDER BY ", orderBy);
    appendClause(query, " LIMIT ", limit);
    return query.toString();
  }
  private static void appendClause(StringBuilder s, String name, String clause) {
    if (clause != null && !clause.isEmpty()) s.append(name).append(clause);
  }
  public SQLiteStatement compileStatement(String sql) { return new SQLiteStatement(this, sql, null); }
  public Cursor rawQuery(String sql, String[] selectionArgs) { return rawQueryWithFactory(null, sql, selectionArgs, null); }
  public Cursor rawQueryWithFactory(CursorFactory cursorFactory, String sql, String[] selectionArgs, String editTable) {
    var driver = new SQLiteDirectCursorDriver(this, sql, editTable);
    return driver.query(cursorFactory != null ? cursorFactory : factory, selectionArgs);
  }

  public Cursor rawQuery(String sql, String[] selectionArgs, CancellationSignal cancellationSignal) {
    return rawQueryWithFactory(null, sql, selectionArgs, null, cancellationSignal);
  }
  public Cursor rawQueryWithFactory(CursorFactory cursorFactory, String sql, String[] selectionArgs, String editTable,
                                    CancellationSignal cancellationSignal) {
    if (cancellationSignal != null) cancellationSignal.throwIfCanceled();
    return rawQueryWithFactory(cursorFactory, sql, selectionArgs, editTable);
  }

  public void beginTransaction() { beginTransactionWithListener(null); }
  public void beginTransactionNonExclusive() { beginTransactionWithListenerNonExclusive(null); }
  public void beginTransactionWithListener(SQLiteTransactionListener listener) {
    begin("BEGIN EXCLUSIVE;", listener);
  }
  public void beginTransactionWithListenerNonExclusive(SQLiteTransactionListener listener) {
    begin("BEGIN IMMEDIATE;", listener);
  }
  public void setTransactionSuccessful() {
    requireTransaction();
    if (transaction.marked)
      throw new IllegalStateException("Cannot perform this operation because the transaction has already been "
          + "marked successful.  The only thing you can do now is call endTransaction().");
    transaction.marked = true;
  }
  public void endTransaction() {
    requireTransaction();
    try {
      var top = transaction;
      boolean successful = top.marked && !top.childFailed;
      // Run callbacks inside the transaction so a failed commit callback rolls back its writes.
      try {
        if (top.listener != null) {
          if (successful) top.listener.onCommit();
          else top.listener.onRollback();
        }
      } catch (RuntimeException | Error e) {
        successful = false;
        throw e;
      } finally {
        transaction = top.parent;
        if (transaction != null) {
          if (!successful) transaction.childFailed = true;
        } else {
          allowSnapshot = false;
          SQLiteNative.execute(open(), successful ? "COMMIT;" : "ROLLBACK;", null, SQLiteNative.RESULT_NONE);
        }
      }
    } finally {
      connection.unlock();  // releases the hold taken by begin()
    }
  }
  public boolean inTransaction() { return connection.isHeldByCurrentThread() && transaction != null; }
  @Override public String toString() { return "SQLiteDatabase: " + path; }

  // CREATE TEMP ... and CREATE TABLE temp.name can shadow a main table.
  // Be conservative around quoted names and comments, but don't disable
  // snapshots for a column named "temp" or "changes" in an ordinary table.
  private static final Pattern TEMP_SCHEMA = Pattern.compile(
      "(?i)^CREATE\\s+TEMP(?:ORARY)?\\b|\\btemp\\b[`'\"\\]]?\\s*(?:\\.|/\\*|--)|^CREATE\\s*(?:/\\*|--)");
  // Only calls to connection-local functions need their owner's state.
  // Allow a closing identifier quote or a comment before the opening paren.
  private static final Pattern LOCAL_READ = Pattern.compile(
      "(?i)\\b(?:changes|total_changes|last_insert_rowid)\\b[`'\"\\]]?\\s*(?:\\(|/\\*|--)"
      + "|\\b(?:temp(?:orary)?|sqlite_temp_master|sqlite_temp_schema|pragma_\\w+)\\b");
  private static final Pattern JOURNAL_CHANGE = Pattern.compile("(?i)^PRAGMA\\s+(?:main\\.)?journal_mode\\s*[=(]");
  // ANALYZE and PRAGMA optimize can update planner statistics. Retire
  // the old reader so the next transaction sees them on a new connection.
  private static final Pattern MAINTENANCE = Pattern.compile(
      "(?i)^(?:ANALYZE|PRAGMA\\s+(?:main\\.)?(?:wal_checkpoint|auto_vacuum|incremental_vacuum|optimize))\\b");
  // These PRAGMAs run on the primary and do not change the result of a plain SELECT.
  private static final Pattern READ_NEUTRAL_PRAGMA = Pattern.compile(
      "(?i)^PRAGMA\\s+(?:main\\.)?(?:journal_mode\\s*;?$|(?:user_version|schema_version|table_info|table_xinfo|"
      + "index_info|index_list|index_xinfo|foreign_keys|foreign_key_list|integrity_check|database_list|"
      + "page_size|max_page_count|page_count|synchronous|busy_timeout|cache_size|wal_autocheckpoint|"
      + "journal_size_limit|quick_check|freelist_count|mmap_size|analysis_limit)\\b)");
  private void retireReader() {
    allowSnapshot = false;
    synchronized (readerLock) {
      if (reader != 0) SQLiteNative.close(reader);
      reader = 0;
    }
  }
  private static boolean starts(String sql, String word) {
    return sql.regionMatches(true, 0, word, 0, word.length());
  }
  // A temporary table can shadow a main table even in an unqualified SELECT.
  // Keep unfamiliar connection settings and attached schemas on their owner.
  private void beforePrimary(String sql) {
    if (primaryOnly || starts(sql, "SELECT") || starts(sql, "INSERT") || starts(sql, "UPDATE")
        || starts(sql, "DELETE") || starts(sql, "REPLACE") || starts(sql, "WITH")
        || starts(sql, "SAVEPOINT") || starts(sql, "RELEASE") || starts(sql, "ROLLBACK")
        || READ_NEUTRAL_PRAGMA.matcher(sql).find()) return;
    boolean schema = starts(sql, "CREATE") || starts(sql, "ALTER") || starts(sql, "DROP");
    if (schema) {
      primaryOnly = starts(sql, "CREATE") && TEMP_SCHEMA.matcher(sql).find();
    } else {
      primaryOnly = !starts(sql, "VACUUM") && !JOURNAL_CHANGE.matcher(sql).find() && !MAINTENANCE.matcher(sql).find();
    }
    // After DDL or file maintenance, reopen against the updated database on
    // the next transaction. Neither VACUUM nor a checkpoint adds private state.
    retireReader();
  }
  // A stream of back-to-back transactions can otherwise starve a queued
  // statement. Let short operations take a free connection immediately.
  private void lockStatement() {
    if (connection.tryLock()) return;
    waitingStatements.incrementAndGet();
    try { connection.lock(); }
    finally { waitingStatements.decrementAndGet(); }
  }
  // Both statement construction and execution need the same routing rule.
  private interface Read<T> { T run(long db); }
  private <T> T read(String sql, Read<T> operation) {
    if (allowSnapshot && !connection.isHeldByCurrentThread() && starts(sql, "SELECT")
        && !LOCAL_READ.matcher(sql).find()) {
      synchronized (readerLock) {
        if (allowSnapshot) {
          if (reader == 0) {
            try { reader = openConnection(SQLiteNative.OPEN_READONLY); }
            catch (SQLiteException unavailable) { allowSnapshot = false; }
          }
          // A query can already have appended rows when it fails. Never replay it.
          if (reader != 0) return operation.run(reader);
        }
      }
    }
    lockStatement();
    try {
      beforePrimary(sql);
      return operation.run(open());
    } finally { connection.unlock(); }
  }
  Object[] describe(String sql) {
    return read(sql, db -> SQLiteNative.prepare(db, sql));
  }
  long execute(String sql, Object[] args, int result) {
    if (executeSpecial(sql)) return 0;
    lockStatement();
    try {
      beforePrimary(sql);
      // execSQL rejects the result row even if SQLite already switched modes.
      if (starts(sql, "PRAGMA") && JOURNAL_CHANGE.matcher(sql).find()) writeAheadLogging = false;
      return SQLiteNative.execute(open(), sql, args, result);
    } finally { connection.unlock(); }
  }
  void query(String sql, Object[] args, List<Object[]> rows) {
    if (executeSpecial(sql)) return;
    read(sql, db -> {
      SQLiteNative.query(db, sql, args, rows);
      if (starts(sql, "PRAGMA") && JOURNAL_CHANGE.matcher(sql).find()) recordJournalMode(rows);
      return null;
    });
  }

  static boolean isTransactionStatement(String sql) { return transactionVerb(sql) != null; }
  // DatabaseUtils.getSqlStatementType: the first three letters name the statement.
  // Since API 28 a rollback containing " TO " (to a savepoint) is STATEMENT_OTHER.
  private static String transactionVerb(String sql) {
    String trimmed = sql.trim();
    if (trimmed.length() < 3) return null;
    return switch (trimmed.substring(0, 3).toUpperCase(Locale.ROOT)) {
      case "BEG" -> "BEGIN";
      case "COM", "END" -> "COMMIT";
      case "ROL" -> trimmed.toUpperCase(Locale.ROOT).contains(" TO ") ? null : "ROLLBACK";
      default -> null;
    };
  }
  private boolean executeSpecial(String sql) {
    String verb = transactionVerb(sql);
    if (verb == null) return false;
    switch (verb) {
      case "BEGIN" -> beginTransaction();
      case "COMMIT" -> { setTransactionSuccessful(); endTransaction(); }
      default -> endTransaction();
    }
    return true;
  }
  private void begin(String sql, SQLiteTransactionListener listener) {
    // Use the fair queue when a statement is waiting. Contending writers
    // can still start consecutive transactions if nobody needs a turn.
    if (waitingStatements.get() != 0 || !connection.tryLock()) connection.lock();
    try {
      if (transaction == null) {
        SQLiteNative.execute(open(), sql, null, SQLiteNative.RESULT_NONE);
        allowSnapshot = writeAheadLogging && !primaryOnly;
      }
      if (listener != null) {
        try {
          listener.onBegin();
        } catch (RuntimeException | Error e) {
          if (transaction == null) {
            allowSnapshot = false;
            SQLiteNative.execute(open(), "ROLLBACK;", null, SQLiteNative.RESULT_NONE);
          }
          throw e;
        }
      }
      transaction = new Transaction(transaction, listener);
    } catch (RuntimeException | Error e) {
      connection.unlock();
      throw e;
    }
  }
  private void requireTransaction() {
    if (!inTransaction())
      throw new IllegalStateException("Cannot perform this operation because there is no current transaction.");
  }
  private long open() {
    if (handle == 0)
      throw new IllegalStateException("attempt to re-open an already-closed object: " + this);
    return handle;
  }
  // SQLiteConnection.bindArguments via DatabaseUtils.getTypeOfObject.
  private static Object bindValue(Object value) {
    if (value == null || value instanceof byte[] || value instanceof String || value instanceof Long
        || value instanceof Double) return value;
    if (value instanceof Float f) return (double) f;
    if (value instanceof Integer || value instanceof Short || value instanceof Byte) return ((Number) value).longValue();
    if (value instanceof Boolean b) return b ? 1L : 0L;
    return value.toString();
  }
}
