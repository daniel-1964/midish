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

/*
 * PortMidi Portable Real-Time MIDI Library
 *
 * license.txt -- a copy of the PortMidi copyright notice and license information
 *
 * Latest version available at: http://sourceforge.net/projects/portmedia
 *
 * Copyright (c) 1999-2000 Ross Bencina and Phil Burk
 * Copyright (c) 2001-2009 Roger B. Dannenberg
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files
 * (the "Software"), to deal in the Software without restriction,
 * including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR
 * ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
 * CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
 * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * This driver is deeply inspired by the PortMIDI's winmm driver,
 * but it has been reworked to suit midish's needs.
 */

#ifdef USE_WINMM

#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/time.h>
#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>

#include "utils.h"
#include "cons.h"
#include "mididev.h"
#include "str.h"
#include "win32.h"

/*
 * From portmidi's pmwinmm.c -- system specific definitions
 */

/*
 * this printf stuff really important for debugging client app w/host errors.
 * probably want to do something else besides read/write from/to console
 * for portability, however
 */
#define STRING_MAX 256

/*
 * asserts used to verify code logic is sound; later may want
 * something more graceful
 */
#include <assert.h>

#define MIDI_SYSEX      0xf0
#define MIDI_EOX        0xf7

/*
 * Windows Multimedia internal messages debug flag
 */
unsigned winmm_debug = 0;

/*
 * callback routines
 */
static void CALLBACK
winmm_in_callback(HMIDIIN hMidiIn,
                  UINT wMsg,
                  DWORD_PTR dwInstance,
                  DWORD_PTR dwParam1,
                  DWORD_PTR dwParam2);
static void CALLBACK
winmm_streamout_callback(HMIDIOUT hmo,
                         UINT wMsg,
                         DWORD_PTR dwInstance,
                         DWORD_PTR dwParam1,
                         DWORD_PTR dwParam2);

/*
 * A note about buffers: WinMM seems to hold onto buffers longer than
 * one would expect, e.g. when I tried using 2 small buffers to send
 * long sysex messages, at some point WinMM held both buffers. This problem
 * was fixed by making buffers bigger. Therefore, it seems that there should
 * be enough buffer space to hold a whole sysex message.
 *
 * The bufferSize passed into winmm_in_open (passed into here as buffer_len)
 * will be used to estimate the largest sysex message (= buffer_len * 4 bytes).
 * Call that the max_sysex_len = buffer_len * 4.
 *
 * For simple midi output (in sync mode), allocate 3 buffers, each with half
 * the size of max_sysex_len, but each at least 256 bytes.
 *
 * For input, use many small buffers rather than 2 large ones so that when
 * there are short sysex messages arriving frequently (as in control surfaces)
 * there will be more free buffers to fill. Use max_sysex_len / 64 buffers,
 * but at least 16, of size 64 bytes each.
 *
 * The following constants help to represent these design parameters:
 */
#define NUM_SIMPLE_SYSEX_BUFFERS 4
#define MIN_SIMPLE_SYSEX_LEN 256

#define INPUT_SYSEX_LEN 64
#define MIN_INPUT_BUFFERS 16

/*
 * if we run out of space for output (assume this is due to a sysex msg,
 * expand by up to NUM_EXPANSION_BUFFERS in increments of EXPANSION_BUFFER_LEN
 */
#define NUM_EXPANSION_BUFFERS 128
#define EXPANSION_BUFFER_LEN 1024

/*
 * A sysex buffer has 3 DWORDS as a header plus the actual message size
 */
#define MIDIHDR_SYSEX_BUFFER_LENGTH(x) ((x) + sizeof(LONG) * 3)

/*
 * A MIDIHDR with a sysex message is the buffer length plus the header size
 */
#define MIDIHDR_SYSEX_SIZE(x) (MIDIHDR_SYSEX_BUFFER_LENGTH(x) + sizeof(MIDIHDR))

/*
 * ==============================================================================
 * win32 mmedia system specific structure passed to midi callbacks
 * ==============================================================================
 */

#define MIDIIN_BUFSIZ 4096

/*
 * ==============================================================================
 * Input device buffer handler
 * ==============================================================================
 */
typedef struct {
        CRITICAL_SECTION lock;          /* prevents reentrant callbacks (input only) */
        HANDLE hDataReadyEvent;		/* Signaled when some data has been sent to the buffer */
        BOOL bOpened;			/* True when device is opened */
        UCHAR bData[MIDIIN_BUFSIZ];		/* Data buffer */
        size_t rPtr;				/* Read PTR */
        size_t wPtr;				/* Write PTR */
} winmm_input_buffer;

/*
 * ==============================================================================
 * WinMM device opening modes
 * ==============================================================================
 */
typedef enum {
        MODE_UNKNOWN,       /* Device not opened */
        MODE_IN,            /* Device opened for input */
        MODE_OUT            /* Device opened for output in synchronious mode */
} OPEN_MODE;

/*
 * ==============================================================================
 * MIDI short message
 * ==============================================================================
 */
typedef struct {
        union {
                DWORD dwData;
                BYTE bData[4];
        } message;
} winmm_midi_short_msg;

/*
 * ==============================================================================
 * MIDI sysex message
 * ==============================================================================
 */
typedef struct {
        DWORD dwLength;
        BYTE bData[];
} winmm_midi_long_message;

/*
 * per device info
 */
typedef struct midiwinmm_struct {
        OPEN_MODE mode;                             /* Open mode for this device */
        union {
                HMIDIOUT out;                           /* windows handle for out calls */
                HMIDIIN in;                             /* windows handle for in calls */
        } handle;
        /*
         * midi output messages are sent in these buffers, which are allocated
         * in a round-robin fashion, using next_buffer as an index
         */
        LPMIDIHDR *buffers;                         /* pool of buffers for midi in or out data */
        UINT max_buffers;                           /* length of buffers array */
        BOOL buffers_expanded;                      /* buffers array expanded for extra msgs? */
        UINT num_buffers;                           /* how many buffers allocated in buffers array */
        UINT next_buffer;                           /* index of next buffer to send */
        HANDLE buffer_signal;                       /* used to wait for buffer to become free */
        LPMIDIHDR hdr;                              /* the message accumulating sysex to send */
        MMRESULT error;                             /* host error from doing port midi call */
        CRITICAL_SECTION lock;                      /* prevents reentrant callbacks (input only) */
        INT devid;					/* devid opened */
        BOOL in_sysex;					/* a sysex is currently output */
	UCHAR last_midi_cmd;                            /* Latest midi short message command */
} midiwinmm_node, *midiwinmm_type;

/*
 * ==============================================================================
 * global winmm device info
 * ==============================================================================
 */
BOOL winmm_inited = FALSE;
static BOOL winmm_com_inited = FALSE;
MIDIINCAPS *midi_in_caps = NULL;
MIDIINCAPS midi_in_mapper_caps;
winmm_input_buffer *midi_in_buffers;
INT midi_num_inputs = 0;
MIDIOUTCAPS *midi_out_caps = NULL;
MIDIOUTCAPS midi_out_mapper_caps;
INT midi_num_outputs = 0;

/*
 * =============================================================================
 * general MIDI device queries
 * =============================================================================
 */
static void
winmm_general_inputs()
{
        INT i;
        WORD wRtn;
        midi_num_inputs = midiInGetNumDevs();
        if (midi_num_inputs == 0) {
                /*
                 * No midi input device available
                 * Stop silently
                 */
                return;
        }
        midi_in_caps = (MIDIINCAPS *)xmalloc(sizeof(MIDIINCAPS) * midi_num_inputs, "winmm");
        if (midi_in_caps == NULL) {
                /*
                 * if you can't open a particular system-level midi interface
                 * (such as winmm), we just consider that system or API to be
                 * unavailable and move on without reporting an error.
                 */
                return;
        }
        if (winmm_debug) {
                logx(1, "%s", "winmm: list of input devices:\n");
        }
        for (i = 0; i < midi_num_inputs; i++) {
                wRtn = midiInGetDevCaps(i, (LPMIDIINCAPS)(&midi_in_caps[i]), sizeof(MIDIINCAPS));
                if (wRtn != MMSYSERR_NOERROR) {
                        char msg[MAXERRORLENGTH];
                        wRtn = midiInGetErrorText(wRtn, msg, MAXERRORLENGTH);
                        assert(wRtn == MMSYSERR_NOERROR);
                        logx(1, "%s", "winmm: ");
                        logx(1, "%s", msg);
                        logx(1, "%s", "\n");
                }
                else if (winmm_debug) {
                        char msg[STRING_MAX];
                        snprintf(msg, STRING_MAX, "winmm: %d: %s\n", i, midi_in_caps[i].szPname);
                        logx(1, "%s", msg);
                }
        }
}

static void
winmm_general_outputs()
{
        INT i;
        DWORD wRtn;
        midi_num_outputs = midiOutGetNumDevs();
        if (midi_num_outputs == 0) {
                /*
                 * No midi output device available
                 * Stop silently
                 */
                return;
        }
        midi_out_caps = xmalloc(sizeof(MIDIOUTCAPS) * midi_num_outputs, "winmm");
        if (midi_out_caps == NULL) {
                /*
                 * no error is reported -- see pm_winmm_general_inputs
                 */
                return;
        }
        if (winmm_debug) {
                logx(1, "%s", "winmm: list of output devices:\n");
        }
        for (i = 0; i < midi_num_outputs; i++) {
                wRtn = midiOutGetDevCaps(i, (LPMIDIOUTCAPS)(&midi_out_caps[i]), sizeof(MIDIOUTCAPS));
                if (wRtn != MMSYSERR_NOERROR) {
                        char msg[MAXERRORLENGTH];
                        wRtn = midiOutGetErrorText(wRtn, msg, MAXERRORLENGTH);
                        assert(wRtn == MMSYSERR_NOERROR);
                        logx(1, "%s", "winmm: ");
                        logx(1, "%s", msg);
                        logx(1, "%s", "\n");
                }
                else if (winmm_debug) {
                        char msg[STRING_MAX];
                        snprintf(msg, STRING_MAX, "winmm: %d: %s\n", i, midi_out_caps[i].szPname);
                        logx(1, "%s", msg);
                }
        }
}

/*
 * =========================================================================================
 * host error handling
 * =========================================================================================
 */
static void
winmm_log_error(char *str, midiwinmm_node *m)
{
        char msg[MAXERRORLENGTH];

        logx(1, "%s", str);
        logx(1, "%s", ": ");
        /*
         * precondition: m != NULL
         */
        assert(m);
        if (m->mode == MODE_IN) {
                /*
                 * input and output use different winmm API calls
                 */
                if (m->error != MMSYSERR_NOERROR) {
                        /*
                         * read and record host error
                         */
                        MMRESULT err = midiInGetErrorText(m->error, msg, MAXERRORLENGTH);
                        assert(err == MMSYSERR_NOERROR);
			(void)err;
                        m->error = MMSYSERR_NOERROR;
                }
        } else {
                /*
                 * output port
                 */
                if (m->error != MMSYSERR_NOERROR) {
                        MMRESULT err = midiOutGetErrorText(m->error, msg, MAXERRORLENGTH);
                        assert(err == MMSYSERR_NOERROR);
			(void)err;
                        m->error = MMSYSERR_NOERROR;
                }
        }
        logx(1, "%s", msg);
        logx(1, "%s", "\n");
}

/*
 * Determine the number of bytes in the MIDI message.
 */
static USHORT
winmm_msg_size(UCHAR status)
{
        USHORT nBytes;

        if ((status < 0x80) ||
            (status == 0xF1) ||
            (status == 0xF3)) {
                nBytes = 2;
        } else if (status == 0xF2) {
                nBytes = 3;
        } else {
                switch (status & 0xF0) {
                case 0x80:
                case 0x90:
                case 0xa0:
                case 0xb0:
                case 0xe0:
                        nBytes = 3;
                        break;
                case 0xC0:
                case 0xD0:
                        nBytes = 2;
                        break;
                default:
                        nBytes = 1;
                        break;
                }
        }
        return (nBytes);
}

/*
 * =============================================================================
 * buffer handling
 * =============================================================================
 */
static MIDIHDR *
allocate_buffer(LONG data_size)
{
        LPMIDIHDR hdr = (LPMIDIHDR) xmalloc(MIDIHDR_SYSEX_SIZE(data_size), "winmm");
        MIDIEVENT *evt;
        if (!hdr)
                return NULL;
        evt = (MIDIEVENT *) (hdr + 1); /* place MIDIEVENT after header */
        hdr->lpData = (LPSTR) evt;
        hdr->dwBufferLength = MIDIHDR_SYSEX_BUFFER_LENGTH(data_size);
        hdr->dwBytesRecorded = 0;
        hdr->dwFlags = 0;
        hdr->dwUser = hdr->dwBufferLength;
        return hdr;
}

static MMRESULT
allocate_buffers(midiwinmm_type m, LONG data_size, LONG count)
{
        int i;
        /*
         * buffers is an array of count pointers to MIDIHDR/MIDIEVENT struct
         */
        m->num_buffers = 0; /* in case no memory can be allocated */
        m->buffers = (LPMIDIHDR *) xmalloc(sizeof(LPMIDIHDR) * count, "winmm");
        if (!m->buffers)
                return MMSYSERR_NOMEM;
        m->max_buffers = count;
        for (i = 0; i < count; i++) {
                LPMIDIHDR hdr = allocate_buffer(data_size);
                if (!hdr) {
                        /*
                         * free everything allocated so far and return
                         */
                        for (i = i - 1; i >= 0; i--)
                                xfree(m->buffers[i]);
                        xfree(m->buffers);
                        m->max_buffers = 0;
                        return MMSYSERR_NOMEM;
                }
                m->buffers[i] = hdr; /* this may be NULL if allocation fails */
        }
        m->num_buffers = count;
        return MMSYSERR_NOERROR;
}

static LPMIDIHDR
get_free_output_buffer(midiwinmm_type m)
{
        LPMIDIHDR r = NULL;
        BOOL found = FALSE;

        while (!found) {
                UINT i;
                for (i = 0; i < m->num_buffers; i++) {
                        /*
                         * cycle through buffers, modulo m->num_buffers
                         */
                        m->next_buffer++;
                        if (m->next_buffer >= m->num_buffers)
                                m->next_buffer = 0;
                        r = m->buffers[m->next_buffer];
                        if ((r->dwFlags & MHDR_PREPARED) == 0) {
                                found = TRUE;
                                break;
                        }
                }
                /*
                 * after scanning every buffer and not finding anything, block
                 */
                if (!found && (WaitForSingleObject(m->buffer_signal, 1000) == WAIT_TIMEOUT)) {
                        if (winmm_debug) {
                                logx(1, "%s", "winmm: get_free_output_buffer() wait timed out after 1000ms\n");
                        }
                        /*
                         * if we're trying to send a sysex message, maybe the
                         * message is too big and we need more message buffers.
                         * Expand the buffer pool by 128KB using 1024-byte buffers.
                         */
                        /*
                         * first, expand the buffers array if necessary
                         */
                        if (!m->buffers_expanded) {
                                LPMIDIHDR *new_buffers = (LPMIDIHDR *) xmalloc(((m->num_buffers +
                                                                                 NUM_EXPANSION_BUFFERS) *
                                                                                sizeof(LPMIDIHDR)),
                                                                               "winmm");
                                /*
                                 * if no memory, we could return a no-memory error, but user
                                 * probably will be unprepared to deal with it. Maybe the
                                 * MIDI driver is temporarily hung so we should just wait.
                                 * I don't know the right answer, but waiting is easier.
                                 */
                                if (!new_buffers)
                                        continue;
                                /*
                                 * copy buffers to new_buffers and replace buffers
                                 */
                                memcpy(new_buffers, m->buffers,
                                       m->num_buffers * sizeof(LPMIDIHDR));
                                xfree(m->buffers);
                                m->buffers = new_buffers;
                                m->max_buffers = m->num_buffers + NUM_EXPANSION_BUFFERS;
                                m->buffers_expanded = TRUE;
                        }
                        /*
                         * next, add one buffer and return it
                         */
                        if (m->num_buffers < m->max_buffers) {
                                r = allocate_buffer(EXPANSION_BUFFER_LEN);
                                /*
                                 * again, if there's no memory, we may not really be
                                 * dead -- maybe the system is temporarily hung and
                                 * we can just wait longer for a message buffer
                                 */
                                if (!r)
                                        continue;
                                m->buffers[m->num_buffers++] = r;
                                found = TRUE; /* break out of 2 loops */
                        }
                        /*
                         * else, we've allocated all NUM_EXPANSION_BUFFERS buffers,
                         * and we have no free buffers to send. We'll just keep
                         * polling to see if any buffers show up.
                         */
                }
        }
        r->dwBytesRecorded = 0;
        /*
         * actual buffer length is saved in dwUser field
         */
        r->dwBufferLength = (DWORD) r->dwUser;
        return r;
}

/*
 * ==============================================================================
 * Input buffer handling functions
 * ==============================================================================
 */

static size_t
winmm_input_buffer_get_used(int devid)
{
        return (MIDIIN_BUFSIZ - midi_in_buffers[devid].rPtr + midi_in_buffers[devid].wPtr) % MIDIIN_BUFSIZ;
}

static size_t
winmm_input_buffer_get_free(int devid)
{
        return (MIDIIN_BUFSIZ - 1 - midi_in_buffers[devid].wPtr + midi_in_buffers[devid].rPtr) % MIDIIN_BUFSIZ;
}

static void
winmm_input_buffer_update_index(size_t *index, size_t bytes)
{
        *index = (*index + bytes) % MIDIIN_BUFSIZ;
}

/*
 * Get data from input buffer and return the number of bytes read
 */
static size_t
winmm_input_buffer_read(int devid, UCHAR *data, size_t bytes)
{
	EnterCriticalSection(&midi_in_buffers[devid].lock);
        bytes = min(bytes, winmm_input_buffer_get_used(devid));
        size_t bytes_read1 = min(bytes, MIDIIN_BUFSIZ - midi_in_buffers[devid].rPtr);
        memcpy(data, midi_in_buffers[devid].bData + midi_in_buffers[devid].rPtr, bytes_read1);
        memcpy(data + bytes_read1, midi_in_buffers[devid].bData, bytes - bytes_read1);
        winmm_input_buffer_update_index(&(midi_in_buffers[devid].rPtr), bytes);
	if (midi_in_buffers[devid].rPtr == midi_in_buffers[devid].wPtr) {
		ResetEvent(midi_in_buffers[devid].hDataReadyEvent);
	}
	LeaveCriticalSection(&midi_in_buffers[devid].lock);
	if (winmm_debug) {
		int size = max(STRING_MAX, (bytes * 3) + 3);
		char msg[size];
		size_t i;
		snprintf(msg,
		         size,
		         "winmm: input_buffer_read -- size: %zu, bytes: ",
		         bytes);
		logx(1, "%s", msg);
		for (i = 0; i < bytes; i++)
			snprintf(msg + (3 * i), 
			        size - (i * 3),
				"%02x ", 
				(UCHAR)data[i]);
		                strcpy(msg + (3 * i), "\n");
		logx(1, "%s", msg);
	}
        return bytes;
}

/*
 * Write data to the input buffer and returns the nomuber of bytes written
 */
static size_t
winmm_input_buffer_write(int devid, const UCHAR *data, DWORD dwTimeStamp, size_t bytes)
{
	if (winmm_debug) {
		int size = max(STRING_MAX, (bytes * 3) + 3);
		char msg[size];
		size_t i;
		snprintf(msg,
		         size,
		         "winmm: input_buffer_write -- timestamp: %lu, size: %zu, bytes: ",
		         dwTimeStamp,
		         bytes);
		logx(1, "%s", msg);
		for (i = 0; i < bytes; i++)
			snprintf(msg + (3 * i), 
			        size - (i * 3),
				"%02x ", 
				(UCHAR)data[i]);
		                strcpy(msg + (3 * i), "\n");
		logx(1, "%s", msg);
	}
	EnterCriticalSection(&midi_in_buffers[devid].lock);
        bytes = min(bytes, winmm_input_buffer_get_free(devid));
        size_t bytes_write1 = min(bytes, MIDIIN_BUFSIZ - midi_in_buffers[devid].wPtr);
        memcpy(midi_in_buffers[devid].bData + midi_in_buffers[devid].wPtr, data, bytes_write1);
        memcpy(midi_in_buffers[devid].bData, data + bytes_write1, bytes - bytes_write1);
        winmm_input_buffer_update_index(&(midi_in_buffers[devid].wPtr), bytes);
        if (bytes > 0) {
                SetEvent(midi_in_buffers[devid].hDataReadyEvent);
        }
	LeaveCriticalSection(&midi_in_buffers[devid].lock);
        return bytes;
}

/*
 * =========================================================================================
 * begin midi input implementation
 * =========================================================================================
 */

static MMRESULT
allocate_input_buffer(HMIDIIN h, LONG buffer_len)
{
        MMRESULT error;

        LPMIDIHDR hdr = allocate_buffer(buffer_len);
        if (!hdr)
                return MMSYSERR_NOMEM;
        error = midiInPrepareHeader(h, hdr, sizeof(MIDIHDR));
        if (error != MMSYSERR_NOERROR) {
                xfree(hdr);
                return error;
        }
        error = midiInAddBuffer(h, hdr, sizeof(MIDIHDR));
        return error;
}

static MMRESULT
winmm_in_open(midiwinmm_type m, DWORD dwDevice)
{
        int num_input_buffers = MIN_INPUT_BUFFERS;
        MMRESULT error = MMSYSERR_NOERROR;
        int i;

        /*
         * create system dependent device data
         */
        assert(m != NULL);
        m->mode = MODE_IN;
        m->handle.in = NULL;
        m->buffers = NULL; /* not used for input */
        m->num_buffers = 0; /* not used for input */
        m->max_buffers = 0; /* not used for input */
        m->buffers_expanded = FALSE; /* not used for input */
        m->next_buffer = 0; /* not used for input */
        m->buffer_signal = 0; /* not used for input */
        m->hdr = NULL; /* not used for input */
        m->in_sysex = FALSE;
        m->error = MMSYSERR_NOERROR;
        /*
         * 4000 is based on Windows documentation -- that's the value used in the
         * memory manager. It's small enough that it should not hurt performance even
         * if it's not optimal.
         */
        InitializeCriticalSectionAndSpinCount(&m->lock, 4000);
        /*
         * open device
         */
        error = midiInOpen(&(m->handle.in),  /* input device handle */
                           dwDevice,  /* device ID */
                           (DWORD_PTR) winmm_in_callback,  /* callback address */
                           (DWORD_PTR) m,  /* callback instance data */
                           CALLBACK_FUNCTION); /* callback is a procedure */
        if (error == MMSYSERR_NOERROR) {
                for (i = 0; i < num_input_buffers; i++) {
                        if ((error = allocate_input_buffer(m->handle.in, INPUT_SYSEX_LEN)) != MMSYSERR_NOERROR) {
                                /*
                                 * either pm_hosterror was set, or the proper return code
                                 * is pmInsufficientMemory
                                 */
                                break;
                        }
                }
		if (winmm_debug) {
			char msg[STRING_MAX];
			snprintf(msg, 
			         STRING_MAX,
			         "winmm: Created %d input buffers of %d bytes\n",
			         num_input_buffers,
			         INPUT_SYSEX_LEN);
			logx(1, "%s", msg);
		}
                /*
                 * start device
                 */
                if ((error == MMSYSERR_NOERROR) &&
                    ((error = midiInStart(m->handle.in)) != MMSYSERR_NOERROR)) {
                        /*
                         * ignore return code (we already have an error to report)
                         */
                        midiInReset(m->handle.in);
                }
        }
        if (error != MMSYSERR_NOERROR) {
                /*
                 * undo steps leading up to the detected error
                 */
                midiInClose(m->handle.in); /* ignore return code */
	        DeleteCriticalSection(&m->lock);
        }
        m->error = error;
        return error;
}

/*
 * winmm_in_close -- close an open midi input device
 *
 * assume midi is non-null (checked by caller)
 */
static MMRESULT
winmm_in_close(midiwinmm_type m)
{
        MMRESULT error;

        assert(m != NULL);
        /*
         * device to close
         */
        if ((error = midiInStop(m->handle.in)) != MMSYSERR_NOERROR) {
                midiInReset(m->handle.in); /* try to reset and close port */
                midiInClose(m->handle.in);
        } else if ((error = midiInReset(m->handle.in)) != MMSYSERR_NOERROR) {
                midiInClose(m->handle.in); /* best effort to close midi port */
        } else {
                error = midiInClose(m->handle.in);
        }
        DeleteCriticalSection(&m->lock);
        m->error = error;
        return error;
}

/*
 * Callback function executed via midiInput SW interrupt (via midiInOpen).
 */
static void CALLBACK
winmm_in_callback(HMIDIIN hMidiIn,    /* midiInput device Handle */
                  UINT wMsg,          /* midi msg */
                  DWORD_PTR dwInstance,   /* application data */
                  DWORD_PTR dwParam1,     /* MIDI data */
                  DWORD_PTR dwParam2)    /* device timestamp (wrt most recent midiInStart) */
{
        midiwinmm_type m = (midiwinmm_type)dwInstance;

        /*
         * NOTE: we do not just EnterCriticalSection() here because an
         * MIM_CLOSE message arrives when the port is closed, but then
         * the m->lock has been destroyed.
         */
#ifndef NDEBUG
	if (winmm_debug) {
        	char msg[STRING_MAX];
        	snprintf(msg, 
		         STRING_MAX,
		         "winmm: in_callback -- dwParam1=%08lX, dwParam2=%08lX, wMsg=%04X: ", 
		         (ULONG)dwParam1, 
		         (ULONG)dwParam2, 
		         wMsg);
        	logx(1, "%s", msg);
	}
#endif	
        (void)dwParam2;
        switch (wMsg) {
        case MIM_DATA: {
#ifndef NDEBUG
		if (winmm_debug) {
                	logx(1, "%s", "MIM_DATA\n");
		}
#endif
                /*
                 * if this callback is reentered with data, we're in trouble.
                 * It's hard to imagine that Microsoft would allow callbacks
                 * to be reentrant -- isn't the model that this is like a
                 * hardware interrupt? -- but I've seen reentrant behavior
                 * using a debugger, so it happens.
                 */
                winmm_midi_short_msg event;
                EnterCriticalSection(&m->lock);
                /*
                 * dwParam1 is MIDI data received, packed into DWORD w/ 1st byte of
                 * message LOB;
                 * dwParam2 is time message received by input device driver, specified
                 * in [ms] from when midiInStart called.
                 * each message is expanded to include the status byte
                 */
                event.message.dwData = dwParam1;
                if ((dwParam1 & 0x80) == 0) {
                        /*
                         * not a status byte -- ignore it. This happened running the
                         * sysex.c test under Win2K with MidiMan USB 1x1 interface,
                         * but I can't reproduce it. -RBD
                         */
			if (winmm_debug) {
                        	logx(1, "%s", "winmm: non-status byte found\n");
			}
                } else {
                        /*
                         * data to process
                         */
                        winmm_input_buffer_write(m->devid, event.message.bData, dwParam2, winmm_msg_size(event.message.bData[0]));
                }
                LeaveCriticalSection(&m->lock);
                break;
        }
        case MIM_LONGDATA: {
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "MIM_LONGDATA\n");
		}
#endif
                MIDIHDR *lpMidiHdr = (MIDIHDR *) dwParam1;
                EnterCriticalSection(&m->lock);
                /*
                 * when a device is closed, the pending MIM_LONGDATA buffers are
                 * returned to this callback with dwBytesRecorded == 0. In this
                 * case, we do not want to send them back to the interface (if
                 * we do, the interface will not close, and Windows OS may hang).
                 */
                if (lpMidiHdr->dwBytesRecorded > 0) {
                        MMRESULT rslt;
	                winmm_midi_long_message *event = (winmm_midi_long_message *)alloca(sizeof(winmm_midi_long_message) +
        	                                                                           lpMidiHdr->dwBytesRecorded * sizeof(BYTE));
                	event->dwLength = lpMidiHdr->dwBytesRecorded;
	                memcpy(event->bData, lpMidiHdr->lpData, lpMidiHdr->dwBytesRecorded * sizeof(BYTE));
                        lpMidiHdr->dwBytesRecorded = 0;
                        lpMidiHdr->dwFlags = 0;
                        /*
                         * note: no error checking -- can this actually fail?
                         */
                        rslt = midiInPrepareHeader(hMidiIn, lpMidiHdr, sizeof(MIDIHDR));
                        assert(rslt == MMSYSERR_NOERROR);
			(void)rslt;
                        /*
                         * note: I don't think this can fail except possibly for
                         * MMSYSERR_NOMEM, but the pain of reporting this
                         * unlikely but probably catastrophic error does not seem
                         * worth it.
                         */
                        rslt = midiInAddBuffer(hMidiIn, lpMidiHdr, sizeof(MIDIHDR));
                        assert(rslt == MMSYSERR_NOERROR);
			winmm_input_buffer_write(m->devid, event->bData, dwParam2, event->dwLength);
                } else {
                        midiInUnprepareHeader(hMidiIn, lpMidiHdr, sizeof(MIDIHDR));
                        xfree(lpMidiHdr);
                }
                LeaveCriticalSection(&m->lock);
                break;
        }
        case MIM_OPEN:
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "MIM_OPEN\n");
		}
#endif
                break;
        case MIM_CLOSE:
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "MIM_CLOSE\n");
		}
#endif
                break;
        case MIM_ERROR:
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "MIM_ERROR\n");
		}
#endif
                break;
        case MIM_LONGERROR:
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "MIM_LONGERROR\n");
		}
#endif
                break;
        default:
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "unexpected\n");
		}
#endif
                break;
        }
} 

/*
 * =========================================================================================
 * begin midi output implementation
 * =========================================================================================
 */

/*
 * begin helper routines used by midiOutStream interface
 */

/*
 * winmm_out_delete -- carefully free data associated with midi
 */
static void
winmm_out_delete(midiwinmm_type m)
{
        UINT i;
        /*
         * delete system dependent device data
         */
        assert(m != NULL);
        if (m->buffer_signal) {
                /*
                 * don't report errors -- better not to stop cleanup
                 */
                CloseHandle(m->buffer_signal);
        }
        /*
         * if using stream output, free buffers
         */
        for (i = 0; i < m->num_buffers; i++) {
                if (m->buffers[i])
                        xfree(m->buffers[i]);
        }
        m->num_buffers = 0;
        xfree(m->buffers);
        m->max_buffers = 0;
}

/*
 * end helper routines used by midiOutStream interface
 */

static MMRESULT
winmm_out_open(midiwinmm_type m, DWORD dwDevice)
{
        int output_buffer_len = MIN_SIMPLE_SYSEX_LEN;
        int num_buffers = NUM_SIMPLE_SYSEX_BUFFERS;
        MMRESULT error = MMSYSERR_NOERROR;

        /*
         * create system dependent device data
         */
        assert(m != NULL);
        m->handle.out = NULL;
        m->buffers = NULL;
        m->num_buffers = 0;
        m->max_buffers = 0;
        m->buffers_expanded = FALSE;
        m->next_buffer = 0;
        m->hdr = NULL;
        m->error = MMSYSERR_NOERROR;
        /*
         * create a signal
         */
        m->buffer_signal = CreateEvent(NULL, FALSE, FALSE, NULL);
        /*
         * this should only fail when there are very serious problems
         */
        assert(m->buffer_signal);
        /*
         * open device
         */
        /*
         * use simple midi out calls
         */
        m->mode = MODE_OUT;
        error = midiOutOpen((LPHMIDIOUT) & m->handle.out,  /* device Handle */
                            dwDevice,  /* device ID  */
                            (DWORD_PTR) winmm_streamout_callback, /* callback fn */
                            (DWORD_PTR) m,  /* callback instance data */
                            CALLBACK_FUNCTION); /* callback type */
        /*
         * allocate buffers
         */
        if ((error != MMSYSERR_NOERROR) ||
            (error = allocate_buffers(m, output_buffer_len, num_buffers)) != MMSYSERR_NOERROR) {
                /*
                 * buffers are freed below by winmm_out_delete
                 */
                midiOutClose(m->handle.out);
                winmm_out_delete(m); /* frees buffers and m */
        }
	if (winmm_debug) {
		char msg[STRING_MAX];
		snprintf(msg, 
		         STRING_MAX,
		         "winmm: Created %d output buffers of %d bytes\n",
		         num_buffers,
		         output_buffer_len);
		logx(1, "%s", msg);
	}
        m->error = error;
        return error;
}

/*
 * see comments for winmm_in_close
 */
static MMRESULT
winmm_out_close(midiwinmm_type m)
{
        MMRESULT error = MMSYSERR_NOERROR;

        if (m->handle.out) {
                /*
                 * device to close
                 */
                error = midiOutClose(m->handle.out);
                /*
                 * regardless of outcome, free memory
                 */
                winmm_out_delete(m);
        }
        m->error = error;
        return error;
}

static MMRESULT
winmm_write_flush(midiwinmm_type m)
{
        MMRESULT error = MMSYSERR_NOERROR;

        assert(m);
        if (m->hdr) {
                error = midiOutPrepareHeader(m->handle.out, m->hdr,
                                             sizeof(MIDIHDR));
                if (error != MMSYSERR_NOERROR) {
                        /*
                         * do not send message
                         */
                        if (winmm_debug) {
                                logx(1, "%s", "winmm: message not sent\n");
                        }
                } else {
                        /*
                         * As pointed out by Nigel Brown, 20Sep06, dwBytesRecorded
                         * should be zero. This is set in get_free_sysex_buffer().
                         * The msg length goes in dwBufferLength in spite of what
                         * Microsoft documentation says (or doesn't say).
                         */
                        m->hdr->dwBufferLength = m->hdr->dwBytesRecorded;
                        m->hdr->dwBytesRecorded = 0;
                        error = midiOutLongMsg(m->handle.out, m->hdr, sizeof(MIDIHDR));
                }
                if (error != MMSYSERR_NOERROR) {
                        m->hdr->dwFlags = 0; /* release the buffer */
                }
                m->hdr = NULL;
        }
        m->error = error;
        return error;
}

static MMRESULT
winmm_write_short(midiwinmm_type m, winmm_midi_short_msg *event)
{
        MMRESULT rslt = MMSYSERR_NOERROR;

        assert(m);
        /*
         * use midiOut interface, ignore timestamps
         */
        if (winmm_debug) {
                /*
                 * DEBUG CODE:
                 */
                int i;
                int len = winmm_msg_size(event->message.bData[0]);
                char msg[STRING_MAX];
                snprintf(msg, 
		         STRING_MAX,
		         "winmm: OutShortMsg %d bytes: ", 
		         len);
                logx(1, "%s", msg);
                for (i = 0; i < len; i++) {
                        snprintf(msg + (3 * i),
			         STRING_MAX - (3 * i),
                                 "%02x ",
                                 (UCHAR)event->message.bData[i]);
                }
                strcpy(msg + (3 * i), "\n");
                logx(1, "%s", msg);
        }
        rslt = midiOutShortMsg(m->handle.out, event->message.dwData);
        m->error = rslt;
        return rslt;
}

static MMRESULT
winmm_end_sysex(midiwinmm_type m)
{
        /*
         * could check for callback_error here, but I haven't checked
         * what happens if we exit early and don't finish the sysex msg
         * and clean up
         */
        MMRESULT rslt = MMSYSERR_NOERROR;
        LPMIDIHDR hdr = m->hdr;

        if (!hdr) {
                /*
                 * something bad happened earlier,
                 * do not report an error because it would have been
                 * reported (at least) once already
                 */
                return rslt;
        }
        /*
         * a(n old) version of MIDI YOKE requires a zero byte after
         * the sysex message, but do not increment dwBytesRecorded:
         */
        hdr->lpData[hdr->dwBytesRecorded] = 0;
        if (winmm_debug) {
                /*
                 * DEBUG CODE:
                 */
                int i;
                int len = m->hdr->dwBytesRecorded;
		size_t size = max(STRING_MAX, (len * 3) + 3);
                char msg[size];
                snprintf(msg,
		         size,
                         "winmm: OutLongMsg %d bytes: ",
                         len);
                logx(1, "%s", msg);
                for (i = 0; i < len; i++) {
                        snprintf(msg + (3 * i),
			         size - (i * 3),
                                 "%02x ",
                                 (UCHAR)m->hdr->lpData[i]);
                }
                strcpy(msg + (3 * i), "\n");
                logx(1, "%s", msg);
        }
        rslt = winmm_write_flush(m);
        return rslt;
}

static MMRESULT
winmm_write_byte(midiwinmm_type m,
                 unsigned char byte)
{
        /*
         * write a sysex byte
         */
        MMRESULT rslt = MMSYSERR_NOERROR;
        LPMIDIHDR hdr = m->hdr;
        unsigned char *msg_buffer;
        assert(m);

        if (!hdr) {
                m->hdr = hdr = get_free_output_buffer(m);
                assert(hdr);
        }
        /*
         * add the data byte
         */
        msg_buffer = (unsigned char *) (hdr->lpData);
        msg_buffer[hdr->dwBytesRecorded++] = byte;
        /*
         * see if buffer is full, leave one byte extra for pad
         */
        if (hdr->dwBytesRecorded >= hdr->dwBufferLength - 1) {
                /*
                 * write what we've got and continue
                 */
                rslt = winmm_end_sysex(m);
        }
        return rslt;
}

/*
 * write a midi message
 */
static MMRESULT
winmm_write_message(midiwinmm_type m,
                    unsigned char *buffer,
                    unsigned int count)
{
        winmm_midi_short_msg event;
        unsigned int written = 0;

        if (winmm_debug) {
		size_t size = max(STRING_MAX, (count * 3) + 3);
                char msg[size];
                unsigned int i;
                snprintf(msg,
		         size,
                         "winmm: winmm_write_message -- count=%u bytes, msg=",
                         count);
                logx(1, "%s", msg);
                for (i = 0; i < count; i++)
                        snprintf(msg + (3 * i), 
			         size - (i * 3),
			         "%02x ", 
			         buffer[i]);
                strcpy(msg + (3 * i), "\n");
                logx(1, "%s", msg);
        }
        while ((m->error == MMSYSERR_NOERROR) && (written < count)) {
                if (buffer[written] == MIDI_SYSEX) {
                        m->in_sysex = TRUE;
                        winmm_write_byte(m, buffer[written++]);
                } else if (buffer[written] == MIDI_EOX) {
                        winmm_write_byte(m, buffer[written++]);
                        winmm_end_sysex(m);
                        m->in_sysex = FALSE;
                } else if (m->in_sysex) {
                        winmm_write_byte(m, buffer[written++]);
                } else {
                        unsigned size = 0;
                        event.message.dwData = 0;
			if ((buffer[written] & 0xF0) != 0xF0) {
				if (buffer[written] & 0x80) {
					m->last_midi_cmd = buffer[written];
					size = winmm_msg_size(buffer[written]);
					memcpy(event.message.bData, buffer + written, size);
				} else {
					*event.message.bData = m->last_midi_cmd;
					size = winmm_msg_size(m->last_midi_cmd) - 1;
					memcpy(event.message.bData + 1, buffer + written, size);
				}
			} else {
				size = winmm_msg_size(buffer[written]);
				memcpy(event.message.bData, buffer + written, size);
			}
			winmm_write_short(m, &event);
                        written += size;
                }
        }
        return (written);
}

/*
 * winmm_streamout_callback -- unprepare (free) buffer header
 */
static void CALLBACK
winmm_streamout_callback(HMIDIOUT hmo, UINT wMsg,
                         DWORD_PTR dwInstance, DWORD_PTR dwParam1, DWORD_PTR dwParam2)
{
        midiwinmm_type m = (midiwinmm_type) dwInstance;
        LPMIDIHDR hdr = (LPMIDIHDR) dwParam1;
        int err;

        /*
         * Even if an error is pending, I think we should unprepare msgs and
         * signal their arrival
         */
#ifndef NDEBUG
	if (winmm_debug) {
	        char msg[STRING_MAX];
	        snprintf(msg,
		         STRING_MAX,
	                 "winmm: streamout_callback -- dwParam1=%.08lX, dwParam2=%.08lX, wMsg=%04X: ",
	                 (ULONG)dwParam1,
	                 (ULONG)dwParam2,
	                 wMsg);
	        logx(1, "%s", msg);
	}
#endif
        (void)hmo;
        (void)dwParam2;
        switch (wMsg) {
        case MOM_DONE: {
#ifndef NDEBUG
		if (winmm_debug) {
                	logx(1, "%s", "MOM_DONE\n");
		}
#endif
                MMRESULT ret = midiOutUnprepareHeader(m->handle.out,
                                                      hdr,
                                                      sizeof(MIDIHDR));
                assert(ret == MMSYSERR_NOERROR);
		(void)ret;
                break;
        }
        case MOM_OPEN: {
#ifndef NDEBUG
		if (winmm_debug) {
        	        logx(1, "%s", "MOM_OPEN\n");
		}
#endif
                break;
        }
        case MOM_CLOSE: {
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "MOM_CLOSE\n");
		}
#endif
                break;
        }
        default: {
#ifndef NDEBUG
		if (winmm_debug) {
	                logx(1, "%s", "unexpectedE\n");
		}
#endif
                break;
        }
        }
        /*
         * signal client in case it is blocked waiting for buffer
         */
        err = SetEvent(m->buffer_signal);
        assert(err); /* false -> error */
	(void)err;
}

/*
 * ==============================================================================
 * midish's input buffer handling
 * ==============================================================================
 */

static void
winmm_input_buffers_cleanup(void)
{
        if (winmm_inited && (midi_num_inputs > 0)) {
		int i;
		if (midi_in_buffers != NULL) {
			for (i = 0; i < midi_num_inputs; i++) {
				DeleteCriticalSection(&midi_in_buffers[i].lock);
				CloseHandle(midi_in_buffers[i].hDataReadyEvent);
			}
			xfree(midi_in_buffers);
		}
	}
	if (winmm_com_inited) {
		CoUninitialize();
		winmm_com_inited = FALSE;
	}
	winmm_inited = FALSE;
}

static void
winmm_input_buffers_startup(void)
{
        if (!winmm_inited) {
                int i;
                /*
                 * The Microsoft GS Wavetable Synth is implemented through
                 * COM/DirectMusic, so COM must be initialized on this
                 * thread before enumerating or opening WinMM devices.
                 */
                /* DirectMusic (used by the GS synth) requires STA COM. */
                HRESULT hr = CoInitialize(NULL);
                if (hr == S_OK || hr == S_FALSE) {
                        winmm_com_inited = TRUE;
                } else if (winmm_debug) {
                        logx(1, "winmm: CoInitialize failed (0x%lx)\n",
                            (unsigned long)hr);
                }
                winmm_general_inputs();
                winmm_general_outputs();
                if (midi_num_inputs > 0) {
                        midi_in_buffers = (winmm_input_buffer *)xmalloc(midi_num_inputs * sizeof(winmm_input_buffer), "winmm");
                        if (midi_in_buffers == NULL) {
                                exit(1);
                        } else {
                                for (i = 0; i < midi_num_inputs; i++) {
        				/*
        				 * 4000 is based on Windows documentation -- that's the value used in the
        				 * memory manager. It's small enough that it should not hurt performance even
        				 * if it's not optimal.
        				 */
        				InitializeCriticalSectionAndSpinCount(&midi_in_buffers[i].lock, 4000);
                                        midi_in_buffers[i].bOpened = FALSE;
                                        /*
                                         * create an event to be signaled when datas are available
					 * and reset when all datas are read.
                                         */
                                        midi_in_buffers[i].hDataReadyEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
                                        /*
                                         * this should only fail when there are very serious problems
                                         */
                                        assert(midi_in_buffers[i].hDataReadyEvent);
                                        midi_in_buffers[i].rPtr = midi_in_buffers[i].wPtr = 0;
                                }
                        }
                }
		atexit(winmm_input_buffers_cleanup);
                winmm_inited = TRUE;
        }
}

/*
 * ==============================================================================
 * midish's mdep_winmm specific implementation
 * ==============================================================================
 */

struct winmm {
        struct mididev mididev;	/* device stuff */
        int devid;			/* Midi device ID from 0 to midi_num_xxx */
        midiwinmm_node *internal;	/* winmm internal datas */
};

void	 winmm_open(struct mididev *);
unsigned winmm_read(struct mididev *, unsigned char *, unsigned);
unsigned winmm_write(struct mididev *, unsigned char *, unsigned);
unsigned winmm_nfds(struct mididev *);
unsigned winmm_pollfd(struct mididev *, struct pollfd *, int);
int	 winmm_revents(struct mididev *, struct pollfd *);
void	 winmm_close(struct mididev *);
void	 winmm_del(struct mididev *);

struct devops winmm_ops = {
        winmm_open,
        winmm_read,
        winmm_write,
        winmm_nfds,
        winmm_pollfd,
        winmm_revents,
        winmm_close,
        winmm_del
};

struct mididev *
winmm_new(char *path, unsigned mode)
{
        struct winmm *dev;
        int devid = -1;

	winmm_input_buffers_startup();
        if (mode == (MIDIDEV_MODE_IN | MIDIDEV_MODE_OUT)) {
                logx(1, "%s", "winmm: rw mode not handled, falling back to wo\n");
                mode = MIDIDEV_MODE_OUT;
        }
        if ((mode == MIDIDEV_MODE_IN) && (midi_num_inputs == 0)) {
                logx(1, "%s", "no available midi input devices");
                return NULL;
        }
        if ((mode == MIDIDEV_MODE_OUT) && (midi_num_outputs == 0)) {
                logx(1, "%s", "no available midi output devices");
                return NULL;
        }
        if (path == NULL) {
		if (winmm_debug) {
	                logx(1, "%s", "winmm: path is empty, falling back to default device\n");
		}
                path = "0";
        }
        dev = xmalloc(sizeof(struct winmm), "winmm");
        mididev_init(&dev->mididev, &winmm_ops, mode);
        if (mode == MIDIDEV_MODE_IN) {
                if (isdigit(*path)) {
                        devid = atoi(path);
                        if ((devid < 0) || (devid >= midi_num_inputs)) {
                                logx(1, "%s", "winmm:: device ID not found, falling back to default device\n");
                                devid = 0;
                        }
                } else {
                        for (devid = 0; devid < midi_num_inputs; devid++) {
				/* 
				 * Win32 USB device name can have a random 
				 * number before the true name: 
				 * We use strstr instead strcmp
				 */
                                if (StrStrI(midi_in_caps[devid].szPname, path) != NULL) {
                                        break;
                                }
                        }
                        if (devid == midi_num_inputs) {
                                logx(1, "%s", "winmm: path not found, falling back to default device\n");
                                devid = 0;
                        }
                }
                path = midi_in_caps[devid].szPname;
        } else if (mode == MIDIDEV_MODE_OUT) {
                if (isdigit(*path)) {
                        devid = atoi(path);
                        if ((devid < 0) || (devid >= midi_num_outputs)) {
                                logx(1, "%s", "winmm: device ID not found, falling back to default device\n");
                                devid = 0;
                        }
                } else {
                        for (devid = 0; devid < midi_num_outputs; devid++) {
				/* 
				 * Win32 USB device name can have a random 
				 * number before the true name: 
				 * We use strstr instead strcmp
				 */
                                if (StrStrI(midi_out_caps[devid].szPname, path) != NULL) {
                                        break;
                                }
                        }
                        if (devid == midi_num_outputs) {
                                logx(1, "%s", "winmm: path not found, falling back to default device\n");
                                devid = 0;
                        }
                }
                path = midi_out_caps[devid].szPname;
        }
        dev->mididev.path = str_new(path);
        dev->internal = (struct midiwinmm_struct *)xmalloc(sizeof(struct midiwinmm_struct), "winmm");
        dev->internal->devid = devid;
        return (struct mididev *)&dev->mididev;
}

void
winmm_del(struct mididev *addr)
{
        struct winmm *dev = (struct winmm *)addr;

        mididev_done(&dev->mididev);
        xfree(dev->internal);
        str_delete(dev->mididev.path);
        xfree(dev);
}

void
winmm_open(struct mididev *addr)
{
        struct winmm *dev = (struct winmm *)addr;

        if (dev->internal == NULL) {
                logx(1, "%s", "winmm_open: internal error\n");
                panic();
                dev->mididev.eof = 1;
                return;
        }
        if (dev->mididev.mode == MIDIDEV_MODE_IN) {
                if (midi_in_buffers[dev->internal->devid].bOpened) {
                        errno = EACCES;
                        log_perror(dev->mididev.path);
                        dev->mididev.eof = 1;
                        return;
                } else if (winmm_in_open(dev->internal, dev->internal->devid) != MMSYSERR_NOERROR) {
                        winmm_log_error(dev->mididev.path, dev->internal);
                        dev->mididev.eof = 1;
                        return;
                } else {
                        midi_in_buffers[dev->internal->devid].bOpened = TRUE;
                        midi_in_buffers[dev->internal->devid].rPtr = midi_in_buffers[dev->internal->devid].wPtr = 0;
                        ResetEvent(midi_in_buffers[dev->internal->devid].hDataReadyEvent);
                }
        } else if (dev->mididev.mode == MIDIDEV_MODE_OUT) {
                if (winmm_out_open(dev->internal, dev->internal->devid) != MMSYSERR_NOERROR) {
                        winmm_log_error(dev->mididev.path, dev->internal);
                        dev->mididev.eof = 1;
                        return;
                }
        } else {
                logx(1, "%s", "winmm_open: not allowed mode\n");
                panic();
                dev->mididev.eof = 1;
                return;
        }
}

void
winmm_close(struct mididev *addr)
{
        struct winmm *dev = (struct winmm *)addr;

        if (dev->internal->mode == MODE_IN) {
                winmm_in_close(dev->internal);
                if (dev->internal->error != MMSYSERR_NOERROR) {
                        winmm_log_error(dev->mididev.path, dev->internal);
                }
                midi_in_buffers[dev->internal->devid].bOpened = FALSE;
                midi_in_buffers[dev->internal->devid].rPtr = midi_in_buffers[dev->internal->devid].wPtr= 0;
                ResetEvent(midi_in_buffers[dev->internal->devid].hDataReadyEvent);
        } else if (dev->internal->mode == MODE_OUT) {
                winmm_out_close(dev->internal);
                if (dev->internal->error != MMSYSERR_NOERROR) {
                        winmm_log_error(dev->mididev.path, dev->internal);
                }
        }
}

unsigned
winmm_read(struct mididev *addr, unsigned char *buf, unsigned count)
{
        struct winmm *dev = (struct winmm *)addr;
        ssize_t res;

        if (dev->internal->mode == MODE_IN) {
                res = winmm_input_buffer_read(dev->internal->devid, buf, count);
                return res;
        } else {
                errno = EACCES;
                log_perror(dev->mididev.path);
                dev->mididev.eof = 1;
                return 0;
        }
}

unsigned
winmm_write(struct mididev *addr, unsigned char *buf, unsigned count)
{
        struct winmm *dev = (struct winmm *)addr;
        unsigned res;

        if (dev->internal->mode == MODE_OUT) {
                res = winmm_write_message(dev->internal, buf, count);
                if (dev->internal->error != MMSYSERR_NOERROR) {
                        winmm_log_error(dev->mididev.path, dev->internal);
                        dev->mididev.eof = 1;
                        return 0;
                }
                return res;
        } else {
                errno = EACCES;
                log_perror(dev->mididev.path);
                dev->mididev.eof = 1;
                return 0;
        }
}

unsigned
winmm_nfds(struct mididev *addr)
{
        struct winmm *dev = (struct winmm *)addr;

        if (dev->internal->mode == MODE_IN) {
                return 1;
        } else {
                return 0;
        }
}

unsigned
winmm_pollfd(struct mididev *addr, struct pollfd *pfd, int events)
{
        struct winmm *dev = (struct winmm *)addr;

        if (dev->internal->mode == MODE_IN) {
		pfd->h = midi_in_buffers[dev->internal->devid].hDataReadyEvent;
		pfd->t = HT_MEDIA;
                pfd->events = events;
                pfd->revents = 0;
                return 1;
        } else {
                return 0;
        }
}

int
winmm_revents(struct mididev *addr, struct pollfd *pfd)
{
        struct winmm *dev = (struct winmm *)addr;

        if (dev->internal->mode == MODE_IN) {
                return (pfd->revents);
        } else {
                return 0;
        }
}

#endif
