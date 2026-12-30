/-! 列を共有メモリの輪で作る。wr は JS だけ、rd は描画側だけが進める。 -/
namespace Ring
structure R (α : Type) where
  mem : Nat → Option α
  wr : Nat
  rd : Nat
  q : List α        -- 抽象的な列 (Dom.queue)

def push {α} (N : Nat) (r : R α) (x : α) : Option (R α) :=
  if r.wr - r.rd < N then
    some { r with mem := fun i => if i = r.wr % N then some x else r.mem i, wr := r.wr + 1, q := r.q ++ [x] } else none
def pop {α} (r : R α) : Option (R α) := if r.rd < r.wr then some { r with rd := r.rd + 1, q := r.q.tail } else none

structure Inv {α} (N : Nat) (r : R α) : Prop where
  len : r.wr = r.rd + r.q.length
  fits : r.q.length ≤ N
  at' : ∀ i, (h : i < r.q.length) → r.mem ((r.rd + i) % N) = some r.q[i]

theorem mod_ne {N a b : Nat} (h : a < b) (h' : b < a + N) : a % N ≠ b % N := by
  intro e
  have h1 := Nat.div_add_mod a N
  have h2 := Nat.div_add_mod b N
  rw [e] at h1
  have h3 : N * (a / N) < N * (b / N) := by omega
  have h4 : a / N < b / N := Nat.lt_of_mul_lt_mul_left h3
  have h5 : N * (a / N + 1) ≤ N * (b / N) := Nat.mul_le_mul_left N h4
  rw [Nat.mul_add] at h5; omega

theorem inv_init {α} (N : Nat) : Inv N ({ mem := fun _ => none, wr := 0, rd := 0, q := [] } : R α) := by
  constructor <;> simp

/-- 書き込む場所は、まだ読まれていないどの場所とも (今読んでいる先頭とも) 重ならない -/
theorem push_apart {α} {N : Nat} {r r' : R α} {x : α} (I : Inv N r) (h : push N r x = some r') :
    ∀ i, i < r.q.length → (r.rd + i) % N ≠ r.wr % N := by
  intro i hi
  simp only [push] at h; split at h <;> simp at h
  have := I.len
  exact mod_ne (by omega) (by omega)

theorem inv_push {α} {N : Nat} {r r' : R α} {x : α} (I : Inv N r) (h : push N r x = some r') : Inv N r' := by
  have ap := push_apart I h
  simp only [push] at h; split at h <;> simp at h
  have hl := I.len
  subst h
  constructor
  · simp; omega
  · simp; omega
  · intro i hi
    simp at hi
    by_cases e : i < r.q.length
    · simp [ap i e, List.getElem_append_left e, I.at' i e]
    · have : i = r.q.length := by omega
      subst this; simp [← hl]

theorem inv_pop {α} {N : Nat} {r r' : R α} (I : Inv N r) (h : pop r = some r') : Inv N r' := by
  simp only [pop] at h; split at h <;> simp at h
  have hl := I.len; have hf := I.fits
  subst h
  constructor
  · simp; omega
  · simp; omega
  · intro i hi
    simp at hi
    have := I.at' (i + 1) (by omega)
    simp only [List.getElem_tail]
    rw [← this]; congr 2; omega

/-- 読む側が見る先頭は、抽象的な列の先頭と同じ -/
theorem head_ok {α} {N : Nat} {r : R α} (I : Inv N r) (h : 0 < r.q.length) : r.mem (r.rd % N) = some r.q[0] := by
  simpa using I.at' 0 h

/-- 使い終わる前に rd を進めると (popEarly)、読んでいる場所を JS が書き換える: 大きさ 1 の輪 -/
theorem bad_popEarly :
    ((push 1 ({ mem := fun _ => none, wr := 0, rd := 0, q := [] } : R Nat) 5).bind fun r =>
      (pop r).bind fun r1 => (push 1 r1 6).map fun r2 => r2.mem (r.rd % 1)) = some (some 6) := by decide
end Ring
#print axioms Ring.inv_push
#print axioms Ring.inv_pop
