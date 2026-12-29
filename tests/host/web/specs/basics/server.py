"""Answers that no file gives.  answer(h, path, query, body) -> True if it answered; h.reply() as in test_web.py."""
import json


def answer(h, path, query, body):
    if path == "/answer":
        h.reply(json.dumps({"method": h.command, "query": query}).encode(), ctype="application/json")
        return True
