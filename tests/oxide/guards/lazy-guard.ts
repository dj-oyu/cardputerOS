// The same shape can hold a mixture of resolved functions and pending fields.
class LazyFields {
  value = 7;
  a = () => this.value;
  b = () => this.value + 1;
  c = () => this.value + 2;
}
let savedLazy = new LazyFields();
app.get("/lazycheck", () => {
  const x = new LazyFields();
  const y: Partial<LazyFields> & Pick<LazyFields, "a" | "c"> = new LazyFields();
  if (Object.keys(x).join(",") !== "value,a,b,c") throw Error("keys");
  const d = Object.getOwnPropertyDescriptor(x, "a");
  if (!d || !d.writable || !d.enumerable || !d.configurable || d.value !== x.a ||
      x.a === y.a || x.a !== x.a) throw Error("identity");
  x.value = 11;
  const read = x.a;
  if (read() !== 11 || y.a() !== 7) throw Error("this");
  delete y.b;
  y.a = () => 17;
  if ("b" in y || y.c() !== 9 || y.a() !== 17) throw Error("dictionary");
  x.b = () => 19;
  Object.defineProperty(x, "c", {enumerable: false});
  if (x.b() !== 19 || x.c() !== 13 || Object.keys(x).join(",") !== "value,a,b")
    throw Error("redefine");
  const z = new LazyFields();
  Object.defineProperty(z, "a", {get() { return () => 23 }});
  const copy = {...z};
  if (copy.a() !== 23 || copy.c !== z.c || copy.b() !== 8) throw Error("copy");
  const frozen = Object.freeze(new LazyFields());
  if (!Object.isFrozen(frozen) || frozen.b() !== 8) throw Error("freeze");
  const old = savedLazy;
  savedLazy = new LazyFields();
  if (Object.create(old).c !== old.c || old.c() !== 9) throw Error("prototype");
  return new Reply("1");
});
