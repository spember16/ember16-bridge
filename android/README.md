# EMBERLINE for Android

Record the SP-16 to your phone over Wi-Fi. The phone receives EMBERLINE (VBAN) the same way the desktop Bridge does
and saves each take to `Music/EMBERLINE/<date and time>/` as 24-bit 44.1 kHz WAV files, with the SP-16's samples
unchanged. MAIN records the stereo mix. ALL TRACKS records every stem (set NETWORK AUDIO to TRACKS on the SP-16).
MONITOR plays the mix on the phone about 0.1 s late.

On the SP-16: UTILITY > NETWORK AUDIO > SEND TO > your phone's name. Always send to the phone, not ALL: sending to
everyone over Wi-Fi loses most of the audio. Stay close to the router (a signal of -65 dBm or better).

Build (Android 10 or newer, no Android Studio needed):

    export JAVA_HOME=<JDK 21>  ANDROID_HOME=<Android SDK with platform 35>
    ./gradlew assembleRelease testReleaseUnitTest

Licence: AGPL-3.0, as EMBER16.
