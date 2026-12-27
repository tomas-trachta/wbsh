#pragma once

/**
 * @file jq_prelude.h
 * @brief The jq builtins that are written in jq.
 */

namespace wbsh::jq_detail {

	inline constexpr char kPrelude[] = R"JQ(
def halt_error: halt_error(5);
def error($msg): $msg | error;
def map(f): [.[] | f];
def map_values(f): .[] |= f;
def values: select(. != null);
def nulls: select(. == null);
def arrays: select(type == "array");
def objects: select(type == "object");
def iterables: select(type | . == "array" or . == "object");
def scalars: select(type | . != "array" and . != "object");
def booleans: select(type == "boolean");
def numbers: select(type == "number");
def strings: select(type == "string");
def isfinite: type == "number" and (isinfinite | not);
def finites: select(isfinite);
def normals: select(isnormal);
def isvalid(f): try (f | true) catch false;
def toarray: if type == "array" then . else [.] end;
def abs: if . < 0 then - . else . end;
def have_literal_numbers: true;
def have_decnum: false;

def add: if type == "array" then _add else reduce .[] as $x (null; . + $x) end;
def add(f): reduce f as $x (null; . + $x);
def join($x): if type == "array" then _join($x) else [.[]] | _join($x) end;
def flatten($x):
	if $x < 0 then error("flatten depth must not be negative")
	elif type == "array" then _flatten($x)
	else [.[]] | _flatten($x) end;
def flatten: flatten(1e9);
def reverse: if type == "array" then _reverse else [.[length - 1 - range(0; length)]] end;
def sort_by(f): _sort_by_impl(map([f]));
def group_by(f): _group_by_impl(map([f]));
def unique_by(f): [group_by(f)[] | .[0]];
def unique: unique_by(.);
def max_by(f): _max_by_impl(map([f]));
def min_by(f): _min_by_impl(map([f]));

def range($x): range(0; $x);
def while(cond; update): def _while: if cond then ., (update | _while) else empty end; _while;
def until(cond; update): def _until: if cond then . else (update | _until) end; _until;
def repeat(f): def _repeat: f, _repeat; _repeat;
def range($from; $upto; $by):
	if $by > 0 then $from | while(. < $upto; . + $by)
	elif $by < 0 then $from | while(. > $upto; . + $by)
	else empty end;
def recurse: ..;
def recurse(f): def r: ., (f | r); r;
def recurse(f; cond): def r: ., (f | select(cond) | r); r;
def first(f): label $out | f | ., break $out;
def isempty(f): label $out | (f | false, break $out), true;
def limit($n; f):
	if $n > 0 then label $out | foreach f as $item (0; . + 1; $item, if . >= $n then break $out else empty end)
	elif $n == 0 then empty
	else f end;
def skip($n; f):
	if $n > 0 then foreach f as $item ($n; . - 1; if . < 0 then $item else empty end)
	elif $n == 0 then f
	else error("skip doesn't support negative count") end;
def last(f): reduce f as $item (null; $item);
def nth($n; f):
	if $n < 0 then error("nth doesn't support negative indices") else first(skip($n; f)) end;
def first: .[0];
def last: .[-1];
def nth($n): .[$n];
def all(generator; condition): isempty(generator | condition and empty);
def any(generator; condition): isempty(generator | condition or empty) | not;
def all(condition): all(.[]; condition);
def any(condition): any(.[]; condition);
def all: all(.[]; .);
def any: any(.[]; .);
def in(xs): . as $x | xs | has($x);
def inside(xs): . as $x | xs | contains($x);
def inputs: try repeat(input) catch if . == "break" then empty else error end;
def debug(messages): (messages | debug | empty), .;

def del(f): delpaths([path(f)]);
def paths: path(..) | select(length > 0);
def paths(f): path(.. | select(f)) | select(length > 0);
def leaf_paths: paths(scalars);
def pick(f): . as $in | reduce path(f) as $p (null; setpath($p; $in | getpath($p)));
def to_entries: [keys_unsorted[] as $k | {key: $k, value: .[$k]}];
def from_entries:
	reduce .[] as $e ({};
		. + {($e | .key // .Key // .name // .Name):
				($e | if has("value") then .value else .Value end)})
	| . //= {};
def with_entries(f): to_entries | map(f) | from_entries;
def walk(f):
	def w: if type == "object" then map_values(w) elif type == "array" then map(w) else . end | f;
	w;
def transpose: [range(0; map(length) | max // 0) as $i | [.[][$i]]];
def combinations:
	if length == 0 then [] else .[0][] as $x | (.[1:] | combinations) as $rest | [$x] + $rest end;
def combinations(n): . as $dot | [range(n) | $dot] | combinations;

def indices($i):
	if type == "array" and ($i | type) == "array" then .[$i]
	elif type == "array" then .[[$i]]
	elif type == "string" and ($i | type) == "string" then _strindices($i)
	else .[$i] end;
def index($i): indices($i) | .[0];
def rindex($i): indices($i) | .[-1:][0];
def trimstr($x): ltrimstr($x) | rtrimstr($x);
)JQ"
	R"JQ(
def todateiso8601: strftime("%Y-%m-%dT%H:%M:%SZ");
def fromdateiso8601: strptime("%Y-%m-%dT%H:%M:%SZ") | mktime;
def todate: todateiso8601;
def fromdate: fromdateiso8601;
def date: todate;
def dateadd(unit; n): . + n;
def datesub(unit; n): . - n;

def match(re; mode): _match_impl(re; mode; false) | .[];
def test(re; mode): _match_impl(re; mode; true);
def _named: [.captures[] | select(.name != null) | {key: .name, value: .string}] | from_entries;
def capture(re; mode): match(re; mode) | _named;
def _regex_args($re):
	($re | type) as $t
	| if $t == "string" then [$re, null]
		elif $t == "array" and ($re | length) > 0 then [$re[0], $re[1]]
		else error($t + " not a string or array") end;
def match($re): _regex_args($re) as [$r, $m] | match($r; $m);
def test($re): _regex_args($re) as [$r, $m] | test($r; $m);
def capture($re): _regex_args($re) as [$r, $m] | capture($r; $m);
def scan($re; $flags):
	match($re; "g" + $flags) | if (.captures | length) > 0 then [.captures[].string] else .string end;
def scan($re): scan($re; null);
def _nwise($n): def n: if length <= $n then . else .[0:$n], (.[$n:] | n) end; n;
def _nwise(a; $n): a | _nwise($n);
def splits($re; flags):
	. as $s
	| foreach (match($re; "g" + flags), null) as $m ({next: 0};
			{start: .next, end: ($m | .offset), next: ($m | .offset + .length)};
			$s[.start:.end]);
def splits($re): splits($re; null);
def split($re; flags): [splits($re; flags)];
def sub($re; s; $flags):
	. as $in
	| (reduce match($re; $flags) as $edit ({result: [], previous: 0};
				$in[.previous:($edit | .offset)] as $gap
				| [$edit | _named | s] as $inserts
				| reduce range(0; $inserts | length) as $ix (.; .result[$ix] += $gap + $inserts[$ix])
				| .previous = ($edit | .offset + .length))
		| .result[] + $in[.previous:]) // $in;
def sub($re; s): sub($re; s; "");
def gsub($re; s; flags): sub($re; s; flags + "g");
def gsub($re; s): sub($re; s; "g");

def truncate_stream(stream):
	. as $n | null | stream | . as $input
	| if (.[0] | length) > $n then setpath([0]; $input[0][$n:]) else empty end;
def fromstream(i):
	{x: null, e: false} as $init
	| foreach i as $i ($init;
			if .e then $init else . end
			| if $i | length == 2
				then setpath(["e"]; $i[0] | length == 0) | setpath(["x"] + $i[0]; $i[1])
				else setpath(["e"]; $i[0] | length == 1) end;
			if .e then .x else empty end);
def tostream:
	path(def r: (.[]? | r), .; r) as $p
	| getpath($p) | reduce path(.[]?) as $q ([$p, .]; [$p + $q]);
def bsearch($target):
	. as $in
	| {low: 0, high: length}
	| until(.low >= .high;
			((.low + .high) / 2 | floor) as $middle
			| if $in[$middle] < $target then .low = $middle + 1 else .high = $middle end)
	| .low as $at
	| if $at < ($in | length) and $in[$at] == $target then $at else -1 - $at end;

def INDEX(stream; f): reduce stream as $row ({}; .[$row | f | tostring] = $row);
def INDEX(f): INDEX(.[]; f);
def JOIN($index; f): [.[] | [., $index[f]]];
def JOIN($index; stream; f): stream | [., $index[f]];
def JOIN($index; stream; f; join): stream | [., $index[f]] | join;
def IN(s): any(s == .; .);
def IN(source; s): any(source == s; .);
)JQ";

}  // namespace wbsh::jq_detail
