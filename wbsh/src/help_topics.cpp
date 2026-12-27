/**
 * @file help_topics.cpp
 * @brief wbsh's own help on the shell's builtins and keywords.
 */

#include "help_topics.h"

#include <iterator>
#include <string>

namespace wbsh {

	struct HelpEntry {
		const char* name;
		const char* text;
	};

	static const HelpEntry kHelpEntries[] = {
		{ ".",
			"Reads FILENAME and runs its commands here, not in a new process, so the\n"
			"variables, functions and options it sets stay. A name without a slash\n"
			"is looked for on PATH, then in the current directory. ARGUMENTS become\n"
			"$1, $2 ... while the file runs.\n"
			"\n"
			"The status is that of the last command run, or 1 when the file cannot\n"
			"be read." },
		{ ":",
			"Expands its arguments, which can have side effects such as in\n"
			"`: \"${NAME:=default}\"`, and succeeds." },
		{ "[",
			"The same as `test`, with a closing `]` as its last argument. `help test`\n"
			"lists the expressions; `[[` is the keyword that needs less quoting." },
		{ "alias",
			"`alias NAME=VALUE` makes the first word NAME of a command stand for\n"
			"VALUE. When VALUE ends in a blank, the word after it is looked up too.\n"
			"`alias NAME` shows one alias; without arguments, or with -p, all are\n"
			"shown in a form that can be read back.\n"
			"\n"
			"Aliases work at the prompt, and in scripts after `shopt -s\n"
			"expand_aliases`." },
		{ "bg",
			"Lets stopped jobs go on in the background, as if started with `&`.\n"
			"Without JOB_SPEC the current job is meant, the one `jobs` marks with +." },
		{ "bind",
			"`bind '\"\\C-xg\": \"git status\\n\"'` makes a key type text, `bind\n"
			"'\"\\C-g\": abort'` makes it run a command of the line editor, and `bind\n"
			"'set completion-ignore-case on'` sets a variable. The same lines work in\n"
			"~/.inputrc.\n"
			"\n"
			"  -l       list the commands\n"
			"  -p, -P   list the commands with their keys, to read back or to look at\n"
			"  -s, -S   list the keys that type text\n"
			"  -v, -V   list the variables\n"
			"  -X       list the keys bound with -x\n"
			"  -m MAP   use the key map MAP: emacs, vi-insert or vi-command\n"
			"  -q NAME  tell which keys run the command NAME\n"
			"  -u NAME  take all keys away from the command NAME\n"
			"  -r KEYS  remove what KEYS are bound to\n"
			"  -f FILE  read bindings from FILE\n"
			"  -x KEYS:COMMAND\n"
			"           run a shell command; it can read and change READLINE_LINE\n"
			"           and READLINE_POINT" },
		{ "break",
			"Leaves the innermost loop, or the N innermost ones." },
		{ "builtin",
			"Runs the builtin SHELL-BUILTIN even when a function has the same name.\n"
			"A function called `cd` can use `builtin cd` to do the real work." },
		{ "caller",
			"Without EXPR, prints the line and the file the running function or\n"
			"sourced file was called from. With EXPR, goes that many calls further\n"
			"up (0 is the last one) and prints the function's name as well, and\n"
			"fails when there are not that many calls." },
		{ "cd",
			"Goes to DIR, to $HOME without DIR, and to the previous directory with\n"
			"`cd -`. Windows paths work as well as /c/... ones; quote a path with\n"
			"backslashes, as in cd 'C:\\Users'.\n"
			"\n"
			"A DIR that does not start with / or . is also looked for in the\n"
			"directories of CDPATH. PWD and OLDPWD are set.\n"
			"\n"
			"  -L  keep the names of links in PWD (the default)\n"
			"  -P  replace links by where they lead\n"
			"\n"
			"At the prompt, `shopt -s cdspell` corrects small typing errors in DIR,\n"
			"and `shopt -s autocd` goes to a directory typed as a command." },
		{ "command",
			"Runs COMMAND as a builtin or a program, passing over a function of that\n"
			"name.\n"
			"\n"
			"  -p  look for it in the default PATH\n"
			"  -v  print how NAME would run: a path, a name or an alias\n"
			"  -V  the same as a sentence" },
		{ "compgen",
			"Prints what completing WORD would offer, one match a line, with the\n"
			"options that `complete` has. `compgen -c gi` lists commands, `compgen\n"
			"-W \"start stop\" st` picks from a list. Fails when nothing matches." },
		{ "complete",
			"Tells Tab how to complete the arguments of the command NAME.\n"
			"\n"
			"  -W LIST      offer the words of LIST\n"
			"  -F FUNCTION  call FUNCTION, which leaves the matches in COMPREPLY\n"
			"  -C COMMAND   offer the lines COMMAND prints\n"
			"  -G PATTERN   offer the files that match PATTERN\n"
			"  -A ACTION    offer names of a kind, such as file, directory,\n"
			"               function or variable; -a to -v are short forms of these\n"
			"  -P, -S TEXT  put TEXT before or after each match\n"
			"  -X PATTERN   leave out what matches PATTERN\n"
			"  -o OPTION    change the result: nospace, filenames, default, ...\n"
			"  -D, -E, -I   apply to commands without a rule, to an empty line, to\n"
			"               the first word\n"
			"  -p, -r       print rules, or remove them" },
		{ "compopt",
			"Switches completion options on (-o) or off (+o), for NAME, or inside a\n"
			"completion function for the completion being made. The options are\n"
			"those of `complete -o`." },
		{ "continue",
			"Goes on with the next round of the innermost loop, or of the N-th one\n"
			"around it." },
		{ "declare",
			"Sets variables and their attributes, or shows them. Inside a function\n"
			"the variable is local unless -g is given.\n"
			"\n"
			"  -a  an array with numbers as indices\n"
			"  -A  an array with strings as keys\n"
			"  -i  values are computed as arithmetic\n"
			"  -l, -u, -c  values are turned to lower case, upper case, or start\n"
			"      with a capital\n"
			"  -n  a reference: the value is the name of the variable meant\n"
			"  -r  read-only\n"
			"  -x  exported to the commands that are run\n"
			"  -t  with -f: the function runs the DEBUG and RETURN traps too\n"
			"  -g  global, also inside a function\n"
			"  -f, -F  functions instead of variables, with or without their text\n"
			"  -p  show attributes and values in a form that can be read back\n"
			"  -I  a local variable starts with the value it has outside\n"
			"\n"
			"A + instead of the - takes an attribute away." },
		{ "dirs",
			"Shows the directories that `pushd` keeps, the current one first.\n"
			"\n"
			"  -l  write $HOME out instead of ~\n"
			"  -p  one a line\n"
			"  -v  one a line, numbered\n"
			"  -c  forget all of them\n"
			"  +N, -N  only the N-th from the start, or from the end" },
		{ "disown",
			"Forgets jobs, so that `jobs` does not list them and the shell does not\n"
			"end them when it exits. Without an argument the current job is meant.\n"
			"\n"
			"  -h  keep the job in the list, but let it outlive the shell\n"
			"  -a  all jobs\n"
			"  -r  only jobs that are running" },
		{ "echo",
			"Prints its arguments, separated by blanks, and a newline.\n"
			"\n"
			"  -n  no newline at the end\n"
			"  -e  replace \\n, \\t, \\e, \\xHH, \\uHHHH and the like\n"
			"  -E  do not (the default, unless `shopt -s xpg_echo` is set)\n"
			"\n"
			"`printf` is the better choice for text that can start with a - or hold\n"
			"backslashes." },
		{ "enable",
			"Switches builtins on, or off with -n; the program of the same name on\n"
			"PATH runs in place of a builtin that is off. Without NAME the builtins\n"
			"that are on are listed.\n"
			"\n"
			"  -n  switch off, or list the ones that are off\n"
			"  -a  list all, telling which are off\n"
			"  -p  print the list in a form that can be read back\n"
			"  -s  only the special builtins of POSIX" },
		{ "eval",
			"Joins the arguments with blanks and runs the result as a command, so\n"
			"that it is expanded a second time." },
		{ "exec",
			"Runs COMMAND in place of the shell, which does not come back. Without\n"
			"COMMAND the redirections stay in force: `exec 2> log` sends all later\n"
			"error messages to a file.\n"
			"\n"
			"  -a NAME  pass NAME as the program's own name\n"
			"  -c       run it with an empty environment\n"
			"  -l       mark it as a login shell" },
		{ "exit",
			"Ends the shell with status N, or that of the last command. A trap on\n"
			"EXIT runs first." },
		{ "export",
			"Marks variables so that the commands run from here on see them.\n"
			"\n"
			"  -n  take the mark away\n"
			"  -f  export functions\n"
			"  -p  list what is exported, in a form that can be read back" },
		{ "false",
			"Does nothing and fails with status 1." },
		{ "fc",
			"Opens the last command, or the ones from FIRST to LAST, in an editor\n"
			"(ENAME, else $FCEDIT, else $EDITOR) and runs what is saved. FIRST and\n"
			"LAST are numbers, negative ones counted back from the end, or the text\n"
			"a command starts with.\n"
			"\n"
			"  -l  list the commands instead of editing them\n"
			"  -n  without numbers\n"
			"  -r  newest first\n"
			"  -s  run the command again at once, with PAT replaced by REP" },
		{ "fg",
			"Brings a job to the foreground and waits for it. Without JOB_SPEC the\n"
			"current job is meant. `%1` alone does the same as `fg %1`." },
		{ "getopts",
			"Takes the next option of a script or function, for use in a loop:\n"
			"\n"
			"  while getopts 'vo:' option; do\n"
			"      case $option in\n"
			"          v) verbose=1 ;;\n"
			"          o) output=$OPTARG ;;\n"
			"          *) exit 2 ;;\n"
			"      esac\n"
			"  done\n"
			"  shift $((OPTIND - 1))\n"
			"\n"
			"A letter with a : after it takes a value, which goes to OPTARG; OPTIND\n"
			"is the index of the next argument. A : at the start of OPTSTRING turns\n"
			"the error messages off. Fails when no option is left." },
		{ "hash",
			"The shell remembers where on PATH it found a program. Without arguments\n"
			"the remembered paths are listed.\n"
			"\n"
			"  -r       forget all of them\n"
			"  -d       forget NAME\n"
			"  -p PATH  run PATH for NAME\n"
			"  -t       print the path remembered for NAME\n"
			"  -l       list in a form that can be read back" },
		{ "help",
			"Prints the help of the shell builtins, keywords and carried commands\n"
			"whose names match PATTERN, or start with it when none matches as a\n"
			"whole. Without PATTERN all of them are listed.\n"
			"\n"
			"  -d  one line about each\n"
			"  -s  only how it is written\n"
			"  -m  as a manual page" },
		{ "history",
			"Lists the commands typed so far with their numbers, or the last N.\n"
			"!N runs number N again, !! the last one and !TEXT the last one that\n"
			"started with TEXT.\n"
			"\n"
			"  -c         forget all of them\n"
			"  -d OFFSET  forget one, or a range as in 5-9; -1 is the last one\n"
			"  -a         append the new ones to the history file\n"
			"  -n         read the ones other shells have added to the file\n"
			"  -r, -w     read the file, or write it anew\n"
			"  -p         expand the arguments as history does and print the result\n"
			"  -s         add the arguments as one entry\n"
			"\n"
			"HISTFILE names the file, HISTSIZE and HISTFILESIZE limit the length,\n"
			"HISTCONTROL and HISTIGNORE say what is left out, and with\n"
			"HISTTIMEFORMAT set each entry shows its time." },
		{ "jobs",
			"Lists the commands started with & or stopped with Ctrl-Z.\n"
			"\n"
			"  -l  with process ids\n"
			"  -p  only the process ids\n"
			"  -n  only what changed since the last message\n"
			"  -r, -s  only running, or only stopped ones\n"
			"  -x  run COMMAND with each job in ARGS replaced by its process id" },
		{ "kill",
			"Sends a signal, TERM unless told otherwise, to processes given by id or\n"
			"to jobs as in `kill %1`. On Windows TERM, INT and KILL end the program;\n"
			"signal 0 only asks whether it exists.\n"
			"\n"
			"  -l  list the signals, or translate a number or an exit status" },
		{ "let",
			"Computes each ARG as arithmetic, as in `let n+=1 m=n*2`. The status is\n"
			"1 when the last result is 0. `(( ... ))` does the same without the\n"
			"quoting." },
		{ "local",
			"Makes variables that exist until the running function returns, and are\n"
			"seen by the functions it calls. The options are those of `declare`." },
		{ "logout",
			"Ends a login shell with status N." },
		{ "mapfile",
			"Reads lines into ARRAY, or into MAPFILE, one element a line:\n"
			"`mapfile -t lines < file`.\n"
			"\n"
			"  -t        drop the newline at the end of each\n"
			"  -d DELIM  lines end in DELIM instead\n"
			"  -n COUNT  read at most COUNT lines\n"
			"  -s COUNT  skip the first COUNT\n"
			"  -O INDEX  start at INDEX and keep what is in the array\n"
			"  -u FD     read from the descriptor FD\n"
			"  -C CALLBACK, -c COUNT\n"
			"            run CALLBACK for every COUNT lines" },
		{ "popd",
			"Drops the first directory of the list that `pushd` keeps and goes to\n"
			"the one after it. +N and -N drop another one, counted from the start or\n"
			"the end.\n"
			"\n"
			"  -n  change the list only, stay where you are" },
		{ "printf",
			"Prints ARGUMENTS as FORMAT says: %s a text, %q one quoted for the shell,\n"
			"%b one with \\n and the like replaced, %d a number, %x in hexadecimal, %f\n"
			"with decimals, %c a character, %(FORMAT)T a time, %% a percent sign. A\n"
			"width and precision fit in between, as in %-10s or %.2f. FORMAT is used\n"
			"again while arguments are left.\n"
			"\n"
			"  -v VAR  store the result in VAR instead" },
		{ "pushd",
			"Goes to DIR and remembers where you were; `popd` goes back. Without DIR\n"
			"the two last directories change places. +N and -N bring that directory\n"
			"of the list to the front.\n"
			"\n"
			"  -n  change the list only, stay where you are" },
		{ "pwd",
			"Prints where you are.\n"
			"\n"
			"  -L  with the links you came through (the default)\n"
			"  -P  without links\n"
			"  -W  as a Windows path, C:\\..." },
		{ "read",
			"Reads one line and splits it at the characters of IFS: each NAME gets a\n"
			"word, the last one the rest. Without NAME the line goes to REPLY. Fails\n"
			"at the end of the input.\n"
			"\n"
			"  -r          take backslashes as they are; nearly always wanted\n"
			"  -p PROMPT   print PROMPT first\n"
			"  -s          do not show what is typed\n"
			"  -n N, -N N  read N characters; -N does not stop at the end of a line\n"
			"  -d DELIM    stop at DELIM instead of the end of the line\n"
			"  -t SECONDS  give up after that time\n"
			"  -a ARRAY    store the words in ARRAY\n"
			"  -u FD       read from the descriptor FD\n"
			"  -e, -i TEXT  use the line editor, starting with TEXT\n"
			"\n"
			"A loop over a file: `while IFS= read -r line; do ...; done < file`." },
		{ "readarray",
			"Another name of `mapfile`." },
		{ "readonly",
			"Makes variables, or functions with -f, unchangeable until the shell\n"
			"ends. Without NAME, or with -p, lists them." },
		{ "return",
			"Ends the running function or sourced file with status N, or that of the\n"
			"last command." },
		{ "set",
			"Without arguments, lists the variables. `set -- a b c` replaces $1, $2\n"
			"and so on. An option is switched on with -, off with +:\n"
			"\n"
			"  -e  end the shell when a command fails (errexit)\n"
			"  -u  using an unset variable is an error (nounset)\n"
			"  -x  show each command before it runs (xtrace)\n"
			"  -o pipefail  a pipeline fails when any part of it does\n"
			"  -f  leave * and ? alone (noglob)\n"
			"  -n  read commands but do not run them (noexec)\n"
			"  -v  show the input as it is read (verbose)\n"
			"  -C  > does not overwrite files (noclobber)\n"
			"  -a  export every variable that is set (allexport)\n"
			"  -b  tell at once when a job ends (notify)\n"
			"  -m  job control (monitor)\n"
			"  -k  assignments count anywhere on the line (keyword)\n"
			"  -o vi, -o emacs  the keys of the line editor\n"
			"\n"
			"`set -o` lists all options and their state." },
		{ "shift",
			"Drops $1, or the first N arguments, and moves the others down. Fails\n"
			"when there are fewer than N." },
		{ "shopt",
			"Shows options of the shell beyond those of `set -o`, or changes them.\n"
			"\n"
			"  -s  switch on\n"
			"  -u  switch off\n"
			"  -q  print nothing; the status tells whether all are on\n"
			"  -p  print in a form that can be read back\n"
			"  -o  the options of `set -o` instead\n"
			"\n"
			"Worth a look: globstar (** goes through directories), nullglob,\n"
			"dotglob, extglob, nocaseglob, autocd, cdspell, histappend." },
		{ "source",
			"The same as `.`: reads FILENAME and runs its commands here, not in a\n"
			"new process, so what it sets stays. ARGUMENTS become $1, $2 ... while\n"
			"it runs." },
		{ "suspend",
			"Stops the shell until it is told to go on. A login shell refuses\n"
			"without -f." },
		{ "test",
			"Succeeds when EXPR is true.\n"
			"\n"
			"  -e FILE  exists            -f FILE  is a regular file\n"
			"  -d FILE  is a directory    -L FILE  is a link\n"
			"  -s FILE  is not empty      -r -w -x FILE  can be read, written, run\n"
			"  A -nt B  A is newer        A -ot B  A is older\n"
			"  -t FD    is a terminal     A -ef B  are the same file\n"
			"  -v NAME  is set\n"
			"  -n TEXT  is not empty      -z TEXT  is empty\n"
			"  A = B    are the same      A != B   are not\n"
			"  N -eq M  numbers are equal; also -ne -lt -le -gt -ge\n"
			"  ! EXPR   is not true\n"
			"\n"
			"Quote variables: with `[ -n $x ]` an empty x is no argument at all.\n"
			"`[[ ... ]]` does not need that." },
		{ "times",
			"Prints the processor time of the shell, then that of the programs it\n"
			"ran: first in programs, then in the system." },
		{ "trap",
			"Runs ARG when the shell gets a signal such as INT or TERM, or on an\n"
			"event: EXIT when it ends, ERR when a command fails, DEBUG before each\n"
			"command, RETURN after a function.\n"
			"\n"
			"An empty ARG ignores the signal, a - as ARG gives it its usual effect\n"
			"back. `trap 'rm -f \"$temp\"' EXIT` cleans up whatever happens.\n"
			"\n"
			"  -p  show the traps\n"
			"  -l  list the signals" },
		{ "true",
			"Does nothing and succeeds." },
		{ "type",
			"Tells what NAME would run: an alias, a keyword, a function, a builtin or\n"
			"a program.\n"
			"\n"
			"  -t  only the kind, as one word\n"
			"  -p  only the path, when a program would run\n"
			"  -P  the path of the program even when something else would run\n"
			"  -a  everything of that name\n"
			"  -f  leave functions out" },
		{ "typeset",
			"Another name of `declare`." },
		{ "ulimit",
			"Shows a limit of the shell and what it starts, or sets it to LIMIT.\n"
			"Windows has few of them; -a lists what there is.\n"
			"\n"
			"  -a  all limits\n"
			"  -n  open files\n"
			"  -S, -H  the soft or the hard limit" },
		{ "umask",
			"Shows or sets the permissions new files do not get, as an octal number\n"
			"or in letters as `chmod` takes them.\n"
			"\n"
			"  -S  show in letters\n"
			"  -p  show in a form that can be read back" },
		{ "unalias",
			"Removes aliases, all of them with -a." },
		{ "unset",
			"Removes variables, elements as in `unset 'list[2]'`, or functions.\n"
			"\n"
			"  -v  only variables\n"
			"  -f  only functions\n"
			"  -n  the reference itself, not the variable it stands for" },
		{ "wait",
			"Waits until background commands have ended, those given by process id or\n"
			"job, or all. The status is that of the last one waited for.\n"
			"\n"
			"  -n      wait for the next one to end\n"
			"  -p VAR  store its process id in VAR\n"
			"  -f      wait for the end, not for a mere stop" },
		{ "if",
			"Runs the first list whose condition succeeds. A condition is any\n"
			"command: `if grep -q x file; then ...`. `[[ ... ]]`, `(( ... ))` and\n"
			"`test` are the usual ones." },
		{ "for",
			"The first form runs COMMANDS once for each word, with NAME set to it;\n"
			"without `in` the words are the arguments of the script or function. The\n"
			"second counts: INIT is computed first, then COMMANDS and STEP run while\n"
			"TEST is not 0, as in `for ((i = 0; i < 10; i++)); do ...; done`." },
		{ "select",
			"Prints the words as a numbered menu, asks with PS3, sets NAME to the\n"
			"word chosen and REPLY to what was typed, and runs COMMANDS. This goes\n"
			"on until `break` or the end of the input." },
		{ "case",
			"Runs the list after the first PATTERN that WORD matches. Patterns are\n"
			"those of file names, such as *.txt, and *) takes everything else. ;;\n"
			"ends the command, ;& goes on into the next list, ;;& tries the next\n"
			"patterns." },
		{ "while",
			"Runs COMMANDS as long as the condition succeeds." },
		{ "until",
			"Runs COMMANDS as long as the condition fails." },
		{ "function",
			"Defines a function. Its arguments are $1, $2 and so on, $# their number\n"
			"and \"$@\" all of them; `local` makes variables of its own and `return`\n"
			"ends it. NAME () { ... } is the form every POSIX shell knows." },
		{ "time",
			"Tells how long PIPELINE took: by the clock, in programs and in the\n"
			"system. TIMEFORMAT sets how this is written; -p uses the form of POSIX." },
		{ "coproc",
			"Runs COMMAND in the background with its input and output connected to\n"
			"the shell: ${NAME[0]} is the descriptor to read from, ${NAME[1]} the one\n"
			"to write to and NAME_PID its process id. NAME is COPROC when left out." },
		{ "{",
			"Runs COMMANDS here as one unit, for example to redirect them all:\n"
			"`{ date; ls; } > log`. The blank after { and the ; before } are needed." },
		{ "(",
			"Runs COMMANDS in a copy of the shell: what they change, the directory\n"
			"or variables, is not seen after the )." },
		{ "((",
			"Computes EXPRESSION; variables need no $. The status is 0 when the\n"
			"result is not 0, so it can be the condition of `if` and `while`.\n"
			"`$(( ... ))` gives the result as text." },
		{ "[[",
			"Tests as `test` does, but variables are not split and need no quotes,\n"
			"and there is more:\n"
			"\n"
			"  A == PATTERN   A matches a pattern as in file names; quote what is\n"
			"                 to be taken as it is\n"
			"  A =~ REGEX     A matches an extended regular expression; the parts in\n"
			"                 ( ) go to BASH_REMATCH\n"
			"  A < B, A > B   compare as text\n"
			"  EXPR && EXPR, EXPR || EXPR, ! EXPR, ( EXPR )" },
		{ "!",
			"Turns the status of PIPELINE round: 0 becomes 1, everything else 0." },
	};

	static const KeywordTopic kKeywordTopics[] = {
		{ "!", "! PIPELINE", "negate the status of a pipeline" },
		{ "(", "( COMMANDS )", "run commands in a subshell" },
		{ "((", "(( EXPRESSION ))", "evaluate an arithmetic expression" },
		{ "[[", "[[ EXPRESSION ]]", "evaluate a conditional expression" },
		{ "case", "case WORD in [[(]PATTERN [| PATTERN]...) COMMANDS ;;]... esac",
			"run the commands of the pattern a word matches" },
		{ "coproc", "coproc [NAME] COMMAND [REDIRECTIONS]",
			"run a command in the background, connected to the shell" },
		{ "for", "for NAME [in WORDS ...]; do COMMANDS; done\n"
			"for (( INIT; TEST; STEP )); do COMMANDS; done",
			"run commands for each word of a list, or counting" },
		{ "function", "NAME () { COMMANDS; }\nfunction NAME { COMMANDS; }",
			"define a shell function" },
		{ "if", "if COMMANDS; then COMMANDS; [elif COMMANDS; then COMMANDS;]... "
			"[else COMMANDS;] fi", "run commands when a condition holds" },
		{ "select", "select NAME [in WORDS ...]; do COMMANDS; done",
			"let the user choose from a menu" },
		{ "time", "time [-p] PIPELINE", "tell how long a pipeline takes" },
		{ "until", "until COMMANDS; do COMMANDS; done", "run commands until a condition holds" },
		{ "while", "while COMMANDS; do COMMANDS; done", "run commands while a condition holds" },
		{ "{", "{ COMMANDS; }", "group commands as one unit" },
	};

	const char* helpText(const std::string& name) {
		for (const HelpEntry& entry : kHelpEntries) {
			if (name == entry.name) return entry.text;
		}

		return nullptr;
	}

	const KeywordTopic* keywordTopicsBegin() {
		return std::begin(kKeywordTopics);
	}

	const KeywordTopic* keywordTopicsEnd() {
		return std::end(kKeywordTopics);
	}

}  // namespace wbsh
