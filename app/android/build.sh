#!/bin/bash
# Builds app/android/out/myhome.apk without Gradle (Android SDK build-tools + JDK 17).
# The signing key lives in ~/.myhome, outside the repository. Keep it: updates need the same key.
set -euo pipefail
cd "$(dirname "$0")"
SDK="${ANDROID_HOME:-$LOCALAPPDATA/Android/Sdk}"
BT="$SDK/build-tools/36.0.0"
JAR="$SDK/platforms/android-34/android.jar"
KEYS="$(cygpath -m "$HOME/.myhome" 2>/dev/null || echo "$HOME/.myhome")"

rm -rf out && mkdir -p out/assets out/classes out/dex
cp ../web/index.html ../web/app.js ../web/style.css out/assets/

"$BT/aapt2" compile --dir res -o out/res.zip
"$BT/aapt2" link -I "$JAR" --manifest AndroidManifest.xml -A out/assets -o out/base.apk out/res.zip
javac -encoding utf-8 --release 11 -classpath "$JAR" -d out/classes $(find src -name '*.java')
"$BT/d8.bat" --release --min-api 26 --lib "$JAR" --output out/dex $(find out/classes -name '*.class')
(cd out/dex && jar uf ../base.apk classes.dex)
"$BT/zipalign" -f 4 out/base.apk out/aligned.apk

if [ ! -f "$KEYS/release.jks" ]; then
	mkdir -p "$KEYS"
	head -c 24 /dev/urandom | base64 | tr -d '\n/+=' > "$KEYS/keystore.pass"
	keytool -genkeypair -keystore "$KEYS/release.jks" -storepass:file "$KEYS/keystore.pass" \
		-alias myhome -keyalg RSA -keysize 3072 -validity 10000 -dname "CN=MyHome"
fi
"$BT/apksigner.bat" sign --ks "$KEYS/release.jks" --ks-pass "file:$KEYS/keystore.pass" --out out/myhome.apk out/aligned.apk
"$BT/apksigner.bat" verify out/myhome.apk
ls -l out/myhome.apk
