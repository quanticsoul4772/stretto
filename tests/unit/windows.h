/* Just enough of windows.h to compile audio_midi_winmm.c on Linux.
   See tests/unit/test_midi_winmm.c. */
#ifndef FAKE_WINDOWS_H
#define FAKE_WINDOWS_H
#include <stdint.h>
#include <stddef.h>
#define CALLBACK
typedef unsigned int UINT;
typedef uint32_t     DWORD;
typedef uintptr_t    DWORD_PTR;
#endif
