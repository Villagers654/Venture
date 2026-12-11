#include "platform/host_call_guard.h"
#include "common/paths.h"
#include <windows.h>
namespace venture::platform {
namespace {
struct Caught { DWORD code = 0; void* address = nullptr; };
int fault_filter(EXCEPTION_POINTERS* exception, Caught& caught) {
  switch (exception->ExceptionRecord->ExceptionCode) {
  case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_IN_PAGE_ERROR: case EXCEPTION_ILLEGAL_INSTRUCTION:
  case EXCEPTION_PRIV_INSTRUCTION: case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    break;
  default: return EXCEPTION_CONTINUE_SEARCH;
  }
  caught = {exception->ExceptionRecord->ExceptionCode, exception->ExceptionRecord->ExceptionAddress};
  return EXCEPTION_EXECUTE_HANDLER;
}
// No C++ object lives in this frame and the call is indirect, so the guarded
// scope covers it (see platform/win32/memory.cpp on Clang's SEH scopes).
bool invoke(void (*call)(void*), void* context, Caught& caught) {
  __try {
    call(context);
  } __except(fault_filter(GetExceptionInformation(), caught)) {
    return false;
  }
  return true;
}
}  // namespace
bool guarded_host_call(void (*call)(void*), void* context, HostCallFault& fault) {
  Caught caught;
  if (invoke(call, context, caught)) return true;
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     static_cast<LPCWSTR>(caught.address), &module);
  fault.code = caught.code;
  fault.module = "unknown";
  fault.offset = reinterpret_cast<std::uintptr_t>(caught.address);
  if (module) {
    wchar_t path[MAX_PATH]{};
    if (const auto length = GetModuleFileNameW(module, path, MAX_PATH); length && length < MAX_PATH)
      fault.module = paths::utf8(std::filesystem::path(path).filename());
    fault.offset -= reinterpret_cast<std::uintptr_t>(module);
  }
  return false;
}
}  // namespace venture::platform
