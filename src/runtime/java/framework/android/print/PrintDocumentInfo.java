package android.print;

/** AOSP android.print.PrintDocumentInfo: what a PrintDocumentAdapter reports about its document after layout. */
public final class PrintDocumentInfo {
  public static final int PAGE_COUNT_UNKNOWN = -1;
  public static final int CONTENT_TYPE_UNKNOWN = -1, CONTENT_TYPE_DOCUMENT = 0, CONTENT_TYPE_PHOTO = 1;
  private String name;
  private int pageCount, contentType;
  private long dataSize;
  private PrintDocumentInfo() {}
  public String getName() { return name; }
  public int getPageCount() { return pageCount; }
  public int getContentType() { return contentType; }
  public long getDataSize() { return dataSize; }

  public static final class Builder {
    private final PrintDocumentInfo info = new PrintDocumentInfo();
    public Builder(String name) {
      if (name == null || name.isEmpty()) throw new IllegalArgumentException("name cannot be empty");
      info.name = name;
    }
    public Builder setPageCount(int pageCount) {
      if (pageCount < 0 && pageCount != PAGE_COUNT_UNKNOWN)
        throw new IllegalArgumentException("pageCount must be greater than or equal to zero or DocumentInfo#PAGE_COUNT_UNKNOWN");
      info.pageCount = pageCount;
      return this;
    }
    public Builder setContentType(int type) {
      info.contentType = type;
      return this;
    }
    public PrintDocumentInfo build() {
      if (info.pageCount == 0) info.pageCount = PAGE_COUNT_UNKNOWN;
      PrintDocumentInfo built = new PrintDocumentInfo();
      built.name = info.name;
      built.pageCount = info.pageCount;
      built.contentType = info.contentType;
      built.dataSize = info.dataSize;
      return built;
    }
  }
}
