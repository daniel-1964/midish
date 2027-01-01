# midish — Windows port

This repository contains a Windows port of [midish](https://github.com/ratchov/midish), the MIDI sequencer originally developed by Roman Chernyatchik.

The Windows port uses WinMM for MIDI input and output.

## Status

- Based on upstream midish 1.5.0.
- Successfully built and tested on Windows.
- Uses the Windows MIDI API (WinMM).

## Upstream

The original project is available at https://github.com/ratchov/midish.

This fork maintains Windows-specific changes and may not immediately follow the latest upstream release.

## Windows usage

Add `bin` from the release archive to your `PATH`. Alongside `midish.exe`, the
following wrappers are provided for `smfplay` and `smfrec`:

- `smfplay`, `smfrec`: POSIX shell scripts (MSYS/MinGW)
- `smfplay.bat`, `smfrec.bat`: Windows cmd.exe batch scripts
- `smfplay.ps1`, `smfrec.ps1`: PowerShell scripts

Documentation is shipped in `share/doc/midish`:
`manual.html` (user manual) and `midish.html`, `smfplay.html`, `smfrec.html`
(HTML versions of the man pages for Windows users without a man viewer).

On Windows, MIDI devices are WinMM port numbers or substrings of their names,
for instance `dnew 0 "Microsoft GS" wo`. WinMM does not support bidirectional
`rw` devices: open one `wo` and one `ro` device and join them with `fmap`.
Run `debug winmm 1` inside midish to list the available ports.

## Building

See the build instructions in manual.html. To regenerate the HTML man pages
from the `.1` sources (requires groff with grohtml), run `./gen-manhtml.sh`.

## Original README

Midish is an open-source MIDI sequencer/filter for Unix-like operating
systems. Implemented as a simple command-line interpreter, it's intended to
be lightweight, fast and reliable for real-time performance.

Important features:
	- multiple MIDI devices handling
	- synchronization to external audio/MIDI hardware/software
	- real-time MIDI filtering/routing (controller 
	  mapping, keyboard splitting, ...)
	- track recording, metronome
	- basic track editing (insert, copy, delete, ...)
	- progressive track quantisation
	- import and export of standard MIDI files
	- tempo and time-signature changes
	- system exclusive messages handling
	- unlimited undo

Contents:
	- midish - the sequencer/filter
	- smfplay, smfrec - MIDI file player and recorder

See also the user manual (manual.html).
