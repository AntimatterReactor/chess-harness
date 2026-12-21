/* board: describe a chess position from FEN, in plain text for an LLM.
 *
 *   board "<FEN>"              describe the whole position
 *   board info "<FEN>" <sq>    what the piece on <sq> attacks/defends,
 *                              and what attacks/defends that square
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
        if (strspn(castling, "KQkq") != strlen(castling)) return "bad castling field";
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
    /* shortcut: no pins or x-rays (a rook behind a rook is not counted); add with move generation */
}

static int usage(void)
{
    fprintf(stderr, "usage: board \"<FEN>\"\n       board info \"<FEN>\" <square>\n");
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
    return usage();
}
