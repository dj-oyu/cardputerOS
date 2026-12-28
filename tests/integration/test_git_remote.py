"""czgit's Git remotes: clone, fetch, pull and push against git-http-backend and sshd on the host."""
import base64
import getpass
import http.server
import os
import re
import shutil
import socket
import subprocess
import threading
import time

from czlib import test, check, Skip
from test_net import _net_session, _wait_ip

TOKEN = "emu-token/1"           # with a character that needs an escape in the file


def _git(*args, cwd=None, **env):
    e = dict(os.environ, GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null", GIT_AUTHOR_NAME="Host",
             GIT_AUTHOR_EMAIL="host@example.com", GIT_COMMITTER_NAME="Host", GIT_COMMITTER_EMAIL="host@example.com", **env)
    r = subprocess.run(["git", *args], cwd=cwd, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = r.stdout.decode(errors="replace")
    check(r.returncode == 0, f"host git {args}: {out[-600:]}")
    return out.strip()


def _server(root):
    """git http-backend for ROOT on 127.0.0.1.  /private needs TOKEN, /old/ redirects to /."""
    backend = os.path.join(_git("--exec-path"), "git-http-backend")
    if not os.path.exists(backend):
        raise Skip("host has no git-http-backend")
    basic = "Basic " + base64.b64encode(f"x-access-token:{TOKEN}".encode()).decode()

    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *a):
            pass

        def do_GET(self):
            path, _, query = self.path.partition("?")
            n = int(self.headers.get("Content-Length") or 0)
            body = self.rfile.read(n)
            def plain(code, *headers):
                self.send_response(code)
                for k, v in headers:
                    self.send_header(k, v)
                self.send_header("Content-Length", "0")
                self.end_headers()
            if path.startswith("/old/"):
                return plain(301, ("Location", self.path[4:]))
            if path.startswith("/private") and self.headers.get("Authorization") != basic:
                return plain(401, ("WWW-Authenticate", 'Basic realm="git"'))
            env = dict(os.environ, GIT_PROJECT_ROOT=root, GIT_HTTP_EXPORT_ALL="1", PATH_INFO=path, QUERY_STRING=query,
                       REQUEST_METHOD=self.command, CONTENT_TYPE=self.headers.get("Content-Type", ""),
                       CONTENT_LENGTH=str(n), GIT_PROTOCOL=self.headers.get("Git-Protocol", ""), REMOTE_USER="emu")
            r = subprocess.run([backend], input=body, env=env, stdout=subprocess.PIPE).stdout
            head, _, data = r.partition(b"\r\n\r\n")
            fields = [x.split(": ", 1) for x in head.decode().split("\r\n")]
            code = next((int(v[:3]) for k, v in fields if k == "Status"), 200)
            self.send_response(code)
            for k, v in fields:
                if k != "Status":
                    self.send_header(k, v)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        do_POST = do_GET

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def _bare(root, name):
    path = os.path.join(root, name)
    _git("init", "-q", "--bare", "-b", "main", path)
    for key in ("http.receivepack", "uploadpack.allowFilter"):
        _git("config", key, "true", cwd=path)
    return path


class Guest:
    def __init__(self, ctx, name):
        ctx.require_symbols("czgit_net", what="Git remotes")
        self.root = os.path.abspath(ctx.artifact(name))
        shutil.rmtree(self.root, ignore_errors=True)
        os.makedirs(self.root)
        self.srv = _server(self.root)
        self.url = f"http://10.0.2.2:{self.srv.server_address[1]}"
        self.g = _net_session(ctx, name)
        check(_wait_ip(ctx, self.g), "no DHCP lease")

    def sh(self, line, rc=0, want="", timeout=30):
        out = self.g.cmd(f"{line}; echo RC$?", timeout=timeout, expect=r"RC\d+\r?\n")
        got = int(re.search(r"RC(\d+)", out).group(1))
        check(got == rc and want in out, f"`{line}`: status {got}, wanted {rc} and {want!r}: {out[-700:]!r}")
        return out

    def stop(self):
        self.g.stop()
        self.srv.shutdown()


@test("git-remote", "czgit", slow=True)
def git_remote(ctx):
    """Clone a repository with an executable, a symlink, a submodule, a big file and a merge; commit,
    push, and check on the host that nothing but the edited file changed; pull a fast-forward and a
    real merge, refuse a push that is behind, run gc and fsck, and push a merge."""
    t = Guest(ctx, "git-remote")
    try:
        bare = _bare(t.root, "Demo.App.git")
        host = os.path.join(t.root, "host")
        _git("clone", "-q", bare, host)

        def write(path, data, mode=0o644):
            path = os.path.join(host, path)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(data if isinstance(data, bytes) else data.encode())
            os.chmod(path, mode)

        def commit(msg):
            _git("add", "-A", cwd=host)
            _git("commit", "-qm", msg, cwd=host)
            return _git("rev-parse", "HEAD", cwd=host)

        write("README.md", "hello\n")
        write("src/deep/main.c", "int main(void) { return 0; }\n" * 40)
        write("run.sh", "#!/bin/sh\necho hi\n", 0o755)
        write("big.bin", os.urandom(300 * 1024))
        write("名前.txt", "日本語\n")
        os.symlink("README.md", os.path.join(host, "link"))
        first = commit("最初のコミット")
        _git("update-index", "--add", "--cacheinfo", f"160000,{first},sub", cwd=host)
        _git("commit", "-qm", "Add a submodule", cwd=host)
        _git("checkout", "-qb", "side", cwd=host)
        write("side.txt", "side\n")
        _git("add", "side.txt", cwd=host)
        _git("commit", "-qm", "Side", cwd=host)
        _git("checkout", "-q", "main", cwd=host)
        write("src/other.c", "int x;\n")
        _git("add", "src/other.c", cwd=host)
        _git("commit", "-qm", "Other", cwd=host)
        _git("merge", "-q", "--no-edit", "side", cwd=host)
        _git("tag", "v1.0", cwd=host)
        _git("tag", "-a", "v1.1", "-m", "annotated", cwd=host)
        tip = _git("rev-parse", "HEAD", cwd=host)
        _git("push", "-q", "origin", "main", "side", "--tags", cwd=host)

        out = t.sh(f"git clone {t.url}/old/Demo.App.git", want="demo-app")
        check("sub (submodule)" in out and "big.bin" in out, f"hidden files are not named: {out!r}")
        tree = re.search(r"(/\S*wt/)demo-app is on main", out).group(1) + "demo-app"
        t.sh(f"cd {tree}")
        t.sh("cat 名前.txt", want="日本語")
        t.sh("cat src/deep/main.c", want="return 0")
        t.sh("git status --short")
        t.sh("git log --oneline -n 3", want=tip[:7])
        t.sh(f"git show {tip[:9]}", want="Merge branch")
        t.sh("git tag", want="v1.1")
        t.sh("git branch -r", want="origin/main " + tip[:10])
        t.sh("git remote -v", want="origin http://10.0.2.2")
        t.sh("git fetch", want="Already up to date")
        t.sh("git push", rc=1, want="git config user.name")
        t.sh('git config user.name "Emu User"')
        t.sh("git config user.email emu@example.com")
        t.sh("git push", want="Everything up to date")

        # edit an executable, add and delete
        t.sh("echo changed > run.sh")
        t.sh("mkdir docs")
        t.sh("echo new > docs/a.txt")
        t.sh("git add run.sh docs/a.txt")
        t.sh("git commit -m Edit on the device")
        t.sh("rm side.txt")
        t.sh("git add side.txt")
        t.sh("git commit -m Remove side")
        t.sh("git push", want="main -> main", timeout=90)
        _git("fsck", "--strict", cwd=bare)
        new = _git("rev-parse", "main", cwd=bare)
        check(_git("diff", "--raw", "--no-abbrev", tip, new, cwd=bare).count("\n") == 2, "other files changed")
        names = _git("ls-tree", "-r", new, cwd=bare)
        for want in ("100755 blob", "120000 blob", f"160000 commit {first}", "big.bin", "docs/a.txt"):
            check(want in names, f"{want} is missing: {names}")
        check(_git("log", "-1", "--format=%an <%ae>|%s", new, cwd=bare) == "Emu User <emu@example.com>|Remove side", "author")
        check(_git("rev-parse", f"{new}~2", cwd=bare) == tip, "parent")

        # fast-forward
        _git("pull", "-q", cwd=host)
        write("README.md", "hello\nfrom the host\n", 0o755)
        _git("add", "README.md", cwd=host)
        _git("commit", "-qm", "Host edit", cwd=host)
        _git("push", "-q", cwd=host)
        t.sh("git pull", want="Fast-forward", timeout=90)
        t.sh("cat README.md", want="from the host")

        # both sides move: refused, then merged
        _git("rm", "-q", "--cached", "sub", cwd=host)
        write("host.txt", "host\n")
        _git("add", "host.txt", cwd=host)
        _git("commit", "-qm", "Host two", cwd=host)
        _git("push", "-q", cwd=host)
        t.sh("echo local > local.txt")
        t.sh("git add local.txt")
        t.sh("git commit -m Local")
        t.sh("git push", rc=1, want="git pull first")
        t.sh("git push --force", rc=1, want="git fetch first")
        t.sh("git pull", want="commit main", timeout=90)
        t.sh("cat host.txt", want="host")
        t.sh("git fsck", want="fsck: OK")
        t.sh("git gc --aggressive --prune=now", timeout=90)
        t.sh("git push", want="main -> main", timeout=90)
        _git("fsck", "--strict", cwd=bare)
        names = _git("ls-tree", "-r", "main", cwd=bare)
        check("160000" not in names and "local.txt" in names and "host.txt" in names and "big.bin" in names, f"merge: {names}")
        check(len(_git("log", "-1", "--format=%P", "main", cwd=bare).split()) == 2, "the merge has one parent")

        # the same line on both sides
        _git("pull", "-q", cwd=host)
        write("README.md", "host line\n", 0o755)
        _git("add", "README.md", cwd=host)
        _git("commit", "-qm", "Host line", cwd=host)
        _git("push", "-q", cwd=host)
        t.sh("echo device line > README.md")
        t.sh("git add README.md")
        t.sh("git commit -m Device line")
        t.sh("git pull", rc=1)
        t.sh("git resolve", want="host line")
        t.sh("git resolve theirs")
        t.sh("git resolve --continue", timeout=60)
        t.sh("cat README.md", want="host line")
        t.sh("git push", want="main -> main")
        _git("fsck", "--strict", cwd=bare)
        check("100755 blob" in _git("ls-tree", "main", "README.md", cwd=bare), "README.md lost its mode")
        t.sh("git filter-repo --path run.sh --invert-paths --force", rc=1, want="on a server")

        # another branch of the server
        t.sh("git fetch origin side", want="origin/side")
        t.sh("git branch side origin/side")
        t.sh("git fsck", want="fsck: OK")
        t.sh("git push origin main:copy", want="copy")
        t.sh("git push --delete origin copy", want="Deleted copy")
        check("copy" not in _git("branch", cwd=bare), "copy is still there")
    finally:
        t.stop()


@test("git-auth", "czgit", slow=True)
def git_auth(ctx):
    """An empty private repository: no token, a wrong one and the right one; the first push from `git
    init`, tags, a shallow clone and a push from it, --force after a fetch, and the errors of a
    server that is not one."""
    t = Guest(ctx, "git-auth")
    try:
        bare = _bare(t.root, "private.git")
        url = f"{t.url}/private.git"
        t.sh(f"git clone {url}", rc=1, want="git auth HOST")

        def token(value):
            t.g.cmd(f"git auth {t.url}", expect="Token for")
            out = t.g.cmd(value, expect=r"Saved in|Cannot|Nothing")
            check(value not in out, "the token is echoed")
        token("wrong")
        t.sh(f"git ls-remote {url}", rc=1, want="refused the token")
        token(TOKEN)
        check(TOKEN not in t.sh("git auth", want=f"{t.url} x-access-token"), "token shown")
        t.sh(f"git clone {url}", rc=1, want="empty")
        t.sh("git clone https://user:secret@example.com/a/b", rc=1, want="without a password")
        t.sh(f"git ls-remote {t.url}/none.git", rc=1, want="No such repository")

        t.sh("git init")
        t.sh("git checkout main work")
        root = re.search(r"/\S*wt/", t.sh("git worktree list")).group(0)
        t.sh(f"cd {root}work")
        t.sh(f"git remote add origin {url}")
        t.sh(f"git remote add origin {url}", rc=1, want="exists")
        t.sh("git config user.name Emu")
        t.sh("git config user.email emu@example.com")
        t.sh("git push", rc=1, want="commit first")
        for i in range(4):
            t.sh(f"echo {i} > n.txt")
            t.sh("git add n.txt")
            t.sh(f"git commit -m Step {i}")
        t.sh("git push -u origin main", want="main -> main")
        t.sh("git tag v1")
        t.sh("git push origin v1", want="v1 -> v1")
        _git("fsck", "--strict", cwd=bare)
        check(_git("log", "--format=%s", "main", cwd=bare).split("\n") == [f"Step {i}" for i in (3, 2, 1, 0)], "history")
        check(_git("rev-parse", "v1", cwd=bare) == _git("rev-parse", "main", cwd=bare), "tag")
        t.sh("git log --oneline -n 1", want="Step 3")

        # the server moves by one; a commit takes its place only after a fetch
        host = os.path.join(t.root, "host")
        _git("clone", "-q", bare, host)
        with open(os.path.join(host, "h"), "w") as f:
            f.write("h")
        _git("add", "h", cwd=host)
        _git("commit", "-qm", "Host", cwd=host)
        _git("push", "-q", cwd=host)
        t.sh("echo x > x.txt")
        t.sh("git add x.txt")
        t.sh("git commit -m Mine")
        t.sh("git push --force", rc=1, want="git fetch first")
        t.sh("git fetch", want="updated origin/main")
        t.sh("git push", rc=1, want="git pull first")
        t.sh("git push --force", want="main -> main")
        check(_git("log", "-1", "--format=%s", "main", cwd=bare) == "Mine", "--force")

        # a shallow copy of another repository
        pub = _bare(t.root, "pub.git")
        other = os.path.join(t.root, "other")
        _git("clone", "-q", pub, other)
        for i in range(3):
            with open(os.path.join(other, "n.txt"), "w") as f:
                f.write(f"other {i}")
            _git("add", "n.txt", cwd=other)
            _git("commit", "-qm", f"Other {i}", cwd=other)
        _git("push", "-q", cwd=other)
        t.sh(f"git clone --depth 1 {t.url}/pub.git two", want="1 commits")
        t.sh(f"cd {root}two")
        t.sh("cat n.txt", want="other 2")
        t.sh("git ls-remote", want=_git("rev-parse", "main", cwd=pub))
        t.sh("git push origin HEAD:x", want="-> x")
        t.sh("git push --delete origin x", want="Deleted x")
        t.sh("echo two > two.txt")
        t.sh("git add two.txt")
        t.sh("git commit -m Two")
        t.sh("git push", want="-> main")
        check(_git("log", "--format=%s", "main", cwd=pub).split("\n") == ["Two", "Other 2", "Other 1", "Other 0"],
              "push from a shallow clone")
        _git("pull", "-q", cwd=other)
        _git("commit", "-q", "--allow-empty", "-m", "Empty", cwd=other)
        _git("push", "-q", cwd=other)
        t.sh("git pull", want="Fast-forward")
        _git("fsck", "--strict", cwd=pub)
        t.sh("git fsck", want="fsck: OK")
        t.sh("git remote remove pub", rc=1, want="Unknown remote")
        t.sh("git remote remove origin")
        t.sh(f"cd {root}work")
        t.sh("git remote -v", want="private.git")
        # the local store may hold branches of several servers
        t.sh(f"git remote add two {t.url}/pub.git")
        t.sh("git push -u two main:y", want="-> y")
        t.sh("git push origin HEAD:x", rc=1, want="origin is another repository")
        t.sh(f"git auth --remove {t.url}", want="Removed")
        t.sh(f"git ls-remote {url}", rc=1, want="git auth HOST")
    finally:
        t.stop()


def _sshd(root):
    """OpenSSH's sshd for the user of the tests; ROOT/keys lists who may log in.  (process, port)"""
    exe = shutil.which("sshd") or "/usr/sbin/sshd"
    if not os.path.exists(exe):
        raise Skip("host has no sshd")
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    key, conf = os.path.join(root, "hostkey"), os.path.join(root, "sshd_config")
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", key], check=True)
    with open(conf, "w") as f:
        f.write(f"Port {port}\nListenAddress 127.0.0.1\nHostKey {key}\nAuthorizedKeysFile {root}/keys\n"
                "PidFile none\nUsePAM no\nStrictModes no\nPasswordAuthentication no\n"
                "KbdInteractiveAuthentication no\nAcceptEnv GIT_PROTOCOL\n")
    p = subprocess.Popen([exe, "-D", "-E", os.path.join(root, "sshd.log"), "-f", conf])
    time.sleep(1)
    if p.poll() is not None:
        raise Skip("sshd cannot start")
    return p, port


@test("git-ssh", "czgit", slow=True)
def git_ssh(ctx):
    """The same over SSH: an unknown server, a key that is not registered, then clone, push (2 MB),
    pull and a repository that does not exist; a changed host key; GitHub's address."""
    t = Guest(ctx, "git-ssh")
    sshd = None
    try:
        sshd, port = _sshd(t.root)
        bare = _bare(t.root, "ssh-repo.git")
        host = os.path.join(t.root, "host")
        _git("clone", "-q", bare, host)
        with open(os.path.join(host, "a.bin"), "wb") as f:
            f.write(os.urandom(200 * 1024))
        _git("add", "a.bin", cwd=host)
        _git("commit", "-qm", "One", cwd=host)
        _git("push", "-q", cwd=host)
        url = f"ssh://{getpass.getuser()}@10.0.2.2:{port}{bare}"

        t.sh("git auth", want="settings/ssh/new")
        t.sh("git auth help", want="git auth --remove")
        t.g.cmd(f"git ls-remote {url}", expect="right key")
        t.g.cmd("no", expect="not accepted")
        t.g.cmd(f"git ls-remote {url}", expect="right key")
        t.g.cmd("yes", expect="git auth --ssh")
        key = re.search(r"ssh-ed25519 \S+", t.sh("git auth --ssh", want="Deploy keys")).group(0)
        check(key in t.sh("git auth --ssh"), "the key changed")
        t.sh("git auth", want="SSH key /sd/system/ssh/id_ed25519")
        with open(os.path.join(t.root, "keys"), "w") as f:
            f.write(key + "\n")
        t.sh(f"git ls-remote {url}", want="refs/heads/main (default)")
        out = t.sh(f"git clone {url}", want="ssh-repo is on main", timeout=60)
        t.sh("cd " + re.search(r"(/\S*wt/ssh-repo) is on", out).group(1))
        t.sh("git config user.name Emu")
        t.sh("git config user.email emu@example.com")
        # more than one channel window
        for i in range(10):
            t.sh(f"dd if=/dev/urandom of=b{i}.bin bs=1024 count=200" if ctx.info.has_cmd("dd") else f"cp a.bin b{i}.bin")
            t.sh(f"echo {i} >> b{i}.bin")
            t.sh(f"git add b{i}.bin")
        t.sh("git commit -m Two")
        t.sh("git push", want="main -> main", timeout=90)
        t.sh("git push", want="Everything up to date")
        t.sh("echo -n > empty.txt")
        t.sh("ls -l", want="empty.txt")
        t.sh("git add empty.txt")
        t.sh("git commit -m Two")
        t.sh("git push", want="main -> main", timeout=90)
        _git("fsck", "--strict", cwd=bare)
        check(_git("log", "-1", "--format=%an %s", "main", cwd=bare) == "Emu Two", "push")
        check(_git("ls-tree", "--name-only", "main", cwd=bare).count("\n") == 11, "files")
        _git("pull", "-q", cwd=host)
        with open(os.path.join(host, "c.txt"), "w") as f:
            f.write("three\n")
        _git("add", "c.txt", cwd=host)
        _git("commit", "-qm", "Three", cwd=host)
        _git("push", "-q", cwd=host)
        t.sh("git push origin main:refs/heads/x", want="x")
        t.sh("git push --delete origin x", want="Deleted x")
        t.sh("git pull", want="Fast-forward")
        t.sh("cat c.txt", want="three")
        t.sh("git fsck", want="fsck: OK")
        t.sh(f"git ls-remote {url}-none", rc=1, want="The server says: ")
        t.sh("git ls-remote ssh://-oProxy@h/x", rc=1, want="Use OWNER/REPO")

        # another key at the same address
        sshd.terminate()
        sshd.wait()
        os.remove(os.path.join(t.root, "hostkey"))
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", os.path.join(t.root, "hostkey")], check=True)
        sshd = subprocess.Popen([shutil.which("sshd") or "/usr/sbin/sshd", "-D", "-E", os.path.join(t.root, "sshd.log"),
                                 "-f", os.path.join(t.root, "sshd_config")])
        time.sleep(1)
        t.sh("git fetch", rc=1, want="HOST KEY CHANGED")
    finally:
        if sshd:
            sshd.terminate()
        t.stop()


@test("git-repos", "czgit", slow=True)
def git_repos(ctx):
    """One database per repository: two clones keep the names origin and main, 50 branches on the
    server, worktrees NAME@TREE, more repositories than open databases, copies between them, the
    choice outside of a worktree, and deleting: refused while something is only here."""
    t = Guest(ctx, "git-repos")
    try:
        host = os.path.join(t.root, "host")
        for name in ("a", "b"):
            bare = _bare(t.root, f"{name}.git")
            _git("clone", "-q", bare, host + name)
            with open(os.path.join(host + name, "who.txt"), "w") as f:
                f.write(f"I am {name}\n")
            with open(os.path.join(host + name, "big.txt"), "w") as f:
                f.write(f"{name} 0123456789\n" * 3000)
            _git("add", "-A", cwd=host + name)
            _git("commit", "-qm", f"First {name}", cwd=host + name)
            _git("push", "-q", cwd=host + name)
        for i in range(50):
            _git("branch", f"topic{i}", cwd=host + "a")
        _git("push", "-q", "--all", cwd=host + "a")

        t.sh("git branch", rc=1, want="No repository yet")
        t.sh("git repo", want="No repository yet")
        out = t.sh(f"git clone {t.url}/a.git", want="50 more branches")
        root = re.search(r"(/\S*wt/)a is on main", out).group(1)
        t.sh("git branch", want="main ")                    # the only one needs no cd
        t.sh("git --repo local branch", rc=1, want="no repository local")
        t.sh(f"git clone {t.url}/b.git", want="b is on main")
        t.sh(f"git clone {t.url}/a.git", rc=1, want="exists; give another name")
        t.sh("git branch", rc=1, want="Several repositories")
        t.sh("git --repo b log --oneline -n 1", want="First b")
        t.sh("git repo", want="b /sd/git/b.db")
        t.sh("ls /sd/git", want="a.db")
        for name in ("a", "b"):
            t.sh(f"cd {root}{name}")
            t.sh("cat who.txt", want=f"I am {name}")
            t.sh("git remote -v", want=f"origin {t.url}/{name}.git")
            t.sh("git log --oneline -n 1", want=f"First {name}")
            t.sh("git worktree list", want=f"wt/{name} main")
        t.sh("git config user.name Emu")
        t.sh("git config user.email emu@example.com")
        t.sh("echo from b > who.txt")
        t.sh("git add who.txt")
        t.sh("git commit -m Second b")
        t.sh("git push", want="main -> main")
        check(_git("log", "-1", "--format=%s", "main", cwd=os.path.join(t.root, "a.git")) == "First a", "wrong repository")

        # another worktree, and a branch of the server
        t.sh(f"cd {root}a")
        t.sh("git switch topic7", rc=1, want="fetch origin NAME")
        t.sh("git fetch origin topic7", want="origin/topic7")
        t.sh("git branch topic7 origin/topic7")
        t.sh("git worktree add fix topic7", want="wt/a@fix topic7")
        t.sh(f"cd {root}a@fix")
        t.sh("cat who.txt", want="I am a")
        t.sh("echo fixed > who.txt")
        t.sh("git status --short", want="who.txt")
        t.sh(f"cat {root}a/who.txt", want="I am a")
        t.sh("git add who.txt")
        t.sh("git commit -m Fix")
        # copies between repositories, large enough to be shared inside one
        t.sh(f"cp {root}b/big.txt {root}a@fix/copy.txt")
        t.sh(f"cp {root}a/big.txt {root}b/big.txt")
        t.sh(f"cat {root}a@fix/copy.txt | tail -n 1", want="b 0123456789")
        t.sh(f"cat {root}b/big.txt | tail -n 1", want="a 0123456789")
        t.sh("git add copy.txt")
        t.sh("git commit -m Copy")
        t.sh("git fsck", want="fsck: OK")

        # the local store beside them, and more repositories than are open at once
        t.sh("cd /sd")
        t.sh("git init")
        t.sh("git init", rc=1, want="already exists")
        t.sh("git checkout main a", rc=1, want="repository has this name")
        t.sh("git checkout main work", want="wt/work main")
        t.sh("git init work", rc=1, want="worktree has this name")
        t.sh("git init Bad", rc=1, want="names use")
        t.sh("git init local", rc=1, want="names use")
        for i in range(4):
            t.sh(f"git init r{i}", want=f"wt/r{i} main")
            t.sh(f"echo {i} > {root}r{i}/n.txt")
        for i in range(4):
            t.sh(f"cat {root}r{i}/n.txt", want=str(i))
        names = t.sh(f"ls {root}")
        for name in ("a@fix", "b", "r0", "r3", "work"):
            check(name in names, f"{name} is missing: {names}")
        t.sh("git repo", want="local /sd/cz")

        # many local branches
        t.sh(f"cd {root}r0")
        for i in range(63):
            t.sh(f"git branch b{i} main")
        t.sh("git branch one-more main", rc=1, want="limit")
        t.sh("git branch", want="b62 ")
        t.sh("git log", want="Initial empty tree")
        t.sh("cd /sd")

        # deleting
        t.sh("git repo remove none", rc=1, want="No such repository")
        t.sh("git repo remove r1", rc=1, want="not committed")
        t.sh("git repo remove a", rc=1, want="on no server")
        t.sh("git repo remove a --force", want="Deleted a")
        t.sh("git repo remove b", rc=1, want="not committed")
        t.sh(f"cd {root}b")
        t.sh("git reset --hard")
        t.sh("cd /sd")
        t.sh("git repo remove b", want="Deleted b")
        t.sh("git repo remove r0", rc=1, want="not committed")
        for i in range(4):
            t.sh(f"git repo remove r{i} --force", want=f"Deleted r{i}")
        names = t.sh(f"ls {root}", want="work")
        check("r0" not in names and "a@fix" not in names, f"worktrees are left: {names}")
        check(".db" not in t.sh("ls /sd/git"), "databases are left")
        t.sh("git repo remove local", want="Deleted local")
        t.sh("git repo", want="No repository yet")
        t.sh(f"git clone {t.url}/a.git", want="a is on main")
        t.sh(f"cat {root}a/who.txt", want="I am a")
        t.sh(f"git clone {t.url}/none.git", rc=1)
        check("none" not in t.sh("git repo"), "a failed clone leaves a repository")
    finally:
        t.stop()


@test("git-app", "czgit", slow=True)
def git_app(ctx):
    """The czgit app: clone a private repository (it asks for the token), commit in the shell, push
    from the branch menu (it asks for the author once) and pull."""
    t = Guest(ctx, "git-app")
    g = t.g
    n = 0

    def shot(name):
        nonlocal n
        n += 1
        g.shot(ctx.artifact(f"git-app-{n}-{name}.png"))

    def keys(*names):
        for k in names:
            g.key(k)
            time.sleep(0.35)

    def answer(text):
        g.type(text)
        time.sleep(0.5)
        keys("ENTER")
    try:
        bare = _bare(t.root, "private.git")
        host = os.path.join(t.root, "host")
        _git("clone", "-q", bare, host)
        with open(os.path.join(host, "a.txt"), "w") as f:
            f.write("one\n")
        _git("add", "a.txt", cwd=host)
        _git("commit", "-qm", "One", cwd=host)
        _git("push", "-q", cwd=host)
        g.serial("app czgit\n")
        time.sleep(1.5)
        shot("empty")
        keys("ENTER")
        answer(f"{t.url}/private.git")
        time.sleep(3)
        shot("token")
        keys("ESC", "ESC")              # no token: back to the first screen
        shot("back")
        keys("ENTER")
        answer(f"{t.url}/private.git")
        time.sleep(3)
        keys("ENTER")
        answer(TOKEN)                   # saved, and the clone starts again
        time.sleep(4)
        shot("cloned")
        root = re.search(r"/\S*wt/", t.sh("git worktree list", want="private main")).group(0)
        t.sh(f"cd {root}private")
        t.sh("echo two > b.txt")
        t.sh("git add b.txt")
        t.sh("git commit -m Two")
        keys("ENTER", "ENTER", *["DOWN"] * 8, "ENTER")
        shot("author")
        answer("Emu")
        answer("emu@example.com")
        time.sleep(0.5)
        shot("confirm")
        keys("ENTER")
        time.sleep(4)
        shot("pushed")
        check(_git("log", "-1", "--format=%an %s", "main", cwd=bare) == "Emu Two", "not pushed from the app")
        _git("pull", "-q", cwd=host)
        _git("commit", "-q", "--allow-empty", "-m", "Three", cwd=host)
        _git("push", "-q", cwd=host)
        keys("ESC", "ENTER", *["DOWN"] * 7, "ENTER")
        time.sleep(4)
        shot("pulled")
        t.sh("git log --oneline -n 1", want="Three")

        # a second repository, then delete both: one is saved on the server, one is not
        t.sh("cd /sd")
        keys("ESC", "ESC", "DOWN", "DOWN", "ENTER")
        answer("notes")
        time.sleep(1)
        shot("new")
        t.sh("git repo", want="notes /sd/git/notes.db")
        t.sh("git --repo notes worktree list", want="wt/notes main")
        keys("ESC")
        shot("list")
        keys("DOWN", "ENTER", "ENTER", *["DOWN"] * 9)
        shot("menu")
        keys("ENTER", "ENTER")
        time.sleep(1)
        shot("deleted")
        check("private" not in t.sh("git repo", want="notes"), "not deleted from the app")
        t.sh(f"echo draft > {root}notes/d.txt")
        t.sh(f"cd {root}notes")
        t.sh("git add d.txt")
        t.sh("cd /sd")
        keys("ENTER", "ENTER", *["DOWN"] * 9, "ENTER", "ENTER")
        time.sleep(1)
        shot("unsaved")
        keys("ENTER")
        time.sleep(1)
        shot("nothing")
        t.sh("git repo", want="No repository yet")
        g.key("ESC")
    finally:
        t.stop()
