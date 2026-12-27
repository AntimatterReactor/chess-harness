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
PIN="rnbqk1nr/pppp1ppp/8/4p3/1b1P4/2N5/PPP1PPPP/R1BQKBNR w KQkq - 2 3"
expect "mate"            "Checkmate. White wins."                       "$SCHOLAR"
expect "stalemate"       "Stalemate. The game is a draw."               "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1"
expect "legal count"     "Legal moves available: 20."                   "$START"
expect "pin describe"    "Pinned: white knight on c3 is pinned to its king by black bishop on b4." "$PIN"
expect "pin info"        "Pinned to its king by black bishop on b4."   info "$PIN" c3
expect "pinned no moves" "Legal moves: none."                           info "$PIN" c3
expect "piece moves"     "Legal moves: b1c3 b1a3."                      info "$START" b1
expect "xray battery"    "X-ray control by white (lined up behind): white rook on a1." info "4k3/8/8/8/8/8/R7/R3K3 w - - 0 1" a8
expect "moves list"      "  white knight on g1: g1h3 g1f3"              moves "$START"
expect "moves mate"      "none: checkmate."                             moves "$SCHOLAR"
expect "play ep"         "rnbqkbnr/1pp1pppp/p7/3pP3/8/8/PPPP1PPP/RNBQKBNR w KQkq d6 0 3" play "$START" e2e4 a7a6 e4e5 d7d5
expect "play ep take"    "rnbqkbnr/1pp1pppp/p2P4/8/8/8/PPPP1PPP/RNBQKBNR b KQkq - 0 3" play "$START" e2e4 a7a6 e4e5 d7d5 e5d6
expect "play promo"      "N7/7k/8/8/8/8/8/K7 b - - 0 1"                 play "8/P6k/8/8/8/8/8/K7 w - - 0 1" a7a8n
expect "play castle"     "4k2r/8/8/8/8/8/8/r4RK1 w k - 0 2"             play "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1" e1g1 a8a1
expect "play castle e1h1"  "2kr3r/8/8/8/8/8/8/R4RK1 w - - 2 2"           play "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1" e1h1 e8a8
expect "play illegal"    "illegal move 'e2e5'"                          play "$START" e2e5
expect "play bad uci"    "illegal move 'zz'"                            play "$START" zz
expect "bad castling"    "bad castling field"                           "4k3/8/8/8/8/8/8/4K3 w KKKKKK - 0 1"
HANG="r1bqkbnr/pppp1ppp/2n5/4p2Q/2B1P3/8/PPPP1PPP/RNB1K1NR b KQkq - 2 3"
expect "scan quiet"      "  +0: b1c3 b1a3 g1h3"                         scan "$START"
expect "scan threats"    "Threats against Black if nothing is done: h5f7 is checkmate, c4f7 wins 1." scan "$HANG"
expect "scan mate next"  "g8f6, ALLOWS MATE by h5f7"                    scan "$HANG"
expect "scan mate"       "checkmate"                              scan "$HANG" a7a6
expect "scan hangs"      "-9: d8h4, best capture against it h5h4"       scan "$HANG"
expect "scan pinned"     "  +3: f3d5, takes knight"                      scan "1k6/1b6/8/3n4/8/5B2/8/1R2K3 w - - 0 1"
expect "scan promo"      "  +8: a7a8q"                                  scan "8/P6k/8/8/8/8/8/K7 w - - 0 1"
expect "scan ep"         "  +0: e5d6, takes pawn en passant"             scan "$START" e2e4 a7a6 e4e5 d7d5
expect "scan mate takes" "h5f7, takes pawn, checkmate"                  scan "$HANG" a7a6
expect "scan lost"       "  lost: c6e7 g8e7, ALLOWS MATE by c4f7"       scan "$HANG"
expect "many queens"     "White to move"                                "QQQQQQQQ/Qk5Q/Q1K4Q/Q6Q/Q6Q/Q6Q/Q6Q/QQQQQQQQ w - - 0 1"
expect "scan bad line"   "illegal move 'e2e5'"                          scan "$START" e2e5
# Reference perft counts (chessprogramming.org) validate move generation end to end.
expect "perft start"     "197281"                                       perft "$START" 4
expect "perft kiwipete"  "97862"                                        perft "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1" 3
expect "perft pos3"      "674624"                                       perft "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1" 5
expect "perft pos4"      "9467"                                         perft "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1" 3
expect "perft pos5"      "62379"                                        perft "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8" 3
exit $fail
