#include <android/log.h>
namespace mock {
XRAPI_ATTR XrResult XRAPI_CALL m_xrGetInstanceProcAddr(XrInstance, const char*, PFN_xrVoidFunction*);
}
XrResult RuntimeInterface::LoadRuntime(const std::string&) {
    if (GetInstance()) return XR_SUCCESS;
    auto handle = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (!handle) return XR_ERROR_INITIALIZATION_FAILED;
    GetInstance().reset(new RuntimeInterface(handle, mock::m_xrGetInstanceProcAddr));
    std::vector<std::string> names;
    std::vector<XrExtensionProperties> props;
    GetInstance()->GetInstanceExtensionProperties(props);
    for (const auto& prop : props) names.emplace_back(prop.extensionName);
    GetInstance()->SetSupportedExtensions(names);
    __android_log_print(ANDROID_LOG_INFO, "VentureQuestLayer", "Venture fixed pose runtime active");
    return XR_SUCCESS;
}
