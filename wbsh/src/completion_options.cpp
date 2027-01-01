/**
 * @file completion_options.cpp
 * @brief The long options of the commands wbsh carries, for Tab after a `-`.
 */

#include "completion_tools.h"

#include <algorithm>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace wbsh {

	namespace completion_options_detail {

		struct CommandOptions {
			const char* command;
			const char* options;
		};

		// Sorted by command.
		static const CommandOptions kOptions[] = {
			{ "awk",
				"--field-separator --assign --file --source --optimize --posix --re-interval" },
			{ "base32",
				"--decode --ignore-garbage --wrap" },
			{ "base64",
				"--decode --ignore-garbage --wrap" },
			{ "basename",
				"--multiple --suffix --zero" },
			{ "bc",
				"--mathlib --quiet --standard --warn --interactive --expression --version" },
			{ "bunzip2",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "bzcat",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "bzip2",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "cal",
				"--one --year" },
			{ "cat",
				"--show-all --number-nonblank --show-ends --number --squeeze-blank "
				"--show-tabs --show-nonprinting" },
			{ "chgrp",
				"--changes --silent --quiet --verbose --recursive --no-dereference "
				"--dereference --reference --preserve-root --no-preserve-root --from" },
			{ "chmod",
				"--reference --recursive --verbose --changes --silent --quiet "
				"--preserve-root --no-preserve-root" },
			{ "chown",
				"--changes --silent --quiet --verbose --recursive --no-dereference "
				"--dereference --reference --preserve-root --no-preserve-root --from" },
			{ "cmp",
				"--silent --quiet --print-bytes --ignore-initial --verbose --bytes" },
			{ "column",
				"--table --separator --output-separator" },
			{ "cp",
				"--recursive --archive --preserve --no-preserve --force --interactive "
				"--no-clobber --update --verbose --dereference --no-dereference "
				"--remove-destination --target-directory --no-target-directory" },
			{ "cpio",
				"--extract --create --list --make-directories --verbose --unconditional "
				"--preserve-modification-time --file --format" },
			{ "crond",
				"--once" },
			{ "crontab",
				"--next-runs" },
			{ "curl",
				"--cacert --capath --compressed --config --connect-timeout --continue-at "
				"--cookie --cookie-jar --create-dirs --data --data-ascii --data-binary "
				"--data-raw --data-urlencode --disable --dump-header --expect100-timeout "
				"--fail --fail-early --fail-with-body --form --form-string --get --globoff "
				"--head --header --http1.0 --http1.1 --http2 --include --insecure --ipv4 "
				"--ipv6 --json --keepalive-time --location --location-trusted --max-redirs "
				"--max-time --no-buffer --no-progress-meter --noproxy --output --output-dir "
				"--parallel --parallel-max --path-as-is --progress-bar --proxy --range --raw "
				"--referer --remote-name --remote-name-all --request --retry "
				"--retry-all-errors --retry-connrefused --retry-delay --retry-max-time "
				"--show-error --silent --ssl-reqd --styled-output --tcp-nodelay --tlsv1 "
				"--tlsv1.0 --tlsv1.1 --tlsv1.2 --tlsv1.3 --upload-file --url --user "
				"--user-agent --verbose --version --write-out" },
			{ "cut",
				"--bytes --characters --delimiter --fields --complement --only-delimited "
				"--output-delimiter --zero-terminated" },
			{ "cygpath",
				"--unix --windows --mixed --dos --type --absolute --long-name --short-name "
				"--path --file --allusers --desktop --homeroot --mydocs --smprograms "
				"--sysdir --windir --folder --codepage --proc-cygdrive --version --null" },
			{ "date",
				"--date --file --iso-8601 --rfc-email --rfc-822 --rfc-2822 --rfc-3339 "
				"--reference --set --utc --universal --version" },
			{ "df",
				"--human-readable --all --block-size --si --local --portability --print-type" },
			{ "diff",
				"--normal --unified --context --side-by-side --brief "
				"--report-identical-files --width --left-column --suppress-common-lines "
				"--show-c-function --show-function-line --label --expand-tabs --initial-tab "
				"--tabsize --color --recursive --new-file --unidirectional-new-file "
				"--exclude --exclude-from --starting-file --ignore-case "
				"--ignore-tab-expansion --ignore-trailing-space --ignore-space-change "
				"--ignore-all-space --ignore-blank-lines --ignore-matching-lines --text "
				"--strip-trailing-cr --minimal --speed-large-files --horizon-lines --version" },
			{ "dirname",
				"--zero" },
			{ "du",
				"--summarize --human-readable --all --null --bytes --block-size --total "
				"--max-depth --dereference-args --count-links --no-dereference "
				"--separate-dirs --threshold --one-file-system --apparent-size --exclude --si" },
			{ "ed",
				"--quiet --silent --prompt --verbose --loose-exit-status --traditional" },
			{ "egrep",
				"--regexp --file --max-count --after-context --before-context --context "
				"--include --exclude --exclude-dir --label --color --binary-files "
				"--extended-regexp --fixed-strings --basic-regexp --perl-regexp "
				"--ignore-case --invert-match --word-regexp --line-regexp --count "
				"--files-with-matches --files-without-match --only-matching --quiet --silent "
				"--no-messages --line-number --byte-offset --with-filename --no-filename "
				"--recursive --dereference-recursive --line-buffered --null-data --text" },
			{ "env",
				"--ignore-environment --null --unset --split-string" },
			{ "expand",
				"--tabs" },
			{ "fgrep",
				"--regexp --file --max-count --after-context --before-context --context "
				"--include --exclude --exclude-dir --label --color --binary-files "
				"--extended-regexp --fixed-strings --basic-regexp --perl-regexp "
				"--ignore-case --invert-match --word-regexp --line-regexp --count "
				"--files-with-matches --files-without-match --only-matching --quiet --silent "
				"--no-messages --line-number --byte-offset --with-filename --no-filename "
				"--recursive --dereference-recursive --line-buffered --null-data --text" },
			{ "file",
				"--brief --mime --mime-type --mime-encoding --dereference --no-dereference "
				"--uncompress --files-from --separator --no-pad --print0 --version "
				"--keep-going --special-files --preserve-date --raw --no-buffer --exclude "
				"--parameter --uncompress-noreport --no-sandbox" },
			{ "find",
				"-amin -and -anewer -atime -cmin -cnewer -ctime -daystart -delete -depth "
				"-empty -exec -execdir -executable -false -fls -follow -fprint -fprint0 "
				"-fprintf -gid -group -ilname -iname -inum -ipath -iregex -iwholename -links "
				"-lname -ls -maxdepth -mindepth -mmin -mount -mtime -name -newer -nogroup "
				"-noleaf -not -nouser -nowarn -ok -okdir -or -path -perm -print -print0 "
				"-printf -prune -quit -readable -regex -regextype -samefile -size -true "
				"-type -uid -user -warn -wholename -writable -xdev -xtype" },
			{ "flock",
				"--timeout --shared --exclusive --nonblock --command" },
			{ "fold",
				"--bytes --characters --spaces" },
			{ "free",
				"--bytes --kibi --mebi --gibi --kilo --mega --giga --si --human --total" },
			{ "fsync",
				"--data --file-system" },
			{ "ftpget",
				"--username --password --port --continue --verbose" },
			{ "ftpput",
				"--username --password --port --continue --verbose" },
			{ "fzf",
				"--filter --query --multi --no-multi --exact --no-exact --extended "
				"--no-extended --ignore-case --no-ignore-case --smart-case --literal "
				"--scheme --tiebreak --sort --no-sort --tac --print-query --ansi --height "
				"--prompt --header --header-lines --cycle --bash --version --select-1 "
				"--exit-0 --read0 --print0" },
			{ "gawk",
				"--field-separator --assign --file" },
			{ "getopt",
				"--options --longoptions --name --shell --quiet --quiet-output --alternative "
				"--unquoted --test" },
			{ "gmake",
				"--always-make --assume-new --assume-old --check-symlink-times --debug "
				"--directory --dry-run --environment-overrides --eval --file --ignore-errors "
				"--include-dir --jobs --just-print --keep-going --load-average --makefile "
				"--new-file --no-builtin-rules --no-builtin-variables --no-keep-going "
				"--no-print-directory --old-file --output-sync --print-data-base "
				"--print-directory --question --quiet --recon --shuffle --silent --stop "
				"--touch --trace --version --warn-undefined-variables --what-if" },
			{ "grep",
				"--regexp --file --max-count --after-context --before-context --context "
				"--include --exclude --exclude-dir --label --color --binary-files "
				"--extended-regexp --fixed-strings --basic-regexp --perl-regexp "
				"--ignore-case --invert-match --word-regexp --line-regexp --count "
				"--files-with-matches --files-without-match --only-matching --quiet --silent "
				"--no-messages --line-number --byte-offset --with-filename --no-filename "
				"--recursive --dereference-recursive --line-buffered --null-data --text" },
			{ "gunzip",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "gzip",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "hd",
				"--one-byte-octal --one-byte-char --canonical --two-bytes-decimal "
				"--two-bytes-octal --two-bytes-hex --format --format-file --length --skip "
				"--no-squeezing" },
			{ "head",
				"--lines --bytes --quiet --silent --verbose" },
			{ "hexdump",
				"--one-byte-octal --one-byte-char --canonical --two-bytes-decimal "
				"--two-bytes-octal --two-bytes-hex --format --format-file --length --skip "
				"--no-squeezing" },
			{ "hostname",
				"--domain --fqdn --long --short" },
			{ "httpd",
				"--port --home --foreground --verbose --config" },
			{ "iconv",
				"--list --from-code --to-code" },
			{ "id",
				"--group --groups --name --real --user --zero" },
			{ "install",
				"--backup --suffix --compare --directory --group --mode --owner "
				"--preserve-timestamps --strip --strip-program --target-directory "
				"--no-target-directory --verbose --preserve-context --context" },
			{ "ipcalc",
				"--broadcast --netmask --network --prefix" },
			{ "join",
				"--ignore-case --nocheck-order --check-order" },
			{ "jq",
				"--slurp --raw-output --join-output --compact-output --color-output "
				"--monochrome-output --ascii-output --unbuffered --sort-keys --raw-input "
				"--null-input --from-file --binary --tab --seq --stream --stream-errors "
				"--exit-status --args --jsonargs --indent --arg --argjson --slurpfile "
				"--rawfile --version" },
			{ "ln",
				"--symbolic --force --no-dereference --physical --relative "
				"--target-directory --no-target-directory --verbose" },
			{ "locale",
				"--all-locales --charmaps --category-name --keyword-name --verbose" },
			{ "ls",
				"--all --almost-all --human-readable --reverse --classify --file-type "
				"--indicator-style --recursive --directory --color --full-time --time-style" },
			{ "lzcat",
				"--decompress --compress --stdout --keep --force --test --quiet --verbose "
				"--fast --best --suffix --extreme --threads --check --format" },
			{ "lzma",
				"--decompress --compress --stdout --keep --force --test --quiet --verbose "
				"--fast --best --suffix --extreme --threads --check --format" },
			{ "lzop",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "lzopcat",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "make",
				"--always-make --assume-new --assume-old --check-symlink-times --debug "
				"--directory --dry-run --environment-overrides --eval --file --ignore-errors "
				"--include-dir --jobs --just-print --keep-going --load-average --makefile "
				"--new-file --no-builtin-rules --no-builtin-variables --no-keep-going "
				"--no-print-directory --old-file --output-sync --print-data-base "
				"--print-directory --question --quiet --recon --shuffle --silent --stop "
				"--touch --trace --version --warn-undefined-variables --what-if" },
			{ "man",
				"--apropos --whatis --all --sections --pager --encoding" },
			{ "md5sum",
				"--check --status --quiet --warn" },
			{ "mkdir",
				"--mode --parents --verbose" },
			{ "mkfifo",
				"--mode --context --version" },
			{ "mknod",
				"--mode --context --version" },
			{ "mktemp",
				"--directory --dry-run --quiet --tmpdir" },
			{ "mv",
				"--force --interactive --no-clobber --update --verbose --target-directory "
				"--no-target-directory" },
			{ "nc",
				"--listen --udp --keep --source-port --source --wait --zero --verbose" },
			{ "netcat",
				"--listen --udp --keep --source-port --source --wait --zero --verbose" },
			{ "nice",
				"--adjustment" },
			{ "nl",
				"--body-numbering --section-delimiter --footer-numbering --header-numbering "
				"--line-increment --join-blank-lines --number-format --no-renumber "
				"--number-separator --starting-line-number --number-width" },
			{ "nproc",
				"--all --ignore" },
			{ "paste",
				"--delimiters --serial --zero-terminated" },
			{ "patch",
				"--batch --force --unified --silent --quiet --remove-empty-files --reverse "
				"--forward --dry-run --backup" },
			{ "printenv",
				"--null" },
			{ "ps",
				"--format --pid --quick-pid --ppid --user --deselect --no-headers --sort "
				"--width --forest --User --no-heading" },
			{ "readlink",
				"--canonicalize --canonicalize-existing --canonicalize-missing --no-newline "
				"--quiet --silent --verbose --zero" },
			{ "realpath",
				"--canonicalize-existing --logical --canonicalize-missing --physical --quiet "
				"--strip --no-symlinks --zero --relative-to --relative-base" },
			{ "renice",
				"--priority --relative --pid --pgrp --user" },
			{ "rev",
				"--zero" },
			{ "rgrep",
				"--regexp --file --max-count --after-context --before-context --context "
				"--include --exclude --exclude-dir --label --color --binary-files "
				"--extended-regexp --fixed-strings --basic-regexp --perl-regexp "
				"--ignore-case --invert-match --word-regexp --line-regexp --count "
				"--files-with-matches --files-without-match --only-matching --quiet --silent "
				"--no-messages --line-number --byte-offset --with-filename --no-filename "
				"--recursive --dereference-recursive --line-buffered --null-data --text" },
			{ "rm",
				"--force --interactive --recursive --dir --verbose --one-file-system "
				"--preserve-root --no-preserve-root" },
			{ "rmdir",
				"--ignore-fail-on-non-empty --parents --verbose" },
			{ "script",
				"--append --command --return --flush --quiet --log-in --log-out --log-io "
				"--version" },
			{ "sed",
				"--quiet --silent --expression --file --regexp-extended --in-place "
				"--separate --null-data --unbuffered --binary --posix --debug --sandbox "
				"--follow-symlinks --line-length" },
			{ "seq",
				"--format --separator --equal-width" },
			{ "setsid",
				"--ctty --fork --wait --version" },
			{ "sha1sum",
				"--check --status --quiet --warn" },
			{ "sha224sum",
				"--check --status --quiet --warn" },
			{ "sha256sum",
				"--check --status --quiet --warn" },
			{ "sha384sum",
				"--check --status --quiet --warn" },
			{ "sha3sum",
				"--check --status --quiet --warn" },
			{ "sha512sum",
				"--check --status --quiet --warn" },
			{ "shuf",
				"--zero-terminated --echo --repeat" },
			{ "sort",
				"--ignore-leading-blanks --dictionary-order --ignore-case "
				"--general-numeric-sort --human-numeric-sort --ignore-nonprinting "
				"--month-sort --numeric-sort --random-sort --reverse --version-sort --sort "
				"--check --merge --key --output --stable --field-separator --unique "
				"--zero-terminated --buffer-size --temporary-directory --parallel "
				"--batch-size --random-source --compress-program" },
			{ "split",
				"--additional-suffix --numeric-suffixes --verbose" },
			{ "stat",
				"--format --printf --dereference --terse" },
			{ "stty",
				"--save --all" },
			{ "sync",
				"--data --file-system" },
			{ "tac",
				"--before --separator" },
			{ "tail",
				"--lines --bytes --sleep-interval --quiet --silent --verbose --follow" },
			{ "tar",
				"--file --directory --exclude --files-from --exclude-from --strip-components "
				"--create --extract --get --list --gzip --gunzip --bzip2 --xz --compress "
				"--auto-compress --verbose --to-stdout --keep-old-files --touch "
				"--dereference --absolute-names --no-same-owner --same-permissions "
				"--preserve-permissions --lzma --lzop --overwrite --no-recursion --version" },
			{ "tee",
				"--append --ignore-interrupts --output-error" },
			{ "timeout",
				"--signal --kill-after --preserve-status --foreground --verbose" },
			{ "top",
				"--batch-mode --cmdline-toggle --delay --iterations --pid "
				"--filter-only-euser --filter-any-user --sort-override --idle-toggle "
				"--accum-time-toggle --secure-mode --threads-show --width" },
			{ "touch",
				"--no-create --date --reference --time --no-dereference" },
			{ "tr",
				"--complement --delete --squeeze-repeats --truncate-set1" },
			{ "tree",
				"--gitignore --ignore-case --matchdirs --prune --noreport --filelimit "
				"--charset --si --du --timefmt --dirsfirst --filesfirst --sort --version" },
			{ "truncate",
				"--size --no-create --reference" },
			{ "uname",
				"--all --kernel-name --nodename --kernel-release --kernel-version --machine "
				"--processor --hardware-platform --operating-system --sysname --release" },
			{ "uncompress",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "unexpand",
				"--all --tabs" },
			{ "uniq",
				"--count --repeated --all-repeated --skip-fields --ignore-case --skip-chars "
				"--unique --zero-terminated --check-chars" },
			{ "unlzma",
				"--decompress --compress --stdout --keep --force --test --quiet --verbose "
				"--fast --best --suffix --extreme --threads --check --format" },
			{ "unlzop",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "unxz",
				"--decompress --compress --stdout --keep --force --test --quiet --verbose "
				"--fast --best --suffix --extreme --threads --check --format" },
			{ "update",
				"--check --refresh" },
			{ "uptime",
				"--pretty --since" },
			{ "uuencode",
				"--base64" },
			{ "uuidgen",
				"--random" },
			{ "watch",
				"--no-title --color --differences --interval --exec" },
			{ "wc",
				"--lines --words --bytes --chars --max-line-length" },
			{ "wget",
				"--output-document --directory-prefix --user-agent --header --timeout "
				"--post-data --post-file --tries --no-check-certificate --quiet --continue "
				"--server-response --spider --no-verbose --version" },
			{ "whois",
				"--host --port" },
			{ "xargs",
				"--null --arg-file --delimiter --eof --replace --max-lines --max-args "
				"--open-tty --max-procs --interactive --no-run-if-empty --max-chars "
				"--verbose --exit" },
			{ "xxd",
				"--plain --revert" },
			{ "xz",
				"--decompress --compress --stdout --keep --force --test --quiet --verbose "
				"--fast --best --suffix --extreme --threads --check --format" },
			{ "xzcat",
				"--decompress --compress --stdout --keep --force --test --quiet --verbose "
				"--fast --best --suffix --extreme --threads --check --format" },
			{ "zcat",
				"--decompress --stdout --keep --force --test --quiet --verbose --fast --best "
				"--suffix --no-name --name" },
			{ "zip",
				"--recurse-paths" },
		};

	}  // namespace completion_options_detail

	std::vector<std::string> carriedCommandOptions(const std::string& command) {
		using completion_options_detail::CommandOptions;
		using completion_options_detail::kOptions;

		const auto before = [](const CommandOptions& entry, const std::string& name) {
			return entry.command < name;
		};
		const CommandOptions* const end = std::end(kOptions);
		const CommandOptions* const found =
			std::lower_bound(std::begin(kOptions), end, command, before);
		if (found == end || found->command != command) return {};

		std::istringstream words(found->options);
		std::vector<std::string> options;
		std::string option;
		while (words >> option) options.push_back(option);
		options.push_back("--help");
		return options;
	}

}  // namespace wbsh
