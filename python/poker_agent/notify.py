"""Telegram notifications (stdlib only, so it runs on the watcher VM's plain python3).

Reads TELEGRAM_TOKEN and TELEGRAM_CHAT_ID from a config.env-style file or the environment.
Sending is best effort: a missing token or a failed request never raises.

Usage: python -m poker_agent.notify --config infra/config.env "message"
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import urllib.parse
import urllib.request

from poker_agent.cloud_run import read_env


class Telegram:
    def __init__(self, token: str | None, chat_id: str | None, timeout: float = 15):
        self.token, self.chat_id, self.timeout = token, chat_id, timeout

    @classmethod
    def from_config(cls, path: str | os.PathLike | None = None) -> "Telegram":
        env = read_env(path) if path else {}
        get = lambda k: env.get(k) or os.environ.get(k)  # noqa: E731
        return cls(get("TELEGRAM_TOKEN"), get("TELEGRAM_CHAT_ID"))

    @property
    def enabled(self) -> bool:
        return bool(self.token and self.chat_id)

    def call(self, method: str, params: dict, timeout: float | None = None) -> dict:
        """Raw Bot API call; raises on network errors. Never put the URL in a message (token)."""
        data = urllib.parse.urlencode(params).encode()
        req = urllib.request.Request(f"https://api.telegram.org/bot{self.token}/{method}", data=data)
        with urllib.request.urlopen(req, timeout=timeout or self.timeout) as r:
            return json.load(r)

    def send(self, text: str) -> bool:
        """True if Telegram accepted the message. Errors never mention the URL (it holds the token)."""
        if not self.enabled:
            return False
        try:
            return bool(self.call("sendMessage", {"chat_id": self.chat_id, "text": text}).get("ok"))
        except Exception as e:  # noqa: BLE001 - best effort by design
            print(f"telegram send failed: {type(e).__name__}", file=sys.stderr, flush=True)
            return False

    def get_updates(self, offset: int | None, wait: int = 30) -> list[dict]:
        params = {"timeout": wait, "allowed_updates": '["message"]'}
        if offset is not None:
            params["offset"] = offset
        return self.call("getUpdates", params, timeout=wait + 15).get("result", [])

    def set_commands(self, commands: dict[str, str]) -> None:
        self.call("setMyCommands", {"commands": json.dumps(
            [{"command": c, "description": d} for c, d in commands.items()])})


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config")
    p.add_argument("text")
    args = p.parse_args()
    sys.exit(0 if Telegram.from_config(args.config).send(args.text) else 1)


if __name__ == "__main__":
    main()
