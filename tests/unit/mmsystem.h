/* The midiIn calls audio_midi_winmm.c makes, implemented by
   tests/unit/test_midi_winmm.c. MAXPNAMELEN is larger than the real 32
   so that the name limit of midi_input_device_t can be tested. */
#ifndef FAKE_MMSYSTEM_H
#define FAKE_MMSYSTEM_H
#include "windows.h"
#define MAXPNAMELEN       100
#define MMSYSERR_NOERROR  0u
#define CALLBACK_FUNCTION 0x00030000u
#define MIM_CLOSE     0x3C2
#define MIM_DATA      0x3C3
#define MIM_LONGDATA  0x3C4
typedef UINT MMRESULT;
typedef struct fake_midiin *HMIDIIN;
typedef struct { char szPname[MAXPNAMELEN]; } MIDIINCAPS;
UINT     midiInGetNumDevs(void);
MMRESULT midiInGetDevCaps(DWORD_PTR id, MIDIINCAPS *caps, UINT size);
MMRESULT midiInOpen(HMIDIIN *h, UINT id, DWORD_PTR cb, DWORD_PTR inst, DWORD flags);
MMRESULT midiInStart(HMIDIIN h);
MMRESULT midiInStop(HMIDIIN h);
MMRESULT midiInReset(HMIDIIN h);
MMRESULT midiInClose(HMIDIIN h);
#endif
