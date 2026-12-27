#!/bin/bash
# A name with a path runs the script or program it names, as in bash, even
# with a `.bat` beside it (#291). A PATH lookup finds `.exe` first, then a
# script of that name, then `.cmd` and `.bat` (#347).

mkdir -p _run_tmp/plo
dir=$(cd _run_tmp/plo && pwd)
printf '#!/bin/sh\necho "the POSIX script"\n' > "$dir/tool"
printf '@echo the batch file\r\n' > "$dir/tool.bat"
printf 'just some text\n' > "$dir/notes"
printf '@echo notes.cmd\r\n' > "$dir/notes.cmd"
chmod +x "$dir/tool"

echo "=== by path: the named script"
(cd "$dir" && command -v ./tool && ./tool)
"$dir/tool"

echo "=== by path: a plain file does not win over .cmd"
command -v "$dir/notes" | sed "s|^$dir/||"
"$dir/notes" | tr -d '\r'

echo "=== on PATH: the script before the batch file, which a plain file is not"
mkdir "$dir/later"
printf '@echo a batch file in a later folder\r\n' > "$dir/later/early.cmd"
printf '#!/bin/sh\necho "a script in an earlier folder: $1"\n' > "$dir/early"
printf '#!/bin/sh\necho "a script beside a program"\n' > "$dir/both"
cp "$SYSTEMROOT/System32/whoami.exe" "$dir/both.exe"
(
    PATH="$dir:$dir/later:$PATH"
    for name in tool notes both early; do
        command -v "$name" | sed "s|^$dir/||"
    done

    type -a tool early | sed "s|$dir/||"
    tool | tr -d '\r'
    tool.bat | tr -d '\r'
    notes | tr -d '\r'
    early 'é ř 日本 & "quoted"'
)

echo "=== looking upwards until pwd says /"
climb() (
    steps=0
    cd "$dir"
    until [ "$(pwd)" = / ] || [ $steps -gt 50 ]; do
        cd ..
        steps=$((steps + 1))
    done

    [ $steps -le 50 ] && echo "ended at $PWD"
)
climb

(
    cd "$dir"
    root=$(cd /; pwd)
    cd "$root"
    [ "$PWD" = "$root" ] && echo "cd into the root itself keeps its name"
    cd ..
    pwd
    cd ..; cd .
    echo "$PWD $(pwd -P)"
    [ "$OLDPWD" = "$root" ] && echo "OLDPWD names the drive"
    cd "$dir" && [ "$OLDPWD" = "$root" ] && echo "also on the way back"
    cd - > /dev/null; [ "$PWD" = "$root" ] && echo "cd - returns there"
    cd "$root.."; pwd
    cd "$dir/.."; [ "$PWD" = "${dir%/*}" ] && echo "elsewhere .. is as before"
)

rm -rf _run_tmp/plo
