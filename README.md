# EMBERLINE Bridge

EMBERLINE is EMBER16's network audio: the SP-16 sends its audio over **VBAN** (VB-Audio's open network audio
protocol), and this Bridge receives it on Windows or Mac. (Formerly "EMBER16 Bridge".)

A desktop app that receives the TORAIZ SP-16's network audio from EMBER16 (UTILITY > NETWORK AUDIO: SEND, FORMAT VBAN
or AES67) and
plays it on any audio device: an audio interface, or on Mac the free BlackHole virtual device, so a DAW can record
every stream's channels.

**On Windows,** receive EMBERLINE directly in **VB-Audio Matrix** or **Voicemeeter**: they speak VBAN themselves and feed
your DAW with every track on its own channel. In our tests on a wired network, that's about 50 ms from the SP-16 to
the speakers. Fine for recording: set your DAW's track delay to line the takes up. Use the Bridge on Windows with a
real audio interface, or to record WAV files with its REC button. **Don't play the Bridge into a virtual device for
now** (VB-Cable, or Voicemeeter's or VB-Audio Matrix's virtual inputs): those can run off their stated rate and in
bursts, which this version doesn't handle (crackles, drifting delay). A fix is in testing.

On Mac, the Bridge plus the free BlackHole (16 or 64 ch) covers all tracks.

**DriftOS:** EMBER16 and hdslave's [DriftOS](https://github.com/hdslave/DriftOS) work side by side. Receiving DriftOS's
network audio ([SPante](https://github.com/hdslave/SPante), the format hdslave's DriftNet uses) is coming to the
EMBERLINE Bridge.

- VBAN on UDP 6980, or AES67-style RTP (L24) found through SAP announcements (multicast groups joined by themselves).
- Streams: `SP16-OUTS` (MAIN L R + OUT 3-8) or `SP16-MASTER` + `SP16-T01-04` .. `SP16-T13-16` (four stereo tracks each),
  plus `SP16-BUSES` from newer EMBER16 builds (FX return, headphone mix, dry input: outputs 35-40, off until routed).
- Low, steady latency: a small jitter buffer (default 10 ms, at least two device blocks) and continuous resampling that
  follows the SP-16's clock (drift absorbed without clicks), 44.1 kHz in, any device rate out.
- One clock per SP-16: every stream from the same unit follows the first one's timing and stays sample-aligned
  (multitrack stems line up with each other and the master).
- The 16 tracks show as the SP-16's 4 x 4 pads with level meters. Default outputs: master on 1-2, track n on
  2n+1 - 2n+2 (TRACKS); the 8 outputs on 1-8 (OUTPUTS). Any track can be moved to any output pair, folded to mono,
  muted (M) or soloed (S); each row has an on / off switch and can be moved by one pair.
- REC (can be switched off): every track and the master to 24-bit WAV at the SP-16's own 44.1 kHz, taken before any
  resampling, one dated folder per take (default ~/Music/EMBERLINE); all files of a take start on the same sample.
- Pick which SP-16 to play (any, or one by address) when several are on the network.
- Remembers its settings (device, buffers, routing, mutes, record folder, chosen SP-16) between runs.
- Clear warnings: port busy, no audio device, no audio from the SP-16, gaps (raise the buffer / use a cable).
- Light: all tracks take about 1 % of a fast computer's core (up to 0.2.2 it was a third, too much for older computers).
- Writes `latency.log` (Mac: `~/Library/EMBERLINE Bridge`, Windows: `%APPDATA%\EMBERLINE Bridge`): buffer, gaps, lost packets
  and audio load every 2 seconds. Helpful when something crackles.
- The latency shown is the receive buffer only; the audio device, any virtual cable and the DAW add their own.

Build (JUCE 9, CMake): `cmake -S . -B build/app -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/app`
(`-DJUCE_DIR=<path>` if JUCE is not at ~/code/juce-9). Tests: `tests/bridge_test.sh` first, then `tests/{tracks,stall,load,resampler}_test.sh`. A fake SP-16 for trying it
(`tests/vban_send.h` is a copy of EMBER16's sender): `tests/fake_sp16.sh`, then `build/test/fake/fake_sp16 [seconds] [tracks 0/1] [host]`.

## Push 2

With an Ableton Push 2 on this computer, the Bridge makes it a second front panel for EMBER16 (2.0 or newer): pads, buttons,
encoders, the touch strip, LEDs and the display go over the network.

1. On the SP-16: UTILITY > PLAYING > **PUSH 2** = **VIA BRIDGE**. The computer and the SP-16 are on the same network, best with cables.
2. In the Bridge, under **PUSH 2**, switch on **Push 2 to EMBER16**.
3. With Live closed, also switch on **Push without Live**: Push shows EMBER16 at once, display included. With Live open, press
   **User** on Push to go to EMBER16 and again to go back to Live; Live keeps the display. In Live's MIDI settings, set Track, Sync
   and Remote of Push 2's *User Port* to off.

The Bridge plays no part in it when Push is plugged into the SP-16 itself (PUSH 2 = **USB**). The Push display on Windows is new and
has not been tried with a real Push 2 yet. Tests: `tests/push_test.sh`.

## EMBERLINE device for DAWs (Mac)

`mac/driver` builds **EMBERLINE**, a 40-channel, 48 kHz CoreAudio device: the Bridge plays into it and your DAW records
from it (inputs 1-2 master, track n on 2n+1 - 2n+2, 35-40 FX return / phones / input), no BlackHole needed.
`mac/driver/build.sh` builds and tests it, `sudo mac/driver/install.sh` installs it (the Mac's sound restarts for a
moment), `sudo mac/driver/uninstall.sh` removes it. On first start the Bridge picks EMBERLINE as its output when it is
installed; otherwise choose it under Audio device. Set the DAW to 48 kHz. Adapted from the DriftNet SP-16 device by
hdslave (MIT OR Apache-2.0); both can be installed side by side.

## DriftOS (SPante)

The Bridge also receives a TORAIZ SP-16 running [DriftOS](https://github.com/hdslave/DriftOS) by hdslave, over his
[SPante](https://github.com/hdslave/SPante) network audio (the protocol his [DriftNet](https://github.com/hdslave/DriftNet)
uses). On the unit: UTILITY > AUDIO > NETWORK AUDIO = AUTO. In the Bridge, pick **DriftOS <address>** at the top right:
that asks the unit to send (it streams to one computer at a time; quit DriftNet on this computer first, it uses the
same ports). With Stereo Tracks on the unit (DriftOS's 40-channel layout) you get the 16 tracks in stereo (track n on
outputs 2n+1 - 2n+2 like EMBERLINE), the master (outputs 1-2), and the FX return, headphone mix and the unit's dry input
(off until you route them). A DriftOS without it sends 16 mono tracks and the master / FX return / headphone mix: the
Bridge takes whichever arrives. 48 kHz, 24-bit; REC writes one file per track (mono files for mono tracks). Not yet
tested against a real DriftOS unit.

- Control: UDP 52167 (SPANTE1 SP16 / SELECT / OFFER / BUSY / BUSES / STEREO / PLAY / STOP). Audio: RTP L24/48000,
  1 ms packets, all flows on one RTP timeline (kept sample-aligned here). Stereo layout (PT 97): tracks 1-4 on UDP 5004,
  5-8 on 5006, 9-12 on 5010, 13-16 on 5012, the mixes + input on 5008. Mono layout (PT 96): tracks 1-8 on 5004, 9-16
  on 5006, the mixes on 5008.
- Thanks to hdslave for SPante and DriftNet (Apache-2.0 / MIT): the Bridge follows his protocol notes and code.

VBAN: VB-Audio's protocol, public and free to implement (spec revision 13). Licence: AGPL-3.0, as EMBER16.
Fonts: Barlow and Barlow Condensed (The Barlow Project Authors), SIL Open Font License 1.1, see `Resources/fonts/OFL.txt`.
