# The Mech Bay's Android app

Finds a Mech Bay on the phone's Wi-Fi and shows it: the TeslaTech pilots
server's (port 8770, every game's garage) or the launcher's (8765, Firestorm's
alone). How it is used: [docs/PLAYING.md](../docs/PLAYING.md#the-mech-bay-on-an-android-phone).

## Building it

```
python android/build.py
```

It needs Python 3.11 and a JDK (17 or later), not Android Studio, the SDK or
Gradle: the first run fetches the open-source tools (160 MB) into
`android/build/tools` and checks them. The app is `android/build/MechBay.apk`.

**The signing key** is made the first time, in `work/android-key` beside the
repository (`--key FILE.p12` for another). Android updates an app only with one
signed by the same key: back it up, and never commit it. For a new version,
raise `VERSION` and `CODE` in `build.py`.

**On a phone:** put the APK in `launcher/mechbay/` on the PC that serves the
bay, whose page then offers it to Android phones (or copy it to the phone and
open it). Android asks once to allow installing from that source.

## How it works

| File | What |
|---|---|
| `Finder.java` | The search: asks every address of the network for `/mechbay/`, 64 at a time, and looks for the page's title; a large network only near the phone and its router. A PC with both bays is listed once, with the pilots server's |
| `MainActivity.java` | The search screen, and the page in a WebView. The page goes by the Wi-Fi even when that has no internet and the phone would rather use mobile data. Links off the bay open in the browser |
| `mechbay.css` (`#signin`) | In the launcher's Mech Bay: the page's sign-in, to the same measures as `MainActivity`'s search screen, so that one turns into the other. Change both or neither; the app tells the page how far down the camera reaches, at the end of its user agent |
| `Steel.java` | The console's look, drawn |
| `art.py` | Draws the metal and the icon |
| `Sign.java` | Signs the APK and verifies it, for `build.py` |

It asks for two permissions, neither of which Android puts to the user: the
network, and the network's state. The search is tested on a PC by
`test/FinderTest.java` (its first lines say how).

The font is Michroma, under the [SIL Open Font License](../teslatech/console/web/Michroma-OFL.txt).
