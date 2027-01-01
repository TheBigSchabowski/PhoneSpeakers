#pragma once

#include <stdbool.h>
#include <stdint.h>

// The Mac as a loudspeaker of a paired PC: what the Swift side sees of Engine.cpp.
// All functions belong to the main thread.

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool connected, playing;
    bool refused;  // the PC does not know this Mac (any more)
    bool blocked;  // macOS does not let the app into the local network
    float delayMs;
    uint32_t lost, gaps, speakers;
} EngineState;

void engineNewSecret(uint8_t secret[32]);
// hosts: separated by commas. token: 16 bytes, or NULL once the Mac is paired.
void engineStart(uint32_t id, const char* name, const char* hosts, uint16_t port, const uint8_t computer[32],
                 const uint8_t secret[32], const uint8_t* token);
void engineStop(void);
void engineSetSide(int side);  // 0 left, 1 stereo, 2 right
void engineSetMode(int mode);  // 0 fast, 1 safe, 2 music
EngineState engineState(void);

#ifdef __cplusplus
}
#endif
