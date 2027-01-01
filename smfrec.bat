@echo off
rem smfrec - record a standard MIDI file (Windows cmd.exe version)
rem Equivalent to the POSIX smfrec shell script; requires midish.exe in PATH.
setlocal EnableExtensions

set "extclock=0"
set "sendrt=0"
set "append=0"
set "input="
set "device=%MIDIDEV%"
set "metronome=off"
set "pos=0"
set "midifile="

:options
if "%~1"=="" goto options_done
if /i "%~1"=="-a" (
    set "append=1"
    shift
    goto options
)
if /i "%~1"=="-m" (
    set "metronome=on"
    shift
    goto options
)
if /i "%~1"=="-x" (
    set "extclock=1"
    shift
    goto options
)
if /i "%~1"=="-y" (
    set "sendrt=1"
    shift
    goto options
)
if /i "%~1"=="-d" goto opt_d
if /i "%~1"=="-i" goto opt_i
if /i "%~1"=="-g" goto opt_g
if /i "%~1"=="-h" goto usage
if "%~1"=="-?" goto usage
set "arg=%~1"
if "%arg:~0,1%"=="-" goto usage
if defined midifile goto usage
set "midifile=%~1"
shift
goto options

:opt_d
shift
if "%~1"=="" goto usage
set "device=%~1"
shift
goto options

:opt_i
shift
if "%~1"=="" goto usage
set "input=%~1"
shift
goto options

:opt_g
shift
if "%~1"=="" goto usage
set "pos=%~1"
shift
goto options

:options_done
if not defined midifile goto usage

set "tmpfile=%TEMP%\midish_smfrec_%RANDOM%.msh"
if not "%append%"=="1" goto no_append
>>"%tmpfile%" echo if %append% {
>>"%tmpfile%" echo     import "%midifile%"
>>"%tmpfile%" echo }
:no_append
>>"%tmpfile%" echo g %pos%
if not defined device goto no_device
>>"%tmpfile%" echo if "%device%" {
>>"%tmpfile%" echo     dnew 0 "%device%" wo
if "%extclock%"=="1" >>"%tmpfile%" echo     dclkrx 0
if "%sendrt%"=="1" >>"%tmpfile%" echo     dclktx {0}
>>"%tmpfile%" echo }
:no_device
if not defined input goto no_input
>>"%tmpfile%" echo if "%input%" {
>>"%tmpfile%" echo     dnew 1 "%input%" ro
>>"%tmpfile%" echo     fnew myfilt
>>"%tmpfile%" echo     fmap {any {1 0..15}} {any {0 0..15}}
>>"%tmpfile%" echo }
:no_input
>>"%tmpfile%" echo m %metronome%
>>"%tmpfile%" echo tnew rec
>>"%tmpfile%" echo xnew sx
>>"%tmpfile%" echo r
>>"%tmpfile%" echo export "%midifile%"

midish -b < "%tmpfile%"
set "rc=%ERRORLEVEL%"
del /q "%tmpfile%"
exit /b %rc%

:usage
echo usage: smfrec [-amxy] [-d device] [-i device] [-g measure] midifile 1>&2
exit /b 2
