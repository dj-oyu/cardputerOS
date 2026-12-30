"""Answers for the specs of area apis."""


def answer(h, path, query, body):
    if path == "/bytes":
        h.reply(bytes(range(256)) * 80, ctype="application/octet-stream")
        return True
    if path == "/text":
        h.reply("こんにちは, streams".encode(), ctype="text/plain; charset=utf-8")
        return True
