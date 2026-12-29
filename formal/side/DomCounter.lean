import Dom
namespace Dom
/-! まずい手順の反例。文書は (節の数, 文字) だけの小さなもの。 -/
inductive W | new | put (n : Nat)
/-- アプリの操作 a: false は何も変えない (描画)、true は節を 1 つ作る -/
def toy (appMakes : Bool) : Sys :=
  { D := Nat × Nat, W := W, R := Unit, A := Unit, V := Nat, X := Nat, d0 := (1, 0),
    wr := fun d w => match w with | .new => (d.1 + 1, d.2) | .put n => (d.1, n),
    wa := fun d w => match w with | .new => d.1 | .put _ => 0,
    rd := fun d _ => d, ra := fun d _ => d.2,
    ap := fun d _ => if appMakes then (d.1 + 1, d.2) else d, aa := fun _ _ => 99,
    view := fun d => d.1, vw := fun v w => match w with | .new => v + 1 | .put _ => v,
    va := fun v w => match w with | .new => v | .put _ => 0 }

theorem toy_lawful : Lawful (toy false) := by
  constructor
  · rintro d (_ | _) <;> rfl
  · rintro d (_ | _) <;> rfl
  · intros; rfl
  · intros; rfl

def holds {S : Sys} (o : Option (State S)) (p : State S → Bool) : Bool := match o with | some s => p s | none => false

/-- 0. 正しい手順: 書き込み 7 の後の問い合わせは 7 を読む (間にアプリが割り込んでも) -/
theorem good : holds (run (S := toy false) { cap := 2 } (init _)
    [.issue (.put 7), .ask (.r ()), .push, .push, .app (), .begin, .apply, .begin, .apply, .app (), .take])
    (fun s => (show List Nat from s.told) == ([0, 7] : List Nat)) = true := by decide

/-- 1. 追い越し: 自分の書いた 7 が読めない -/
theorem bad_jump : holds (run (S := toy false) { cap := 2, jump := true } (init _)
    [.issue (.put 7), .ask (.r ()), .begin, .apply, .take])
    (fun s => (show List Nat from s.told) == ([0, 0] : List Nat)) = true := by decide

/-- 2. 答えの置き場の共用: JS が受け取る前にアプリの答え 99 で上書きされる -/
theorem bad_sharedBox : holds (run (S := toy false) { cap := 2, sharedBox := true } (init _)
    [.issue (.put 7), .ask (.r ()), .push, .push, .begin, .apply, .begin, .apply, .app (), .take])
    (fun s => (show List Nat from s.told) == ([0, 99] : List Nat)) = true := by decide

/-- 3. 切り離す前に次のページを開く: 前のページの書き込みが新しい文書に入る -/
theorem bad_openEarly : holds (run (S := toy false) { cap := 2, openEarly := true } (init _)
    [.issue (.put 7), .push, .open, .begin, .apply])
    (fun s => s.ep == 1 && s.page == 0 && s.doc.2 == (7 : Nat)) = true := by decide

/-- 4. 読んでいる最中にメモリを返す -/
theorem bad_freeEarly : holds (run (S := toy false) { cap := 2, freeEarly := true } (init _)
    [.issue (.put 7), .push, .begin, .halt, .free]) (fun s => s.freed && s.reading) = true := by decide

/-- 5. 番号の予想: アプリ側も節を作ると、JS の予想 1 と実際の 2 が食い違う -/
theorem bad_predict : holds (run (S := toy true) { cap := 2 } (init _)
    [.issue .new, .push, .app (), .begin, .apply])
    (fun s => (show List Nat from s.told) == ([1] : List Nat) && (show List Nat from s.actual) == ([2] : List Nat)) = true := by decide
end Dom
