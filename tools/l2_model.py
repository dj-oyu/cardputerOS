"""Match per-draw replayed code and texture misses to V3D event 29."""
import factor_model as factor
import lab_model
import v3d_stalls


def accounting(rows, source):
    """Compare events 28+29 against 21+23+25, without assuming an identity."""
    deltas = [r["l2_hits"] + r["l2_misses"] - r["icache_misses"] -
              r["uniform_misses"] - r["tmu_misses"] for r in rows]
    if not deltas:
        raise ValueError("empty counter log")
    return dict(source=source, draws=len(deltas), mismatches=sum(d != 0 for d in deltas),
                max_absolute=max(map(abs, deltas)))


def audit(runs, directory):
    checks = []
    for mode, d, _ in runs:
        if mode != "fresh":
            checks.append(accounting(lab_model.parse(directory/mode/"overlap.txt", "overlap"),
                                     mode+"-overlap"))
        log = d/"log.txt"
        if not log.exists():
            log = d/"test/log.txt"
        rows = [dict(zip(v3d_stalls.EVENTS, values)) for key, role, values in v3d_stalls.parse(log)
                if key[-1] == "render" and role != "mesh"]
        checks.append(accounting(rows, mode+"-avatars"))
    return checks

CANDIDATES = range(20)


def attach(rows, root, names, check_code=True):
    logs = sum((factor.read(root/(name+"-l2.csv")) for name in names), [])
    if len(rows) != len(logs):
        raise ValueError("incomplete L2 trace")
    for row, log in zip(rows, logs):
        if (any(row[k] != log[k] for k in ("index", "groups", "words"))
                or (check_code and row["i4"] != log["code_reads"])
                or row.get("b32k4w8", 0) != log["texture_reads"]):
            raise ValueError("different L1 streams")
        for k in CANDIDATES:
            if (not 0 <= log[f"evict_code{k}"] <= log[f"tex{k}"] <= log["texture_reads"]
                    or not 0 <= log[f"evict_tex{k}"] <= log[f"code{k}"] <= log["code_reads"]):
                raise ValueError("inconsistent L2 trace")
        row.update(log)


def misses(row, k):
    return row[f"code{k}"] + row[f"tex{k}"]


def rank(rows):
    def error(width, k):
        draws = [r for r in rows if r["width"] == width]
        total = sum(r["l2_misses_hw"] for r in draws)
        if not total:
            raise ValueError("missing measured L2 misses")
        return 100*sum(abs(misses(r, k)-r["l2_misses_hw"]) for r in draws)/total

    fit = {k: error(96, k) for k in CANDIDATES}
    winner = min(fit, key=fit.get)
    return winner, [dict(index=k, kib=8 << (k%4), ways=4 if k >= 16 else 1 << (k//4),
                         offset=2048 if k >= 16 else 0, fit=fit[k], selected=k == winner,
                         validation=error(256, k)) for k in CANDIDATES]


def features(r, k):
    return dict(r, l2=misses(r, k), displaced=r[f"evict_code{k}"]+r[f"evict_tex{k}"])
