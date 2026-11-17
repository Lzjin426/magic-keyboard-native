#pragma once
#include "protocol.h"

/* Each report is a complete 6-key HID snapshot. Latch transformations at key
   down so changing Fn/configuration while a key is held cannot strand a key. */
typedef struct MKN_ENGINE {
    unsigned short Latched[256];
    unsigned char Previous[256];
    unsigned int Held;
    unsigned int MediaDefault;
    unsigned int ConfigGeneration;
    unsigned int FnDown;
    unsigned int FnUsed;
} MKN_ENGINE;

static unsigned short MknNavigation(unsigned short key) {
    switch (key) {
    case 0x2a: return 0x4c;
    case 0x28: return 0x49;
    case 0x50: return 0x4a;
    case 0x4f: return 0x4d;
    case 0x52: return 0x4b;
    case 0x51: return 0x4e;
    default: return key;
    }
}

static void MknInsert(unsigned char* body, unsigned short key) {
    unsigned int i;
    if (key >= 0xe0 && key <= 0xe7) {
        body[0] |= (unsigned char)(1u << (key - 0xe0));
        return;
    }
    if (!key || key > 0x65) return;
    for (i = 2; i < 8; ++i) if (body[i] == key) return;
    for (i = 2; i < 8; ++i) {
        if (!body[i]) { body[i] = (unsigned char)key; return; }
    }
    for (i = 2; i < 8; ++i) body[i] = 1; /* HID ErrorRollOver */
}

static int MknTransform(MKN_ENGINE* state, const MKN_CONFIG* config,
    unsigned int generation, unsigned char* body, unsigned int length,
    unsigned char lockMask, MKN_EVENT* event) {
    unsigned char present[256] = {0};
    unsigned int i, fn = 0, chord = 0, held = 0, pressed;
    unsigned int previousMode = state->MediaDefault;
    unsigned int previousFn = state->FnDown;
    if (length != 9) return 0;
    for (i = 2; i < 8; ++i) if (body[i] >= 1 && body[i] <= 3) return 0;
    for (i = 0; i < 8; ++i) present[0xe0 + i] = (body[0] >> i) & 1;
    for (i = 2; i < 8; ++i) if (body[i] >= 4) present[body[i]] = 1;
    present[MKN_FN] = (body[8] & 2) != 0;
    present[0xfe] = (body[8] & lockMask) != 0;
    chord = present[0xfe] && config->LockAction != 0;
    if (state->ConfigGeneration != generation) {
        state->MediaDefault = config->MediaDefault;
        state->ConfigGeneration = generation;
    }
    /* Resolve the logical Fn sources before transforming simultaneous keys. */
    for (i = 4; i < 256; ++i) {
        unsigned short target;
        if (!present[i] || i == 0xfe) continue;
        target = state->Previous[i] ? state->Latched[i] : (config->Enabled ? config->Map[i] : (unsigned short)i);
        if (config->Enabled && target == MKN_FN) fn = 1;
        else if (target && target != MKN_FN) chord = 1;
    }
    if (fn && !state->FnDown) state->FnUsed = 0;
    if (fn && chord) state->FnUsed = 1;
    if (config->Enabled && fn && present[0x29] && !state->Previous[0x29]) state->MediaDefault ^= 1;
    for (i = 4; i < 256; ++i) {
        unsigned short target;
        if (!present[i]) { state->Latched[i] = 0; continue; }
        if (state->Previous[i]) continue;
        target = config->Enabled ? config->Map[i] : (unsigned short)i;
        if (i == MKN_FN && !config->Enabled) target = 0;
        if (i == 0xfe) target = config->Enabled ?
            (config->LockAction == 1 ? MKN_ACTION_BASE + MKN_ACTION_LOCK : (config->LockAction == 2 ? 0x4c : 0)) : 0;
        if (config->Enabled && target != MKN_FN) {
            if (i == 0x29 && fn) target = 0;
            else if (target >= 0x3a && target <= 0x45 && (state->MediaDefault != fn)) target = (unsigned short)(MKN_ACTION_BASE + target - 0x3a);
            else if (fn) target = MknNavigation(target);
        }
        state->Latched[i] = target;
    }
    body[0] = 0;
    for (i = 2; i < 8; ++i) body[i] = 0;
    for (i = 4; i < 256; ++i) {
        unsigned short target = state->Latched[i];
        if (!present[i]) continue;
        if (target >= MKN_ACTION_BASE && target < MKN_ACTION_BASE + MKN_ACTION_COUNT) held |= 1u << (target - MKN_ACTION_BASE);
        else if (target != MKN_FN) MknInsert(body, target);
    }
    pressed = held & ~state->Held;
    if (config->Enabled && config->FnEmoji && state->FnDown && !fn && !state->FnUsed) pressed |= 1u << MKN_ACTION_EMOJI;
    event->Held = held;
    event->Pressed = pressed;
    event->MediaDefault = state->MediaDefault;
    event->FnDown = fn;
    i = held != state->Held || pressed || previousMode != state->MediaDefault || previousFn != fn;
    state->Held = held;
    state->FnDown = fn;
    for (unsigned int key = 0; key < 256; ++key) state->Previous[key] = present[key];
    body[8] &= (unsigned char)~(2 | lockMask);
    return (int)i;
}
