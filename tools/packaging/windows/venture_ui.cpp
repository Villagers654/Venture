// NSIS Unicode plug-in. Keep native buttons, tab order, keyboard shortcuts
// and checkbox semantics, painting them with launcher/ui/style.h tokens.
#define UNICODE
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <cwchar>
#include <initializer_list>

namespace {
using namespace Gdiplus;
constexpr DWORD bg = 0xff1a1b1e, surface = 0xff25262a, raised = 0xff303236, pressed = 0xff3c3e43;
constexpr DWORD accent = 0xff0064e0, hover = 0xff1a77f2, down = 0xff0054be;
constexpr COLORREF text = RGB(228, 230, 235), secondary = RGB(168, 171, 178);
enum Role { Frame, Page, Title, Success, Folder, Toggle, Primary, Secondary, Note, Progress, Privacy };
int dpi;
ULONG_PTR token;
HBRUSH background;
HFONT body, heading, small;
HICON logo;

int px(int n) { return MulDiv(n, dpi, 96); }

HFONT font(int size, int weight) {
  return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

void pill(Graphics &g, int x, int y, int w, int h, DWORD color) {
  SolidBrush brush{Color(color)};
  GraphicsPath path;
  path.AddArc(x, y, h, h, 90, 180);
  path.AddArc(x + w - h, y, h, h, 270, 180);
  path.CloseFigure();
  g.FillPath(&brush, &path);
}

void paint(HWND window, HDC dc, Role role, RECT r) {
  const int w = r.right, h = r.bottom;
  const auto state = SendMessageW(window, BM_GETSTATE, 0, 0);
  const bool hot = state & BST_HOT, held = state & BST_PUSHED;
  const DWORD blue = held ? down : hot ? hover : accent;
  const DWORD grey = held ? pressed : hot ? raised : surface;
  FillRect(dc, &r, background);
  if ((role == Primary || role == Secondary) && !IsWindowEnabled(window)) return;
  {
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    if (role == Toggle) {
      const bool on = SendMessageW(window, BM_GETCHECK, 0, 0) == BST_CHECKED;
      const int x = w - px(48), y = (h - px(24)) / 2;
      pill(g, x, y, px(44), px(24), on ? blue : hot ? 0xff484a50 : pressed);
      SolidBrush knob(Color::White);
      g.FillEllipse(&knob, x + px(on ? 23 : 3), y + px(3), px(18), px(18));
      r.right = x - px(10);
      r.left = px(4);
    } else if (role == Primary || role == Secondary || role == Privacy || role == Folder) {
      pill(g, 1, 1, w - 2, h - 2, role == Primary ? blue : grey);
    } else if (role == Progress) {
      const int total = int(SendMessageW(window, PBM_GETRANGE, FALSE, 0));
      const int pos = int(SendMessageW(window, PBM_GETPOS, 0, 0));
      pill(g, 0, 0, w - 1, h - 1, raised);
      if (pos && total > 0) {
        g.SetClip(Rect(0, 0, MulDiv(w, pos, total), h));
        pill(g, 0, 0, w - 1, h - 1, accent);
      }
      return;
    }
  }
  wchar_t label[1024]{};
  GetWindowTextW(window, label, 1024);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, role == Primary ? RGB(255,255,255) : role == Note ? secondary : text);
  SelectObject(dc, role == Title || role == Success ? heading : role == Note || role == Folder ? small : body);
  UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
  if (SendMessageW(window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) flags |= DT_HIDEPREFIX;
  if (role == Success) {
    const int size = px(88);
    auto mark = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(103),
                                              IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
    DrawIconEx(dc, (w - size) / 2, 0, mark ? mark : logo, size, size, 0, nullptr, DI_NORMAL);
    if (mark) DestroyIcon(mark);
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.TranslateTransform(float(w) / 2, 0);
    g.ScaleTransform(dpi / 96.f, dpi / 96.f);
    SolidBrush border{Color(bg)}, badge{Color(0xff45bd62)};
    g.FillEllipse(&border, 12, 52, 38, 38);
    g.FillEllipse(&badge, 16, 56, 30, 30);
    Pen tick(Color(bg), 3.f);
    tick.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    const Point points[] = {{24, 71}, {29, 76}, {38, 66}};
    g.DrawLines(&tick, points, 3);
    r.top = px(106);
    flags |= DT_CENTER;
  } else if (role == Title) {
    DrawIconEx(dc, 0, (h - px(30)) / 2, logo, px(30), px(30), 0, nullptr, DI_NORMAL);
    r.left = px(41);
  } else if (role == Folder) {
    RECT change = r;
    change.right -= px(18);
    DrawTextW(dc, L"Browse", -1, &change, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    flags = DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS | DT_NOPREFIX;
    r.left += px(18);
    r.right -= px(86);
    SetTextColor(dc, secondary);
  } else if (role == Primary || role == Secondary || role == Privacy) {
    flags |= DT_CENTER;
  }
  DrawTextW(dc, label, -1, &r, flags);
  if (GetFocus() == window && !(SendMessageW(window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
    GetClientRect(window, &r);
    InflateRect(&r, -2, -2);
    DrawFocusRect(dc, &r);
  }
}

LRESULT CALLBACK themed(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
  const auto role = Role(data);
  if (msg == WM_NCDESTROY) {
    RemoveWindowSubclass(window, themed, id);
    if (role == Frame) {
      DeleteObject(background);
      DeleteObject(body);
      DeleteObject(heading);
      DeleteObject(small);
      GdiplusShutdown(token);
    }
  } else if (role == Frame || role == Page) {
    if (msg == WM_CTLCOLORDLG) return reinterpret_cast<LRESULT>(background);
    if (msg == WM_ERASEBKGND) {
      RECT r;
      GetClientRect(window, &r);
      FillRect(reinterpret_cast<HDC>(wp), &r, background);
      return 1;
    }
  } else if (msg == WM_ERASEBKGND) {
    return 1;
  } else if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
    PAINTSTRUCT ps{};
    HDC dest = msg == WM_PAINT ? BeginPaint(window, &ps) : reinterpret_cast<HDC>(wp);
    RECT r;
    GetClientRect(window, &r);
    HDC dc = CreateCompatibleDC(dest);
    HBITMAP buffer = CreateCompatibleBitmap(dest, r.right, r.bottom);
    auto old = SelectObject(dc, buffer);
    paint(window, dc, role, r);
    BitBlt(dest, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(buffer);
    DeleteDC(dc);
    if (msg == WM_PAINT) EndPaint(window, &ps);
    return 0;
  }
  return DefSubclassProc(window, msg, wp, lp);
}

void place(HWND control, Role role, int x, int y, int w, int h) {
  SetWindowSubclass(control, themed, 1, role);
  MoveWindow(control, px(x), px(y), px(w), px(h), TRUE);
}

void init(HWND parent) {
  HDC dc = GetDC(parent);
  dpi = GetDeviceCaps(dc, LOGPIXELSX);
  ReleaseDC(parent, dc);
  GdiplusStartupInput input;
  GdiplusStartup(&token, &input, nullptr);
  body = font(15, 600);
  small = font(14, 400);
  heading = font(22, 600);
  background = CreateSolidBrush(RGB(26, 27, 30));
  logo = reinterpret_cast<HICON>(SendMessageW(parent, WM_GETICON, ICON_BIG, 0));
  if (!logo) logo = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(103));
  BOOL dark = TRUE;
  DwmSetWindowAttribute(parent, 20, &dark, sizeof(dark));
  SetWindowSubclass(parent, themed, 1, Frame);
  for (int id : {1028, 1034, 1035, 1037, 1038, 1039, 1045, 1256})
    ShowWindow(GetDlgItem(parent, id), SW_HIDE);
  RECT outer, inner;
  GetWindowRect(parent, &outer);
  GetClientRect(parent, &inner);
  const int dx = px(544) - inner.right, dy = px(376) - inner.bottom;
  MoveWindow(parent, outer.left - dx/2, outer.top - dy/2, outer.right - outer.left + dx,
             outer.bottom - outer.top + dy, FALSE);
  place(GetDlgItem(parent, 1), Primary, 398, 310, 118, 42);
  place(GetDlgItem(parent, 2), Secondary, 280, 310, 106, 42);
  // NSIS controls Back's visibility as the wizard changes pages.
  place(GetDlgItem(parent, 3), Secondary, 28, 310, 106, 42);
}

// NSIS Unicode stack ABI. A plug-in argument is a GlobalAlloc'd list node.
struct Arg { Arg *next; wchar_t value[1]; };
int pop(Arg **stack) {
  auto arg = *stack;
  *stack = arg->next;
  int value = _wtoi(arg->value);
  GlobalFree(arg);
  return value;
}
} // namespace

extern "C" __declspec(dllexport) void __cdecl Style(HWND parent, int, wchar_t *, Arg **stack, void *) {
  auto window = reinterpret_cast<HWND>(pop(stack));
  auto role = Role(pop(stack));
  int y = pop(stack);
  switch (role) {
    case Frame: init(parent); break;
    case Page: place(window, Page, 0, 0, 544, 298); break;
    case Title: place(window, Title, 28, y, 370, 40); break;
    case Success:
      // Cover the wizard footer, including its disabled navigation controls.
      place(GetParent(window), Page, 0, 0, 544, 376);
      place(window, Success, 28, y, 488, 142);
      break;
    case Privacy: place(window, Privacy, 28, y, 150, 37); break;
    case Secondary: place(window, Secondary, 130, y, 108, 44); break;
    case Primary: place(window, Primary, 250, y, 164, 44); break;
    case Folder: place(window, Folder, 28, y, 488, 44); break;
    case Toggle: place(window, Toggle, 28, y, 488, 42); break;
    case Note: place(window, Note, 28, y, 488, 32); break;
    case Progress: place(window, Progress, 28, y, 488, 10); break;
    default: break;
  }
}
