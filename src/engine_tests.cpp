#include <cstdio>
#include <cstring>
#include <utility>
#include <initializer_list>
#include "engine.h"

static int failures = 0;
static int assertions = 0;
static void Check(bool condition, int line, const char* expression) {
    ++assertions;
    if (!condition) { std::printf("FAIL line %d: %s\n", line, expression); ++failures; }
}
#define CHECK(condition) Check((condition), __LINE__, #condition)

int main() {
    MKN_CONFIG config{};
    MKN_ENGINE state{};
    MKN_EVENT event{};
    unsigned char body[9]{};
    unsigned int generation = 1;
    MknDefaultConfig(&config);
    CHECK(sizeof(MKN_CONFIG) == 536);
    CHECK(MknValidConfig(&config));
    config.Enabled = 2;
    CHECK(!MknValidConfig(&config));
    config.Enabled = 1;
    config.Map[4] = 0x70;
    CHECK(!MknValidConfig(&config));
    config.Map[4] = 4;
    CHECK(MknValidConfig(&config));

    body[2] = 0x45; // default F12 -> volume up
    CHECK(MknTransform(&state, &config, generation, body, 9, 8, &event));
    CHECK(body[2] == 0 && event.Pressed == (1u << 11));
    body[2] = 0x45;
    body[8] = 2; // Fn pressed after F12 retains volume action
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(body[2] == 0 && event.Held == (1u << 11) && !event.Pressed);
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(event.Held == 0);
    body[2] = 0x45;
    body[8] = 2;
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(body[2] == 0x45 && event.Held == 0);
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);

    body[2] = 0x29;
    body[8] = 2;
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(event.MediaDefault == 0 && body[2] == 0);
    body[2] = 0x29;
    body[8] = 2;
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(event.MediaDefault == 0);
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);

    const unsigned char navigation[][2] = {{0x2a, 0x4c}, {0x28, 0x49}, {0x50, 0x4a}, {0x4f, 0x4d}, {0x52, 0x4b}, {0x51, 0x4e}};
    for (const auto& pair : navigation) {
        std::memset(body, 0, sizeof(body));
        body[2] = pair[0];
        body[8] = 2;
        MknTransform(&state, &config, generation, body, 9, 8, &event);
        CHECK(body[2] == pair[1]);
        std::memset(body, 0, sizeof(body));
        MknTransform(&state, &config, generation, body, 9, 8, &event);
    }

    config.Map[0xe3] = 0xe0; // Command -> Ctrl
    body[0] = 8;
    MknTransform(&state, &config, ++generation, body, 9, 8, &event);
    CHECK(body[0] == 1);
    config.Map[0xe3] = 0xe2; // config changes mid-hold
    body[0] = 8;
    MknTransform(&state, &config, ++generation, body, 9, 8, &event);
    CHECK(body[0] == 1);
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    body[0] = 8;
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(body[0] == 4);

    state = {};
    config.Map[0xe0] = MKN_FN;
    config.Map[MKN_FN] = 0xe0;
    body[0] = 1;
    body[2] = 0x50;
    MknTransform(&state, &config, ++generation, body, 9, 8, &event);
    CHECK(body[0] == 0 && body[2] == 0x4a && event.FnDown);
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    body[8] = 2;
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(body[0] == 1 && !event.FnDown);

    // Logical Fn + a remapped physical Fn is a chord, not an emoji tap.
    state = {};
    config.Map[0xe0] = 0xe0;
    config.Map[0x39] = MKN_FN;
    config.FnEmoji = 1;
    std::memset(body, 0, sizeof(body));
    body[2] = 0x39;
    body[8] = 2;
    MknTransform(&state, &config, ++generation, body, 9, 8, &event);
    CHECK(event.FnDown && body[0] == 1);
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(!(event.Pressed & (1u << MKN_ACTION_EMOJI)));

    state = {};
    MknDefaultConfig(&config);
    config.Enabled = config.FnEmoji = 1;
    std::memset(body, 0, sizeof(body));
    body[8] = 2;
    MknTransform(&state, &config, ++generation, body, 9, 8, &event);
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(event.Pressed == (1u << MKN_ACTION_EMOJI));
    body[8] = 8;
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(event.Pressed == (1u << MKN_ACTION_LOCK));

    state = {};
    config.Enabled = 0;
    unsigned char original[9] = {0x35, 0, 4, 5, 0x2a, 0x3a, 0, 0, 0};
    std::memcpy(body, original, sizeof(body));
    MknTransform(&state, &config, ++generation, body, 9, 8, &event);
    CHECK(std::memcmp(body, original, sizeof(body)) == 0);
    CHECK(!MknTransform(&state, &config, generation, body, 8, 8, &event));
    std::memset(body, 0, sizeof(body));
    body[2] = 1;
    CHECK(!MknTransform(&state, &config, generation, body, 9, 8, &event));
    CHECK(body[2] == 1);

    // Deterministic stress over valid snapshots and configuration changes.
    unsigned int random = 0x71b3u;
    state = {};
    MknDefaultConfig(&config);
    config.Enabled = 1;
    for (unsigned int round = 0; round < 20000; ++round) {
        random = random * 1664525u + 1013904223u;
        std::memset(body, 0, sizeof(body));
        body[0] = static_cast<unsigned char>(random >> 16);
        body[8] = (random & 1) ? 2 : 0;
        for (unsigned int slot = 2; slot < 8; ++slot) {
            random = random * 1664525u + 1013904223u;
            body[slot] = static_cast<unsigned char>(4 + random % 98);
        }
        MknTransform(&state, &config, generation, body, 9, 8, &event);
        for (unsigned int slot = 2; slot < 8; ++slot) CHECK(body[slot] <= 0x65);
    }
    std::memset(body, 0, sizeof(body));
    MknTransform(&state, &config, generation, body, 9, 8, &event);
    CHECK(body[0] == 0 && event.Held == 0 && state.FnDown == 0);
    std::printf("%d assertions, %d failures\n", assertions, failures);
    return failures ? 1 : 0;
}
