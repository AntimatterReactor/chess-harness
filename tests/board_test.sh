#!/bin/sh
# Assert-based checks for board. Run via `make check` (or directly from the build dir).
B=${BOARD:-./board}
fail=0
expect() { # expect <description> <pattern> <args...>
    d=$1 pat=$2; shift 2
    if "$B" "$@" 2>&1 | grep -qF -- "$pat"; then :; else echo "FAIL: $d (wanted: $pat)"; fail=1; fi
}
START="rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
expect "start move"      "Move 1, White to move."                       "$START"
expect "start rank 1"    "Rank 1: a1 white rook, b1 white knight"       "$START"
expect "start empty"     "Rank 4: empty"                                "$START"
expect "start material"  "White 39, Black 39, even."                    "$START"
expect "castling"        "White both sides, Black both sides."          "$START"
expect "knight info"     "Controls empty squares: c3 a3."               info "$START" b1
expect "knight defended" "Defended by: white rook on a1."               info "$START" b1
expect "empty control"   "Controlled by white: white pawn on d2, white pawn on f2." info "$START" e3
SCHOLAR="r1bqkb1r/pppp1Qpp/2n2n2/4p3/2B1P3/8/PPPP1PPP/RNB1K1NR b KQkq - 0 4"
expect "check"           "Black is in check from: white queen on f7."  "$SCHOLAR"
expect "material up"     "White is up 1."                               "$SCHOLAR"
expect "queen attacked"  "Attacked by: black king on e8."               info "$SCHOLAR" f7
expect "queen defended"  "Defended by: white bishop on c4."             info "$SCHOLAR" f7
expect "ep"              "En passant capture possible on e3."           "rnbqkbnr/pppp1ppp/8/8/4Pp2/8/PPPP2PP/RNBQKBNR b KQkq e3 0 3"
expect "bad fen"         "invalid FEN"                                  "8/8/8/8/8/8/8/8 w - -"
expect "bad rank"        "invalid FEN"                                  "rnbqkbnr/ppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq -"
expect "bad square"      "bad square"                                   info "$START" z9
exit $fail
