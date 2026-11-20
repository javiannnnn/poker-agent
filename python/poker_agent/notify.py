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

    def send(self, text: str) -> bool:
        """True if Telegram accepted the message. Errors never mention the URL (it holds the token)."""
        if not self.enabled:
            return False
        data = urllib.parse.urlencode({"chat_id": self.chat_id, "text": text}).encode()
        req = urllib.request.Request(f"https://api.telegram.org/bot{self.token}/sendMessage", data=data)
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as r:
                return bool(json.load(r).get("ok"))
        except Exception as e:  # noqa: BLE001 - best effort by design
            print(f"telegram send failed: {type(e).__name__}", file=sys.stderr, flush=True)
            return False


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config")
    p.add_argument("text")
    args = p.parse_args()
    sys.exit(0 if Telegram.from_config(args.config).send(args.text) else 1)


if __name__ == "__main__":
    main()
