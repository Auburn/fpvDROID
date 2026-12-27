// Forced into libusb's os/windows_common.c as it is compiled (cmake/deps.cmake), whose source stays as it came. libusb
// starts one thread there for each context, and every finished transfer comes through it: the answers of the adapter's
// chip and the video. It ran at normal priority, so on a busy PC all that waits for it did too, however far ahead those
// threads were. MEASURED 2026-12-25 on a PC at 100 % (Windows 11, 16 cores), the two by turns, 11 openings of the adapter
// each: 3.3 to 18 s, and 2.1 to 2.4 with this, but for two of 11.5 (the firmware's second start, it seems:
// patches/README.md, devourer). At 40 MS/s one block in a thousand reached the program 9 ms late, and 0.4 to 0.8 with
// this. The thread has a few microseconds of work for each transfer, so it holds nobody up.
#pragma once

#include <winsock2.h>  // (before windows.h, which else has the old winsock)

#include <windows.h>

#include <process.h>

static uintptr_t fpv_start_ahead(void *security, unsigned stack, unsigned(__stdcall *run)(void *), void *arg,
                                 unsigned flags, unsigned *id) {
  const uintptr_t thread = _beginthreadex(security, stack, run, arg, flags, id);
  if (thread) SetThreadPriority((HANDLE)thread, THREAD_PRIORITY_TIME_CRITICAL);
  return thread;
}
#define _beginthreadex fpv_start_ahead
