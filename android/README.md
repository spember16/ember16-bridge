# EMBERLINE for Android

Record the SP-16 to your phone over Wi-Fi. The phone receives EMBERLINE (VBAN) the same way the desktop Bridge does
and saves each take to `Music/EMBERLINE/<date and time>/` as 24-bit 44.1 kHz WAV files, with the SP-16's samples
unchanged. MAIN records the stereo mix. ALL TRACKS records every stem (set NETWORK AUDIO to TRACKS on the SP-16).
MONITOR plays the mix on the phone about 0.1 s late.

CAMERA films the jam: with it on, RECORD also saves an MP4 (1080p, 30 fps) to `Movies/EMBERLINE` whose sound is the
SP-16's mix as received (AAC 256 kb/s), lined up with the picture, not the phone's microphone. The WAVs are saved too.

SEND TWICE: when you pick the phone in SEND TO, EMBER16 sends every packet a second time ~17 ms later. The app waits
up to ~26 ms for a missing packet's copy, so short Wi-Fi drop-outs no longer leave gaps (needs EMBER16 with SEND TWICE).

On the SP-16: UTILITY > NETWORK AUDIO > SEND TO > your phone's name. Always send to the phone, not ALL: sending to
everyone over Wi-Fi loses most of the audio. Stay close to the router (a signal of -65 dBm or better).

Build (Android 10 or newer, no Android Studio needed):

    export JAVA_HOME=<JDK 21>  ANDROID_HOME=<Android SDK with platform 35>
    ./gradlew assembleRelease testReleaseUnitTest

Licence: AGPL-3.0, as EMBER16.
