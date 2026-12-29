#!/bin/bash
# run.sh - feeds escape codes to the terminal and compares the screen.
cd "$(dirname "$0")" || exit 1
export ASAN_OPTIONS=detect_leaks=0 LC_ALL=C.UTF-8
pass=0 fail=0

# check NAME EXPECTED step...   (trailing empty lines do not matter)
check() {
	local name=$1 want=$2 got
	shift 2
	got=$(./screen "$@" 2>&1)
	if [ "$got" == "$(printf '%b' "$want")" ]; then pass=$((pass + 1))
	else
		fail=$((fail + 1))
		printf 'FAILED: %s\n--- expected\n%b\n--- got\n%s\n\n' "$name" "$want" "$got"
	fi
}

# ---- printing and wrapping
check "plain text"            'hello'                   10x3 'text:hello' show
check "wrap"                  'abcde\\\nfgh'            5x3  'text:abcdefgh' cells
check "wrap waits"            '4,0+'                    5x3  'text:abcde' cursor
check "no wrap mode"          'abcdh'                   5x2  'text:\e[?7labcdefgh' show
check "carriage return"       'Xbc'                     5x2  'text:abc\rX' show
check "backspace"             'aXc'                     5x2  'text:abc\x08\x08X' show
check "tab"                   'a       b'               20x2 'text:a\tb' show
check "tab stops"             'a  b'                    20x2 'text:\e[3g\e[4G\eH\ra\tb' show
check "insert mode"           'aXbc'                    8x2  'text:abc\e[2G\e[4hX' show
check "scroll"                'b\nc'                    5x2  'text:a\r\nb\r\nc' show
check "repeat"                'xxxx'                    8x2  'text:x\e[3b' show
check "line drawing"          '┌─┐x'                    8x2  'text:\e(0lqk\e(Bx' show
check "vertical tab, feed"    'a\n b\n  c'              5x3  'text:a\x0bb\x0cc' show

# ---- unicode
check "utf-8"                 'zażółć €'                10x2 'text:zażółć €' show
check "bad utf-8"             '�a��'                    10x2 'text:\xffa\xc3\xc3' 'text:\r\n' show
check "overlong utf-8"        '��x'                     10x2 'text:\xc0\xafx' show
check "wide"                  '日本\n5,0'               10x1 'text:日本x\x08' 'text:\e[1P\e[6G' show cursor
check "wide wraps whole"      'abcd\n日'                5x2  'text:abcd日' show
check "overwrite left half"   'x 本'                    10x1 'text:日本\rx' show
check "overwrite right half"  ' x本'                    10x1 'text:日本\e[2Gx' show
check "combining"             'e\xcc\x811'                   10x1 'text:e\xcc\x811' show
check "combining at the edge" 'abe\xcc\x81'                   3x1  'text:abe\xcc\x81' show
check "combining after wide"  '日́x'                     10x1 'text:日\xcc\x81x' show
check "mark without a base"   'a'                       10x1 'text:\xcc\x81a' show

# ---- cursor
check "position"              '4,2'                     10x5 'text:\e[3;5H' cursor
check "position is clamped"   '9,4'                     10x5 'text:\e[99;99H' cursor
check "moves"                 '3,1'                     10x5 'text:\e[3;3H\e[A\e[C' cursor
check "huge numbers"          '9,4'                     10x5 'text:\e[99999999999B\e[99999999999C' cursor
check "save and restore"      '2,1'                     10x5 'text:\e[2;3H\e7\e[H\e8' cursor
check "origin mode"           '0,1'                     10x5 'text:\e[2;4r\e[?6h' cursor
check "origin is clamped"     '0,3'                     10x5 'text:\e[2;4r\e[?6h\e[9H' cursor
check "up stops at region"    '0,1'                     10x5 'text:\e[2;4r\e[3H\e[9A' cursor

# ---- erasing and shifting
check "erase to end"          'ab'                      10x1 'text:abcdef\e[3G\e[K' show
check "erase to start"        '   def'                  10x1 'text:abcdef\e[3G\e[1K' show
check "erase line"            ''                        10x1 'text:abcdef\e[2K' show
check "erase below"           'a\nb'                    5x4  'text:a\r\nbb\r\nc\e[2;2H\e[J' show
check "delete characters"     'adef'                    10x1 'text:abcdef\e[2G\e[2P' show
check "delete too many"       'a'                       10x1 'text:abcdef\e[2G\e[99P' show
check "insert characters"     'a  bcdef'                10x1 'text:abcdef\e[2G\e[2@' show
check "insert pushes out"     'a    bcd'                8x1  'text:abcdefgh\e[2G\e[4@' show
check "insert splits wide"    'ab   '                   5x1  'text:ab日\e[3G\e[2@' show
check "erase characters"      'a  def'                  10x1 'text:abcdef\e[2G\e[2X' show
check "insert line"           'a\n\nb'                  5x3  'text:a\r\nb\e[2H\e[L' show
check "delete line"           'b\nc'                    5x3  'text:a\r\nb\r\nc\e[H\e[M' show
check "delete line in region" 'b\n\nc'                 5x3  'text:a\r\nb\r\nc\e[1;2r\e[H\e[M' show
check "delete line, history"  '0'                       5x3  'text:a\r\nb\e[H\e[M' history
check "scroll region"         'a\nc\n\nd'               5x4  'text:a\r\nb\r\nc\r\nd\e[2;3r\e[3H\n' show
check "reverse index"         'a\n\nb\nd'               5x4  'text:a\r\nb\r\nc\r\nd\e[2;3r\e[2H\eM' show
check "scroll down"           '\na\nb'                  5x3  'text:a\r\nb\r\nc\e[T' show

# ---- colours
check "sgr"                   '{1,1,-1}a{0,-1,-1}b'     10x1 'text:\e[1;31ma\e[mb' cells
check "bright and 256"        '{0,9,208}a'              10x1 'text:\e[91;48;5;208ma' cells
check "true colour"           '{0,#0a141e,-1}a'         10x1 'text:\e[38;2;10;20;30ma' cells
check "colons"                '{0,#0a141e,#010203}a'    10x1 'text:\e[38:2::10:20:30;48:2:1:2:3ma' cells
check "underline styles"      '{8,-1,-1}a{0,-1,-1}b'    10x1 'text:\e[4:3ma\e[4:0mb' cells
check "underline colour"      '{8,-1,-1}a'              10x1 'text:\e[4;58:2::255:0:0ma' cells
check "erase keeps colour"    '{0,-1,1}  '              2x1  'text:\e[41m\e[K' cells

# ---- second screen, history, reflow
check "second screen"         'one'                     10x2 'text:one\e[?1049htwo\e[?1049l' show
check "cursor comes back"     '3,0'                     10x2 'text:one\e[?1049h\e[2;9H\e[?1049l' cursor
check "history"               '3'                       5x2  'text:1\r\n2\r\n3\r\n4\r\n5' history
check "view"                  '2\n3'                    5x2  'text:1\r\n2\r\n3\r\n4\r\n5' view:2 show
check "view follows"          '2\n3'                    5x2  'text:1\r\n2\r\n3\r\n4\r\n5' view:2 'text:\r\n6' show
check "no history on alt"     '0'                       5x2  'text:\e[?1049h1\r\n2\r\n3\r\n4' history
check "history limit"         '2'                       5x1  set:scroll.lines=2 'text:1\r\n2\r\n3\r\n4\r\n5' history
check "clear history"         '0'                       5x1  'text:1\r\n2\r\n3\e[3J' history
check "history keeps style"   '{1,2,#010203}日e\xcc\x81{0,-1,-1} x' 12x1 'text:\e[1;32;48;2;1;2;3m日e\xcc\x81\e[m x\r\n' view:1 cells
check "reflow narrower"       'abc\\\ndef\\\ngh'        8x3  'text:abcdefgh' size:3x3 cells
check "reflow and back"       'abcdefgh'                8x3  'text:abcdefgh' size:3x3 size:8x3 cells
check "reflow with history"   'abcdefgh\nij'            3x2  'text:abcdefgh\r\nij' size:10x3 show
check "reflow keeps cursor"   '2,2'                     8x3  'text:abcdefgh' size:3x3 cursor
check "reflow wide"           'a\\\n日\\\nb'            4x3  'text:a日b' size:2x3 cells
check "shrink height"         'c\nd'                    5x4  'text:a\r\nb\r\nc\r\nd' size:5x2 show
check "grow height"           'a\nb\nc\nd'              5x2  'text:a\r\nb\r\nc\r\nd' size:5x4 show
check "resize alt"            'ab'                      5x2  'text:x\e[?1049h\e[Habcd' size:2x2 show
check "resize under alt"      'abc\ndef'                6x2  'text:abcdef\e[?1049h' size:3x2 'text:\e[?1049l' show

# ---- questions from programs
check "device attributes"     '\\e[?62;22c'             5x2  'text:\e[c' replies
check "cursor report"         '\\e[2;3R'                5x2  'text:\e[2;3H\e[6n' replies
check "mode report"           '\\e[?2004;1$y'           5x2  'text:\e[?2004h\e[?2004$p' replies
check "unknown mode"          '\\e[?9999;0$y'           5x2  'text:\e[?9999$p' replies
check "background colour"     '\\e]11;rgb:0000/0000/0000\\x07' 5x2 'text:\e]11;?\a' replies
check "size report"           '\\e[8;2;5t'              5x2  'text:\e[18t' replies
check "status string"         '\\eP1$r0;1;38:5:1m\\e\\' 5x2 'text:\e[1;31m\eP$qm\e\\' replies
check "title"                 'title: hi there'         5x2  'text:\e]0;hi\x01 there\a'
check "title, bad bytes"      'title: a�b'              5x2  'text:\e]2;a\xffb\e\\'
check "string is cut off"     'x'                       5x2  'text:\eP1;2|zzz\x18x' show
check "unknown sequences"     'ab'                      9x2  'text:a\e[1;2;3|\e[>4;2m\e[=1u\e%G\e_zz\e\\b' show

# ---- keys
check "arrow"                 '\\e[A'                   5x2  key:Up replies
check "arrow, app mode"       '\\eOA'                   5x2  'text:\e[?1h' key:Up replies
check "ctrl arrow"            '\\e[1;5C'                5x2  key:ctrl+Right replies
check "ctrl c"                '\\x03'                   5x2  key:ctrl+c replies
check "alt letter"            '\\eb'                    5x2  key:alt+b replies
check "shift tab"             '\\e[Z'                   5x2  key:shift+Tab replies
check "function keys"         '\\eOP\\e[15~\\e[1;2P'    5x2  key:F1 key:F5 key:shift+F1 replies
check "delete"                '\\e[3~'                  5x2  key:Delete replies
check "euro"                  '€'                       5x2  key:EuroSign replies
check "send action"           'ls\\x0d'                 5x2  'set:keys.ctrl+x=send ls\r' key:ctrl+x replies
check "key can be removed"    '\\x18'                   5x2  'set:keys.ctrl+x=send ls\r' set:keys.ctrl+x=none key:ctrl+x replies

# ---- mouse, copy, paste, links
check "mouse report"          '\\e[<0;3;2M\\e[<0;3;2m'  9x3  'text:\e[?1000;1006h' mouse:p,1,2,1,0 mouse:r,1,2,1,0 replies
check "mouse, old style"      '\\e[M #"'                9x3  'text:\e[?1000h' mouse:p,1,2,1,0 replies
check "wheel in less"         '\\e[A\\e[A\\e[A'         9x3  'text:\e[?1049h' mouse:p,4,2,1,0 replies
check "select"                'bcd'                     9x3  'text:abcdef' mouse:p,1,1,0,0 mouse:m,1,4,0,0 mouse:r,1,4,0,0 copied
check "select a word"         'foo-bar'                 20x2 'text:x foo-bar y' mouse:p,1,4,0,0 mouse:r,1,4,0,0 mouse:p,1,4,0,0 mouse:r,1,4,0,0 copied
check "select joins wraps"    'abcdefgh'                5x3  'text:abcdefgh' mouse:p,1,1,0,0 mouse:r,1,1,0,0 mouse:p,1,1,0,0 mouse:r,1,1,0,0 copied
check "select lines"          'ab\ncd'                  9x3  'text:ab\r\ncd' mouse:p,1,0,0,0 mouse:m,1,2,1,0 mouse:r,1,2,1,0 copied
check "paste"                 'a\\x0db'                 9x3  'text:\e]52;c;YQpi\a' key:ctrl+shift+v replies
check "bracketed paste"       '\\e[200~a\\e[201~'       9x3  'text:\e[?2004h\e]52;c;YRs=\a' key:ctrl+shift+v replies
check "clipboard is private"  ''                        9x3  'text:\e]52;c;?\a' replies

# ---- found by testing against xterm
check "tab in a full line"    'abcdefghij\nX'           10x3 'text:abcdefghij\tX' show
check "backspace, full line"  'abcdefghXj'              10x2 'text:abcdefghij\x08X' show
check "refusals end cleanly"  '\\eP0+r\\e\\\\eP0$r\\e\\' 10x2 'text:\eP+q524742\e\\\eP$qz\e\\' replies
check "repeat only once"      'aaa'                     10x2 'text:a\e[2b\e[2b' show
check "nothing to repeat"     'a'                       10x2 'text:a\r\e[3b' show
check "colour by name"        '\\e]11;rgb:ffff/0000/0000\\x07' 5x2 'text:\e]11;red\a\e]11;?\a' replies
check "colour, long form"     '\\e]11;rgb:1212/5656/9a9a\\x07' 5x2 'text:\e]11;#123456789abc\a\e]11;?\a' replies
check "whole palette"         '\\e]4;255;rgb:0101/0202/0303\\x07' 5x2 "text:\e]4;$(for i in {0..255}; do printf '%d;rgb:01/02/03;' $i; done)\a\e]4;255;?\a" replies
check "very long sgr"         '{1,1,-1}a'               10x1 'text:\e[1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;31;4;7ma' cells
check "titles are put aside"  'title: a\ntitle: b\ntitle: c\ntitle: b\ntitle: a' 5x2 'text:\e]2;a\a\e[22t\e]2;b\a\e[22t\e]2;c\a\e[23t\e[23t\e[23t'
check "title, only bad bytes" "title: $(printf '�%.0s' {1..256})\nok" 5x2  "text:\e]2;$(printf '\\xff%.0s' {1..600})\a" 'text:ok' show
check "second 1049 clears"    ''                        5x2  'text:\e[?1049hx\e[?1049h' show
check "inserted line, joined" 'abcde\nNEW\nfgh\nzz'     5x5  'text:abcdefgh\r\nzz\e[2;1H\e[LNEW' size:10x5 show
check "reset ends scrolling"  ''                        20x3 'text:a\r\nb\r\nc\r\nd\r\ne' view:2 'text:\ec' show
check "borders get the colour" '1\n1'                   5x2  borders 'text:\e]11;#604020\a' borders
check "borders, reversed"     '1\n1'                    5x2  borders 'text:\e[?5h' borders
check "padded lines"          'a  \nb  '                6x4  'text:a     \r\nb     \r' size:3x4 show
check "new wide symbols"      '4,0'                     8x2  'text:☰䷀' cursor

# ---- how letters look
for s in 7 8 9 10 11 12 13 14 16 20; do
	got=$(./screen 9x2 ink:95,0,$s)
	if [[ $got == bright* ]]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAILED: _ is $got at size $s"; fi
done
check "icons far up"          'bright ----'             9x2  set:font.line_height=1 ink:983627,0,12
check "tags are invisible"    'dark ----'               9x2  ink:917569,0,12
check "half blocks meet"      'bright ltr-\nbright l-rb' 9x2 ink:9600,0,12 ink:9604,0,12

# ---- keyboards
check "caps lock, é"          'É'                       5x2  pick:e9,32,7e,0,c
check "caps lock, digits"     '2'                       5x2  pick:32,22,b2,0,c
check "caps lock and shift"   'a'                       5x2  pick:61,41,0,0,cs
check "caps lock and altgr"   '@'                       5x2  pick:71,51,40,7d9,cg
check "caps lock, ą"          'Ą'                       5x2  pick:61,41,1b1,1a1,cg
check "only one symbol"       'A'                       5x2  pick:61,0,0,0,s
check "number pad"            'ffb7\nff95\nff95'           5x2  pick:ff95,ffb7,0,0,n pick:ff95,ffb7,0,0,s pick:ff95,ffb7,0,0,ns
check "zoom with number pad"  'x'                       5x2  'set:keys.ctrl+plus=send x' key:ctrl+KP_Add replies

check "ctrl and symbols"      '\\x00\\e\\x1c\\x1d\\x1e' 5x2 key:ctrl+grave key:ctrl+braceleft key:ctrl+bar key:ctrl+braceright key:ctrl+asciitilde replies
check "ctrl and number pad"   '4'                       5x2  key:ctrl+KP_4 replies
check "menu key"              '\\e[29~'                 5x2  key:Menu replies

# ---- looking at the history while the window changes
lines='text:1\r\n2\r\nabcdefgh\r\n4\r\n5\r\n6\r\n7\r\n8\r\n9'
check "view, taller window"   'abcdefgh\n4\n5\n6'       10x2 "$lines" view:5 size:10x4 show
check "view, lower window"    'abcdefgh\n4'             10x4 "$lines" view:3 size:10x2 show
check "view, narrower"        'abcd\nefgh\n4'           10x3 "$lines" view:4 size:4x3 show
check "view, wider"           'abcdefgh\n4\n5'          4x3  "$lines" view:5 size:10x3 show
check "view, middle of line"  'efgh\n4\n5'              4x3  "$lines" view:4 size:4x4 size:4x3 show
check "view, there and back"  'abcdefgh\n4\n5'          10x3 "$lines" view:4 size:3x7 size:10x3 show
check "bottom stays bottom"   '8\n9'                    10x4 "$lines" size:10x2 show

# ---- more selecting
two='mouse:p,1,17,0,0 mouse:r,1,17,0,0 mouse:p,1,17,0,0'
check "drag words, leftwards" 'beta gamma delta'        30x2 'text:alpha beta gamma delta' $two mouse:m,1,8,0,0 mouse:r,1,8,0,0 copied
check "drag words, rightwards" 'gamma delta'            30x2 'text:alpha beta gamma delta' mouse:p,1,12,0,0 mouse:r,1,12,0,0 mouse:p,1,12,0,0 mouse:m,1,17,0,0 mouse:r,1,17,0,0 copied
check "click, shift+click"    'bcde'                    9x2  'text:abcdefgh' mouse:p,1,1,0,0 mouse:r,1,1,0,0 mouse:p,1,5,0,1 mouse:r,1,5,0,1 copied
check "extend to the left"    'alpha beta'              30x2 'text:alpha beta gamma' mouse:p,1,7,0,0 mouse:r,1,7,0,0 mouse:p,1,7,0,0 mouse:r,1,7,0,0 mouse:p,1,2,0,1 mouse:r,1,2,0,1 copied
check "shift let go of"       'bcde'                    9x2  'text:\e[?1003;1006habcdefgh' mouse:p,1,1,0,1 mouse:m,1,3,0,0 mouse:m,1,5,0,0 mouse:r,1,5,0,0 copied replies
check "shift selects anew"    'fg'                      9x2  'text:\e[?1000habcdefgh' mouse:p,1,1,0,1 mouse:m,1,3,0,1 mouse:r,1,3,0,1 mouse:p,1,5,0,1 mouse:m,1,7,0,1 mouse:r,1,7,0,1 copied

# ---- settings
conf() { # conf NAME EXPECTED TEXT
	printf '%b' "$3" > tmp.conf
	check "$1" "$2" 5x2 config:tmp.conf errors
}
conf "config is fine"         ''                        '[font]\nsize = 14\n[keys]\nctrl + shift + x = copy\n[window]\nbell = YES\n'
conf "wrong section"          'tmp.conf:1: there is no section called [color]; did you mean [colors]?' '[color]\nred = #000\nblue = #000\n'
conf "wrong name"             'tmp.conf:2: no setting called "backgroud" in [colors]; did you mean "background"?' '[colors]\nbackgroud = #000\n'
conf "wrong colour"           'tmp.conf:2: "background" should be a color like #1e1e2e, not "fffff"' '[colors]\nbackground = fffff\n'
conf "wrong place"            'tmp.conf:2: "columns" belongs in [window], not in [font]' '[font]\ncolumns = 3\n'
conf "wrong number"           'tmp.conf:2: "line_height" should be a number from 0.5 to 4, not "0"' '[font]\nline_height = 0\n'
conf "wrong modifier"         'tmp.conf:2: I don'"'"'t know the modifier "strg" in "strg+c"; there are ctrl, shift, alt and super' '[keys]\nstrg+c = copy\n'
conf "wrong action"           'tmp.conf:2: there is no action "cpoy"; did you mean "copy"?' '[keys]\nctrl+c = cpoy\n'
conf "no escape codes"        'tmp.conf:2: expected "name = value", found "??[31mx"' '[font]\n\x01\x1b[31mx\n'
conf "missing file"           'tmp.conf:1: cannot read nothing: No such file or directory' 'include = nothing\n'
check "words"                 '<a><b c><d>'             5x2  'split:a "b c"  d'
check "words, home"           "<$HOME/x><-y>"           5x2  'split:~/x -y'

echo "$pass passed, $fail failed"
[ "$fail" == 0 ]
