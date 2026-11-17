#include "devices.h"
#include <setupapi.h>
#include <initguid.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <cwctype>
#include <sstream>
#include <iomanip>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

static std::wstring Lower(std::wstring text) {
    for (auto& ch : text) ch = static_cast<wchar_t>(std::towlower(ch));
    return text;
}

static bool TargetId(const std::wstring& id) {
    const auto text = Lower(id);
    return (text.find(L"bthenum\\{00001124") == 0 &&
        text.find(L"vid&0001004c_pid&0320") != std::wstring::npos) ||
        text.find(L"usb\\vid_05ac&pid_0320&mi_01") == 0 ||
        text.find(L"usb\\vid_05ac&pid_0321&mi_01") == 0;
}

static std::wstring Property(HDEVINFO list, SP_DEVINFO_DATA& data, const DEVPROPKEY& key) {
    DEVPROPTYPE type = 0;
    DWORD needed = 0;
    SetupDiGetDevicePropertyW(list, &data, &key, &type, nullptr, 0, &needed, 0);
    if (!needed || needed > 65536) return {};
    std::vector<BYTE> buffer(needed + sizeof(wchar_t) * 2, 0);
    if (!SetupDiGetDevicePropertyW(list, &data, &key, &type, buffer.data(), needed, nullptr, 0)) return {};
    if (type != DEVPROP_TYPE_STRING && type != DEVPROP_TYPE_STRING_LIST) return {};
    std::wstring result;
    const auto* value = reinterpret_cast<const wchar_t*>(buffer.data());
    if (type == DEVPROP_TYPE_STRING) return value;
    while (*value) {
        if (!result.empty()) result += L", ";
        result += value;
        value += wcslen(value) + 1;
    }
    return result;
}

Devices DetectDevices() {
    Devices result;
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO list = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (list != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA iface{sizeof(iface)};
        for (DWORD index = 0; SetupDiEnumDeviceInterfaces(list, nullptr, &hidGuid, index, &iface); ++index) {
            DWORD needed = 0;
            SetupDiGetDeviceInterfaceDetailW(list, &iface, nullptr, 0, &needed, nullptr);
            if (!needed || needed > 65536) continue;
            std::vector<BYTE> buffer(needed);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
            detail->cbSize = sizeof(*detail);
            if (!SetupDiGetDeviceInterfaceDetailW(list, &iface, detail, needed, nullptr, nullptr)) continue;
            auto path = Lower(detail->DevicePath);
            if (path.find(L"pid&0320") == std::wstring::npos && path.find(L"vid_05ac&pid_0320") == std::wstring::npos &&
                path.find(L"vid_05ac&pid_0321") == std::wstring::npos) continue;
            HANDLE device = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (device == INVALID_HANDLE_VALUE) continue;
            HIDD_ATTRIBUTES attributes{sizeof(attributes)};
            HIDP_CAPS caps{};
            PHIDP_PREPARSED_DATA preparsed = nullptr;
            HidD_GetAttributes(device, &attributes);
            if (HidD_GetPreparsedData(device, &preparsed)) {
                HidP_GetCaps(preparsed, &caps);
                HidD_FreePreparsedData(preparsed);
            }
            CloseHandle(device);
            if (!((attributes.VendorID == 0x004c && attributes.ProductID == 0x0320) ||
                (attributes.VendorID == 0x05ac && (attributes.ProductID == 0x0320 || attributes.ProductID == 0x0321)))) continue;
            HidCollection collection;
            collection.Path = detail->DevicePath;
            collection.Vendor = attributes.VendorID;
            collection.Product = attributes.ProductID;
            collection.UsagePage = caps.UsagePage;
            collection.Usage = caps.Usage;
            collection.InputBytes = caps.InputReportByteLength;
            device = CreateFileW(detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            collection.Readable = device != INVALID_HANDLE_VALUE;
            collection.ReadError = collection.Readable ? 0 : GetLastError();
            if (collection.Readable) CloseHandle(device);
            result.Collections.push_back(collection);
        }
        SetupDiDestroyDeviceInfoList(list);
    }
    list = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (list != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA data{sizeof(data)};
        for (DWORD index = 0; SetupDiEnumDeviceInfo(list, index, &data); ++index) {
            wchar_t id[MAX_DEVICE_ID_LEN]{};
            if (!SetupDiGetDeviceInstanceIdW(list, &data, id, MAX_DEVICE_ID_LEN, nullptr) || !TargetId(id)) continue;
            result.DriverName = Property(list, data, DEVPKEY_Device_DriverDesc);
            result.DriverProvider = Property(list, data, DEVPKEY_Device_DriverProvider);
            result.Filters = Property(list, data, DEVPKEY_Device_LowerFilters);
            result.Transport = Lower(id).find(L"bthenum") == 0 ? L"蓝牙" : L"USB-C";
            auto filters = Lower(result.Filters);
            result.OtherFilter = !filters.empty() && filters != L"mknfilter";
        }
        SetupDiDestroyDeviceInfoList(list);
    }
    return result;
}

std::wstring DescribeDevices(const Devices& devices) {
    std::wostringstream text;
    text << L"Magic Keyboard Native 0.1.0\r\n\r\n";
    text << L"Transport=" << devices.Transport << L"\r\nDriver=" << devices.DriverName
        << L"\r\nProvider=" << devices.DriverProvider << L"\r\nLowerFilters=" << devices.Filters << L"\r\n";
    for (const auto& device : devices.Collections) {
        text << L"\r\n" << device.Path << L"\r\nVID=" << std::hex << device.Vendor << L" PID=" << device.Product
            << L" Usage=" << device.UsagePage << L":" << device.Usage << std::dec << L" InputBytes=" << device.InputBytes
            << L" Readable=" << device.Readable << L" Error=" << device.ReadError << L"\r\n";
    }
    text << L"\r\nBattery=not verified\r\nTouch ID=unsupported\r\n";
    return text.str();
}

bool WriteUtf8File(const std::wstring& path, const std::wstring& text, DWORD* error) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), size, nullptr, nullptr);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { if (error) *error = GetLastError(); return false; }
    DWORD written = 0;
    const bool ok = WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) && written == utf8.size();
    if (!ok && error) *error = GetLastError();
    CloseHandle(file);
    return ok;
}
