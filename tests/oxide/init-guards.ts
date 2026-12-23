
// Append to the edited Hono source fixture and build a fresh CZC.
class Flags {
  count = 17
  ready = false
  opt = null
  extra?: number
}
class WithBrand {
  value = 7
  #read() { return this.value }
  read() { return this.#read() }
}
let effects = 0
function mark() {
  effects++
  if (effects % 2 === 0) throw 23
  return 11
}
class Effect {
  plain = 1
  result = mark()
}
class Parent { value = 5 }
class Child extends Parent { value = 9 }
// A retry must reach the generic handler before the first coercion.
function checkDispatch() {
  let calls = 0
  const v = { valueOf() { calls++; return 3 } }
  let n: any = v
  if (n++ !== 3 || n !== 4 || calls !== 1) throw Error("increment")
  if ((v as any) < 3 || Number(calls) !== 2) throw Error("comparison")
  let hi = 2147483647, lo = -2147483648
  if (++hi !== 2147483648 || --lo !== -2147483649) throw Error("overflow")
  let i = 0
  do { i++ } while (i < 5)
  if (i !== 5) throw Error("loop")
  const read = (xs: number[]) => {
    const [a, b, c] = xs
    return a + (b ?? 10) + (c ?? 100)
  }
  const xs = [1, 2, 3]
  if (read(xs) !== 6) throw Error("dense")
  delete xs[1]
  if (read(xs) !== 14) throw Error("hole")
  xs.length = 1
  if (read(xs) !== 111) throw Error("length")
  let reads = 0
  const getter = [1, 2, 3]
  Object.defineProperty(getter, "1", { get() { reads++; return 7 } })
  if (read(getter) !== 11 || reads !== 1) throw Error("getter")
  let steps = 0, closes = 0
  const custom: any = [7, 8, 9]
  custom[(globalThis as any).Symbol.iterator] = () => ({
    next() { return { value: ++steps, done: false } },
    return() { closes++; return { done: true } }
  })
  if (read(custom) !== 6 || steps !== 3 || closes !== 1) throw Error("iterator")
}

app.get("/init", () => {
  checkDispatch()
  const text = "a\u3042\ud83d\ude00"
  if (text.charCodeAt(0) !== 97 || text.charCodeAt(1) !== 0x3042 ||
      text.charCodeAt(2) !== 0xd83d || text.charCodeAt(3) !== 0xde00 ||
      !isNaN(text.charCodeAt(-1)) || !isNaN(text.charCodeAt(4))) throw Error("units")
  let converted = 0
  const at = { valueOf() { converted++; return 1 } }
  if (text.charCodeAt(at as any) !== 0x3042 || converted !== 1) throw Error("index")
  const previous = String.prototype.charCodeAt
  try {
    String.prototype.charCodeAt = () => 43
    if (text.charCodeAt(1) !== 43) throw Error("overridden")
  } finally {
    String.prototype.charCodeAt = previous
  }
  const a = new Flags()
  if (a.count !== 17 || a.ready !== false || a.opt !== null ||
      !Object.prototype.hasOwnProperty.call(a, "extra")) throw Error("fields")
  if (new WithBrand().read() !== 7 || new Child().value !== 9) throw Error("class")
  const old = effects
  let result = 0
  try { result = new Effect().result; new Effect() }
  catch (e) { result += Number(e) }
  if (effects !== old + 2) throw Error("effects")
  return new Reply(String(result))
})
