# EMBER16 Bridge

A desktop app that receives the TORAIZ SP-16's network audio from EMBER16 (UTILITY > NETWORK AUDIO: SEND, FORMAT VBAN
or AES67) and
plays it on any audio device: an audio interface, or a virtual cable (BlackHole on Mac, VB-Cable on Windows,
Voicemeeter's inputs) so a DAW can record every stream's channels.

- VBAN on UDP 6980, or AES67-style RTP (L24) found through SAP announcements (multicast groups joined by themselves).
- Streams: `SP16-OUTS` (MAIN L R + OUT 3-8) or `SP16-MASTER` + `SP16-T01-04` .. `SP16-T13-16` (four stereo tracks each).
- Low, steady latency: a small jitter buffer (default 10 ms, at least two device blocks) and continuous resampling that
  follows the SP-16's clock (drift absorbed without clicks), 44.1 kHz in, any device rate out.
- One clock per SP-16: every stream from the same unit follows the first one's timing and stays sample-aligned
  (multitrack stems line up with each other and the master).
- Each stream picks its first output channel; streams lay out side by side by default.
- The latency shown is the receive buffer only; the audio device, any virtual cable and the DAW add their own.

Build (JUCE 9, CMake): `cmake -S . -B build/app -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/app`
(`-DJUCE_DIR=<path>` if JUCE is not at ~/code/juce-9). Tests: `tests/bridge_test.sh`. A fake SP-16 for trying it
(`tests/vban_send.h` is a copy of EMBER16's sender): `tests/fake_sp16.sh`, then `build/test/fake/fake_sp16 [seconds] [tracks 0/1] [host]`.

VBAN: VB-Audio's protocol, public and free to implement (spec revision 13). Licence: AGPL-3.0, as EMBER16.
