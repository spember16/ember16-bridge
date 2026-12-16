# EMBERLINE Bridge

EMBERLINE is EMBER16's network audio: the SP-16 sends its audio over **VBAN** (VB-Audio's open network audio
protocol), and this Bridge receives it on Windows or Mac. (Formerly "EMBER16 Bridge".)

A desktop app that receives the TORAIZ SP-16's network audio from EMBER16 (UTILITY > NETWORK AUDIO: SEND, FORMAT VBAN
or AES67) and
plays it on any audio device: an audio interface, or a virtual cable (BlackHole on Mac, VB-Cable on Windows,
Voicemeeter's inputs) so a DAW can record every stream's channels.

Recording all 16 tracks in a DAW on **Windows**: for now, use **Voicemeeter** (or VB-Audio Matrix) to receive the
VBAN streams instead of the Bridge. They receive VBAN themselves and feed the DAW with many channels; the free
VB-Cable is stereo only. A multichannel option for the Bridge on Windows is planned. On Mac, the Bridge plus the free
BlackHole (16 or 64 ch) covers all tracks.

- VBAN on UDP 6980, or AES67-style RTP (L24) found through SAP announcements (multicast groups joined by themselves).
- Streams: `SP16-OUTS` (MAIN L R + OUT 3-8) or `SP16-MASTER` + `SP16-T01-04` .. `SP16-T13-16` (four stereo tracks each).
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
- The latency shown is the receive buffer only; the audio device, any virtual cable and the DAW add their own.

Build (JUCE 9, CMake): `cmake -S . -B build/app -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/app`
(`-DJUCE_DIR=<path>` if JUCE is not at ~/code/juce-9). Tests: `tests/bridge_test.sh`. A fake SP-16 for trying it
(`tests/vban_send.h` is a copy of EMBER16's sender): `tests/fake_sp16.sh`, then `build/test/fake/fake_sp16 [seconds] [tracks 0/1] [host]`.

VBAN: VB-Audio's protocol, public and free to implement (spec revision 13). Licence: AGPL-3.0, as EMBER16.
Windows ASIO output (Driver = ASIO): lowest latency into an ASIO host, for example VB-Audio Matrix's virtual ASIO
input. Built with the Steinberg ASIO SDK 2.3.4 under its GPLv3 option (the SDK is downloaded at build time, not stored
here). ASIO is a trademark of Steinberg Media Technologies GmbH.
Fonts: Barlow and Barlow Condensed (The Barlow Project Authors), SIL Open Font License 1.1, see `Resources/fonts/OFL.txt`.
