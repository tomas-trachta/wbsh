# jq: options, arguments, ways to read and print, modules and exit statuses.
d=$(mktemp -d)
cd "$d"
export HOME=$d/home
mkdir -p mods/deep home
printf 'def f: "from a";\ndef g(x): x+1;\n' > mods/a.jq
printf 'import "a" as a; def h: a::f + "!";\n' > mods/deep/deep.jq
printf '{"k":[1,2]}\n3\n' > mods/data.json
printf 'def cfg: "from the home file";\n' > home/.jq
printf '{"a":7,"b":[1,{"c":null}]}\n' > in.json

run() {
    echo "== jq $*"
    jq "$@" 2>&1 | cat -v
    echo "status ${PIPESTATUS[0]}"
}

feed() {
    local input=$1
    shift
    echo "== $input | jq $*"
    printf "$input" | jq "$@" 2>&1 | cat -v
    echo "status ${PIPESTATUS[1]}"
}

echo "# printing"
run . in.json
run -c . in.json
run --tab . in.json
run --indent 1 .b in.json
run --indent 0 .b in.json
run --indent 9 . in.json
run -nr '"a\tb","c",[1]'
run -nj '1,"b"'
run -n --raw-output0 '"a","b"'
run -na '"\u00e9\ud83d\ude00"'
run -S -nc '{b:1,a:{d:1,c:2}}'
run -nC '{"a":[1,"x",null,true,{}]}'
JQ_COLORS='0;31:0;32' run -ncC '[null,false,{"a":1}]'
JQ_COLORS=bad run -ncC 1
run -nCM '[1]'

echo "# reading"
feed '1 2\n[3]' -c .
feed '1 2 3' -s -c .
feed '' -s -c .
feed 'a\r\nb' -R .
feed 'a\nb' -Rs .
feed '1\n2\n3\n' -nc '[inputs]'
feed '1\n2\n3\n' -c '[., input]'
feed '[1,[2,3]] 4' --stream -c .
feed '[1,[2' --stream-errors -c .
feed '1 2 3' -s --stream -c .
feed '\0361\n\0362\n' --seq -c .
feed '\036[1}\n\0363\n' --seq -c .
feed '{"a":\r\n1}\r\n' -c .
feed '\357\273\277[1]' -c .
feed '1\n2\n' -c '[., input_line_number]'
feed '[1,}' -c .
feed '{"a":1' -c .
feed '"\\ud83d"' -a .
run -c '[.a, input_filename]' in.json in.json

echo "# arguments"
run -nc --arg a 1 --argjson b '{"x":2}' '[$a, $b, $ARGS.named]'
run -nc '$ARGS' --args a b
run -nc '$ARGS.positional' --jsonargs 1 '"x"' null
run -nc --slurpfile s mods/data.json --rawfile r mods/a.jq '$s, $r'
run -n --argjson b '{' 1
run -n --arg a
FROM_ENV=yes run -nr '$ENV.FROM_ENV, env.FROM_ENV'
printf '#!/usr/bin/env -S jq -f\n.a # a comment\n' > program.jq
run -f program.jq in.json
run -f missing.jq in.json
run -crn '"clustered", [1]'
run --bogus .
run < /dev/null

echo "# modules"
run -n -L mods 'import "a" as a; a::f, a::g(2)'
run -nc -L mods 'import "data" as $d; $d, $d::d'
run -n -L mods 'include "a"; f'
run -n -L mods 'import "deep" as d; d::h'
run -n cfg
run -n -L mods 'import "nope" as a; 1'
run -nc -L mods '"a" | modulemeta'

echo "# exit statuses"
feed null -e .
feed 1 -e .
run -en empty
feed '{' .
run . missing.json
run .a missing.json in.json
run -n '"bye\n" | halt_error'
run -nc '{"a":1} | halt_error(3)'
run -n halt
run -n '1, error("x"), 2'

echo "# deep and large"
run -n 'reduce range(9000) as $x (null; [.]) | [..] | length'
run -n '[limit(100000; repeat(1))] | length'
run -n 'def f: if . < 300000 then .+1 | f else . end; 0 | f'
run -n '[range(100000)] | map(. * 2) | add'
run -n 'def f: 1 + f; f'
run -n '("a" * 40 + "b") | test("^(a|a)*$")'

cd /
rm -r "$d"
