"""Polite client for the Slumbot HTTP API (https://slumbot.com).

Etiquette (agreed with the maintainer in slumbot2019 issue #49): one sequential
session, at least `min_gap_s` between requests, exponential backoff when the
server is overloaded.
"""

from __future__ import annotations

import os
import time
from typing import Callable

import requests

BASE_URL = "https://slumbot.com"
REQUEST_TIMEOUT_S = 30.0
MAX_TRIES = 6
MAX_BACKOFF_S = 60.0

Post = Callable[[str, dict], dict]


class TransientHTTPError(Exception):
    """5xx, timeout or connection failure: the request may or may not have been applied."""


class RateLimitedError(TransientHTTPError):
    """HTTP 429: the server rejected the request unprocessed, so any request may be retried."""


class SlumbotError(Exception):
    """The server answered with an error_msg (or an unusable non-JSON 4xx)."""

    def __init__(self, message: str, response: dict):
        super().__init__(message)
        self.response = response


def requests_post(base_url: str = BASE_URL, timeout: float = REQUEST_TIMEOUT_S,
                  session=None) -> Post:
    session = session or requests.Session()

    def post(path: str, body: dict) -> dict:
        try:
            r = session.post(base_url + path, json=body, timeout=timeout)
        except (requests.Timeout, requests.ConnectionError) as e:
            raise TransientHTTPError(str(e)) from e
        if r.status_code == 429:
            raise RateLimitedError("HTTP 429")
        if r.status_code >= 500:
            raise TransientHTTPError(f"HTTP {r.status_code}")
        try:
            return r.json()
        except ValueError:
            raise SlumbotError(f"HTTP {r.status_code}: non-JSON response", {}) from None

    return post


class SlumbotClient:
    def __init__(
        self,
        post: Post | None = None,
        min_gap_s: float = 0.5,
        clock: Callable[[], float] = time.monotonic,
        sleep: Callable[[float], None] = time.sleep,
    ):
        self._post = post or requests_post()
        self._min_gap_s = min_gap_s
        self._clock = clock
        self._sleep = sleep
        self._last_request: float | None = None
        self._token: str | None = None

    @property
    def token(self) -> str | None:
        return self._token

    def login_from_env(self) -> bool:
        user, password = os.environ.get("SLUMBOT_USER"), os.environ.get("SLUMBOT_PASS")
        if not user or not password:
            return False
        self._request("/api/login", {"username": user, "password": password})
        return True

    def new_hand(self) -> dict:
        if not self._token:
            return self._request("/api/new_hand", {})
        try:
            return self._request("/api/new_hand", {"token": self._token})
        except SlumbotError:
            # Most likely an expired token: start a fresh session once.
            self._token = None
            self.login_from_env()
            return self._request("/api/new_hand", {"token": self._token} if self._token else {})

    def act(self, incr: str) -> dict:
        # Not idempotent: a timed-out act may have been applied, so only 429s are retried.
        return self._request("/api/act", {"token": self._token, "incr": incr},
                             retry_on=RateLimitedError)

    def _request(self, path: str, body: dict,
                 retry_on: type[Exception] = TransientHTTPError) -> dict:
        for attempt in range(MAX_TRIES):
            self._wait_for_gap()
            try:
                response = self._post(path, body)
            except TransientHTTPError as e:
                if attempt == MAX_TRIES - 1 or not isinstance(e, retry_on):
                    raise
                self._sleep(min(2.0**attempt, MAX_BACKOFF_S))
                continue
            if response.get("token"):
                self._token = response["token"]
            if response.get("error_msg"):
                raise SlumbotError(response["error_msg"], response)
            return response
        raise AssertionError("unreachable")

    def _wait_for_gap(self) -> None:
        if self._last_request is not None:
            wait = self._min_gap_s - (self._clock() - self._last_request)
            if wait > 0:
                self._sleep(wait)
        self._last_request = self._clock()
