# chess-harness

Plays chess on [Lichess](https://lichess.org) as a bot account, with an LLM choosing the moves. Written in C11 with libcurl
and yyjson. It talks to the Lichess Bot API directly and to the model through [OpenRouter](https://openrouter.ai)
(default: DeepSeek V4.1 Flash).

The LLM never sees a raw board. A small companion program, `board`, describes the position in plain English, lists the legal
moves and works out what each one wins or loses. The model decides; the harness checks that the move is legal.

A sister project, [chess-harness-jev](https://github.com/AntimatterReactor/chess-harness-jev), replaces the LLM with
TypeSafe's Jev decision model. The test tools behind the numbers below live there, in `eval/`.

## How it plays

![Estimated Elo: DeepSeek 1230, Jev 1030, tactical check alone 950](docs/elo.svg)

This is Stockfish's own rating scale, **not a Lichess rating**. With 16 games, the range for DeepSeek is wide, and it overlaps the others.

![Average loss per move: random 3.46, rapid 1.23, tactical check 1.05, classical 1.02 pawns](docs/move-loss.svg)

Loss is how much worse a move is than Stockfish's choice. On these 48 single positions the differences between DeepSeek and the
tactical check are small enough to be luck. The full games above are the better evidence that the model adds something.

## Architecture

```mermaid
flowchart LR
    L[Lichess Bot API] -- event stream --> E[Event thread<br/>accepts challenges]
    E -- one per game, up to 10 --> G[Game thread]
    L -- game stream --> G
    G -- FEN --> B[board<br/>separate program]
    B -- description, legal moves,<br/>tactical check --> G
    G <-- tool calls --> O[OpenRouter<br/>LLM]
    G -- legal move --> L
```

| File | Role |
|---|---|
| `main.c` | `harness`: Lichess client, game threads, the LLM conversation, system prompt and tool definitions |
| `board.c` | `board`: move generator, position descriptions and the tactical check. Needs only libc |
| `tests/` | Output checks for `board`, and an offline end-to-end test against a mock Lichess and OpenRouter |
| `AGENTS.md` | Detailed behaviour notes and Bot API reference |
| `SPEC` | The original turn protocol |

## One turn

Every turn is a fresh conversation. Only the note the model wrote last turn carries over, so the prompt stays the same size all game.

```mermaid
sequenceDiagram
    participant H as harness
    participant B as board
    participant M as LLM
    H->>B: position (FEN)
    B-->>H: description, legal moves, tactical check
    H->>M: position, clocks, time budget, last note
    loop until it moves
        M->>H: info(squares) or try(moves)
        H->>B: look up
        B-->>H: result
        H-->>M: result
    end
    M->>H: note(text), move(uci)
    H->>B: is it legal?
    H->>H: post the move to Lichess
```

| Tool | What it does |
|---|---|
| `info(squares)` | What a piece attacks and defends, what attacks it, pins and x-rays |
| `try(moves)` | Plays a line on a scratch board and returns the tactical check afterwards |
| `note(text)` | Saves a note for the next turn. Required before moving |
| `move(move)` | Plays a legal move |
| `offer_draw(move)` | Moves and offers a draw, after move 20 |
| `resign()` | Gives up the game |

### The tactical check

`board scan` goes through every legal move and reports the material left after the opponent's best capture (by static exchange),
checks, mates in one for either side, and new threats. It looks one reply ahead and knows nothing about position or plans. It is not an engine.

```
$ ./board scan "r1b1k2r/pq2p3/3p1n1b/8/1nB5/2N1pNP1/PPP1Q2P/R1B1K2R w KQkq - 2 16"
Threats against White if nothing is done: none.
White's legal moves by net material after the opponent's best capture, best first:
  +1: c1e3, takes pawn
  +0: a2a3, new threat on b4
  ...
```

### Thinking time

| Game | Reasoning effort | Time budget per move |
|---|---|---|
| Rapid | none | 1/20 of the clock + 3/4 of the increment, at most 3 min |
| Classical | low | same |
| Correspondence | high, on cheap flex hosts first | 30 min |

At half the budget, the request is cut off and resent with thinking off and an order to move now. If the model still fails, the
harness plays the tactical check's top move, so a game never stalls.

![Average time per move: 36.1 s before the tactical check, 23.0 s with it, 21.3 s on faster hosts, 4.9 s with thinking off](docs/move-time.svg)

Most of the original time went on reasoning: the model rebuilt the board in its head. Giving it the tactical check and turning
thinking off for rapid games cut the average from 36 s to 5 s.

## Build

```sh
sudo apt install libcurl4-openssl-dev libyyjson-dev autoconf automake pkg-config
autoreconf -i && ./configure && make
make check          # offline, needs python3
```

## Run

1. Create a Lichess account that has never played a game, and a token with the `bot:play` scope.
2. Turn it into a bot account. This **cannot be undone**:
   `curl -X POST -H "Authorization: Bearer $LICHESS_TOKEN" https://lichess.org/api/bot/account/upgrade`
3. Copy `.env.example` to `.env` and fill it in.
4. Run `./harness`, or `./harness -v` to see the model's reasoning, tool calls, time and tokens.

| Variable | Meaning |
|---|---|
| `LICHESS_TOKEN` | Required |
| `OPENROUTER_API_KEY` | Required |
| `OPENROUTER_MODEL` | Default `deepseek/deepseek-v4.1-flash-1214` |
| `OPENROUTER_PROVIDERS` | Hosts in order of preference, e.g. `pearl-research/fp4,relace/prime,fireworks/spot` |
| `OPENROUTER_PROVIDERS_CORR` | The same, for correspondence games |

It accepts standard rapid, classical and correspondence challenges, up to 10 games at once. In our tests a rapid game cost
about 2 to 3 US cents.

## Limits

- Standard chess only, no Chess960. Bullet and blitz are declined.
- No chat replies and no takebacks.
- The ratings come from offline games, not from Lichess. Classical and correspondence have only been tested on single positions.
- The model resigned all 10 of the test games it lost. Whether any resignation came too early was not checked.

## License

Copyright 2026 Ezra Alvarion. Licensed under the [Apache License 2.0](LICENSE).
