"""Mock of the Lichess Bot API and OpenRouter for tests/harness_test.sh. Logs checks to stdout."""
import json, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

moved, claimed = threading.Event(), threading.Event()

def log(*a):
    print(*a, flush=True)

def call(i, name, args):
    return {"id": f"c{i}", "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}

class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, obj, code=200):
        self.send_response(code)
        self.end_headers()
        self.wfile.write(json.dumps(obj).encode())

    def lines(self, objs):
        self.send_response(200)
        self.end_headers()
        for o in objs:
            self.wfile.write((json.dumps(o) + "\n").encode())
            self.wfile.flush()

    def lines_more(self, objs):
        for o in objs:
            self.wfile.write((json.dumps(o) + "\n").encode())
        self.wfile.flush()

    def do_GET(self):
        if self.headers.get("Authorization") != "Bearer lt":
            return self.send({"error": "no token"}, 401)
        if self.path == "/api/account":
            return self.send({"id": "chessbot", "username": "ChessBot", "title": "BOT"})
        if self.path == "/api/stream/event":
            ch = lambda i, speed, var: {"type": "challenge", "challenge": {"id": i, "speed": speed,
                "variant": {"key": var}, "challenger": {"id": "opp", "name": "Opp"}}}
            self.lines([ch("c1", "blitz", "standard"), ch("c2", "rapid", "standard"),
                        ch("c3", "rapid", "chess960")]
                       + [ch(f"c{i}", "rapid", "standard") for i in range(4, 14)]  # c2 + 9 fill the 10 slots; c13 is one too many
                       + [{"type": "gameStart", "game": {"gameId": "g1"}}])
            for _ in range(60):  # keep-alives until the test kills us
                time.sleep(0.5)
                self.wfile.write(b"\n")
                self.wfile.flush()
            return
        if self.path == "/api/bot/game/stream/g1":
            st = {"type": "gameState", "moves": "", "wtime": 600000, "btime": 600000, "winc": 0, "binc": 0,
                  "status": "started"}
            self.lines([{"type": "gameFull", "id": "g1", "variant": {"key": "standard"}, "initialFen": "startpos",
                         "clock": {"initial": 600000, "increment": 0}, "white": {"id": "chessbot", "name": "ChessBot"},
                         "black": {"id": "opp", "name": "Opp"}, "state": st}])
            moved.wait(20)
            self.lines_more([dict(st, moves="e2e4"), {"type": "opponentGone", "gone": True, "claimWinInSeconds": 1}])
            claimed.wait(20)
            self.lines_more([dict(st, moves="e2e4", status="timeout", winner="white")])
            return
        self.send({"error": "not found"}, 404)

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
        p = self.path
        if p.startswith("/api/challenge/"):
            _, _, _, cid, action = p.split("/")
            log("CHALLENGE", cid, action, body)
            return self.send({"ok": True})
        if p == "/api/bot/game/g1/claim-victory":
            log("CLAIM g1")
            claimed.set()
            return self.send({"ok": True})
        if p.startswith("/api/bot/game/g1/move/"):
            log("MOVE", p.rsplit("/", 1)[1])
            moved.set()
            return self.send({"ok": True})
        if p == "/v1/chat/completions":
            if self.headers.get("Authorization") != "Bearer ok":
                return self.send({"error": "bad key"}, 401)
            req = json.loads(body)
            msgs = req["messages"]
            tools = [m for m in msgs if m["role"] == "tool"]
            if not tools:
                if (req["model"] == "test/model" and req["provider"]["only"] == ["DeepSeek", "DeepInfra"]
                        and req["provider"]["require_parameters"] and len(req["tools"]) == 5):
                    log("REQUEST_OK")
                u = msgs[1]["content"]
                if ("I'm chess, my name is chess." in msgs[0]["content"] and "You are playing as White against Opp." in u
                        and "Legal moves for White (20):" in u and "Time: your clock 10:00" in u
                        and "Your note from last turn: none" in u):
                    log("TURN_MSG_OK")
                calls = [call(0, "info", {"square": "e2"})]
            elif len(tools) == 1:
                if "white pawn" in tools[0]["content"]:
                    log("INFO_OK")
                calls = [call(1, "move", {"move": "e2e5"})]
            else:
                if "call note first" in tools[-1]["content"]:
                    log("NOTE_ERR_OK")
                calls = [call(2, "note", {"text": "play the centre"}), call(3, "move", {"move": "E2E4"})]
            return self.send({"choices": [{"message": {"role": "assistant", "content": "", "tool_calls": calls}}]})
        self.send({"error": "not found"}, 404)

srv = ThreadingHTTPServer(("127.0.0.1", 0), H)
srv.daemon_threads = True
print(srv.server_address[1], flush=True)
srv.serve_forever()
