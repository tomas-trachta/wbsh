#!/bin/bash
# A .ps1 named like any other command runs through PowerShell (#317):
# arguments, stdin, exit status, PATH lookup, and a `#!` line that wins.
# The policy is the caller's; this variable is PowerShell's own way to set it.

export PSExecutionPolicyPreference=RemoteSigned
D=$(mktemp -d) || exit 1
cd "$D" || exit 1

cat > args.ps1 <<'PS'
"count $($args.Count)"
foreach ($a in $args) { "[" + (($a.ToCharArray() | ForEach-Object { [int]$_ }) -join ' ') + "]" }
exit $args.Count
PS
cat > lines.ps1 <<'PS'
foreach ($line in $input) { "got $line" }
PS

# PowerShell ends its lines with CR LF.
run_cases() {
	echo "=== arguments and the exit status"
	./args.ps1 one 'two  words' 'dvě' 'back\slash' '$HOME'
	echo "status $?"
	./args.ps1; echo "status $?"

	echo "=== spaces and non-ASCII letters in the path"
	mkdir 'mé skripty'
	cp args.ps1 'mé skripty/můj skript.ps1'
	'./mé skripty/můj skript.ps1' x; echo "status $?"
	"$D/mé skripty/můj skript.ps1" x y > /dev/null; echo "status $?"

	echo "=== stdin and pipes"
	printf 'a\nb\n' | ./lines.ps1
	printf 'c\n' > in.txt
	./lines.ps1 < in.txt | tr a-z A-Z
	echo "captured: $(./args.ps1 | tr -d '\r')"

	echo "=== on PATH, in the background, after exec"
	PATH=$D:$PATH args.ps1 found; echo "status $?"
	./args.ps1 1 2 3 > /dev/null & wait $!; echo "status $?"
	(exec ./args.ps1 1 2 > /dev/null); echo "status $?"

	echo "=== assignments before the command reach the script"
	echo '"FOO is $env:FOO"' > env.ps1
	FOO=bar ./env.ps1

	echo "=== a #! line wins"
	printf '#!/bin/sh\necho "sh ran with $1"\n' > shebang.ps1
	./shebang.ps1 this

	echo "=== pwsh is preferred, called without the profile"
	mkdir bin
	printf '#!/bin/sh\necho "pwsh $1 $2 ${3##*[\\\\/]} [$4]"\n' > bin/pwsh
	PATH=$D/bin:$PATH ./args.ps1 'a b'
}

run_cases | tr -d '\r'

cd /
rm -rf "$D"
