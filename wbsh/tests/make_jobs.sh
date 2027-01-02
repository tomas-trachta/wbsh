#!/bin/bash
# make -j: jobs run beside each other up to the limit, also across recursive
# makes; -O, -k, a failure, Ctrl+C, .WAIT and .NOTPARALLEL with several jobs.
# Jobs wait for each other's marker files, so nothing depends on how fast
# the machine is.

WBSH=$(cd ../../x64/Release 2>/dev/null && pwd)/wbsh.exe
[ -x "$WBSH" ] || WBSH=$(cd ../../x64/Debug && pwd)/wbsh.exe

# The temporary folder can have a short name (RUNNER~1); a child process sees
# the long one, which pwd prints.
D=$(cd "$(mktemp -d)" && pwd) || exit 1
cd "$D" || exit 1

run() {
	echo "\$ make $*"
	make "$@" 2>&1 < /dev/null | sed -E "s|$PWD|<top>|g; s/gmake_[a-z]+_[0-9]+_[0-9]+/<name>/g"
	echo "[${PIPESTATUS[0]}]"
}
fresh() { cd "$D" && rm -rf w && mkdir w && cd w; }

# await FILE [TRIES]: until another job has made FILE.
cat > "$D/await" <<'SH'
for ((i = 0; i < ${2:-300}; i++)); do
	[ -e "$1" ] && exit 0
	sleep 0.1
done
exit 1
SH
export AWAIT=$D/await

# count NAME: how many jobs run while this one does.
cat > "$D/count" <<'SH'
touch "running.$1"
sleep 0.2
set -- "$1" running.*
echo $(($# - 1)) >> counts
rm "running.$1"
SH
export COUNT=$D/count
most() { echo "most at once: $(sort -n counts | tail -n 1), jobs: $(wc -l < counts)"; rm counts; }

echo "=== two jobs meet"
fresh
cat > Makefile <<'MK'
all: a b ; @echo all
a: ; @touch a.here; bash $(AWAIT) b.here $(TRIES) && touch a.met
b: ; @touch b.here; bash $(AWAIT) a.here $(TRIES) && touch b.met
MK
run -j2; ls *.met; rm -f *.here *.met
run --jobs=2 a b; ls *.met; rm -f *.here *.met
run -j; ls *.met; rm -f *.here *.met
echo "--- one job"
run -j1 -k TRIES=2; ls *.met

echo "=== never more than the limit"
fresh
cat > Makefile <<'MK'
JOBS = 1 2 3 4 5 6 7 8
all: $(JOBS)
$(JOBS): ; @bash $(COUNT) $@
MK
run -j3; most
run -j1; most
cat > sub.mk <<'MK'
JOBS = $(addprefix $(N),1 2 3 4)
all: $(JOBS)
$(JOBS): ; @bash $(COUNT) $@
MK
cat > Makefile <<'MK'
all: x y
x y: ; @$(MAKE) --no-print-directory -f sub.mk N=$@
MK
run -j3; most

echo "=== what a make inside a make is told"
cat > sub.mk <<'MK'
all: ; @echo '[$(MAKEFLAGS)]'
MK
printf 'all: ; @$(MAKE) --no-print-directory $(MORE) -f sub.mk\n' > Makefile
run -j3; run -j1; run -j; run; run -j3 -O -k; run -Oline; run -j3 MORE=-j2
MAKEFLAGS=' -j4 --jobserver-auth=nowhere' run -f sub.mk
run -j0; run -jx; run -Obad

echo "=== a failure"
fresh
cat > Makefile <<'MK'
all: a b c d
a: ; @bash $(AWAIT) b.here; touch a.here; false
b: ; @touch b.here; bash $(AWAIT) a.here; sleep 0.3; echo b1
	@echo b2
c d: ; @echo $@
MK
run -j2; rm -f *.here
run -j2 -k | sort; rm -f *.here
printf 'all: a nope d\na: ; @sleep 0.3; echo a\nd: ; @echo d\n' > Makefile
run -j3
printf 'all: a b\na: ; -@false\nb: a ; @echo b\n' > Makefile
run -j3

echo "=== output in one piece"
fresh
cat > Makefile <<'MK'
all: a b
a: ; @echo a1; touch a.here; bash $(AWAIT) b.done; echo a2 >&2
	echo a3
b: ; @bash $(AWAIT) a.here; echo b1; echo b2 >&2
	@echo b3; touch b.done
MK
run -j2 -O; rm -f *.here *.done
run -j2 -w -Otarget; rm -f *.here *.done
make -j2 -O 2> err > out; cat out; echo "--- stderr"; cat err; rm -f *.here *.done
cat > Makefile <<'MK'
all: a b
a: ; @echo a1; echo a1
	@touch a.here; bash $(AWAIT) b.done; echo a2; echo a2
b: ; @bash $(AWAIT) a.here; echo b1; echo b1; touch b.done
MK
run -j2 -Oline; rm -f *.here *.done
printf 'all: ; @echo inside; echo inside >&2\n' > sub.mk
printf 'all: a\na: ; @echo before\n\t@$(MAKE) -f sub.mk\n\t@echo after\n' > Makefile
run -j2 -O
run -j2 -Orecurse

echo "=== order"
fresh
printf 'all: a b .WAIT c | .WAIT d\na b c d: ; @sleep 0.$(D_$@); echo $@\nD_a=1\nD_b=6\nD_c=3\n' > Makefile
run -j4
printf '.NOTPARALLEL:\nall: a b\na: ; @sleep 0.3; echo a\nb: ; @echo b\n' > Makefile
run -j4
printf '.NOTPARALLEL: all\nall: a b\na: ; @sleep 0.3; echo a\nb: ; @echo b\n' > Makefile
run -j4

echo "=== one recipe for two files runs once"
fresh
printf 'all: a b\na b &: ; @echo made; sleep 0.2; touch a b\n' > Makefile
run -j3
printf 'all: x.a x.b x.c\n%%.a %%.b: ; @echo made; sleep 0.2; touch $*.a $*.b\nx.c: x.b ; @echo $< $@\n' > Makefile
run -j3

echo "=== shared, intermediate and circular prerequisites"
fresh
cat > Makefile <<'MK'
all: 1.out 2.out 3.out
%.out: %.mid common ; @cat $^ > $@; echo $@ from $^
%.mid: %.in ; @cp $< $@
common: ; @sleep 0.2; echo common | tee $@
MK
touch 1.in 2.in 3.in
run -j3 -O | grep -v "^rm" | sort; ls
run -j3
printf 'all: 4.out 5.out\n%%.out: q.mid ; @echo $@\n%%.mid: 1.in ; @echo $@ is made once\n' > Makefile
run -j1
run -j2 | sort
cat > Makefile <<'MK'
all: x y
x: p y ; @echo x
y: q x ; @echo y
p: ; @bash $(AWAIT) q.done
q: ; @sleep 0.2; touch q.done
MK
run -j3 | sort

echo "=== an included makefile is made first"
fresh
printf 'all: a b\na b: ; @echo $(V)\ninclude v1.mk v2.mk\nv1.mk: ; @echo V = made > $@\nv2.mk: ; @touch $@\n' > Makefile
run -j3

echo "=== up to date"
printf 'all: f g\nf g: ; touch $@\n' > Makefile
run -j3 | sort
run -j3 all f
run -j3 -n -B
run -j3 -q; run -j3 -q -B

echo "=== stdin goes to one job"
printf 'all: a b\na: ; @cat > a.txt\nb: ; @cat > b.txt\n' > Makefile
echo input | make -j2; cat a.txt b.txt

echo "=== Ctrl+C on a pseudoconsole"
fresh
cat > Makefile <<'MK'
all: a b c
a b: ; @echo half > $@; touch $@.here; sleep 60; echo not reached
c: ; @echo half > $@; bash $(AWAIT) a.here; bash $(AWAIT) b.here; touch all.here; sleep 60
MK
export HOME=$D PS1='$ ' INPUTRC=/dev/null
{
	sleep 3
	printf 'make -j3; echo "$?" > status\r'
	sh "$AWAIT" all.here
	sleep 0.5
	printf '\003'
	sleep 3
	printf 'echo "$?" > status\r'
	sleep 1
	printf 'exit\r'
	sleep 1
} | timeout 90 unbuffer -p "$WBSH" --norc | tr -d '\r' | grep -ao '\*\*\* .*' | sed 's/\x1b.*//' | sort
cat status; ls

cd /
rm -rf "$D"
