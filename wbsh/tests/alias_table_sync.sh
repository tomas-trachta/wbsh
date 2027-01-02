shopt -s expand_aliases

alias greet='echo hello'
x=1
greet

BASH_ALIASES[direct]='echo direct'
direct
BASH_ALIASES[greet]='echo changed'
greet

y=2
unalias direct
z=3
alias direct 2> /dev/null || echo "direct is gone"

(
    alias greet='echo inside'
    BASH_ALIASES[only]='echo only inside'
    w=4
    alias greet only
)
v=5
alias greet
alias only 2> /dev/null || echo "only is gone"

alias later='echo later'
unalias greet
u=6
alias greet 2> /dev/null || echo "greet is gone"
later
echo "${#BASH_ALIASES[@]} ${!BASH_ALIASES[*]}"

unalias -a
t=7
echo "${#BASH_ALIASES[@]}"
BASH_ALIASES[again]='echo again'
again

BASH_CMDS[tool]=/somewhere/tool
hash -t tool
s=8
hash -t tool
(hash -r; r=9; hash -t tool 2> /dev/null || echo "forgotten in the subshell")
q=10
hash -t tool
hash -d tool
p=11
hash -t tool 2> /dev/null || echo "tool is gone"
