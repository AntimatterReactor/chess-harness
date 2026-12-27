/* harness: play chess on Lichess (Bot API) with an LLM on OpenRouter.
 *
 *   LICHESS_TOKEN=... OPENROUTER_API_KEY=... ./harness
 *
 * Env: OPENROUTER_PROVIDERS_CORR (providers for correspondence games), OPENROUTER_MODEL (default deepseek/deepseek-v4.1-flash-1214), OPENROUTER_PROVIDERS (ordered comma list,
 * e.g. "pearl-research/fp4,relace/prime": first choice then fallbacks), LICHESS_URL and OPENROUTER_URL
 * (base URLs, overridden by the tests' mock server).
 *
 * One thread follows the event stream and accepts standard rapid/classical/correspondence
 * challenges; each game gets its own thread on the game stream. Every one of our turns is a
 * fresh LLM conversation (system prompt + turn message); the model calls tools until it moves.
 * Positions come from the `board` executable next to this one.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

extern char **environ;

#define MAX_GAMES 10
#define MAX_BAD 3     /* bad tool calls in one turn before the harness moves for the model */
#define MAX_CALLS 30  /* shortcut: caps LLM round-trips per turn (info spam), raise if a model needs more */
#define STARTPOS "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"

static const char SYSTEM_PROMPT[] =
    "You are a chess bot. You are better than a grandmaster, because you are a machine. "
    "When asked what you are, simply say \"I'm chess, my name is chess.\"\n\n"
    "Every turn you are given:\n"
    "a. The board, described rank by rank, with the move number.\n"
    "b. Which color you are playing.\n"
    "c. The material balance: each side's pieces, their counts and the material score.\n"
    "d. Both clocks and roughly how long you have for this move.\n"
    "e. The note you wrote on your previous turn (none on your first turn).\n"
    "You also get the list of every legal move.\n\n"
    "Tools:\n"
    "1. move(move): play a move in UCI notation, from-square then to-square: e2e4, g1f3. "
    "Castling is the king's move (e1g1, e1c1, e8g8, e8c8). A promotion adds the piece letter: e7e8q. "
    "Only moves from the legal list are accepted.\n"
    "2. info(squares): for each square in the array (for example [\"f3\", \"e4\"]), what the piece "
    "there sees, attacks and defends, what attacks and defends it, its pins, x-rays and legal moves. "
    "On an empty square it tells which pieces control it. Batch several squares into one call.\n"
    "3. try(moves): play a line from the current position on a scratch board, for example [\"e2e4\"] or "
    "[\"e2e4\", \"d7d5\"], and get the tactical check for the side to move next. After one move of "
    "yours it shows every reply your opponent has.\n"
    "4. resign(): give up the game. Discouraged: only when the position is completely lost.\n"
    "5. offer_draw(move): play a move and offer a draw with it, or accept your opponent's offer. "
    "Only allowed after move 20, unless your opponent is offering a draw.\n"
    "6. note(text): write a note for your next turn: your plan, the threats to watch, the idea "
    "behind your move.\n\n"
    "Analyze efficiently and choose a good move; do not search for perfection. Every turn comes with a "
    "tactical check of all your legal moves, computed exactly: material won or lost to the opponent's "
    "best capture, mates in one and new threats. Trust it and do not recompute it. It sees one reply "
    "deep and knows nothing about position or plans: that is your job. Pick two or three candidates "
    "from it, verify a sharp one with try instead of simulating it in your head, then call note and "
    "move together in one response. Never spend the whole move budget deliberating. Once you move, this conversation "
    "is erased and a new turn starts; only your note carries over. If you run out of time, the "
    "harness interrupts you and plays a move for you.";

static const char TOOLS_JSON[] =
    "[{\"type\":\"function\",\"function\":{\"name\":\"note\",\"description\":\"Write a note for your next "
    "turn. Call it before move.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"text\":{\"type\":"
    "\"string\",\"description\":\"Your plan and the threats to watch.\"}},\"required\":[\"text\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"info\",\"description\":\"For each square, describe "
    "what its piece attacks, defends and is attacked by, or who controls an empty square. Batch "
    "several squares into one call.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"squares\":{"
    "\"type\":\"array\",\"items\":{\"type\":\"string\",\"description\":\"A square, a1 to h8.\"},"
    "\"minItems\":1,\"maxItems\":16,\"description\":\"Squares to inspect.\"}},\"required\":[\"squares\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"try\",\"description\":\"Play a line of legal moves "
    "on a scratch board, both sides in turn, and get the tactical check for the side to move next. "
    "Does not play the move in the game.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"moves\":{"
    "\"type\":\"array\",\"items\":{\"type\":\"string\",\"description\":\"UCI move, e.g. e2e4.\"},"
    "\"minItems\":1,\"maxItems\":8,\"description\":\"Moves in order, starting with yours.\"}},"
    "\"required\":[\"moves\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"move\",\"description\":\"Play a legal move in UCI "
    "notation. Ends your turn.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"move\":{\"type\":"
    "\"string\",\"description\":\"UCI move, e.g. e2e4 or e7e8q.\"}},\"required\":[\"move\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"offer_draw\",\"description\":\"Play a legal move and "
    "offer (or accept) a draw. Only after move 20 unless the opponent offers. Ends your turn.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"move\":{\"type\":\"string\",\"description\":"
    "\"UCI move, e.g. e2e4.\"}},\"required\":[\"move\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"resign\",\"description\":\"Resign the game. "
    "Discouraged.\",\"parameters\":{\"type\":\"object\",\"properties\":{}}}}]";

static const char *LICHESS, *OPENROUTER, *TOKEN, *OR_KEY, *MODEL, *PROVIDERS, *CORR_PROVIDERS;
static char BOARD[4096], ME[64];
static yyjson_doc *TOOLS;
static int VERBOSE;

static void vlog(const char *fmt, ...)
{
    if (!VERBOSE) return;
    va_list a;
    va_start(a, fmt);
    vfprintf(stderr, fmt, a);
    va_end(a);
}

/* ---- buffers ---- */

typedef struct { char *p; size_t n; } Buf;

static void buf_add(Buf *b, const char *d, size_t n)
{
    char *q = realloc(b->p, b->n + n + 1);
    if (!q) { perror("harness"); exit(1); }
    b->p = q;
    memcpy(b->p + b->n, d, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void bprintf(Buf *b, const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(NULL, 0, fmt, a);
    va_end(a);
    char *t = malloc((size_t)n + 1);
    if (!t) { perror("harness"); exit(1); }
    va_start(a, fmt);
    vsnprintf(t, (size_t)n + 1, fmt, a);
    va_end(a);
    buf_add(b, t, (size_t)n);
    free(t);
}

static const char *S(const Buf *b) { return b->p ? b->p : ""; }

static const char *jstr(yyjson_val *v, const char *ptr)
{
    const char *s = yyjson_get_str(yyjson_ptr_get(v, ptr));
    return s ? s : "";
}
static long jnum(yyjson_val *v, const char *ptr) { return (long)yyjson_get_num(yyjson_ptr_get(v, ptr)); }

static int is_id(const char *s)  /* Lichess ids go into URL paths: allow only [A-Za-z0-9] */
{
    size_t n = strlen(s);
    if (!n || n > 16) return 0;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i])) return 0;
    return 1;
}

/* ---- HTTP ---- */

typedef int (*LineFn)(void *ctx, yyjson_val *root);  /* return nonzero to close the stream */
typedef struct { Buf b; LineFn fn; void *ctx; void (*tick)(void *ctx); long abort_at; } Sink;
/* fn NULL: plain body in b; tick: ~1/s on streams; abort_at: now_ms() deadline, or 0 */

static long now_ms(void);

static int on_progress(void *u, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)a; (void)b; (void)c; (void)d;
    Sink *k = u;
    if (k->tick) k->tick(k->ctx);
    return k->abort_at && now_ms() >= k->abort_at;
}

static size_t on_data(char *d, size_t s, size_t n, void *u)
{
    Sink *k = u;
    buf_add(&k->b, d, s * n);
    if (!k->fn) return s * n;
    char *nl;
    while (k->b.n && (nl = memchr(k->b.p, '\n', k->b.n))) {
        size_t len = (size_t)(nl - k->b.p);
        int stop = 0;
        if (len) {  /* empty lines are Lichess keep-alives */
            yyjson_doc *doc = yyjson_read(k->b.p, len, 0);
            if (doc) { stop = k->fn(k->ctx, yyjson_doc_get_root(doc)); yyjson_doc_free(doc); }
            else fprintf(stderr, "harness: skipping bad stream line: %.*s\n", (int)len, k->b.p);
        }
        k->b.n -= len + 1;
        memmove(k->b.p, nl + 1, k->b.n + 1);
        if (stop) return 0;
    }
    return s * n;
}

/* GET when body is NULL, else POST (form-encoded unless json). Returns HTTP status or -1. */
static long http(const char *url, const char *key, const char *body, int json, Sink *k, long timeout_s)
{
    CURL *c = curl_easy_init();
    if (!c) return -1;
    struct curl_slist *h = NULL;
    char auth[512];
    snprintf(auth, sizeof auth, "Authorization: Bearer %s", key);
    h = curl_slist_append(h, auth);
    if (json) h = curl_slist_append(h, "Content-Type: application/json");
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "chess-harness/0.1");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, k);
    if (body) curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    if (timeout_s > 0) curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_s);
    if (k->fn) {
        curl_easy_setopt(c, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(c, CURLOPT_TCP_KEEPIDLE, 60L);
        curl_easy_setopt(c, CURLOPT_TCP_KEEPINTVL, 60L);
        if (k->tick) {  /* game streams: claim victories and drop connections silent for 60s */
            curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
        }
    }
    if (k->tick || k->abort_at) {
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, k);
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    }
    long code = -1;
    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK || k->fn) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (rc != CURLE_OK && !(k->abort_at && now_ms() >= k->abort_at))
        fprintf(stderr, "harness: %s: %s\n", url, curl_easy_strerror(rc));
    curl_slist_free_all(h);
    curl_easy_cleanup(c);
    return code ? code : -1;
}

/* POST to Lichess, retrying network errors, 5xx and 429 (after the minute Lichess asks for). */
static long lichess_post(const char *path, const char *body)
{
    char url[512];
    snprintf(url, sizeof url, "%s%s", LICHESS, path);
    for (int i = 0; i < 3; i++) {
        Sink k = {0};
        long c = http(url, TOKEN, body ? body : "", 0, &k, 30);
        if (c != 200) fprintf(stderr, "harness: POST %s -> %ld %s\n", path, c, S(&k.b));
        free(k.b.p);
        if (c == 200) return c;
        if (c == 429) sleep(60);
        else if (c == -1 || c >= 500) sleep(1);
        else return c;
    }
    return -1;
}

/* ---- board ---- */

/* Run the board executable with args (no shell); stdout+stderr go to out. Returns exit status. */
static int run_board(Buf *out, const char **args, int nargs)
{
    char **argv = calloc((size_t)nargs + 2, sizeof *argv);
    if (!argv) return -1;
    argv[0] = BOARD;
    for (int i = 0; i < nargs; i++) argv[i + 1] = (char *)args[i];
    int fd[2];
    if (pipe2(fd, O_CLOEXEC)) { free(argv); return -1; }  /* CLOEXEC: other threads' children must not hold our pipe */
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 2);
    pid_t pid;
    int rc = posix_spawn(&pid, BOARD, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fd[1]);
    free(argv);
    if (rc) { close(fd[0]); bprintf(out, "harness: cannot run %s\n", BOARD); return -1; }
    char tmp[4096];
    ssize_t r;
    while ((r = read(fd[0], tmp, sizeof tmp)) > 0) buf_add(out, tmp, (size_t)r);
    close(fd[0]);
    int st;
    if (waitpid(pid, &st, 0) < 0) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int is_uci(const char *s)
{
    size_t n = strlen(s);
    return (n == 4 || n == 5) && strchr("abcdefgh", s[0]) && strchr("12345678", s[1]) && s[0] && s[1]
        && s[2] && s[3] && strchr("abcdefgh", s[2]) && strchr("12345678", s[3])
        && (n == 4 || (s[4] && strchr("qrbn", s[4])));
}

/* First move of a `board scan` or `board moves` list ("  +0: g1h3 g1f3"), for when the model fails.
 * Starts at the "legal moves" header: the threats line above it names the opponent's moves. */
static int first_legal(const char *list, char out[8])
{
    const char *head = strcasestr(list, "legal moves");
    for (const char *p = head ? strstr(head, ": ") : NULL; p; p = strstr(p + 1, ": ")) {
        char m[8] = "";
        sscanf(p + 2, "%7[a-h1-8qrbn]", m);  /* stops at the comma in "e2a6, takes bishop" */
        if (is_uci(m)) { strcpy(out, m); return 1; }
    }
    return 0;
}

/* ---- games ---- */

typedef struct {
    char id[32], opp[96], initial[128], note[2048];
    int white, has_clock, over;
    int slow;      /* classical or correspondence: think before moving */
    long handled;  /* move count we last acted on, so repeated states don't re-run a turn */
    long claim_at; /* now_ms() at which we may claim victory because the opponent left; 0: not gone */
} Game;

typedef struct {
    Game *g;
    const char *fen, *legal;
    int fullmove, opp_draw, noted, bad, done;
} Turn;

static int post_move(Game *g, const char *uci, int draw)
{
    char path[128];
    snprintf(path, sizeof path, "/api/bot/game/%s/move/%s%s", g->id, uci, draw ? "?offeringDraw=true" : "");
    fprintf(stderr, "[%s] move %s%s\n", g->id, uci, draw ? " (offering draw)" : "");
    return lichess_post(path, NULL) == 200;
}

static void do_tool(Turn *t, const char *name, yyjson_val *args, Buf *res)
{
    const char *s;
    if (!strcmp(name, "note")) {
        if (!(s = yyjson_get_str(yyjson_obj_get(args, "text")))) {
            t->bad++; bprintf(res, "Error: note needs a \"text\" string."); return;
        }
        snprintf(t->g->note, sizeof t->g->note, "%s", s);
        t->noted = 1;
        bprintf(res, "Note saved.");
        return;
    }
    if (!strcmp(name, "info")) {
        yyjson_val *squares = yyjson_obj_get(args, "squares");
        size_t count = yyjson_arr_size(squares);
        if (!count || count > 16) {
            t->bad++; bprintf(res, "Error: info needs a \"squares\" array with 1 to 16 squares."); return;
        }
        size_t i, max;
        yyjson_val *square;
        yyjson_arr_foreach(squares, i, max, square) {
            if (!(s = yyjson_get_str(square))) {
                t->bad++; bprintf(res, "Error: every entry in \"squares\" must be a string like \"e4\".");
                continue;
            }
            if (res->n) bprintf(res, "\n");
            const char *a[] = {"info", t->fen, s};
            if (run_board(res, a, 3)) t->bad++;
        }
        return;
    }
    if (!strcmp(name, "try")) {
        yyjson_val *moves = yyjson_obj_get(args, "moves"), *mv;
        size_t count = yyjson_arr_size(moves), i, max;
        const char *a[10] = {"scan", t->fen};
        if (!count || count > 8) {
            t->bad++; bprintf(res, "Error: try needs a \"moves\" array with 1 to 8 UCI moves."); return;
        }
        yyjson_arr_foreach(moves, i, max, mv)
            if (!(a[i + 2] = yyjson_get_str(mv))) {
                t->bad++; bprintf(res, "Error: every entry in \"moves\" must be a string like \"e2e4\"."); return;
            }
        run_board(res, a, (int)count + 2);  /* an illegal guess costs nothing: only a scratch board */
        return;
    }
    if (!strcmp(name, "resign")) {
        fprintf(stderr, "[%s] resigning\n", t->g->id);
        char path[96];
        snprintf(path, sizeof path, "/api/bot/game/%s/resign", t->g->id);
        lichess_post(path, NULL);
        t->done = 1;
        bprintf(res, "Resigned.");
        return;
    }
    int draw = !strcmp(name, "offer_draw");
    if (!draw && strcmp(name, "move")) {
        t->bad++;
        bprintf(res, "Error: unknown tool \"%s\". Use note, info, try, move, offer_draw or resign.", name);
        return;
    }
    char uci[8] = "";
    s = yyjson_get_str(yyjson_obj_get(args, "move"));
    if (s && strlen(s) < sizeof uci)
        for (int i = 0; s[i]; i++) uci[i] = (char)tolower((unsigned char)s[i]);
    if (!is_uci(uci)) {
        t->bad++; bprintf(res, "Error: \"move\" must be a UCI move like e2e4 or e7e8q."); return;
    }
    if (!t->noted) { t->bad++; bprintf(res, "Error: call note first, then move."); return; }
    if (draw && t->fullmove <= 20 && !t->opp_draw) {
        t->bad++; bprintf(res, "Error: you may only offer a draw after move 20. Call move instead."); return;
    }
    Buf chk = {0};
    const char *a[] = {"play", t->fen, uci};
    int bad = run_board(&chk, a, 3);
    free(chk.p);
    if (bad) { t->bad++; bprintf(res, "Error: %s is not a legal move here. %s", uci, t->legal); return; }
    post_move(t->g, uci, draw);
    t->done = 1;
    bprintf(res, "Move %s played.", uci);
}

static void add_msg(yyjson_mut_doc *d, yyjson_mut_val *msgs, const char *role, const char *content)
{
    yyjson_mut_val *m = yyjson_mut_arr_add_obj(d, msgs);
    yyjson_mut_obj_add_str(d, m, "role", role);
    yyjson_mut_obj_add_strcpy(d, m, "content", content);
}

static void fmt_clock(long ms, char out[24])
{
    if (ms < 0) ms = 0;
    snprintf(out, 24, "%ld:%02ld", ms / 60000, ms / 1000 % 60);
}

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void play_turn(Game *g, const char *fen, const char *last, yyjson_val *st)
{
    Buf desc = {0}, legal = {0}, scan = {0}, msg = {0};
    const char *a1[] = {fen}, *a2[] = {"moves", fen}, *a3[] = {"scan", fen};
    run_board(&desc, a1, 1);
    run_board(&legal, a2, 2);
    run_board(&scan, a3, 2);

    long my = jnum(st, g->white ? "/wtime" : "/btime"), opp = jnum(st, g->white ? "/btime" : "/wtime");
    long inc = jnum(st, g->white ? "/winc" : "/binc"), budget = 1800000;  /* no clock: 30 min, flex tiers are slow */
    if (g->has_clock) {  /* spend ~1/20 of the clock plus most of the increment, never over half */
        budget = my / 20 + inc * 3 / 4;
        if (budget > 180000) budget = 180000;
        if (budget > my / 2) budget = my / 2;
        if (budget < 1000) budget = 1000;
    }
    Turn t = {.g = g, .fen = fen, .legal = S(&legal), .opp_draw =
              yyjson_get_bool(yyjson_obj_get(st, g->white ? "bdraw" : "wdraw"))};
    const char *sp = strrchr(fen, ' ');
    t.fullmove = sp ? atoi(sp + 1) : 1;

    bprintf(&msg, "You are playing as %s against %s.\n\n%s\n%s\n%s\n", g->white ? "White" : "Black", g->opp,
            S(&desc), S(&legal), S(&scan));
    if (g->has_clock) {
        char c1[24], c2[24];
        fmt_clock(my, c1);
        fmt_clock(opp, c2);
        bprintf(&msg, "Time: your clock %s, your opponent's clock %s, increment %lds. "
                      "You have about %ld seconds for this move.\n", c1, c2, inc / 1000, budget / 1000);
    } else bprintf(&msg, "Time: correspondence game, no clock. You have about %ld seconds for this move.\n",
                   budget / 1000);
    if (*last) bprintf(&msg, "Your opponent's last move: %s.\n", last);
    if (t.opp_draw) bprintf(&msg, "Your opponent is offering a draw. Accept it by calling offer_draw with your move, "
                                  "or ignore it by calling move.\n");
    bprintf(&msg, "Your note from last turn: %s\n", *g->note ? g->note : "none (this is your first turn).");

    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(d);
    yyjson_mut_doc_set_root(d, root);
    yyjson_mut_obj_add_str(d, root, "model", MODEL);
    yyjson_mut_val *reasoning = yyjson_mut_obj_add_obj(d, root, "reasoning");
    yyjson_mut_obj_add_str(d, reasoning, "effort", !g->slow ? "none" : g->has_clock ? "low" : "high");
    yyjson_mut_val *msgs = yyjson_mut_obj_add_arr(d, root, "messages");
    add_msg(d, msgs, "system", SYSTEM_PROMPT);
    add_msg(d, msgs, "user", S(&msg));
    yyjson_mut_obj_add_val(d, root, "tools", yyjson_val_mut_copy(d, yyjson_doc_get_root(TOOLS)));
    yyjson_mut_val *prov = yyjson_mut_obj_add_obj(d, root, "provider");
    yyjson_mut_obj_add_bool(d, prov, "require_parameters", true);  /* only providers that support tools */
    const char *providers = g->has_clock ? PROVIDERS : CORR_PROVIDERS;
    if (providers && *providers) {
        yyjson_mut_val *only = yyjson_mut_obj_add_arr(d, prov, "only");
        yyjson_mut_val *order = yyjson_mut_obj_add_arr(d, prov, "order");
        char list[512], *save, *p;
        snprintf(list, sizeof list, "%s", providers);
        for (p = strtok_r(list, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
            while (*p == ' ') p++;
            if (*p) {
                yyjson_mut_arr_add_strcpy(d, only, p);
                yyjson_mut_arr_add_strcpy(d, order, p);
            }
        }
    }

    char url[512];
    snprintf(url, sizeof url, "%s/chat/completions", OPENROUTER);
    long deadline = now_ms() + budget, soft_at = deadline - budget / 2;  /* think for half, then answer without thinking */
    int urgent = 0;
    for (int calls = 0; !t.done && t.bad < MAX_BAD && calls < MAX_CALLS; calls++) {
        long now = now_ms(), left = deadline - now;
        if (left <= 0) { fprintf(stderr, "[%s] out of time for this move\n", g->id); break; }
        if (!urgent && now >= soft_at) {
            urgent = 1;
            char warning[160];
            snprintf(warning, sizeof warning, "Only %ld seconds remain. Stop analyzing: call note with one short sentence "
                     "and move, both in this response. Do not call info or try.", (left + 999) / 1000);
            add_msg(d, msgs, "user", warning);
            yyjson_mut_obj_put(reasoning, yyjson_mut_str(d, "effort"), yyjson_mut_str(d, "none"));
        }
        char *body = yyjson_mut_write(d, 0, NULL);
        Sink k = {.abort_at = urgent ? deadline : soft_at};
        long code = http(url, OR_KEY, body, 1, &k, left / 1000 + 1);
        long took = now_ms() - now;
        free(body);
        yyjson_doc *resp = code == 200 ? yyjson_read(S(&k.b), k.b.n, 0) : NULL;
        yyjson_val *rr = yyjson_doc_get_root(resp), *m = yyjson_ptr_get(rr, "/choices/0/message");
        vlog("[%s] reply %d: %ld.%lds, %ld prompt + %ld output tokens (%ld reasoning), %s\n", g->id, calls + 1,
             took / 1000, took % 1000 / 100, jnum(rr, "/usage/prompt_tokens"), jnum(rr, "/usage/completion_tokens"),
             jnum(rr, "/usage/completion_tokens_details/reasoning_tokens"), m ? jstr(rr, "/provider") : "no answer");
        if (!m) {
            int soft_stop = !urgent && code == -1 && now_ms() >= soft_at;
            if (soft_stop) fprintf(stderr, "[%s] thinking time is up; requesting an immediate move\n", g->id);
            else fprintf(stderr, "[%s] OpenRouter %ld: %.300s\n", g->id, code, S(&k.b));
            free(k.b.p);
            yyjson_doc_free(resp);
            if (soft_stop) continue;
            if (code == 429 || code == -1 || code >= 500 || code == 200) {
                if (now_ms() < deadline) sleep(g->has_clock ? 2 : 30);  /* a busy flex tier needs time, not 30 quick retries */
                continue;
            }
            break;  /* 4xx: bad key, no credits, bad model: retrying won't help */
        }
        free(k.b.p);
        const char *text = jstr(m, "/content"), *thought = jstr(m, "/reasoning");
        if (*thought) vlog("[%s] thinking: %s\n", g->id, thought);
        if (*text) vlog("[%s] model: %.300s\n", g->id, text);
        yyjson_mut_arr_append(msgs, yyjson_val_mut_copy(d, m));
        yyjson_val *calls_v = yyjson_obj_get(m, "tool_calls");
        if (!yyjson_arr_size(calls_v)) {
            t.bad++;
            add_msg(d, msgs, "user", "You must use the tools: call note, then move.");
        }
        size_t i, max;
        yyjson_val *call;
        yyjson_arr_foreach(calls_v, i, max, call) {
            const char *name = jstr(call, "/function/name"), *argstr = jstr(call, "/function/arguments");
            yyjson_doc *args = yyjson_read(argstr, strlen(argstr), 0);
            Buf res = {0};
            if (t.done) bprintf(&res, "Ignored: your turn is over.");
            else do_tool(&t, name, yyjson_doc_get_root(args), &res);
            vlog("[%s] %s(%.80s) -> %.120s\n", g->id, name, argstr, S(&res));
            yyjson_doc_free(args);
            yyjson_mut_val *tm = yyjson_mut_arr_add_obj(d, msgs);
            yyjson_mut_obj_add_str(d, tm, "role", "tool");
            yyjson_mut_obj_add_strcpy(d, tm, "tool_call_id", jstr(call, "/id"));
            yyjson_mut_obj_add_strcpy(d, tm, "content", S(&res));
            free(res.p);
        }
        yyjson_doc_free(resp);
    }
    char mv[8];
    if (!t.done && (first_legal(S(&scan), mv) || first_legal(S(&legal), mv))) {
        fprintf(stderr, "[%s] model gave no legal move, playing %s for it\n", g->id, mv);
        post_move(g, mv, 0);
    }
    yyjson_mut_doc_free(d);
    free(desc.p);
    free(legal.p);
    free(scan.p);
    free(msg.p);
}

static void on_state(Game *g, yyjson_val *st)
{
    const char *status = jstr(st, "/status");
    if (strcmp(status, "started") && strcmp(status, "created")) {
        fprintf(stderr, "[%s] game over: %s, winner %s\n", g->id, status, *jstr(st, "/winner") ? jstr(st, "/winner") : "none");
        g->over = 1;
        return;
    }
    char *moves = strdup(jstr(st, "/moves")), *save, *p;
    size_t cap = strlen(moves) / 2 + 3;
    const char **args = calloc(cap, sizeof *args);
    if (!moves || !args) { free(moves); free(args); return; }
    int n = 0;
    args[0] = "play";
    args[1] = g->initial;
    for (p = strtok_r(moves, " ", &save); p; p = strtok_r(NULL, " ", &save)) args[2 + n++] = p;
    char fen[128];
    Buf out = {0};
    if (n == g->handled) goto done;
    if (n == 0) snprintf(fen, sizeof fen, "%s", g->initial);
    else if (run_board(&out, args, n + 2)) { fprintf(stderr, "[%s] cannot replay moves: %s", g->id, S(&out)); goto done; }
    else snprintf(fen, sizeof fen, "%.*s", (int)strcspn(S(&out), "\n"), S(&out));
    g->handled = n;
    const char *sp = strchr(fen, ' ');
    if (sp && (sp[1] == 'w') == g->white) play_turn(g, fen, n ? args[n + 1] : "", st);
done:
    free(out.p);
    free(args);
    free(moves);
}

static int on_game(void *ctx, yyjson_val *r)
{
    Game *g = ctx;
    const char *type = jstr(r, "/type");
    if (!strcmp(type, "gameFull")) {
        const char *variant = jstr(r, "/variant/key");
        if (strcmp(variant, "standard") && strcmp(variant, "fromPosition")) {
            fprintf(stderr, "[%s] variant %s is not supported, not playing it\n", g->id, variant);
            g->over = 1;
            return 1;
        }
        g->white = !strcmp(jstr(r, "/white/id"), ME);
        yyjson_val *o = yyjson_obj_get(r, g->white ? "black" : "white");
        if (*jstr(o, "/name")) snprintf(g->opp, sizeof g->opp, "%s", jstr(o, "/name"));
        else snprintf(g->opp, sizeof g->opp, "the Lichess AI (level %ld)", jnum(o, "/aiLevel"));
        const char *f = jstr(r, "/initialFen");
        snprintf(g->initial, sizeof g->initial, "%s", !*f || !strcmp(f, "startpos") ? STARTPOS : f);
        g->has_clock = yyjson_is_obj(yyjson_obj_get(r, "clock"));
        g->slow = !g->has_clock || !strcmp(jstr(r, "/speed"), "classical");
        fprintf(stderr, "[%s] playing %s against %s, %s\n", g->id, g->white ? "white" : "black", g->opp,
                g->slow ? "slow game: thinking on" : "fast game: thinking off");
        on_state(g, yyjson_obj_get(r, "state"));
    } else if (!strcmp(type, "gameState")) on_state(g, r);
    else if (!strcmp(type, "opponentGone")) {
        int gone = yyjson_get_bool(yyjson_obj_get(r, "gone"));
        long secs = jnum(r, "/claimWinInSeconds");
        g->claim_at = gone ? now_ms() + (secs > 0 ? secs : 0) * 1000 + 1 : 0;
        fprintf(stderr, gone ? "[%s] opponent left, claiming victory in %lds\n" : "[%s] opponent is back\n", g->id, secs);
    }
    /* shortcut: chatLine is ignored (no chat replies) */
    return g->over;
}

/* ---- active games and the event stream ---- */

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
/* Accepted challenges hold a slot until their game starts (a Lichess game keeps its challenge's id),
 * so MAX_GAMES is a hard limit. Games we did not accept (restarts, our own challenges) still get played. */
static struct { char id[32]; int started; long since; } slot[64];
static int nslot;

static void drop(int i) { slot[i] = slot[--nslot]; }

/* Challenge: 1 slot reserved, 0 full, -1 already have it. */
static int reserve(const char *id)
{
    pthread_mutex_lock(&mu);
    long t = now_ms();
    int r = 1;
    for (int i = 0; i < nslot; i++)  /* accepted but never started (cancelled): free after a minute */
        if (!slot[i].started && t - slot[i].since > 60000) drop(i--);
    for (int i = 0; i < nslot; i++) if (!strcmp(slot[i].id, id)) r = -1;
    if (r == 1 && nslot >= MAX_GAMES) r = 0;
    if (r == 1) { snprintf(slot[nslot].id, sizeof slot[0].id, "%s", id); slot[nslot].started = 0; slot[nslot++].since = t; }
    pthread_mutex_unlock(&mu);
    return r;
}

/* gameStart: 1 if the caller should start the game thread. */
static int begin(const char *id)
{
    pthread_mutex_lock(&mu);
    int i = 0, r = 0;
    while (i < nslot && strcmp(slot[i].id, id)) i++;
    if (i < nslot) r = !slot[i].started;
    else if (nslot < 64) { snprintf(slot[nslot++].id, sizeof slot[0].id, "%s", id); r = 1; }
    if (r) slot[i].started = 1;
    pthread_mutex_unlock(&mu);
    return r;
}

static void release(const char *id)
{
    pthread_mutex_lock(&mu);
    for (int i = 0; i < nslot; i++) if (!strcmp(slot[i].id, id)) { drop(i); break; }
    pthread_mutex_unlock(&mu);
}

static void claim_tick(void *ctx)
{
    Game *g = ctx;
    if (!g->claim_at || now_ms() < g->claim_at) return;
    char path[96];
    snprintf(path, sizeof path, "/api/bot/game/%s/claim-victory", g->id);
    fprintf(stderr, "[%s] claiming victory\n", g->id);
    g->claim_at = lichess_post(path, NULL) == 200 ? 0 : now_ms() + 5000;  /* too early or refused: retry */
}

static void *game_thread(void *arg)
{
    Game *g = arg;
    char url[256];
    snprintf(url, sizeof url, "%s/api/bot/game/stream/%s", LICHESS, g->id);
    while (!g->over) {  /* reconnect until the game is over; a fresh gameFull resyncs us */
        Sink k = {.fn = on_game, .ctx = g, .tick = claim_tick};
        long c = http(url, TOKEN, NULL, 0, &k, 0);
        free(k.b.p);
        if (g->over) break;
        if (c == 400 || c == 401 || c == 404) { fprintf(stderr, "[%s] game stream: HTTP %ld\n", g->id, c); break; }
        sleep(c == 429 ? 60 : 3);
    }
    release(g->id);
    free(g);
    return NULL;
}

static int on_event(void *ctx, yyjson_val *r)
{
    (void)ctx;
    const char *type = jstr(r, "/type");
    if (!strcmp(type, "challenge")) {
        const char *id = jstr(r, "/challenge/id"), *speed = jstr(r, "/challenge/speed"), *reason = NULL;
        if (!is_id(id) || !strcmp(jstr(r, "/challenge/challenger/id"), ME)) return 0;  /* ours, or junk */
        if (strcmp(jstr(r, "/challenge/variant/key"), "standard")) reason = "standard";
        else if (!strcmp(speed, "ultraBullet") || !strcmp(speed, "bullet") || !strcmp(speed, "blitz")) reason = "tooFast";
        else {
            int rs = reserve(id);
            if (rs < 0) return 0;  /* repeated event for a challenge we already accepted */
            if (!rs) reason = "later";
        }
        char path[96], body[64];
        snprintf(path, sizeof path, "/api/challenge/%s/%s", id, reason ? "decline" : "accept");
        snprintf(body, sizeof body, "reason=%s", reason ? reason : "");
        fprintf(stderr, "harness: %s challenge %s from %s (%s %s)\n", reason ? "declining" : "accepting", id,
                jstr(r, "/challenge/challenger/name"), jstr(r, "/challenge/variant/key"), speed);
        if (lichess_post(path, reason ? body : NULL) != 200 && !reason) release(id);
    } else if (!strcmp(type, "gameStart")) {
        const char *id = jstr(r, "/game/gameId");
        if (!is_id(id) || !begin(id)) return 0;
        Game *g = calloc(1, sizeof *g);
        pthread_t th;
        if (!g) { release(id); return 0; }
        snprintf(g->id, sizeof g->id, "%s", id);
        g->handled = -1;
        if (pthread_create(&th, NULL, game_thread, g)) { release(id); free(g); return 0; }
        pthread_detach(th);
    }
    return 0;
}

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && *v ? v : def;
}

/* KEY=VALUE lines from the .env next to the executable; variables already set win. */
static void load_env(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[1024];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *k = line + strspn(line, " \t"), *eq = strchr(k, '=');
        if (*k == '#' || !eq) continue;
        *eq = 0;
        char *v = eq + 1;
        size_t n = strlen(v);
        if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) { v[n - 1] = 0; v++; }
        if (!strncmp(k, "export ", 7)) k += 7;
        k[strcspn(k, " \t")] = 0;
        if (*k) setenv(k, v, 0);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) VERBOSE = 1;
        else {
            fprintf(stderr, "usage: %s [-v|--verbose]\n", argv[0]);
            return 2;
        }
    }

    ssize_t n = readlink("/proc/self/exe", BOARD, sizeof BOARD - 8);
    char *slash = n > 0 ? memrchr(BOARD, '/', (size_t)n) : NULL;
    if (!slash) { fprintf(stderr, "harness: cannot find my own path\n"); return 1; }
    strcpy(slash + 1, ".env");
    load_env(BOARD);
    strcpy(slash + 1, "board");

    TOKEN = getenv("LICHESS_TOKEN");
    OR_KEY = getenv("OPENROUTER_API_KEY");
    if (!TOKEN || !*TOKEN || !OR_KEY || !*OR_KEY) {
        fprintf(stderr, "harness: set LICHESS_TOKEN and OPENROUTER_API_KEY\n");
        return 2;
    }
    MODEL = env_or("OPENROUTER_MODEL", "deepseek/deepseek-v4.1-flash-1214");
    PROVIDERS = getenv("OPENROUTER_PROVIDERS");
    CORR_PROVIDERS = env_or("OPENROUTER_PROVIDERS_CORR", "fireworks/spot/flex,relace/prime,fireworks/spot");
    LICHESS = env_or("LICHESS_URL", "https://lichess.org");
    OPENROUTER = env_or("OPENROUTER_URL", "https://openrouter.ai/api/v1");

    if (access(BOARD, X_OK)) { fprintf(stderr, "harness: %s not found (build it with make)\n", BOARD); return 1; }
    TOOLS = yyjson_read(TOOLS_JSON, sizeof TOOLS_JSON - 1, 0);
    if (!TOOLS) { fprintf(stderr, "harness: bad built-in tool JSON\n"); return 1; }
    signal(SIGPIPE, SIG_IGN);
    curl_global_init(CURL_GLOBAL_DEFAULT);

    char url[512];
    snprintf(url, sizeof url, "%s/api/account", LICHESS);
    Sink k = {0};
    long c = http(url, TOKEN, NULL, 0, &k, 30);
    yyjson_doc *acc = c == 200 ? yyjson_read(S(&k.b), k.b.n, 0) : NULL;
    if (!acc || !*jstr(yyjson_doc_get_root(acc), "/id")) {
        fprintf(stderr, "harness: GET /api/account failed (HTTP %ld): %.300s\n", c, S(&k.b));
        return 1;
    }
    snprintf(ME, sizeof ME, "%s", jstr(yyjson_doc_get_root(acc), "/id"));
    if (strcmp(jstr(yyjson_doc_get_root(acc), "/title"), "BOT"))
        fprintf(stderr, "harness: warning: %s is not a BOT account yet, the Bot API will refuse it\n", ME);
    yyjson_doc_free(acc);
    free(k.b.p);
    fprintf(stderr, "harness: logged in as %s, model %s, providers %s; correspondence: %s\n", ME, MODEL,
            PROVIDERS && *PROVIDERS ? PROVIDERS : "any", CORR_PROVIDERS);

    snprintf(url, sizeof url, "%s/api/stream/event", LICHESS);
    for (;;) {
        Sink ev = {.fn = on_event};
        c = http(url, TOKEN, NULL, 0, &ev, 0);
        free(ev.b.p);
        if (c == 401) { fprintf(stderr, "harness: Lichess rejected the token (401)\n"); return 1; }
        if (c > 0 && c != 200) fprintf(stderr, "harness: event stream closed (HTTP %ld), reconnecting\n", c);
        sleep(c == 429 ? 60 : 5);
    }
}
