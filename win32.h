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

#ifndef _WIN32
#error "This file requires Microsoft Windows"
#elif !defined(WIN32_H)
#define WIN32_H

#include <errno.h>
#include <time.h>
#include <windows.h>

/*
 * Avoid name clash
 */
#define clock_gettime        win32_gettime
#define log_perror           win32_log_perror
#define poll                 win32_poll
#define setitimer            win32_setitimer
#define tcgetattr            win32_tcgetattr
#define tcsetattr            win32_tcsetattr
#define set_sigint_handler   win32_set_sigint_handler
#define unset_sigint_handler win32_unset_sigint_handler

/*
 * This should be the highest errno value available
 */
#ifndef __ELASTERROR
#define __ELASTERROR 200
#endif

/*
 * From unix's sys/time.h
 */

/*
 * Names of the interval timers, and structure
 * defining a timer setting.
 */
#define	ITIMER_REAL	0
#define	ITIMER_VIRTUAL	1
#define	ITIMER_PROF	2

struct itimerval {
	struct	timeval it_interval;	/* timer interval */
	struct	timeval it_value;	/* current value */
};

/*
 * From unix's sys/poll.h
 */
#define NPOLLFILE MAXIMUM_WAIT_OBJECTS /* Number of canonical fd's in one call to poll(). */

#ifndef INFTIM
#define INFTIM (-1)                    /* Infinite timeout */
#endif

/*
 * poll emulation attributes from winsock2.h
 */
#define POLLIN     0x0300              /* Set if data to read. */
#define POLLPRI    0x0400              /* Set if urgent data to read. */
#define POLLOUT    0x0010              /* Set if writing data wouldn't block. */
#define POLLERR    0x0001              /* An error occured. */
#define POLLHUP    0x0002              /* Shutdown or close happened. */
#define POLLNVAL   0x0004              /* Invalid file descriptor. */

/* 
 * The following values are defined by XPG4. 
 */
#define POLLRDNORM 0x0100
#define POLLRDBAND 0x0200
#define POLLWRNORM 0x0010
#define POLLWRBAND 0x0020

typedef enum {
	HT_UNKNOWN = -1,               /* Unknown handle type */
	HT_FILE,                       /* File handle type */
	HT_CONSOLE,                    /* Windows console handle */
	HT_SOCKET,                     /* Socket handle type */
	HT_MEDIA,                      /* WinMM handle type */
	HT_TIMER,                      /* Waitable time handle type */
} HANDLE_TYPE;

struct pollfd {
	HANDLE h;                      /* in  param: Windows Handle */
	HANDLE_TYPE t;                 /* In  param: Windows handle type */
	WORD events;                   /* in  param: what to poll for */
	WORD revents;                  /* out param: what events occured */
};

typedef UINT nfds_t;

/*
 * From unix sys/termios.h
 */
#define TCSAFLUSH	1
#define TCSANOW		2
#define TCSADRAIN	3
#define TCSADFLUSH	4

/* 
 * Extra stuff to make porting stuff easier.  
 */
struct winsize {
	WORD ws_row, ws_col;
	WORD ws_xpixel, ws_ypixel;
};

/*
 * termios emulation structure
 *
 * This structure does not reflect unix's termios struct 
 * but use Windows Console attributes
 */
struct termios {
	HANDLE  hIn;                   /* Input handle */
	HANDLE  hOut;                  /* Output handle */
	DWORD  dwInMode;               /* Original console input mode */
	DWORD  dwOutMode;              /* Original console output mode */
};

int  clock_gettime(clockid_t clockid, struct timespec *ts);
void log_perror(char *str);
int  poll(struct pollfd fds[], nfds_t nfds, int timeout);
int  setitimer(int which, const struct itimerval *value, struct itimerval *ovalue);
int  tcgetattr(int fd, struct termios *attrs);
int  get_terminal_size(HANDLE hOut, struct winsize *size);
int  tcsetattr(int fd, int options, const struct termios *attrs);
int  set_sigint_handler(void);
int  unset_sigint_handler();

#endif
