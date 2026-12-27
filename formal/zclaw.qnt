// ZClaw foreground navigation. Menu choices and external outcomes are
// semantic inputs. A key consumed by an overlay never also reaches its parent.
module zclaw {
  // One row per view. check_navigation.py reads this same table for BFS.
  pure val routes = Map(
    "avatar" -> Map("Tab" -> "home", "Esc" -> "home", "ShiftTab" -> "avatar", "CtrlW" -> "workspace",
      "CtrlJ" -> "kana", "?" -> "help", "/clear" -> "avatar", "CtrlH" -> "history", "CtrlO" -> "editor",
      "CtrlK:file" -> "fileMenu", "CtrlK:repo" -> "repo", "F5:ready" -> "sketch", "F5:missing" -> "avatar",
      "Enter:message" -> "sending", "Enter:task" -> "working", "Enter:ask" -> "confirm", "Enter:blocked" -> "avatar",
      "Enter:autoEdit" -> "proposing", "Enter:sketch" -> "sketch"),
    "workspace" -> Map("CtrlW" -> "avatar", "Enter:invalid" -> "workspace", "Enter:select" -> "avatar", "Enter:clear" -> "avatar", "Esc" -> "home"),
    "kana" -> Map("q" -> "katakana", "l" -> "avatar", "Shift" -> "reading", "type" -> "romaji", "CtrlJ" -> "avatar"),
    "katakana" -> Map("q" -> "kana", "l" -> "avatar"),
    "romaji" -> Map("Esc" -> "kana", "Enter" -> "kana"),
    "reading" -> Map("Space" -> "candidate", "Esc" -> "kana", "Enter" -> "kana"),
    "candidate" -> Map("Space" -> "candidate", "x" -> "candidate", "Esc" -> "reading", "Enter" -> "kana"),
    "help" -> Map("Right" -> "help", "Left" -> "help", "type" -> "avatar", "Tab" -> "home"),
    "sending" -> Map("reply" -> "avatar", "voice" -> "speaking", "error" -> "avatar", "Esc" -> "avatar", "Tab" -> "home"),
    "speaking" -> Map("Esc" -> "avatar", "done" -> "avatar", "Enter:message" -> "sending", "Tab" -> "home"),
    "working" -> Map("tool:ask" -> "gate", "tool:auto" -> "working", "tool:read" -> "working", "Esc" -> "stop", "Tab" -> "home", "done" -> "avatar", "error" -> "avatar"),
    "stop" -> Map("yes" -> "avatar", "no" -> "working"),
    "gate" -> Map("y" -> "working", "n" -> "avatar", "Enter" -> "gate", "Esc" -> "gate", "Right" -> "gate", "Left" -> "gate", "Tab" -> "home"),
    "confirm" -> Map("y:create" -> "working", "y:edit" -> "proposing", "n" -> "avatar", "Enter" -> "confirm", "Esc" -> "confirm", "Tab" -> "home"),
    "proposing" -> Map("short" -> "last", "long" -> "review", "error" -> "avatar", "Esc" -> "avatar", "Tab" -> "home"),
    "review" -> Map("Right:last" -> "last", "Right" -> "review", "Left" -> "review", "y" -> "review", "n" -> "discard", "Tab" -> "home"),
    "last" -> Map("Left:more" -> "review", "y" -> "save", "n" -> "discard", "Enter" -> "last", "Tab" -> "home"),
    "save" -> Map("success" -> "avatar", "stale" -> "avatar", "retry" -> "last"),
    "discard" -> Map("done" -> "avatar", "retry" -> "last"),
    "sketch" -> Map("Esc" -> "avatar"),
    "loading" -> Map("mount" -> "avatar", "Tab" -> "home", "Esc" -> "home", "ShiftTab" -> "loading", "Enter" -> "loading", "CtrlO" -> "loading", "failure" -> "failed"),
    "failed" -> Map("Esc" -> "home"),
    "home" -> Map("Tab" -> "loading", "icon" -> "loading", "CtrlH" -> "history", "CtrlK:file" -> "fileMenu",
      "CtrlK:repo" -> "repo", "CtrlO" -> "editor", "F5:ready" -> "homeSketch", "settings" -> "settings",
      "installed" -> "app", "tour" -> "tour", "editor" -> "standalone", "Tab:move" -> "home"),
    "homeSketch" -> Map("Esc" -> "home"),
    "tour" -> Map("ask" -> "working", "Esc" -> "home"),
    "app" -> Map("Esc" -> "home"),
    "history" -> Map("Esc" -> "@origin", "Enter:task" -> "events", "empty" -> "history"),
    "events" -> Map("Esc" -> "history", "Left" -> "events", "Right" -> "events", "Enter" -> "detail",
      "K:patch" -> "patch", "CtrlK:file" -> "fileMenu", "CtrlO" -> "editor", "stale" -> "events"),
    "detail" -> Map("Esc" -> "events", "Down" -> "detail", "CtrlK:file" -> "fileMenu", "CtrlO" -> "editor", "K:patch" -> "patch"),
    "patch" -> Map("Esc" -> "events", "Down" -> "patch", "CtrlK:file" -> "fileMenu", "CtrlO" -> "editor"),
    "editor" -> Map("Esc" -> "loading", "CtrlL" -> "loading", "CtrlL:dirty" -> "editor", "CtrlO" -> "open",
      "CtrlM" -> "editorMenu", "CtrlK:file" -> "fileMenu", "F5:js" -> "preview", "F5:c" -> "editorSketch", "CtrlS" -> "editor"),
    "standalone" -> Map("Esc" -> "home", "CtrlL" -> "loading"),
    "open" -> Map("Esc" -> "editor", "select" -> "editor"),
    "editorMenu" -> Map("Esc" -> "editor", "close:dirty" -> "close", "build" -> "editor"),
    "close" -> Map("cancel" -> "editor", "discard" -> "home"),
    "editorSketch" -> Map("Esc" -> "editor"),
    "preview" -> Map("Esc" -> "editor", "I" -> "install"),
    "install" -> Map("cancel" -> "preview", "ok" -> "preview", "error" -> "preview"),
    "fileMenu" -> Map("Esc" -> "@caller", "diff" -> "diff", "cached" -> "cached", "add" -> "@caller", "unstage" -> "@caller", "commit" -> "message", "clean" -> "@caller"),
    "diff" -> Map("Esc" -> "fileMenu"),
    "cached" -> Map("Esc" -> "fileMenu"),
    "message" -> Map("Esc" -> "@caller", "Enter" -> "commit"),
    "commit" -> Map("yes" -> "@caller", "no" -> "@caller", "stale" -> "@caller"),
    "repo" -> Map("Esc" -> "home", "branch" -> "summary"),
    "summary" -> Map("Esc" -> "repo", "history" -> "log", "work" -> "index", "checks" -> "checks"),
    "log" -> Map("Esc" -> "summary", "Enter" -> "revision"),
    "revision" -> Map("Esc" -> "log", "compare" -> "pick", "read" -> "reader"),
    "reader" -> Map("Esc" -> "revision"),
    "pick" -> Map("Esc" -> "revision", "Enter" -> "compare"),
    "compare" -> Map("Esc" -> "pick", "reverse" -> "compare"),
    "checks" -> Map("Esc" -> "summary"),
    "index" -> Map("Esc" -> "summary", "staged" -> "indexDiff", "pending" -> "indexDiff", "reflog" -> "indexDiff", "stash" -> "shelf", "CtrlK:file" -> "fileMenu"),
    "indexDiff" -> Map("Esc" -> "index"),
    "shelf" -> Map("Esc" -> "index", "Enter" -> "stash"),
    "stash" -> Map("Esc" -> "shelf", "pop" -> "index", "apply" -> "index", "drop" -> "index"),
    "settings" -> Map("H:Enter" -> "preferences", "Esc" -> "home"),
    "preferences" -> Map("Esc" -> "settings", "launcher" -> "launcher", "skin" -> "skins", "fps" -> "fps", "voice" -> "voices", "api" -> "api", "inference" -> "servers", "toggle" -> "preferences"),
    "launcher" -> Map("upstream" -> "preferences", "zclaw" -> "preferences", "Esc" -> "preferences"),
    "skins" -> Map("select" -> "preferences", "Esc" -> "preferences"),
    "fps" -> Map("15" -> "preferences", "30" -> "preferences", "Esc" -> "preferences"),
    "voices" -> Map("off" -> "preferences", "mio" -> "preferences", "yamato" -> "preferences", "Esc" -> "preferences"),
    "api" -> Map("timeout" -> "timeout", "unlink" -> "unlink", "online" -> "api", "history" -> "api", "Esc" -> "preferences"),
    "timeout" -> Map("select" -> "api", "Esc" -> "api"),
    "unlink" -> Map("yes" -> "api", "no" -> "api"),
    "servers" -> Map("Esc" -> "preferences", "add" -> "providers", "select" -> "server"),
    "providers" -> Map("Esc" -> "servers", "custom" -> "url", "preset" -> "server"),
    "url" -> Map("Esc" -> "servers", "ok" -> "server"),
    "server" -> Map("Esc" -> "servers", "name" -> "rename", "endpoint" -> "endpoint", "key" -> "secret", "model" -> "models", "test" -> "test", "delete" -> "remove", "use" -> "server", "effort" -> "server", "images" -> "server", "retain" -> "server", "protocol" -> "server"),
    "rename" -> Map("Esc" -> "server", "ok" -> "server"),
    "endpoint" -> Map("Esc" -> "server", "ok" -> "server"),
    "secret" -> Map("Esc" -> "server", "plain" -> "warn", "encrypted" -> "server"),
    "warn" -> Map("yes" -> "server", "no" -> "server"),
    "models" -> Map("Esc" -> "server", "choose" -> "server", "offline" -> "manual"),
    "manual" -> Map("Esc" -> "server", "ok" -> "server"),
    "test" -> Map("ok" -> "server", "error" -> "server"),
    "remove" -> Map("yes" -> "servers", "no" -> "server")
  )

  var page: str
  var origin: str
  var caller: str
  var split: bool
  var mode: int
  var pending: str
  var safe: bool

  action init = all {
    page' = "avatar", origin' = "avatar", caller' = "avatar", split' = true,
    mode' = 0, pending' = "", safe' = true
  }

  pure val jobs = Set("sending", "working", "gate", "speaking", "proposing", "review", "last")
  pure val fromHome = Set("Tab", "CtrlH", "CtrlK:repo", "CtrlK:file", "CtrlO", "F5:ready")
  def allowed(k: str): bool = all {
    page != "home" or not(fromHome.contains(k)) or split,
    page != "home" or not(Set("Tab:move","icon").contains(k)) or not(split),
    page != "home" or k != "tour" or pending == "",
    k != "Enter:ask" or mode == 1, k != "Enter:autoEdit" or mode == 2,
    k != "tool:auto" or mode == 2, k != "tool:ask" or mode == 1
  }
  action step = {
    nondet k = routes.get(page).keys().filter(x => allowed(x)).union(Set("Home","finish")).oneOf()
    val dest = if (k == "Home") "home" else if (k == "finish") page else routes.get(page).get(k)
    val resume = dest == "avatar" and pending != "" and k != "finish"
    val target = if (dest == "@origin") origin else if (dest == "@caller") caller
      else if (resume) pending else dest
    all {
      page' = target,
      origin' = if (page != "history" and target == "history" and Set("home","avatar").contains(page)) page else origin,
      caller' = if (k == "CtrlK:file") page else caller,
      split' = if (page == "launcher" and k != "Home" and k != "Esc" and k != "finish") k == "zclaw" else split,
      mode' = if (k == "ShiftTab") (mode+1)%3
        else if (Set("Enter:select","Enter:clear").contains(k) or (target == "avatar" and page != "avatar")) 0 else mode,
      pending' = if (resume or (k == "finish" and Set("working","sending","speaking","proposing").contains(pending))) ""
        else if (target == "home" and jobs.contains(page)) page else pending,
      safe' = all {
        k != "Home" or target == "home",
        target != "save" or page == "save" or (page == "last" and k == "y"),
        k != "tool:auto" or mode == 2,
        not(Set("gate","confirm","review","last").contains(page)) or k != "Enter" or target == page,
        page != "review" or k != "y" or target == "review",
        page != "editor" or k != "Esc" or target == "loading",
        page != "history" or k != "Esc" or target == origin,
        page != "fileMenu" or k != "Esc" or target == caller,
        page != "home" or k != "Tab" or split,
        page != "loading" or not(Set("ShiftTab","Enter","CtrlO").contains(k)) or target == "loading"
      }
    }
  }
  val inv_all = safe and routes.keys().contains(page) and mode >= 0 and mode <= 2
    and Set("avatar","home").contains(origin) and (pending == "" or jobs.contains(pending))
    and routes.get(page).keys().exists(k => allowed(k))
}
