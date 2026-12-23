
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
app.get("/init", () => {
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
