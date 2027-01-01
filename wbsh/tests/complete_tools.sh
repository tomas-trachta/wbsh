#!/bin/bash
# What Tab offers without a completion script (#329): variables, only
# directories after cd, options of the carried commands, what an alias or
# `sudo` stands before, git's subcommands, make targets, ssh hosts, signals --
# and the scripts that other tools print, loaded at the first Tab.

D=$(mktemp -d) || exit 1
cd "$D" || exit 1
mkdir -p home/.ssh/config.d 'home/My Docs' home/Music sub bin local
touch home/Mail.txt subfile
export HOME=$D/home LOCALAPPDATA=$D/local
git() { :; }

echo "=== variables"
ZQ_PLAIN=x ZQ_HOME=$D/home
__lineedit 'echo $ZQ_PL' '<TAB>'
__lineedit 'echo ${ZQ_PL' '<TAB>'
__lineedit 'echo "a $ZQ_PL' '<TAB>'
__lineedit 'cd $ZQ_HO' '<TAB>'
__lineedit 'echo $ZQ_' '<TAB>'
__lineedit "echo '\$ZQ_PL" '<TAB>'
__lineedit 'echo \$ZQ_PL' '<TAB>'

echo "=== file names below a variable"
__lineedit 'cat $ZQ_HOME/Ma' '<TAB>'
__lineedit 'cd $ZQ_HOME/My' '<TAB>'
__lineedit 'cd ${ZQ_HOME}/Mu' '<TAB>'
__lineedit 'cd "$ZQ_HOME/My' '<TAB>'
__lineedit 'cd "$ZQ_HOME"/My' '<TAB>'

echo "=== only directories after cd"
__lineedit 'cd su' '<TAB>'
__lineedit 'cat subf' '<TAB>'
__lineedit 'cd subf' '<TAB>'

echo "=== options of the carried commands"
__lineedit 'ls --rec' '<TAB>'
__lineedit 'grep --ignore' '<TAB>'
__lineedit 'df --port' '<TAB>'
__lineedit 'basename --suf' '<TAB>'
__lineedit 'find . -maxd' '<TAB>'
grep() { :; }
__lineedit 'grep --ignore' '<TAB>'
unset -f grep

echo "=== aliases and commands that run a command"
shopt -s expand_aliases
alias g=git gst='git stash' ls='ls --color'
__lineedit 'g che' '<TAB>'
__lineedit 'g cherry' '<TAB>'
__lineedit 'gst dr' '<TAB>'
__lineedit 'ls --rec' '<TAB>'
__lineedit 'sudo -E git cherry' '<TAB>'
__lineedit 'sudo __ltr' '<TAB>'
__lineedit 'time git stash dr' '<TAB>'
__lineedit 'which __ltr' '<TAB>'

echo "=== git"
__lineedit 'git remote get' '<TAB>'
__lineedit 'git worktree rep' '<TAB>'

echo "=== make targets"
cat > Makefile <<'MAKE'
VAR := value
.PHONY: all install
all: prog
	echo not: target
prog.exe prog: main.o
install:: prog
%.o: %.c
$(VAR): x
MAKE
mkdir other && echo 'only-here:' > other/makefile
__lineedit 'make ins' '<TAB>'
__lineedit 'make prog' '<TAB>'
__lineedit 'make -C other on' '<TAB>'
__lineedit 'make no' '<TAB>'

echo "=== ssh hosts"
cat > home/.ssh/config <<'CONFIG'
Include config.d/*
Host build-box *.example.com
	HostName 10.0.0.1
CONFIG
echo 'host included' > home/.ssh/config.d/work
echo '[known.example.com]:2222,10.1.1.1 ssh-ed25519 AAAA' > home/.ssh/known_hosts
echo '|1|abc=|def= ssh-ed25519 AAAA' >> home/.ssh/known_hosts
__lineedit 'ssh bu' '<TAB>'
__lineedit 'ssh me@inc' '<TAB>'
__lineedit 'ssh kn' '<TAB>'
__lineedit 'scp file bu' '<TAB>'
__lineedit 'scp subf' '<TAB>'

echo "=== signals"
__lineedit 'kill -KI' '<TAB>'

echo "=== yarn and scoop"
echo '{ "scripts": { "zbuild": "x" } }' > package.json
mkdir -p home/scoop/apps/zapp
__lineedit 'yarn zb' '<TAB>'
__lineedit 'scoop uninst' '<TAB>'
__lineedit 'scoop update za' '<TAB>'

echo "=== a tool's own script, printed once and kept"
cat > bin/gh <<'TOOL'
#!/bin/bash
echo "called: $*" >> "$LOCALAPPDATA/calls"
cat <<'SCRIPT'
__start_gh() { COMPREPLY=($(compgen -W 'issue release' -- "$2")); }
complete -F __start_gh gh
SCRIPT
TOOL
chmod +x bin/gh
OLDPATH=$PATH PATH=$D/bin:$PATH
__lineedit 'gh rel' '<TAB>'
__lineedit 'gh iss' '<TAB>'
( complete -r gh; __lineedit 'gh rel' '<TAB>' )
cat local/calls
echo '# a new version' >> bin/gh
( complete -r gh; __lineedit 'gh rel' '<TAB>' )
cat local/calls
( complete -r gh; WBSH_NO_COMPLETION_SCRIPTS=1; __lineedit 'gh rel' '<TAB>' )

echo "=== git's script, for what the table does not know"
unset -f git
mkdir -p root/cmd root/mingw64/share/git/completion
printf '#!/bin/bash\n' > root/cmd/git
chmod +x root/cmd/git
cat > root/mingw64/share/git/completion/git-completion.bash <<'SCRIPT'
__zgit() { COMPREPLY=($(compgen -W '--force-with-lease checkoutx' -- "$2")); }
complete -F __zgit git
SCRIPT
PATH=$D/root/cmd:$PATH
__lineedit 'git push --fo' '<TAB>'
__lineedit 'git cherry' '<TAB>'

echo "=== a script of one's own, for a command that had one loaded"
__lineedit 'git cherry-p' '<TAB>'
complete -W 'cherry-mine' git
__lineedit 'git cherry' '<TAB>'

echo "=== half a script is not kept"
printf '#!/bin/bash\necho "complete -W partial pip"\nexit 1\n' > bin/pip
printf '#!/bin/bash\necho "complete -W partial helm"\nsleep 1\n' > bin/helm
chmod +x bin/pip bin/helm
__lineedit 'pip par' '<TAB>'

echo "=== Ctrl-C ends a completion that takes too long"
slow() { sleep 20; COMPREPLY=(late); }
complete -F slow tool
__ctrlc 300; __lineedit 'tool ' '<TAB>' 'x'
__ctrlc 300; __lineedit 'helm par' '<TAB>'
ls local/wbsh/completions

PATH=$OLDPATH
cd /
rm -rf "$D"
