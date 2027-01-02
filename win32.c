/*
 * Copyright (c) 2026 Daniel COTTO <daniel.cotto@gmail.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifdef _WIN32

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>

#include "utils.h"
#include "win32.h"

/*
 * Used by the console ctrl-break handler
 */
extern volatile sig_atomic_t cons_quit;

/*
 * ==============================================================================
 * Windows specific synchronisation fucntions to replace posix ones in mdep.c
 * ==============================================================================
 */

/*
 * Our global synchronisation timer
 */
HANDLE global_timer = NULL;	/* out synchronisation timer */
#define TARGET_RESOLUTION 1 /* Wanted timer resolution */

/*
 * get current time in µs
 */
int 
clock_gettime(int, struct timespec *tv)
{
	static int initialized = 0;
	static LARGE_INTEGER freq, startCount;
	static struct timespec tv_start;
	LARGE_INTEGER curCount;
	time_t sec_part;
	long nsec_part;

	if (!initialized) {
		QueryPerformanceFrequency(&freq);
		QueryPerformanceCounter(&startCount);
		timespec_get(&tv_start, TIME_UTC);
		initialized = 1;
	}
	QueryPerformanceCounter(&curCount);
	curCount.QuadPart -= startCount.QuadPart;
	sec_part = curCount.QuadPart / freq.QuadPart;
	nsec_part = (long)((curCount.QuadPart - (sec_part * freq.QuadPart)) * 1000000000UL / freq.QuadPart);
	tv->tv_sec = tv_start.tv_sec + sec_part;
	tv->tv_nsec = tv_start.tv_nsec + nsec_part;
	if (tv->tv_nsec >= 1000000000L) {
		tv->tv_sec += 1;
		tv->tv_nsec -= 1000000000UL;
	}
	return 0;
}

void
win32_log_perror(char *str)
{
        if (errno < __ELASTERROR) {
                logx(1, "%s: %s", str, strerror(errno));
        } else {
                char messageBuffer[256];
                size_t len;
                /**
                 * Get the error message, if any.
                 */
                DWORD errorMessageID = GetLastError();
                if (errorMessageID == 0) {
                        /**
                         * No error message has been recorded
                         */
                        *messageBuffer = '\0';
                } else {
                        FormatMessage(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                      NULL,
                                      errorMessageID,
                                      MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                      (LPSTR)messageBuffer,
                                      sizeof(messageBuffer),
                                      NULL);
                }
                /* FormatMessage() appends CRLF, log_do() adds its own newline */
                len = strlen(messageBuffer);
                while (len > 0 &&
                       (messageBuffer[len - 1] == '\r' ||
                        messageBuffer[len - 1] == '\n')) {
                        messageBuffer[--len] = '\0';
                }
                logx(1, "%s: %s", str, messageBuffer);
        }
}

int
setitimer(int which, const struct itimerval *it, struct itimerval *ovalue)
{
	static MMRESULT FTimerID = 0;
	static UINT     wTimerRes = 0;
        ULONGLONG usec, usecinterval;
        BOOL bRepeat;

        (void)which;
        (void)ovalue;
	if (wTimerRes == 0) {
		TIMECAPS tc;
		if (timeGetDevCaps(&tc, sizeof(TIMECAPS)) != TIMERR_NOERROR) {
			errno = __ELASTERROR + 1;
			return -1;
		}
		wTimerRes = min(max(tc.wPeriodMin, TARGET_RESOLUTION), tc.wPeriodMax);
	}
        usec = it->it_value.tv_sec * 1000000L + it->it_value.tv_usec;
        usecinterval = it->it_interval.tv_sec * 1000000 + it->it_interval.tv_usec;
        if (usecinterval != 0) {
                usec = usecinterval;
                bRepeat = TRUE;
        } else {
                bRepeat = FALSE;
        }
        if (usec == 0) {
		if (FTimerID) {                
			/* 
			 * is timer event pending?
			 */
			timeKillEvent(FTimerID);
			FTimerID = 0;
			timeEndPeriod(wTimerRes);
		}
		if (global_timer != NULL) {
	                CloseHandle(global_timer);
	                global_timer = NULL;
		}
	} else {
                /*
                 * Make a perriodic waitable synchronisation timer if it does not exist
                 */
                if (global_timer == NULL) {
			if ((global_timer = CreateEvent(NULL, FALSE, FALSE, NULL)) == NULL) {
                                errno = __ELASTERROR + 1;
                                return (-1);
                        }
                }
                /*
                 * Convert to millisecond interval
                 */
		timeBeginPeriod(wTimerRes);
		FTimerID = timeSetEvent(usec / 1000, 
				      wTimerRes, 
				        (LPTIMECALLBACK)global_timer, 
				        (DWORD_PTR)NULL, 
				        (bRepeat ? TIME_PERIODIC : TIME_ONESHOT) | TIME_CALLBACK_EVENT_SET);
		if (FTimerID == 0) {
			errno = __ELASTERROR + 1;
			return (-1);
		}
	}
        return 0;
}

/*
 * ==============================================================================
 * Portion extracted from gnulib/lib/poll.c as of https://github.com/coreutils/gnulib
 * ==============================================================================
 */

/* 
 * Emulation for poll(2)
 *   Contributed by Paolo Bonzini.
 *
 *   Copyright 2001-2003, 2006-2023 Free Software Foundation, Inc.
 *
 *   This file is part of gnulib.
 *
 *   This file is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU Lesser General Public License as
 *   published by the Free Software Foundation; either version 2.1 of the
 *   License, or (at your option) any later version.
 *
 *   This file is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU Lesser General Public License for more details.
 *
 *   You should have received a copy of the GNU Lesser General Public License
 *   along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* 
 * Compute revents values for file handle H.  If some events cannot happen
 * for the handle, eliminate them from *P_SOUGHT.  
 */
static int
windows_compute_revents (HANDLE h, BOOL bIsConsoleHandle, int *p_sought)
{
	int ret;
	INPUT_RECORD *irbuffer;
	DWORD i, avail, nbuffer;

	if (GetFileType (h) == FILE_TYPE_CHAR) {
		ret = WaitForSingleObject (h, 0);
		if (ret != WAIT_OBJECT_0) {
			return 0;
		} else if (!bIsConsoleHandle) {
			return *p_sought & ~(POLLPRI | POLLRDBAND);
		} else {
			nbuffer = avail = 0;
			if (GetNumberOfConsoleInputEvents (h, &nbuffer)) {
				/* Input buffer.  */
				*p_sought &= POLLIN | POLLRDNORM;
				if (nbuffer == 0) {
					return POLLHUP;
				} else if (!*p_sought) {
					return 0;
				} else {
					irbuffer = (INPUT_RECORD *) alloca (nbuffer * sizeof (INPUT_RECORD));
					if (!PeekConsoleInput (h, irbuffer, nbuffer, &avail) || avail == 0) {
						return POLLHUP;
					} else {
						for (i = 0; i < avail; i++) {
							if (irbuffer[i].EventType == KEY_EVENT) {
								if (irbuffer[i].Event.KeyEvent.bKeyDown && 
								    (irbuffer[i].Event.KeyEvent.uChar.AsciiChar != 0)) {
									return *p_sought;
								} else {
									/* An invalid key is in the bufer: we drop it */
									DWORD read;
									ReadConsoleInput(h, irbuffer + i, 1, &read);
								}
							}
						}
						return 0;
					}
				}
			} else {
				/* Screen buffer.  */
				*p_sought &= POLLOUT | POLLWRNORM | POLLWRBAND;
				return *p_sought;
			}
		}
	} else {
		ret = WaitForSingleObject (h, 0);
		if (ret == WAIT_OBJECT_0)
			return *p_sought & ~(POLLPRI | POLLRDBAND);
		return *p_sought & (POLLOUT | POLLWRNORM | POLLWRBAND);
	}
}

/*
 * ==============================================================================
 * End of extraction
 * ==============================================================================
 */

int
poll(struct pollfd fds[], nfds_t nfds, int timeout)
{
        HANDLE wait_objects[nfds + 1];
        DWORD status = 0, nObjs = 0;
        nfds_t i, wait_index[nfds + 1];
	UINT wait_timeout;
	BOOL bRet, bDone, bTimer = FALSE;
	MSG msg;
	int j, rc = 0, happened = 0;

	if ((nfds > NPOLLFILE) || (timeout < INFTIM)) {
		errno = EINVAL;
		return -1;
	}
	for (i = 0; i < nfds; i++) {
		int sought = fds[i].events;
		fds[i].revents = 0;
		if (fds[i].h == NULL) {
			continue;
		} else if (!(sought & 
		    (POLLIN | 
		     POLLRDNORM | 
		     POLLRDBAND |
		     POLLOUT | 
		     POLLWRNORM | 
		     POLLWRBAND |
		     POLLPRI))) {
			continue;
		} else if ((fds[i].t == HT_FILE) || (fds[i].t == HT_CONSOLE)) {
			/* 
			 * Poll now.  If we get an event, do not poll again.  Also,
			 * screen buffer handles are waitable, and they'll block until
			 * a character is available.  windows_compute_revents eliminates
			 * bits for the "wrong" direction. 
			 */
			fds[i].revents = windows_compute_revents (fds[i].h, fds[i].t == HT_CONSOLE, &sought);
			if (sought) {
				wait_index[nObjs] = i;
				wait_objects[nObjs++] = fds[i].h;
			} else {
				wait_index[nObjs] = i;
				wait_objects[nObjs++] = fds[i].h;
			}
			if (fds[i].revents) {
				rc++;
				timeout = 0;
			}
		} else if (fds[i].t == HT_MEDIA) {
			wait_index[nObjs] = i;
			wait_objects[nObjs++] = fds[i].h;
		}
	}
	/*
	 * We ignore the waitable timer if some events have already be signaled
	 */
	if ((rc == 0) && (global_timer != NULL)) {
		wait_index[nObjs] = -1;
		wait_objects[nObjs++] = global_timer;
	}
	wait_timeout = (timeout == INFTIM) ? INFINITE : (UINT)timeout;
redo:
	bDone = FALSE;
	while (!bDone && !cons_quit) {
		switch (status = MsgWaitForMultipleObjects (nObjs, wait_objects, FALSE, wait_timeout, QS_ALLINPUT)) {
		case WAIT_TIMEOUT:
			/*
			 * Normal timeout we return 0
			 */
			return rc;
		case WAIT_FAILED:
			/*
			 * It is an error, we return -1 and set errno to something else than EINTR
			 * winmm_getlasterror will retrieve the error
			 */
			errno = __ELASTERROR + 1;
			return -1;
		default:
			if (status == (WAIT_OBJECT_0 + nObjs)) {
				/* 
				 * new input of some other kind 
				 */
				while ((bRet = PeekMessage (&msg, NULL, 0, 0, PM_REMOVE)) != 0) {
					TranslateMessage (&msg);
					DispatchMessage (&msg);
				}
			} else {
				bDone = TRUE;
			}
			break;
		}
	}
	if ((rc == 0) &&
	    (global_timer != NULL) && 
	    ((status == WAIT_OBJECT_0 + (nObjs - 1)) ||
	     (WaitForSingleObject(global_timer, 0) == WAIT_OBJECT_0))) {
		/*
		 * Only the timer has expired: we return -1 and set errno to EINTR
		 */
		bTimer = TRUE;
	}
	rc = 0;
	/*
	 * Get all signaled events
	 */
	for (i = 0; i < nObjs; i++) {
		j = wait_index[i];
		if (j == -1) {
			continue;
		} else if (fds[j].t == HT_MEDIA) {
			if (((WAIT_OBJECT_0 + i) == status) ||
			    (WaitForSingleObject(fds[j].h, 0) == WAIT_OBJECT_0)) {
				happened = POLLIN;
			}
		} else if ((fds[j].t == HT_FILE) || (fds[j].t == HT_CONSOLE)) {
			int sought = fds[j].events;
			happened = windows_compute_revents (fds[j].h, fds[j].t == HT_CONSOLE, &sought);
		}
		if ((fds[j].revents |= happened) != 0) {
			rc++;
		}
	}
	if (!rc && bTimer) {
		errno = EINTR;
		return -1;
	}
	if (!cons_quit && !rc && (timeout == INFTIM)) {
		SleepEx (1, TRUE);
		goto redo;
	}
	return rc;
}

/*
 * ==============================================================================
 * Windows specific console functions to use in tty.c
 * ==============================================================================
 */

int
get_terminal_size(HANDLE hOut, struct winsize *ws)
{
	CONSOLE_SCREEN_BUFFER_INFO csbi;
	if (!GetConsoleScreenBufferInfo(hOut, &csbi)) {
		errno = __ELASTERROR + 1;
		return -1;
	} else {
		ws->ws_col = (WORD)(csbi.srWindow.Right - csbi.srWindow.Left + 1);
		ws->ws_row  = (WORD)(csbi.srWindow.Bottom - csbi.srWindow.Top + 1);
		ws->ws_xpixel = ws->ws_col * 8;
		ws->ws_ypixel = ws->ws_row * 8;
		return 0;
	}
}

int
tcgetattr(int fd, struct termios *attrs)
{
	if (attrs == NULL) {
		errno = EINVAL;
		return -1;
	}
	(void)fd;
	/*
	 * Get output mode
	 */
	attrs->hOut = GetStdHandle(STD_OUTPUT_HANDLE);
	if (attrs->hOut == INVALID_HANDLE_VALUE) {
		errno = __ELASTERROR + 1;
		return -1;
	}
	if (!GetConsoleMode(attrs->hOut, &(attrs->dwOutMode))) {
		errno = __ELASTERROR + 1;
		return -1;
	}
	/*
	 * Get output mode
	 */
	attrs->hIn = GetStdHandle(STD_INPUT_HANDLE);
	if (attrs->hIn == INVALID_HANDLE_VALUE) {
		errno = __ELASTERROR + 1;
		return -1;
	}
	if (!GetConsoleMode(attrs->hIn, &(attrs->dwInMode))) {
		errno = __ELASTERROR + 1;
		return -1;
	}
	return (0);
}

int
tcsetattr(int fd, int options, const struct termios *attrs)
{
	if (attrs == NULL) {
		errno = EINVAL;
		return -1;
	}
	(void)fd;
	(void)options;
	/*
	 * Set output mode
	 */
	if (!SetConsoleMode(attrs->hOut, attrs->dwOutMode)) {
		errno = __ELASTERROR + 1;
		return -1;
	}
	/*
	 * Set output mode
	 */
	if (!SetConsoleMode(attrs->hIn, attrs->dwInMode)) {
		errno = __ELASTERROR + 1;
		return -1;
	}
	return (0);
}

static BOOL WINAPI 
CtrlHandler(DWORD fdwCtrlType)
{
	switch (fdwCtrlType)
	{
	case CTRL_C_EVENT:
	case CTRL_BREAK_EVENT:
	case CTRL_CLOSE_EVENT:
	case CTRL_LOGOFF_EVENT:
	case CTRL_SHUTDOWN_EVENT:
		/**
		 * Handle the CTRL-C signal.
		 */
		if (cons_quit)
			_exit(1);
		cons_quit = 1;
		return TRUE;
	default:
		/**
		 * Pass other signals to the next handler.
		 */
		return FALSE;
	}
}

int 
set_sigint_handler(void)
{
	if (!SetConsoleCtrlHandler(CtrlHandler, TRUE)) {
		errno = __ELASTERROR + 1;
		return -1;
	} else {
		return 0;
	}
}

int 
unset_sigint_handler(void)
{
	if (!SetConsoleCtrlHandler(CtrlHandler, TRUE)) {
		errno = __ELASTERROR + 1;
		return -1;
	} else {
		return 0;
	}
}

#endif

