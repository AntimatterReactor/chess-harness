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
| `board.c` | Standalone `board` executable. Takes a FEN and prints the position as text for the LLM (SPEC a–c), plus `info <sq>` (SPEC tool 2). libc only. |
| `main.c` | Placeholder for the harness (Lichess client and LLM loop). Empty and not built yet. |
| `configure.ac`, `Makefile.am` | Build. `configure` already checks for libcurl and yyjson. |
| `tests/board_test.sh` | Checks of `board`'s output (assert-style). Runs with `make check`. |
| `SPEC` | Turn protocol and tool list for the LLM. It may be open in an editor (`.SPEC.swp`), so don't edit it unless asked. |

## Build and test

```sh
autoreconf -i && ./configure && make && make check
./board "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
./board info "<FEN>" e4
```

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
- The API gives UCI moves, not a FEN. The harness has to replay moves to get the FEN that
  `board` needs, so it needs move application, which `board.c` doesn't do yet.

## Conventions

- Validate everything from outside (FEN, UCI, JSON from Lichess, the LLM's tool calls) at the
  boundary, and reject bad input with a clear error. Don't crash.
- Output meant for the LLM is plain English and the same every time, so it can be checked
  with `grep -F` in tests.
- Known gaps are marked in the code as `shortcut: <limit>, <when to upgrade>`.
