#pragma once

/* Fixed-width wire structures shared by the native app and the KMDF filter. */
#define MKN_VERSION 1u
#define MKN_DEVICE_TYPE 0x8337u
#define MKN_IOCTL_CONFIG CTL_CODE(MKN_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_WRITE_DATA)
#define MKN_IOCTL_STATUS CTL_CODE(MKN_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_READ_DATA)
#define MKN_IOCTL_EVENT CTL_CODE(MKN_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_READ_DATA)
#define MKN_FN 0xffu
#define MKN_ACTION_BASE 0x100u
#define MKN_ACTION_LOCK 12u
#define MKN_ACTION_EMOJI 13u
#define MKN_ACTION_COUNT 14u

typedef struct MKN_CONFIG {
    unsigned int Version;
    unsigned int Size;
    unsigned int Enabled;
    unsigned int MediaDefault;
    unsigned int FnEmoji;
    unsigned int LockAction; /* 0 ignored, 1 lock workstation, 2 forward delete */
    unsigned short Map[256]; /* HID keyboard usages, MKN_FN means the Fn layer */
} MKN_CONFIG;

typedef struct MKN_EVENT {
    unsigned int Generation;
    unsigned int DeviceId;
    unsigned int Held;
    unsigned int Pressed;
    unsigned int MediaDefault;
    unsigned int FnDown;
    unsigned int Dropped;
} MKN_EVENT;

typedef struct MKN_STATUS {
    unsigned int Version;
    unsigned int Devices;
    unsigned int Reports;
    unsigned int FnReports;
    unsigned int Dropped;
    unsigned int Enabled;
} MKN_STATUS;

static void MknDefaultConfig(MKN_CONFIG* config) {
    unsigned int i;
    config->Version = MKN_VERSION;
    config->Size = sizeof(*config);
    config->Enabled = 0;
    config->MediaDefault = 1;
    config->FnEmoji = 0;
    config->LockAction = 1;
    for (i = 0; i < 256; ++i) config->Map[i] =
        (i >= 4 && i <= 0x65) || (i >= 0xe0 && i <= 0xe7) || i == MKN_FN ? (unsigned short)i : 0;
    config->Map[0xfe] = 0;
}

static int MknValidConfig(const MKN_CONFIG* config) {
    unsigned int i;
    if (config->Version != MKN_VERSION || config->Size != sizeof(*config) ||
        config->Enabled > 1 || config->MediaDefault > 1 || config->FnEmoji > 1 || config->LockAction > 2) return 0;
    for (i = 0; i < 256; ++i) {
        unsigned int key = config->Map[i];
        /* Stay inside the stock 2024 keyboard descriptor's declared range. */
        if (!(key == 0 || (key >= 4 && key <= 0x65) || (key >= 0xe0 && key <= 0xe7) || key == MKN_FN)) return 0;
    }
    return 1;
}
