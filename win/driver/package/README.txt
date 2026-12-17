EMBERLINE driver for Windows (preview)
======================================

The SP-16's network audio (EMBER16's EMBERLINE, over VBAN) as an ASIO device called "EMBERLINE" with 40 inputs:

  1-2    Master L/R
  3-34   Tracks 1-16, a stereo pair each (track N on 2N+1 / 2N+2)
  35-36  FX return L/R     37-38  Phones L/R     39-40  Dry input L/R

It receives the SP-16 itself (UDP port 6980), so in VB-Audio Matrix or Voicemeeter switch their VBAN receive OFF,
and don't run the EMBERLINE Bridge app at the same time (one program per computer can receive it).

PREVIEW: tested on one studio PC with VB-Audio Matrix (32 and 64-bit). Voicemeeter and DAWs should work the same;
tell us how it goes.

Install
-------
1. Close VB-Audio Matrix / Voicemeeter / your DAW.
2. Double-click "Install EMBERLINE.cmd" and allow it to run as administrator. It copies the 64-bit and 32-bit drivers
   to Program Files and registers both, so 32-bit hosts (VB-Audio Matrix's default) and 64-bit hosts both see it.
3. On the SP-16: UTILITY > NETWORK AUDIO, SEND = TRACKS 16X2 (or OUTPUTS 8CH), SEND TO = this computer.
4. In your audio app, pick the ASIO device "EMBERLINE".

Settings (the device's control panel button)
---------------------------------------------
- Buffer size: 64-1024 samples (128 = 2.7 ms at 48 kHz).
- Network cushion: where the receive buffer STARTS. It grows by itself (up to +30 ms) when the network delivers
  late or pauses, and keeps that size while the SP-16 sends. A wired network usually settles around 10-15 ms.
- Clock: the driver keeps time with a real sound card's clock (it plays silence into it). Automatic picks the
  default output and checks it for 3 s; an output that doesn't play at its rate (typically an interface another app
  holds through ASIO) is skipped. Pick the computer's own output (e.g. "Realtek Digital Output") if in doubt.
- Apply saves and asks the app to restart the driver.
Diagnostics: %APPDATA%\EMBERLINE\driver.log (every 2 s).

Timing in a DAW
---------------
The SP-16 arrives roughly 25-40 ms after it plays (network cushion + the host's buffers). With Ableton Link or MIDI
clock sync, set a negative Track Delay on the SP-16 tracks to line recordings up (measured -38 ms with a 15 ms
cushion on one PC). Keep the DAW's Driver Error Compensation for its own hardware, not for EMBERLINE.

Uninstall
---------
Run "Uninstall EMBERLINE.cmd" (also copied to C:\Program Files\EMBERLINE).

Licences
--------
EMBERLINE driver: GNU AGPL v3 (source: https://github.com/spember16/ember16-bridge). It uses the Steinberg ASIO SDK
under its GPLv3 option (ASIO is a trademark of Steinberg Media Technologies GmbH), JUCE 9 (AGPLv3) and the Barlow
typeface (SIL Open Font License 1.1). See LICENSES\.
