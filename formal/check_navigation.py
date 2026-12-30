"""Enumerate navigation paths in zclaw.qnt. No Quint installation needed here.

This checks the static menu graph with modal callers, launcher and permissions.
Background completion and Home interrupts are checked separately by Quint.
"""
from ast import literal_eval
from collections import deque
from pathlib import Path
import argparse
import json
import re


def pages():
    src = Path(__file__).with_name("zclaw.qnt").read_text(encoding="utf8")
    data = src.split("pure val routes = Map(", 1)[1].split("\n  )", 1)[0]
    data = re.sub(r"^\s*//.*$", "", data, flags=re.M)
    # Fail closed on non-literal edges or duplicate inputs.
    graph = {}
    for match in re.split(r',\s*(?="[^"]+"\s*->\s*Map\()', data.strip()):
        title, pairs = match.split(" -> Map(")
        name = literal_eval(title)
        assert name not in graph and pairs.endswith(")"), match
        links = literal_eval("{" + pairs[:-1].replace(" -> ", ":") + "}")
        assert len(links) == pairs.count(" -> ") > 0, name
        graph[name] = links
    return graph


def visit(routes):
    # All witnesses start at the avatar, in read-only mode.
    start = ("avatar", "avatar", "avatar", True, 0)
    paths = {start: []}
    todo = deque([start])
    covered = {}
    reverse = {}
    while todo:
        state = todo.popleft()
        page, origin, caller, split, mode = state
        for key, dest in routes[page].items():
            if page == "home" and key.startswith(("Ctrl", "F5", "Tab", "icon")):
                if split == (key in ("icon", "Tab:move")):
                    continue
            if key in ("Enter:ask", "tool:ask") and mode != 1:
                continue
            if key in ("Enter:autoEdit", "tool:auto") and mode != 2:
                continue
            target = {"@origin": origin, "@caller": caller}.get(dest, dest)
            assert target in routes, (state, key, target)
            path = paths[state] + [(page, key, target)]
            if key == "Esc":
                expected = {"history": origin, "fileMenu": caller, "editor": "loading",
                            "standalone": "home", "events": "history", "detail": "events",
                            "patch": "events", "reading": "kana", "candidate": "reading"}
                assert target == expected.get(page, target), path
            if page in ("gate", "review", "confirm", "last") and key == "Enter":
                assert target == page, path
            if target == "save":
                assert (page, key) == ("last", "y"), path
            if page == "loading" and key not in ("Tab", "Esc", "mount", "failure"):
                assert target == page, path
            new_mode = (mode + 1) % 3 if key == "ShiftTab" else mode
            if key in ("Enter:select", "Enter:clear") or (target == "avatar" and page != "avatar"):
                new_mode = 0
            new = (target, page if key == "CtrlH" else origin,
                   page if key == "CtrlK:file" else caller,
                   True if key == "zclaw" else False if key == "upstream" else split, new_mode)
            reverse.setdefault(new, set()).add(state)
            covered.setdefault((page, key, target), path)
            if new not in paths:
                paths[new] = path
                todo.append(new)
    missing = {(p, k) for p in routes for k in routes[p]} - {(p, k) for p, k, _ in covered}
    assert not missing, missing
    # Even without a global Home escape there must be a way back.
    good = {s for s in paths if s[0] == "avatar"}
    todo = deque(good)
    while todo:
        for parent in reverse.get(todo.popleft(), set()) - good:
            good.add(parent)
            todo.append(parent)
    assert len(paths) == len(good), paths[next(iter(paths.keys() - good))]
    return covered


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--paths", type=Path, help="write one shortest witness per directed edge")
    args = parser.parse_args()
    graph = pages()
    witnesses = visit(graph)
    if args.paths:
        args.paths.write_text(json.dumps(list(witnesses.values()), indent=1) + "\n", encoding="utf8")
    print(f"ZClaw: {len(graph)} views, {sum(map(len, graph.values()))} inputs, "
          f"{len(witnesses)} resolved edges, all can return to avatar")
