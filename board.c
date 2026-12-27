/* board: describe a chess position from FEN, in plain text for an LLM.
 *
 *   board "<FEN>"              describe the whole position
 *   board info "<FEN>" <sq>    what the piece on <sq> attacks/defends, its pins,
 *                              x-rays and legal moves, and what attacks/defends it
 *   board moves "<FEN>"        every legal move, in UCI, grouped by piece
 *   board scan "<FEN>" [<uci>..]  play the moves, then a one-reply tactical check of every
 *                              legal move: material won or lost, checks, mates, new threats
 *   board play "<FEN>" <uci>.. apply UCI moves (as Lichess sends them), print the new FEN
 *   board perft "<FEN>" <n>    count leaf positions at depth n (move generator self-check)
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char sq[64];          /* index = rank*8 + file, a1 = 0; '.' = empty, else FEN letter */
    char side;            /* 'w' or 'b' */
    char castling[5];
    int ep;               /* en passant square or -1 */
    int halfmove, fullmove;
} Pos;

static const char *piece_name(char p)
{
    switch (tolower((unsigned char)p)) {
    case 'p': return "pawn";
    case 'n': return "knight";
    case 'b': return "bishop";
    case 'r': return "rook";
    case 'q': return "queen";
    case 'k': return "king";
    }
    return "?";
}

static int piece_value(char p)
{
    switch (tolower((unsigned char)p)) {
    case 'p': return 1;
    case 'n': case 'b': return 3;
    case 'r': return 5;
    case 'q': return 9;
    }
    return 0;
}

static int is_white(char p) { return isupper((unsigned char)p) != 0; }
static const char *color_name(int white) { return white ? "white" : "black"; }

static void sq_name(int s, char out[3])
{
    out[0] = (char)('a' + s % 8);
    out[1] = (char)('1' + s / 8);
    out[2] = 0;
}

static int parse_sq(const char *s)
{
    if (strlen(s) != 2 || s[0] < 'a' || s[0] > 'h' || s[1] < '1' || s[1] > '8')
        return -1;
    return (s[1] - '1') * 8 + (s[0] - 'a');
}

/* Strict parse: FEN comes from outside (Lichess or the LLM). Returns error text or NULL. */
static const char *parse_fen(const char *fen, Pos *p)
{
    char placement[128], side[8] = "", castling[8] = "", ep[8] = "";
    int half = 0, full = 1;
    int n = sscanf(fen, "%127s %7s %7s %7s %d %d", placement, side, castling, ep, &half, &full);
    if (n < 4)
        return "FEN needs at least 4 fields: placement, side, castling, en passant";

    memset(p->sq, '.', sizeof p->sq);
    int rank = 7, file = 0, wk = 0, bk = 0;
    for (const char *c = placement; *c; c++) {
        if (*c == '/') {
            if (file != 8 || rank == 0) return "bad rank layout in placement";
            rank--, file = 0;
        } else if (*c >= '1' && *c <= '8') {
            file += *c - '0';
            if (file > 8) return "rank has more than 8 squares";
        } else if (strchr("pnbrqkPNBRQK", *c)) {
            if (file >= 8) return "rank has more than 8 squares";
            if ((*c == 'p' || *c == 'P') && (rank == 0 || rank == 7))
                return "pawn on first or last rank";
            wk += *c == 'K', bk += *c == 'k';
            p->sq[rank * 8 + file++] = *c;
        } else {
            return "bad character in placement";
        }
    }
    if (rank != 0 || file != 8) return "placement must have 8 ranks of 8 squares";
    if (wk != 1 || bk != 1) return "each side needs exactly one king";

    if (strcmp(side, "w") && strcmp(side, "b")) return "side to move must be w or b";
    p->side = side[0];

    if (strcmp(castling, "-")) {
        if (strlen(castling) > 4 || strspn(castling, "KQkq") != strlen(castling)) return "bad castling field";
    }
    strcpy(p->castling, castling);

    p->ep = -1;
    if (strcmp(ep, "-")) {
        p->ep = parse_sq(ep);
        if (p->ep < 0 || (p->ep / 8 != 2 && p->ep / 8 != 5)) return "bad en passant square";
    }
    if (n >= 5 && half < 0) return "bad halfmove clock";
    if (n >= 6 && full < 1) return "bad fullmove number";
    p->halfmove = half;
    p->fullmove = full;
    return NULL;
}

/* Squares attacked by the piece on s (stopping at the first blocker). Returns count. */
static int attacks_from(const Pos *p, int s, int out[])
{
    static const int knight[8][2] = {{1,2},{2,1},{2,-1},{1,-2},{-1,-2},{-2,-1},{-2,1},{-1,2}};
    static const int king[8][2] = {{1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},{0,-1},{1,-1}};
    static const int diag[4][2] = {{1,1},{1,-1},{-1,1},{-1,-1}};
    static const int line[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
    char pc = p->sq[s];
    int f = s % 8, r = s / 8, n = 0;

#define ADD(df, dr) do { int nf = f + (df), nr = r + (dr); \
        if (nf >= 0 && nf < 8 && nr >= 0 && nr < 8) out[n++] = nr * 8 + nf; } while (0)
#define SLIDE(dirs) for (int d = 0; d < 4; d++) \
        for (int nf = f + dirs[d][0], nr = r + dirs[d][1]; nf >= 0 && nf < 8 && nr >= 0 && nr < 8; \
             nf += dirs[d][0], nr += dirs[d][1]) { out[n++] = nr * 8 + nf; if (p->sq[nr * 8 + nf] != '.') break; }

    switch (pc) {
    case 'P': ADD(-1, 1); ADD(1, 1); break;
    case 'p': ADD(-1, -1); ADD(1, -1); break;
    case 'N': case 'n': for (int i = 0; i < 8; i++) ADD(knight[i][0], knight[i][1]); break;
    case 'K': case 'k': for (int i = 0; i < 8; i++) ADD(king[i][0], king[i][1]); break;
    case 'B': case 'b': SLIDE(diag); break;
    case 'R': case 'r': SLIDE(line); break;
    case 'Q': case 'q': SLIDE(diag); SLIDE(line); break;
    }
#undef ADD
#undef SLIDE
    return n;
}

/* Squares of pieces of the given color that attack target. Returns count. */
static int attackers_of(const Pos *p, int target, int white, int out[])
{
    int n = 0, a[32];
    for (int s = 0; s < 64; s++) {
        if (p->sq[s] == '.' || is_white(p->sq[s]) != white) continue;
        int k = attacks_from(p, s, a);
        for (int i = 0; i < k; i++)
            if (a[i] == target) { out[n++] = s; break; }
    }
    return n;
}

static int king_sq(const Pos *p, int white)
{
    for (int s = 0; s < 64; s++)
        if (p->sq[s] == (white ? 'K' : 'k')) return s;
    return -1;
}

static int attacked(const Pos *p, int s, int by_white) { int a[16]; return attackers_of(p, s, by_white, a) > 0; }
static int sgn(int x) { return (x > 0) - (x < 0); }
static int attacks_sq(const Pos *p, int from, int to)
{
    int a[32], n = attacks_from(p, from, a);
    for (int i = 0; i < n; i++) if (a[i] == to) return 1;
    return 0;
}

/* Does a piece slide along direction (df, dr)? */
static int slides_along(char pc, int df, int dr)
{
    char c = (char)tolower((unsigned char)pc);
    return c == 'q' || (c == 'r' && (!df || !dr)) || (c == 'b' && df && dr);
}

/* If the piece on s is pinned to its own king, return the pinner's square, else -1. */
static int pinned_by(const Pos *p, int s)
{
    char pc = p->sq[s];
    if (pc == '.' || tolower((unsigned char)pc) == 'k') return -1;
    int white = is_white(pc), k = king_sq(p, white);
    int fd = s % 8 - k % 8, rd = s / 8 - k / 8;
    if (fd && rd && abs(fd) != abs(rd)) return -1;
    int df = sgn(fd), dr = sgn(rd), f = k % 8 + df, r = k / 8 + dr;
    for (; r * 8 + f != s; f += df, r += dr)
        if (p->sq[r * 8 + f] != '.') return -1;
    for (f += df, r += dr; f >= 0 && f < 8 && r >= 0 && r < 8; f += df, r += dr) {
        char t = p->sq[r * 8 + f];
        if (t == '.') continue;
        return is_white(t) != white && slides_along(t, df, dr) ? r * 8 + f : -1;
    }
    return -1;
}

/* Pieces of the given color lined up behind a direct attacker of target (batteries). */
static int xrays_of(const Pos *p, int target, int white, int out[])
{
    static const int dirs[8][2] = {{1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1}};
    int n = 0;
    for (int d = 0; d < 8; d++) {
        int df = dirs[d][0], dr = dirs[d][1], front = 1;
        for (int f = target % 8 + df, r = target / 8 + dr; f >= 0 && f < 8 && r >= 0 && r < 8; f += df, r += dr) {
            int s = r * 8 + f;
            char t = p->sq[s];
            if (t == '.') continue;
            if (is_white(t) != white) break;
            if (front) { if (!attacks_sq(p, s, target)) break; front = 0; continue; }
            if (!slides_along(t, df, dr)) break;
            out[n++] = s;
        }
    }
    return n;
}

typedef struct { int from, to; char promo; } Move;  /* promo: 0 or q r b n */

static void move_uci(Move m, char out[6])
{
    sq_name(m.from, out);
    sq_name(m.to, out + 2);
    out[4] = m.promo;
    out[5] = 0;
}

static Pos make_move(const Pos *p, Move m)
{
    Pos q = *p;
    char pc = p->sq[m.from], lc = (char)tolower((unsigned char)pc);
    int white = is_white(pc), capture = p->sq[m.to] != '.';
    q.sq[m.to] = m.promo ? (white ? (char)toupper((unsigned char)m.promo) : m.promo) : pc;
    q.sq[m.from] = '.';
    if (lc == 'p' && m.to == p->ep && m.from % 8 != m.to % 8) {
        q.sq[m.to + (white ? -8 : 8)] = '.';
        capture = 1;
    }
    if (lc == 'k' && abs(m.to - m.from) == 2) {  /* castling: bring the rook over */
        int rf = m.to > m.from ? m.from + 3 : m.from - 4, rt = (m.from + m.to) / 2;
        q.sq[rt] = q.sq[rf];
        q.sq[rf] = '.';
    }
    char keep[5];
    int k = 0;
    for (const char *c = p->castling; *c; c++) {
        if (*c == '-') continue;
        int ks = isupper((unsigned char)*c) ? 4 : 60, rs = ks + (tolower((unsigned char)*c) == 'k' ? 3 : -4);
        if (m.from != ks && m.from != rs && m.to != rs) keep[k++] = *c;
    }
    keep[k] = 0;
    strcpy(q.castling, k ? keep : "-");
    q.ep = -1;
    if (lc == 'p' && abs(m.to - m.from) == 16) {  /* record ep only if an enemy pawn can take */
        char opp = white ? 'p' : 'P';
        int tf = m.to % 8;
        if ((tf > 0 && q.sq[m.to - 1] == opp) || (tf < 7 && q.sq[m.to + 1] == opp))
            q.ep = (m.from + m.to) / 2;
    }
    q.halfmove = lc == 'p' || capture ? 0 : p->halfmove + 1;
    q.fullmove += !white;
    q.side = white ? 'b' : 'w';
    return q;
}

/* All legal moves for the side to move. Returns count. */
static int gen_legal(const Pos *p, Move out[])
{
    int white = p->side == 'w', nc = 0, n = 0, a[32];
    Move cand[256];
/* shortcut: moves past 256 are dropped, only impossible FENs (dozens of queens) have that many */
#define PUSH(f, t, pr) do { if (nc < 256) cand[nc++] = (Move){(f), (t), (pr)}; } while (0)
    for (int s = 0; s < 64; s++) {
        char pc = p->sq[s];
        if (pc == '.' || is_white(pc) != white) continue;
        int k = attacks_from(p, s, a);
        if (tolower((unsigned char)pc) == 'p') {
            int dir = white ? 8 : -8, tg[4], nt = 0;
            if (p->sq[s + dir] == '.') {
                tg[nt++] = s + dir;
                if (s / 8 == (white ? 1 : 6) && p->sq[s + 2 * dir] == '.') tg[nt++] = s + 2 * dir;
            }
            for (int i = 0; i < k; i++) {
                char t = p->sq[a[i]];
                if ((t != '.' && is_white(t) != white) || a[i] == p->ep) tg[nt++] = a[i];
            }
            for (int i = 0; i < nt; i++) {
                if (tg[i] / 8 == 0 || tg[i] / 8 == 7)
                    for (const char *pr = "qrbn"; *pr; pr++) PUSH(s, tg[i], *pr);
                else
                    PUSH(s, tg[i], 0);
            }
        } else {
            for (int i = 0; i < k; i++) {
                char t = p->sq[a[i]];
                if (t == '.' || is_white(t) != white) PUSH(s, a[i], 0);
            }
        }
    }
    /* shortcut: standard castling only (king e1/e8, rooks in the corners), add Chess960 if we accept it */
    int ks = white ? 4 : 60;
    if (p->sq[ks] == (white ? 'K' : 'k') && !attacked(p, ks, !white)) {
        for (int side = 0; side < 2; side++) {
            if (!strchr(p->castling, (white ? "KQ" : "kq")[side])) continue;
            int dir = side ? -1 : 1, rs = side ? ks - 4 : ks + 3, ok = p->sq[rs] == (white ? 'R' : 'r');
            for (int x = ks + dir; ok && x != rs; x += dir) ok = p->sq[x] == '.';
            if (ok && !attacked(p, ks + dir, !white)) PUSH(ks, ks + 2 * dir, 0);
        }
    }
#undef PUSH
    for (int i = 0; i < nc; i++) {
        Pos q = make_move(p, cand[i]);
        if (!attacked(&q, king_sq(&q, white), !white)) out[n++] = cand[i];
    }
    return n;
}

static long perft(const Pos *p, int depth)
{
    Move m[256];
    int n = gen_legal(p, m);
    if (depth <= 1) return depth == 1 ? n : 1;
    long total = 0;
    for (int i = 0; i < n; i++) { Pos q = make_move(p, m[i]); total += perft(&q, depth - 1); }
    return total;
}

static void print_fen(const Pos *p)
{
    char nm[3];
    for (int r = 7; r >= 0; r--) {
        int run = 0;
        for (int f = 0; f < 8; f++) {
            char c = p->sq[r * 8 + f];
            if (c == '.') { run++; continue; }
            if (run) putchar('0' + run), run = 0;
            putchar(c);
        }
        if (run) putchar('0' + run);
        if (r) putchar('/');
    }
    if (p->ep >= 0) sq_name(p->ep, nm); else strcpy(nm, "-");
    printf(" %c %s %s %d %d\n", p->side, p->castling, nm, p->halfmove, p->fullmove);
}

/* "white knight on f3, black pawn on e5" (or "none") */
static void print_pieces_at(const Pos *p, const int *sqs, int n)
{
    char nm[3];
    if (!n) { printf("none"); return; }
    for (int i = 0; i < n; i++) {
        sq_name(sqs[i], nm);
        printf("%s%s %s on %s", i ? ", " : "", color_name(is_white(p->sq[sqs[i]])),
               piece_name(p->sq[sqs[i]]), nm);
    }
}

static void describe(const Pos *p)
{
    char nm[3];
    int white_to_move = p->side == 'w';
    printf("Move %d, %s to move.\n", p->fullmove, white_to_move ? "White" : "Black");

    int chk[16], nchk = attackers_of(p, king_sq(p, white_to_move), !white_to_move, chk);
    if (nchk) {
        printf("%s is in check from: ", white_to_move ? "White" : "Black");
        print_pieces_at(p, chk, nchk);
        printf(".\n");
    }
    Move mv[256];
    int nmv = gen_legal(p, mv);
    if (!nmv) printf(nchk ? "Checkmate. %s wins.\n" : "Stalemate. The game is a draw.\n", white_to_move ? "Black" : "White");
    else printf("Legal moves available: %d.\n", nmv);
    for (int s = 0; s < 64; s++) {
        int by = pinned_by(p, s);
        if (by < 0) continue;
        printf("Pinned: "); print_pieces_at(p, &s, 1);
        printf(" is pinned to its king by "); print_pieces_at(p, &by, 1); printf(".\n");
    }

    const char *c = p->castling;
    printf("Castling rights: White %s, Black %s.\n",
           strchr(c, 'K') && strchr(c, 'Q') ? "both sides" : strchr(c, 'K') ? "kingside only" :
           strchr(c, 'Q') ? "queenside only" : "none",
           strchr(c, 'k') && strchr(c, 'q') ? "both sides" : strchr(c, 'k') ? "kingside only" :
           strchr(c, 'q') ? "queenside only" : "none");
    if (p->ep >= 0) { sq_name(p->ep, nm); printf("En passant capture possible on %s.\n", nm); }
    else printf("En passant: none.\n");
    printf("Halfmove clock (50-move rule): %d.\n\n", p->halfmove);

    printf("Position by rank:\n");
    for (int r = 7; r >= 0; r--) {
        int any = 0;
        printf("Rank %d: ", r + 1);
        for (int f = 0; f < 8; f++) {
            int s = r * 8 + f;
            if (p->sq[s] == '.') continue;
            sq_name(s, nm);
            printf("%s%s %s %s", any++ ? ", " : "", nm, color_name(is_white(p->sq[s])), piece_name(p->sq[s]));
        }
        printf("%s\n", any ? "" : "empty");
    }
    printf("\n");

    static const char order[] = "kqrbnp";
    int total[2] = {0, 0};
    for (int w = 1; w >= 0; w--) {
        printf("%s pieces:\n", w ? "White" : "Black");
        for (const char *o = order; *o; o++) {
            char pc = w ? (char)toupper(*o) : *o;
            int cnt = 0;
            for (int s = 0; s < 64; s++) cnt += p->sq[s] == pc;
            if (!cnt) continue;
            printf("  %d %s%s:", cnt, piece_name(pc), cnt > 1 ? "s" : "");
            for (int s = 0; s < 64; s++)
                if (p->sq[s] == pc) { sq_name(s, nm); printf(" %s", nm); }
            printf("\n");
            total[w] += cnt * piece_value(pc);
        }
    }
    int diff = total[1] - total[0];
    printf("\nMaterial (P=1 N=3 B=3 R=5 Q=9): White %d, Black %d, ", total[1], total[0]);
    if (diff) printf("%s is up %d.\n", diff > 0 ? "White" : "Black", abs(diff));
    else printf("even.\n");
}

static void info(const Pos *p, int s)
{
    char nm[3], pc = p->sq[s];
    int a[32], att[32], def[32], na, nw, nb;
    sq_name(s, nm);

    if (pc == '.') {
        printf("%s is empty.\n", nm);
        nw = attackers_of(p, s, 1, att);
        nb = attackers_of(p, s, 0, def);
        printf("Controlled by white: "); print_pieces_at(p, att, nw); printf(".\n");
        printf("Controlled by black: "); print_pieces_at(p, def, nb); printf(".\n");
        nw = xrays_of(p, s, 1, att);
        nb = xrays_of(p, s, 0, def);
        printf("X-ray control by white (lined up behind): "); print_pieces_at(p, att, nw); printf(".\n");
        printf("X-ray control by black (lined up behind): "); print_pieces_at(p, def, nb); printf(".\n");
        return;
    }

    int white = is_white(pc);
    printf("%s: %s %s.\n", nm, color_name(white), piece_name(pc));

    int empty[32], ne = 0, hits[32] = {0}, nh = 0, guards[32] = {0}, ng = 0;
    na = attacks_from(p, s, a);
    for (int i = 0; i < na; i++) {
        char t = p->sq[a[i]];
        if (t == '.') empty[ne++] = a[i];
        else if (is_white(t) != white) hits[nh++] = a[i];
        else guards[ng++] = a[i];
    }
    printf("Attacks: "); print_pieces_at(p, hits, nh); printf(".\n");
    printf("Defends: "); print_pieces_at(p, guards, ng); printf(".\n");
    printf("Controls empty squares:");
    for (int i = 0; i < ne; i++) { sq_name(empty[i], nm); printf(" %s", nm); }
    printf("%s\n", ne ? "." : " none.");

    nb = attackers_of(p, s, !white, att);
    nw = attackers_of(p, s, white, def);
    printf("Attacked by: "); print_pieces_at(p, att, nb); printf(".\n");
    printf("Defended by: "); print_pieces_at(p, def, nw); printf(".\n");
    nb = xrays_of(p, s, !white, att);
    nw = xrays_of(p, s, white, def);
    printf("X-ray attackers (lined up behind): "); print_pieces_at(p, att, nb); printf(".\n");
    printf("X-ray defenders (lined up behind): "); print_pieces_at(p, def, nw); printf(".\n");
    /* shortcut: x-rays through enemy pieces (skewers, discovered attacks) are not listed, add if the LLM misses them */
    int by = pinned_by(p, s);
    if (by >= 0) { printf("Pinned to its king by "); print_pieces_at(p, &by, 1); printf(".\n"); }

    Move mv[256];
    char u[6];
    int n = gen_legal(p, mv), any = 0;
    printf("Legal moves:");
    for (int i = 0; i < n; i++)
        if (mv[i].from == s) { move_uci(mv[i], u); printf(" %s", u); any = 1; }
    printf("%s\n", any ? "." : white == (p->side == 'w') ? " none." : " none (not this side's turn).");
}

static void list_moves(const Pos *p)
{
    Move mv[256];
    char u[6];
    int n = gen_legal(p, mv);
    printf("Legal moves for %s (%d):\n", p->side == 'w' ? "White" : "Black", n);
    if (!n) printf("  none: %s.\n", attacked(p, king_sq(p, p->side == 'w'), p->side != 'w') ? "checkmate" : "stalemate");
    for (int s = 0; s < 64; s++) {
        int any = 0;
        for (int i = 0; i < n; i++) {
            if (mv[i].from != s) continue;
            if (!any++) { printf("  "); print_pieces_at(p, &s, 1); printf(":"); }
            move_uci(mv[i], u);
            printf(" %s", u);
        }
        if (any) printf("\n");
    }
}

/* ---- scan: material tactics one reply deep (static exchanges, not a search engine) ---- */

/* Material a move takes at once, counting a promotion's gain. */
static int taken(const Pos *p, Move m)
{
    int v = piece_value(p->sq[m.to]);
    if (tolower((unsigned char)p->sq[m.from]) == 'p' && m.to == p->ep) v = 1;
    return v + (m.promo ? piece_value(m.promo) - 1 : 0);
}

/* What a move nets once both sides finish capturing on its target square, cheapest piece first.
 * Uses legal moves, so pinned pieces do not recapture. */
static int exchange(const Pos *p, Move m)
{
    Pos q = make_move(p, m);
    Move mv[256];
    int n = gen_legal(&q, mv), best = -1, low = 1000;
    for (int i = 0; i < n; i++) {
        if (mv[i].to != m.to) continue;
        char pc = q.sq[mv[i].from];
        int v = tolower((unsigned char)pc) == 'k' ? 100 : piece_value(pc);
        if (v < low) low = v, best = i;
    }
    int reply = best < 0 ? 0 : exchange(&q, mv[best]);
    return taken(p, m) - (reply > 0 ? reply : 0);
}

static int in_check(const Pos *p) { return attacked(p, king_sq(p, p->side == 'w'), p->side != 'w'); }

static int is_mate(const Pos *p, Move m)
{
    Move mv[256];
    Pos q = make_move(p, m);
    return in_check(&q) && !gen_legal(&q, mv);
}

/* The same position with the other side to move: "what if I passed?" Only valid when not in check. */
static Pos pass(const Pos *p)
{
    Pos q = *p;
    q.side = p->side == 'w' ? 'b' : 'w';
    q.ep = -1;
    return q;
}

/* Best exchange for the side to move on each target square (0 = nothing to win there). */
static void targets(const Pos *p, int won[64], Move by[64])
{
    Move mv[256];
    int n = gen_legal(p, mv);
    memset(won, 0, 64 * sizeof *won);
    for (int i = 0; i < n; i++) {
        if (!taken(p, mv[i])) continue;
        int g = exchange(p, mv[i]);
        if (g > won[mv[i].to]) won[mv[i].to] = g, by[mv[i].to] = mv[i];
    }
}

typedef struct { Move m; int net, rank; char why[256]; } Scan;

static void scan_move(const Pos *p, const int had[64], Scan *s)
{
    Pos q = make_move(p, s->m);
    Move mv[256], by[64];
    int n = gen_legal(&q, mv), check = in_check(&q), won[64], worst = 0, at = -1;
    size_t len = 0;
    char u[6], nm[3];
    s->why[0] = 0;
#define WHY(...) (len += (size_t)snprintf(s->why + len, sizeof s->why - len, __VA_ARGS__))
    s->net = s->rank = taken(p, s->m);
    if (p->sq[s->m.to] != '.') WHY(", takes %s", piece_name(p->sq[s->m.to]));
    else if (tolower((unsigned char)p->sq[s->m.from]) == 'p' && s->m.to == p->ep) WHY(", takes pawn en passant");
    if (!n) {
        WHY(check ? ", checkmate" : ", stalemate (draw)");
        s->rank = check ? 1000 : -500;
        return;
    }
    if (check) WHY(", check");
    for (int i = 0; i < n; i++)
        if (is_mate(&q, mv[i])) {
            move_uci(mv[i], u);
            WHY(", ALLOWS MATE by %s", u);
            s->net = 0;
            s->rank = -1000;
            return;
        }
    targets(&q, won, by);
    for (int i = 0; i < 64; i++) if (won[i] > worst) worst = won[i], at = i;
    if (at >= 0) { move_uci(by[at], u); WHY(", best capture against it %s", u); }
    s->net = s->rank -= worst;
    if (check) return;
    Pos again = pass(&q);
    targets(&again, won, by);
    for (int i = 0, any = 0; i < 64; i++)  /* even 64 squares fit in why[] */
        if (won[i] && !had[i]) { sq_name(i, nm); WHY("%s %s", any++ ? "" : ", new threat on", nm); }
#undef WHY
}

static void scan(const Pos *p)
{
    static Scan s[256];
    Move mv[256], by[64];
    int n = gen_legal(p, mv), won[64], had[64], any = 0;
    const char *us = p->side == 'w' ? "White" : "Black";
    char u[6];
    if (!n) { printf("%s has no legal moves: %s.\n", us, in_check(p) ? "checkmate" : "stalemate"); return; }
    if (!in_check(p)) {
        Pos q = pass(p);
        Move om[256];
        int k = gen_legal(&q, om);
        targets(&q, won, by);
        printf("Threats against %s if nothing is done:", us);
        for (int i = 0; i < k; i++)
            if (is_mate(&q, om[i])) { move_uci(om[i], u); printf("%s %s is checkmate", any++ ? "," : "", u); }
        for (int i = 0; i < 64; i++)
            if (won[i]) { move_uci(by[i], u); printf("%s %s wins %d", any++ ? "," : "", u, won[i]); }
        printf("%s.\n", any ? "" : " none");
    }
    targets(p, had, by);
    for (int i = 0; i < n; i++) { s[i].m = mv[i]; scan_move(p, had, &s[i]); }
    printf("%s's legal moves by net material after the opponent's best capture, best first:\n", us);
    for (int left = n; left; ) {  /* moves with the same result share a line */
        int b = -1;
        for (int i = 0; i < n; i++) if (s[i].m.from >= 0 && (b < 0 || s[i].rank > s[b].rank)) b = i;
        Scan top = s[b];
        if (top.rank == -1000) printf("  lost:"); else printf("  %+d:", top.net);
        for (int i = b; i < n; i++) {
            if (s[i].m.from < 0 || s[i].rank != top.rank || s[i].net != top.net || strcmp(s[i].why, top.why)) continue;
            move_uci(s[i].m, u);
            printf(" %s", u);
            s[i].m.from = -1;
            left--;
        }
        printf("%s\n", top.why);
    }
}

/* Parse a UCI move from outside and accept it only if it is legal here. */
static int parse_legal_uci(const Pos *p, const char *uci, Move *out)
{
    size_t len = strlen(uci);
    if (len != 4 && len != 5) return 0;
    char a[3] = {uci[0], uci[1], 0}, b[3] = {uci[2], uci[3], 0};
    int from = parse_sq(a), to = parse_sq(b);
    char promo = len == 5 ? uci[4] : 0;
    if (from < 0 || to < 0 || (len == 5 && !strchr("qrbn", promo))) return 0;
    /* Lichess may send castling as king-takes-own-rook (e1h1); map it to e1g1 */
    char k = p->sq[from], r = p->sq[to];
    if (tolower((unsigned char)k) == 'k' && tolower((unsigned char)r) == 'r' && is_white(k) == is_white(r)
        && from / 8 == to / 8 && !promo)
        to = from + (to > from ? 2 : -2);
    Move mv[256];
    int n = gen_legal(p, mv);
    for (int i = 0; i < n; i++)
        if (mv[i].from == from && mv[i].to == to && mv[i].promo == promo) { *out = mv[i]; return 1; }
    return 0;
}

static int usage(void)
{
    fprintf(stderr, "usage: board \"<FEN>\"\n       board info \"<FEN>\" <square>\n"
                    "       board moves \"<FEN>\"\n       board play \"<FEN>\" <uci> [<uci>...]\n"
                    "       board scan \"<FEN>\" [<uci>...]\n"
                    "       board perft \"<FEN>\" <depth>\n");
    return 2;
}

int main(int argc, char **argv)
{
    Pos p;
    const char *err;
    if (argc == 2) {
        if ((err = parse_fen(argv[1], &p))) { fprintf(stderr, "board: invalid FEN: %s\n", err); return 1; }
        describe(&p);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "info")) {
        if ((err = parse_fen(argv[2], &p))) { fprintf(stderr, "board: invalid FEN: %s\n", err); return 1; }
        int s = parse_sq(argv[3]);
        if (s < 0) { fprintf(stderr, "board: bad square '%s' (use a1..h8)\n", argv[3]); return 1; }
        info(&p, s);
        return 0;
    }
    if (argc < 3 || (strcmp(argv[1], "moves") && strcmp(argv[1], "play") && strcmp(argv[1], "scan")
                     && strcmp(argv[1], "perft")))
        return usage();
    if ((err = parse_fen(argv[2], &p))) { fprintf(stderr, "board: invalid FEN: %s\n", err); return 1; }
    if (!strcmp(argv[1], "moves")) {
        if (argc != 3) return usage();
        list_moves(&p);
    } else if (!strcmp(argv[1], "perft")) {
        int d = argc == 4 ? atoi(argv[3]) : 0;
        if (d < 1 || d > 6) { fprintf(stderr, "board: perft depth must be 1..6\n"); return 1; }
        printf("%ld\n", perft(&p, d));
    } else {
        int scanning = !strcmp(argv[1], "scan");
        if (argc < 4 && !scanning) return usage();
        for (int i = 3; i < argc; i++) {
            Move m;
            if (!parse_legal_uci(&p, argv[i], &m)) {
                fprintf(stderr, "board: illegal move '%s' (move %d of the list)\n", argv[i], i - 2);
                return 1;
            }
            p = make_move(&p, m);
        }
        if (scanning) scan(&p); else print_fen(&p);
    }
    return 0;
}
