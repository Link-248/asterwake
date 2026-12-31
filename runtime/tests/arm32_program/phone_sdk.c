// Functions of the SDK that the host calls itself for a game (phone.c looks at what they left): 32-bit code, so a plain call from the host would stop the game
typedef unsigned u32;
void _ZN2nn5audio17SetVoicePlayStateEPNS0_9VoiceTypeENS1_9PlayStateE(int *voice, int state) { *voice = state + 40; }
void _ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE(u32 *ev) { ev[0] = 0x77; }
typedef struct { u32 w[13]; } version;
version glslcGetVersion(void) { return (version){{1, 2, 0x7001, 0x7002}}; }   // the numbers of the newest code come third and fourth
