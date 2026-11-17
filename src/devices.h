#pragma once
#include <windows.h>
#include <string>
#include <vector>

struct HidCollection {
    std::wstring Path;
    unsigned short Vendor = 0;
    unsigned short Product = 0;
    unsigned short UsagePage = 0;
    unsigned short Usage = 0;
    unsigned short InputBytes = 0;
    bool Readable = false;
    DWORD ReadError = 0;
};

struct Devices {
    std::vector<HidCollection> Collections;
    std::wstring DriverName;
    std::wstring DriverProvider;
    std::wstring Filters;
    std::wstring Transport;
    bool OtherFilter = false;
};

Devices DetectDevices();
std::wstring DescribeDevices(const Devices& devices);
bool WriteUtf8File(const std::wstring& path, const std::wstring& text, DWORD* error = nullptr);
