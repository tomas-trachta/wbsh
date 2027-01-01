#!/bin/bash
# patch and CRLF: endings the patch changes are changed, those it does not
# mention stay, and a patch saved with CRLF applies to a file with LF.

cd "$(mktemp -d)" || exit 1
show() { od -An -c "$1"; }

echo "=== from LF to CRLF and back"
printf 'a\nb\n' > f
printf -- '--- f\n+++ f\n@@ -1,2 +1,2 @@\n-a\n-b\n+a\r\n+b\r\n' > to-crlf
patch < to-crlf; show f
patch -R < to-crlf; show f

echo "=== one line of a file with both"
printf 'a\r\nb\nc\r\n' > f
printf -- '--- f\n+++ f\n@@ -1,3 +1,3 @@\n a\r\n-b\n+B\n c\r\n' | patch; show f

echo "=== endings that differ follow the file"
printf 'a\r\nb\r\nc\r\n' > f
printf -- '--- f\n+++ f\n@@ -1,3 +1,4 @@\n a\n-b\n+B\n+more\n c\n' | patch; show f

echo "=== a patch saved with CRLF"
printf 'a\nb\n' > f
printf -- '--- f\r\n+++ f\r\n@@ -1,2 +1,2 @@\r\n a\r\n-b\r\n+B\r\n' | patch; show f

echo "=== a new file"
printf -- '--- /dev/null\n+++ new\n@@ -0,0 +1,2 @@\n+a\r\n+b\n' | patch; show new

echo "=== lines the hunk only names are left alone, also with fuzz"
printf '1\r\n2\n3\nX\n5\n6\n7\r\n' > f
printf -- '--- f\n+++ f\n@@ -1,7 +1,7 @@\n one\n 2\n 3\n-X\n+Y\n 5\n 6\n seven\n' | patch; show f
