# chess-harness

A harness that lets an LLM play chess on Lichess as a bot account. The game rules and the
LLM's turn protocol are in `SPEC`. Read it first.

## Hard constraints

- **C only (C11).** No C++.
- **Talk to the Lichess Bot API directly** (`https://lichess.org/api/bot/...`) with **libcurl**.
  Do **not** use or vendor the `lichess-bot` Python bridge.
- **Parse JSON with yyjson** (`pkg-config yyjson`). We chose it over simdjson because simdjson
  has no C API.
- **Build with autotools** (autoconf + automake). Don't hand-write a top-level Makefile.

## Layout

| File | What it is |
|------|-----------|
| `board.c` | Standalone `board` executable, libc only. `board <FEN>` prints the position for the LLM (SPEC a–c, plus check/mate/stalemate and pins). `info <FEN> <sq>` is SPEC tool 2 (attacks, defenders, x-ray batteries, pin, legal moves). `moves <FEN>` lists legal moves in UCI. `scan <FEN> [<uci>...]` plays the moves, then checks every legal move one reply deep: net material by static exchange, checks, mates in one, new threats (no search, no positional score). `play <FEN> <uci>...` applies Lichess moves and prints the new FEN. `perft <FEN> <n>` checks the move generator. |
| `main.c` | `harness` executable: Lichess Bot API client + OpenRouter LLM loop. Holds the system prompt (`SYSTEM_PROMPT`) and tool schemas (`TOOLS_JSON`). Runs `board` (found next to itself) for every position. |
| `configure.ac`, `Makefile.am` | Build. `configure` already checks for libcurl and yyjson. |
| `tests/board_test.sh` | Checks of `board`'s output (assert-style). Runs with `make check`. |
| `tests/harness_test.sh`, `tests/mock_server.py` | Offline end-to-end check of `harness` against a mock Lichess + OpenRouter (python3). `KEEP=<dir>` keeps the logs. |
| `SPEC` | Turn protocol and tool list for the LLM. It may be open in an editor (`.SPEC.swp`), so don't edit it unless asked. |

## Build and test

```sh
autoreconf -i && ./configure && make && make check
./board "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
./board info "<FEN>" e4
./board moves "<FEN>"
./board play "<FEN>" e2e4 e7e5
```

## Running the bot

1. Create the Lichess account, then make a token at https://lichess.org/account/oauth/token with the
   `bot:play` scope (`challenge:read` is not needed: bot accounts get challenges on the event stream).
2. Upgrade it to BOT once (irreversible, only on an account that has never played a game):
   `curl -X POST -H "Authorization: Bearer $LICHESS_TOKEN" https://lichess.org/api/bot/account/upgrade`
3. Fill in `.env` next to `./harness` (template: `.env.example`; `.env` is gitignored, never commit it):
   `LICHESS_TOKEN`, `OPENROUTER_API_KEY`, `OPENROUTER_MODEL` (default `deepseek/deepseek-v4.1-flash-1214`),
   optional `OPENROUTER_PROVIDERS="pearl-research/fp4,relace/prime,fireworks/spot"` (first choice, then fallbacks). Variables already set in the shell override `.env`.
   Then run `./harness` (add `-v` or `--verbose` for model replies and tool calls).
   Logs go to stderr; verbose tool-call lines are prefixed with the game id.

What the harness does:
- Accepts standard-variant challenges at rapid, classical and correspondence speed; declines variants
  (`standard`), bullet/blitz (`tooFast`) and anything past 10 games (`later`). The limit is hard: an accepted challenge holds a slot
  until its game starts (game id = challenge id), or for 60 s if it never starts.
- One thread per game. Each of our turns is a fresh conversation: system prompt + a turn message
  (color, opponent, `board` description, `board moves` list, `board scan` check, clocks, move-time budget, opponent's last move,
  draw offer, last turn's note). The model must call `note` then `move`/`offer_draw`; `info` and `try` (`board scan` after a line of moves)
  any number of times; `resign` ends the turn. Bad calls get an error message back.
- Move-time budget: 1/20 of our clock plus 3/4 of the increment, at most 3 min and half the clock; 30 min for
  correspondence. After 3 bad tool calls, 30 LLM round-trips, a hard OpenRouter error (4xx) or the budget
  running out, the harness plays the first `board scan` move (best by material) so the game goes on.
- Thinking by speed (`speed` in `gameFull`), same model for all: rapid and faster use reasoning effort `none`, classical
  `low`, correspondence `high`. Correspondence uses `OPENROUTER_PROVIDERS_CORR` (flex tier first), the rest `OPENROUTER_PROVIDERS`.
- Once half the budget is used, the request is cut off and resent with effort `none` and an order to note and move at once.
- `--verbose` logs seconds, tokens, reasoning tokens, provider and reasoning text for each model reply
  (a reply that was cut off has no text).
- OpenRouter requests send `provider.require_parameters=true` (only providers that support tools), plus
  `provider.only` and `provider.order` from `OPENROUTER_PROVIDERS` (first choice, then fallbacks).
- When the game stream says `opponentGone` with `claimWinInSeconds`, the harness waits that long and POSTs
  `/api/bot/game/{id}/claim-victory` (retrying every 5 s if refused); `gone:false` cancels it.
- Not done: chat replies, takebacks (Lichess bots can't take back anyway).

System packages: `libcurl4-openssl-dev libyyjson-dev autoconf automake pkg-config`.

## Lichess Bot API notes (for the harness)

- Auth: `Authorization: Bearer $LICHESS_TOKEN`. The token needs the `bot:play` scope, and the
  account must be upgraded once with `POST /api/bot/account/upgrade` (this is irreversible and
  only works on an account that has never played a game). Read the token from the environment
  and never commit it.
- `GET /api/stream/event` is an NDJSON stream of `challenge`, `gameStart` and `gameFinish`
  events. Accept a challenge with `POST /api/challenge/{id}/accept`.
- `GET /api/bot/game/stream/{gameId}` is an NDJSON stream. The first line is `gameFull`, which
  has `initialFen`, `state.moves`, the clocks and the player ids. After that come `gameState`
  lines, where `moves` is the whole game in UCI, space-separated, and `chatLine` lines.
- Make a move with `POST /api/bot/game/{gameId}/move/{uci}`. Resign with `.../resign`. Offer a
  draw with `.../move/{uci}?offeringDraw=true`.
- Streams are long-lived. Use a libcurl write callback that splits on `\n`, skip empty
  keep-alive lines, and parse each line with `yyjson_read`. Run one stream per game (curl multi
  or threads).
- Rate limit: on HTTP 429, wait at least a minute before retrying.
- Castling may arrive as king-takes-own-rook (`e1h1`); `board play` accepts both forms.
- The API gives UCI moves, not a FEN. Replay `initialFen` + `moves` with `board play` (or its
  `make_move`/`parse_legal_uci`) to get the FEN, and check the LLM's move with the same legality test.
  Standard chess only: Chess960 castling is not supported.

## Conventions

- Validate everything from outside (FEN, UCI, JSON from Lichess, the LLM's tool calls) at the
  boundary, and reject bad input with a clear error. Don't crash.
- Output meant for the LLM is plain English and the same every time, so it can be checked
  with `grep -F` in tests.
- Known gaps are marked in the code as `shortcut: <limit>, <when to upgrade>`.
