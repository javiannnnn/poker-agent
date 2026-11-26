from poker_agent.notify import Telegram


def test_disabled_without_token_or_chat(monkeypatch):
    monkeypatch.delenv("TELEGRAM_TOKEN", raising=False)
    monkeypatch.delenv("TELEGRAM_CHAT_ID", raising=False)
    assert not Telegram.from_config().enabled
    assert Telegram(None, "1").send("hi") is False


def test_config_file_and_env(tmp_path, monkeypatch):
    cfg = tmp_path / "c.env"
    cfg.write_text("TELEGRAM_TOKEN=abc\n")
    monkeypatch.setenv("TELEGRAM_CHAT_ID", "42")
    t = Telegram.from_config(cfg)
    assert (t.token, t.chat_id) == ("abc", "42")


def test_send_failure_returns_false_without_leaking_token(monkeypatch, capsys):
    def fail(*a, **k):
        raise OSError("https://api.telegram.org/botSECRET/sendMessage unreachable")
    monkeypatch.setattr("urllib.request.urlopen", fail)
    assert Telegram("SECRET", "1").send("hi") is False
    assert Telegram("SECRET", "1").send_photo(b"\x89PNG\r\n\x1a\n", caption="cap") is False
    assert "SECRET" not in capsys.readouterr().err
