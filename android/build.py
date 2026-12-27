"""Builds the Mech Bay's Android app: out/MechBay.apk.

    python android/build.py [--key FILE.p12]

Needs a JDK (17 or later; JAVA_HOME or on the PATH) and nothing else: no Android Studio, SDK or Gradle.
The first run fetches the open-source tools (160 MB) into android/build/tools, each checked
against its SHA-256: Google's aapt2, r8 and apksig, and Robolectric's build of Android itself, which
the app is compiled against.

The key: Android takes an update only when it is signed with the key of the app already installed, so
keep it, and never commit it. By default ../../work/android-key/mechbay.p12, beside the repo; it is made
if it is missing, its password in mechbay.pass next to it."""
import glob
import hashlib
import os
import secrets
import shutil
import subprocess
import sys
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD, TOOLS, OUT = (os.path.join(HERE, "build", d) for d in ("work", "tools", ""))
VERSION, CODE = "1.1", "2"
MIN, TARGET = "26", "34"            # Android 8 and later; behaves as on Android 14
GOOGLE, CENTRAL = "https://dl.google.com/android/maven2/com/android/tools", "https://repo1.maven.org/maven2"
EXE = {"win32": "windows", "darwin": "osx"}.get(sys.platform, "linux")
FETCH = {
    "aapt2.jar": (GOOGLE + "/build/aapt2/9.5.3-16666295/aapt2-9.5.3-16666295-%s.jar" % EXE,
                  {"windows": "0cca28660dd8f8ac75c28023c14e929392e6d094ddac1564945d6ceca8fc6df8"}.get(EXE)),
    "r8.jar": (GOOGLE + "/r8/9.6.3/r8-9.6.3.jar", "1b6a1ae2e088c7821256c71e1e5df7b0d0b1e4ed397bede779bfe116754895ac"),
    "apksig.jar": (GOOGLE + "/build/apksig/9.5.3/apksig-9.5.3.jar", "7ae2e5980c77d853e3513074ee7c822bbdcdcde1668889d17faa7fe8bc8aa821"),
    "android.jar": (CENTRAL + "/org/robolectric/android-all/14-robolectric-10818077/android-all-14-robolectric-10818077.jar",
                    "6be2218c6a53fe3c57bc22ebdc723edcb7270a8a6f187545708aa5c0ed813977"),
}


def java(name):
    home = os.environ.get("JAVA_HOME")
    p = os.path.join(home, "bin", name) if home else name
    return p


def run(*args):
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        sys.exit("%s\n%s%s" % (" ".join(args)[:300], r.stdout, r.stderr))
    return r.stdout


def tool(name):
    path = os.path.join(TOOLS, name)
    url, want = FETCH[name]
    if not os.path.exists(path):
        os.makedirs(TOOLS, exist_ok=True)
        print("fetching", url)
        with urllib.request.urlopen(url) as r, open(path + ".part", "wb") as f:
            shutil.copyfileobj(r, f)
        os.replace(path + ".part", path)
    with open(path, "rb") as f:
        got = hashlib.file_digest(f, "sha256").hexdigest()
    if want and got != want:
        sys.exit("%s is not the file it should be (SHA-256 %s): delete it and try again" % (path, got))
    return path


def key(path):
    word = os.path.splitext(path)[0] + ".pass"
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(word, "w") as f:
            f.write(secrets.token_urlsafe(24))
        run(java("keytool"), "-genkeypair", "-keystore", path, "-storetype", "PKCS12", "-storepass:file", word, "-alias", "mechbay",
            "-keyalg", "RSA", "-keysize", "3072", "-validity", "18250", "-dname", "CN=Mech Bay")
        print("a new signing key: %s - keep it, updates need it" % path)
    return path, word


def main(argv):
    store, word = key(os.path.abspath(argv[argv.index("--key") + 1]) if "--key" in argv
                      else os.path.join(os.path.dirname(os.path.dirname(HERE)), "work", "android-key", "mechbay.p12"))
    aapt, r8, sig, android = (tool(n) for n in ("aapt2.jar", "r8.jar", "apksig.jar", "android.jar"))
    shutil.rmtree(BUILD, ignore_errors=True)
    os.makedirs(os.path.join(BUILD, "classes"))
    with zipfile.ZipFile(aapt) as z:
        exe = z.extract(next(n for n in z.namelist() if n.startswith("aapt2")), TOOLS)
    os.chmod(exe, 0o755)
    b = lambda *p: os.path.join(BUILD, *p)
    run(exe, "compile", "--dir", os.path.join(HERE, "res"), "-o", b("res.zip"))
    run(exe, "link", "-I", android, "--manifest", os.path.join(HERE, "AndroidManifest.xml"), "-o", b("app.apk"), "--java", b("gen"),
        "--min-sdk-version", MIN, "--target-sdk-version", TARGET, "--version-code", CODE, "--version-name", VERSION, b("res.zip"))
    src = glob.glob(os.path.join(HERE, "src", "**", "*.java"), recursive=True) + glob.glob(b("gen", "**", "*.java"), recursive=True)
    run(java("javac"), "--release", "17", "-Xlint:-options", "-cp", android, "-d", b("classes"), *src)
    with zipfile.ZipFile(b("classes.jar"), "w") as z:
        for f in glob.glob(b("classes", "**", "*.class"), recursive=True):
            z.write(f, os.path.relpath(f, b("classes")).replace(os.sep, "/"))
    run(java("java"), "-cp", r8, "com.android.tools.r8.D8", "--release", "--min-api", MIN, "--lib", android, "--output", BUILD, b("classes.jar"))
    with zipfile.ZipFile(b("app.apk"), "a", zipfile.ZIP_DEFLATED) as z:
        z.write(b("classes.dex"), "classes.dex")
    out = os.path.join(OUT, "MechBay.apk")
    run(java("java"), "-cp", sig, os.path.join(HERE, "Sign.java"), b("app.apk"), out, store, word, MIN)
    print("%s  version %s, %d KB" % (os.path.normpath(out), VERSION, os.path.getsize(out) // 1024))


if __name__ == "__main__":
    main(sys.argv[1:])
