# `wbsh setup claude-code`: the copy called bash.exe, the one setting it changes,
# going back, and the settings files it leaves alone.
work=$(mktemp -d)
work=$(cygpath -m "$work" 2>/dev/null || echo "$work")
export CLAUDE_CONFIG_DIR="$work/config"
settings="$CLAUDE_CONFIG_DIR/settings.json"
current=$("$BASH" --version | sed -n '1s/^wbsh //p')

masked() {
    sed 's|\\\\|/|g; s|\\|/|g' | sed "s|$work|WORK|g; s|$current|CURRENT|g"
}

run() {
    ./wbsh.exe "$@" > "$work/out" 2>&1
    local status=$?
    masked < "$work/out"
    echo "status $status"
}

cp "$BASH" "$work/wbsh.exe"
for dll in "$(dirname "$BASH")"/*.dll; do
    cp "$dll" "$work/"
done
cd "$work"

echo "== no settings yet"
run setup claude-code
masked < "$settings"
./agents/bash.exe -c 'echo "${0##*/} ${WBSH_VERSION:+is wbsh}"'

echo "== going back"
run setup claude-code --undo
cat "$settings"
run setup claude-code --undo

echo "== other settings stay"
cat > "$settings" <<'END'
{"model":"opus","env":{"FOO":"a\\b","CLAUDE_CODE_GIT_BASH_PATH":"C:\\Git\\bin\\bash.exe"},
 "permissions":{"allow":["Bash(ls:*)"],"deny":[]},"ratio":1.50,"name":"Tomáš"}
END
run setup claude-code
masked < "$settings"
run setup --undo claude-code
masked < "$settings"

echo "== a shell somebody else chose"
echo '{"env":{"CLAUDE_CODE_GIT_BASH_PATH":"C:\\Git\\bin\\bash.exe"}}' > "$settings"
run setup claude-code --undo
cat "$settings"

echo "== files it does not understand"
for text in '{"env":{}, // a comment' '[1]' '{"env":"text"}'; do
    echo "$text" > "$settings"
    run setup claude-code
    cat "$settings"
done

echo "== an empty file"
: > "$settings"
run setup claude-code | tail -1
jq -r '.env | keys[]' "$settings"

echo "== the default folder"
(
    unset CLAUDE_CONFIG_DIR
    export USERPROFILE="$work/profile"
    run setup claude-code | grep settings
)

echo "== a newer wbsh.exe while the copy runs"
./agents/bash.exe -c 'sleep 20' &
sleeper=$!
sleep 0.5
touch -d '2001-02-03 04:05:06' wbsh.exe
run --setup claude-code --refresh
date -r agents/bash.exe +%Y
kill "$sleeper"
wait "$sleeper" 2>/dev/null

echo "== nothing to refresh"
rm -rf agents
run --setup claude-code --refresh
ls -d agents 2>/dev/null

echo "== a script called setup wins"
echo 'echo "my script: $*"' > setup
run setup claude-code
run --setup claude-code --undo
rm setup

echo "== errors"
run setup
run setup emacs
run setup claude-code now
run setup claude-code --bogus

cd /
rm -rf "$work"
