"""Telegram commands for auto_eval: /status, /eval, /help.

Only the owner's chat (TELEGRAM_CHAT_ID) is answered; anything else is ignored silently.
Telegram allows one getUpdates poller per bot, so this listener is the only one.
"""
from __future__ import annotations

import re
import sys
import threading
import time

COMMANDS = {
    "status": "training progress and evaluation state",
    "eval": "snapshot the live checkpoint and evaluate it; /eval <name> re-runs a snapshot",
    "slumbot": "play a snapshot vs Slumbot (/slumbot [name[-search]] [hands], default 20000; -search adds river re-solving)",
    "slumboteval": "snapshot live checkpoint and run 20k-hand Slumbot eval (/slumboteval [hands] [blueprint])",
    "help": "list commands",
}
HELP = "\n".join(f"/{c} - {d}" for c, d in COMMANDS.items())
NAME_RE = re.compile(r"^[A-Za-z0-9._-]+$")


class Commands:
    """Pure dispatcher: maps one message to a reply, enqueueing eval requests through `request`."""

    def __init__(self, owner_chat: str, status, request, snapshots, slumbot=None, slumbot_eval=None):
        self.owner, self.status, self.request, self.snapshots = str(owner_chat), status, request, snapshots
        self.slumbot, self.slumbot_eval = slumbot, slumbot_eval

    def handle(self, update: dict) -> str | None:
        msg = update.get("message") or {}
        if str((msg.get("chat") or {}).get("id")) != self.owner:
            return None
        parts = (msg.get("text") or "").split()
        if not parts or not parts[0].startswith("/"):
            return HELP
        cmd, args = parts[0][1:].split("@", 1)[0].lower(), parts[1:]
        if cmd == "status":
            return self.status()
        if cmd == "eval":
            return self._eval(args[0] if args else "now")
        if cmd == "slumbot" and self.slumbot:
            return self._slumbot(args)
        if cmd == "slumboteval" and self.slumbot_eval:
            return self._slumbot_eval(args)
        return HELP

    def _slumbot_eval(self, args: list[str]) -> str:
        hands, search = 20_000, True
        for a in args:
            low = a.lower()
            if a.isdigit():
                hands = int(a)
            elif low in ("blueprint", "nosearch", "no-search"):
                search = False
            elif low == "search":
                search = True
            else:
                return f"bad argument: {a!r} (usage: /slumboteval [hands] [blueprint])"
        if not 100 <= hands <= 1_000_000:
            return "hands must be between 100 and 1,000,000"
        return self.slumbot_eval(hands, search)

    def _slumbot(self, args: list[str]) -> str:
        name, hands = None, 20_000
        for a in args:
            if a.isdigit():
                hands = int(a)
            elif NAME_RE.match(a) and a.removesuffix("-search") in self.snapshots():
                name = a
            else:
                return f"unknown snapshot or bad argument: {a!r}"
        if not 100 <= hands <= 1_000_000:
            return "hands must be between 100 and 1,000,000"
        return self.slumbot(name, hands)

    def _eval(self, name: str) -> str:
        if name == "now":
            return self.request(None)
        if not NAME_RE.match(name):
            return f"invalid snapshot name: {name!r}"
        if name not in self.snapshots():
            return f"no snapshot {name!r}; have: {', '.join(self.snapshots()) or 'none'}"
        return self.request(name)


def skip_backlog(tg) -> int | None:
    """Offset just past the newest pending update, so a restart doesn't replay old commands."""
    latest = tg.get_updates(offset=-1, wait=0)
    return latest[-1]["update_id"] + 1 if latest else None


def listen(tg, commands: Commands, stop: threading.Event | None = None, sleep=time.sleep) -> None:
    """Long-polls getUpdates and replies until `stop` is set. Network errors back off and retry."""
    offset, backoff = None, 5
    while True:
        try:
            if offset is None:
                offset = skip_backlog(tg) or 0
            break
        except Exception as e:  # noqa: BLE001
            print(f"telegram listener start failed: {type(e).__name__}", file=sys.stderr, flush=True)
            sleep(backoff)
    try:
        tg.set_commands(COMMANDS)
    except Exception as e:  # noqa: BLE001 - menu is cosmetic
        print(f"setMyCommands failed: {type(e).__name__}", file=sys.stderr, flush=True)
    while not (stop and stop.is_set()):
        try:
            updates = tg.get_updates(offset=offset or None)
            backoff = 5
        except Exception as e:  # noqa: BLE001
            print(f"getUpdates failed: {type(e).__name__}", file=sys.stderr, flush=True)
            sleep(backoff)
            backoff = min(backoff * 2, 300)
            continue
        for u in updates:
            offset = u["update_id"] + 1
            try:
                reply = commands.handle(u)
            except Exception as e:  # noqa: BLE001 - a bad command must not kill the listener
                reply = f"command failed: {type(e).__name__}: {e}"
            if reply:
                tg.send(reply)
