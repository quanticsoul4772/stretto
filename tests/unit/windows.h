/* Just enough of windows.h to compile audio_midi_winmm.c and
   audio_winmm.c on Linux. See test_midi_winmm.c and test_audio_winmm.c. */
#ifndef FAKE_WINDOWS_H
#define FAKE_WINDOWS_H
#include <stdint.h>
#include <stddef.h>
#define CALLBACK
typedef unsigned int UINT;
typedef uint32_t     DWORD;
typedef uintptr_t    DWORD_PTR;
typedef uint16_t     WORD;
typedef char        *LPSTR;
typedef void        *HANDLE;
#define FALSE    0
#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define WAIT_FAILED  0xFFFFFFFFu
void   Sleep(DWORD ms);
HANDLE CreateEvent(void *security, int manual, int set, const char *name);
DWORD  WaitForSingleObject(HANDLE h, DWORD ms);
#define THREAD_PRIORITY_HIGHEST 2
HANDLE GetCurrentThread(void);
int    SetThreadPriority(HANDLE thread, int priority);
#endif
