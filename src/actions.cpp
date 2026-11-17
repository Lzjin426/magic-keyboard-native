#include "actions.h"
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <wbemidl.h>
#include <wrl/client.h>
#include <vector>
#include <initializer_list>

#pragma comment(lib, "dxva2.lib")
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

static bool Shortcut(std::initializer_list<WORD> keys) {
    // Match SendInput's documented integrity restriction and preserve physical
    // modifiers. Leave multi-key shell shortcuts untouched while another
    // physical modifier is held.
    if (keys.size() > 1) {
        for (int key : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN})
            if (GetAsyncKeyState(key) & 0x8000) return false;
    }
    std::vector<INPUT> inputs;
    for (WORD key : keys) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = key;
        inputs.push_back(input);
    }
    for (auto iter = keys.end(); iter != keys.begin();) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = *--iter;
        input.ki.dwFlags = KEYEVENTF_KEYUP;
        inputs.push_back(input);
    }
    const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    if (sent == inputs.size()) return true;
    // If Windows accepts a prefix, release every key we actually pressed.
    for (size_t index = 0; index < sent && index < keys.size(); ++index) {
        INPUT release = inputs[index];
        release.ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(1, &release, sizeof(release));
    }
    return false;
}

struct BrightnessContext { int Delta; bool Changed = false; };

static BOOL CALLBACK AdjustMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) {
    auto& context = *reinterpret_cast<BrightnessContext*>(parameter);
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(monitor, &count) || count == 0 || count > 32) return TRUE;
    std::vector<PHYSICAL_MONITOR> physical(count);
    if (!GetPhysicalMonitorsFromHMONITOR(monitor, count, physical.data())) return TRUE;
    for (const auto& item : physical) {
        DWORD minimum, current, maximum;
        if (!GetMonitorBrightness(item.hPhysicalMonitor, &minimum, &current, &maximum)) continue;
        const int step = max(1, static_cast<int>((maximum - minimum) / 20));
        int target = static_cast<int>(current) + context.Delta * step;
        target = max(static_cast<int>(minimum), min(static_cast<int>(maximum), target));
        if (SetMonitorBrightness(item.hPhysicalMonitor, static_cast<DWORD>(target))) context.Changed = true;
    }
    DestroyPhysicalMonitors(count, physical.data());
    return TRUE;
}

static bool InternalBrightness(int delta) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWbemLocator> locator;
    ComPtr<IWbemServices> services;
    ComPtr<IEnumWbemClassObject> items;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&locator)))) return false;
    BSTR name = SysAllocString(L"ROOT\\WMI");
    HRESULT result = locator->ConnectServer(name, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &services);
    SysFreeString(name);
    if (FAILED(result)) return false;
    if (FAILED(CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
        RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE))) return false;
    BSTR language = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT CurrentBrightness FROM WmiMonitorBrightness WHERE Active=TRUE");
    result = services->ExecQuery(language, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &items);
    SysFreeString(query);
    if (FAILED(result)) { SysFreeString(language); return false; }
    ULONG returned = 0;
    ComPtr<IWbemClassObject> brightness;
    result = items->Next(1000, 1, &brightness, &returned);
    if (result != S_OK || returned == 0) { SysFreeString(language); return false; }
    VARIANT current;
    VariantInit(&current);
    result = brightness->Get(L"CurrentBrightness", 0, &current, nullptr, nullptr);
    if (FAILED(result)) { SysFreeString(language); return false; }
    const int value = current.vt == VT_UI1 ? current.bVal : current.vt == VT_I4 ? current.lVal : -1;
    VariantClear(&current);
    if (value < 0) { SysFreeString(language); return false; }
    items.Reset();
    query = SysAllocString(L"SELECT __PATH FROM WmiMonitorBrightnessMethods WHERE Active=TRUE");
    result = services->ExecQuery(language, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &items);
    SysFreeString(query);
    SysFreeString(language);
    if (FAILED(result)) return false;
    ComPtr<IWbemClassObject> methods;
    if (items->Next(1000, 1, &methods, &returned) != S_OK || returned == 0) return false;
    VARIANT path;
    VariantInit(&path);
    if (FAILED(methods->Get(L"__PATH", 0, &path, nullptr, nullptr)) || path.vt != VT_BSTR) { VariantClear(&path); return false; }
    ComPtr<IWbemClassObject> type, signature, parameters;
    name = SysAllocString(L"WmiMonitorBrightnessMethods");
    result = services->GetObject(name, 0, nullptr, &type, nullptr);
    SysFreeString(name);
    if (SUCCEEDED(result)) result = type->GetMethod(L"WmiSetBrightness", 0, &signature, nullptr);
    if (SUCCEEDED(result)) result = signature->SpawnInstance(0, &parameters);
    if (SUCCEEDED(result)) {
        VARIANT timeout, target;
        VariantInit(&timeout);
        VariantInit(&target);
        timeout.vt = VT_I4;
        timeout.lVal = 0;
        target.vt = VT_UI1;
        target.bVal = static_cast<BYTE>(max(0, min(100, value + delta * 5)));
        result = parameters->Put(L"Timeout", 0, &timeout, CIM_UINT32);
        if (SUCCEEDED(result)) result = parameters->Put(L"Brightness", 0, &target, CIM_UINT8);
        if (SUCCEEDED(result)) {
            BSTR method = SysAllocString(L"WmiSetBrightness");
            result = services->ExecMethod(path.bstrVal, method, 0, nullptr, parameters.Get(), nullptr, nullptr);
            SysFreeString(method);
        }
        VariantClear(&timeout);
    }
    VariantClear(&path);
    return SUCCEEDED(result);
}

bool PerformAction(unsigned int action) {
    switch (action) {
    case 0:
    case 1: {
        BrightnessContext context{action == 0 ? -1 : 1};
        EnumDisplayMonitors(nullptr, nullptr, AdjustMonitor, reinterpret_cast<LPARAM>(&context));
        return InternalBrightness(context.Delta) || context.Changed;
    }
    case 2: return Shortcut({VK_LWIN, VK_TAB});
    case 3: return Shortcut({VK_LWIN, 'S'});
    case 4: return Shortcut({VK_LWIN, 'H'});
    case 5: return Shortcut({VK_LWIN, 'N'});
    case 6: return Shortcut({VK_MEDIA_PREV_TRACK});
    case 7: return Shortcut({VK_MEDIA_PLAY_PAUSE});
    case 8: return Shortcut({VK_MEDIA_NEXT_TRACK});
    case 9: return Shortcut({VK_VOLUME_MUTE});
    case 10: return Shortcut({VK_VOLUME_DOWN});
    case 11: return Shortcut({VK_VOLUME_UP});
    case 12: return LockWorkStation() != FALSE;
    case 13: return Shortcut({VK_LWIN, VK_OEM_PERIOD});
    default: return false;
    }
}
