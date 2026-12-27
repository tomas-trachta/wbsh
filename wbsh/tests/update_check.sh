# `wbsh update`: reading a release, comparing versions, a copy that no installer
# owns, a script called `update`, and errors. The release is a local folder, so
# nothing is contacted and nothing is installed.
unset WBSH_UPDATE_CHECK

work=$(mktemp -d)
work=$(cygpath -m "$work" 2>/dev/null || echo "$work")
export LOCALAPPDATA="$work/appdata"
export WBSH_UPDATE_URL="file:///$work/releases"
current=$("$BASH" --version | sed -n '1s/^wbsh //p')
arch=$(uname -m | sed 's/x86_64/x64/; s/aarch64/arm64/')

release() {
    mkdir -p "$work/releases/latest/download"
    cat > "$work/releases/latest/download/SHA256SUMS.txt" <<EOF
1111111111111111111111111111111111111111111111111111111111111111  wbsh-$1-portable-arm64.zip
2222222222222222222222222222222222222222222222222222222222222222  wbsh-$1-portable-x64.zip
3333333333333333333333333333333333333333333333333333333333333333  wbsh-setup-x64.exe
EOF
}

masked() {
    sed "s|$current|CURRENT|g; s|$work|WORK|g; s|portable-$arch|portable-ARCH|g"
}

cp "$BASH" "$work/wbsh.exe"
for dll in "$(dirname "$BASH")"/*.dll; do
    cp "$dll" "$work/"
done
cd "$work"

echo "== a newer release"
release 99.0.0
./wbsh.exe update --check 2>&1 | masked
echo "status ${PIPESTATUS[0]}"
cat "$LOCALAPPDATA/wbsh/latest-version"

echo "== a copy without an installer"
./wbsh.exe update 2>&1 | masked
echo "status ${PIPESTATUS[0]}"

echo "== numbers compare as numbers"
release 0.10.0
./wbsh.exe --update --check 2>&1 | masked
release "$current"
./wbsh.exe update 2>&1 | masked

echo "== a script called update wins"
echo 'echo "my script: $*"' > update
./wbsh.exe update --check
./wbsh.exe --update --check | masked
rm update

echo "== errors"
./wbsh.exe update --bogus
echo "status $?"
./wbsh.exe update now
echo "status $?"
echo "not a checksum list" > "$work/releases/latest/download/SHA256SUMS.txt"
./wbsh.exe update
echo "status $?"
rm "$work/releases/latest/download/SHA256SUMS.txt"
./wbsh.exe update 2>&1 | grep -c "cannot read the latest release"

cd /
rm -rf "$work"
