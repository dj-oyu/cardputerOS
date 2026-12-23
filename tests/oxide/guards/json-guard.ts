// Exercise both the ordinary shape walk and paths with observable key order.
app.get("/jsoncheck", () => {
  const encoded = '{"id":42,"name":"test"}';
  const rows = JSON.parse("[" + new Array(65).join(encoded + ",").slice(0, -1) + "]");
  const bulk = JSON.stringify(rows);
  if (bulk.length !== 1537 || JSON.parse(bulk)[63].name !== "test") throw Error("rows");
  const varied = '[{"a":1,"b":2},{"a":3},{"a":4,"b":5},{"a":6,"c":7},{"c":8,"a":9},null,[],{},{"":0},{"":1}]';
  if (JSON.stringify(JSON.parse(varied)) !== varied) throw Error("shape mismatch");
  const fields = '{"a":1,"b":2,"c":3,"d":4,"e":5,"f":6,"g":7,"h":8}';
  // Growth during a predicted fifth field may collect. Check the value,
  // following slots, a shortened row and a changed key at that boundary.
  const grow = '{"a":1,"b":2,"c":3,"d":4,"e":{"x":5},"f":6}';
  const boundary = '[' + new Array(257).join(grow + ',') +
    '{"a":1,"b":2,"c":3,"d":4,"z":7},{"a":1,"b":2,"c":3,"d":4}]';
  if (JSON.stringify(JSON.parse(boundary)) !== boundary) throw Error("shape growth");
  const mixedRows = '[{},{"a":1},{"a":2},null,{"a":3},' + fields + ',' + fields + ']';
  if (JSON.stringify(JSON.parse(mixedRows)) !== mixedRows) throw Error("empty first sibling");
  const nested = '[' + fields + ',{"a":[' + bulk + '],"b":2,"b":3,"4":5,"__proto__":1},' + fields + ',' + fields + ']';
  const siblings = JSON.parse(nested, (k: string, v: any) => v);
  if (siblings[1].a[0][63].id !== 42 || siblings[1].b !== 3 || siblings[1][4] !== 5 ||
      siblings[1].__proto__ !== 1 || JSON.stringify(siblings[3]) !== fields) throw Error("shape sibling");
  const backslash = '[{"a\\\\n":1},{"a\\n":2}]';
  if (JSON.parse(backslash)[1]["a\n"] !== 2) throw Error("escaped sibling");
  for (const s of ['[{"a\\nb":1},{"a\nb":2}]', '[{"a\\"b":1},{"a"b":2}]', '[{"a":1},{"a"']) {
    let failed = false;
    try { JSON.parse(s) } catch { failed = true }
    if (!failed) throw Error("invalid sibling");
  }
  const text = 'a\\b"\t\n\u0000\u001fÿ漢字😀\ud800x\udc00';
  const wire = JSON.stringify(text);
  if (JSON.parse(wire) !== text || wire.indexOf("\\ud800x\\udc00") < 0) throw Error("quote");
  const wide = new Array(9).join("12345678あいうえおかきく");
  if (JSON.parse(JSON.stringify(wide)) !== wide) throw Error("wide");
  const names = JSON.parse('{"\\u0061":1,"a":2,"ÿ":3,"漢":4,"__proto__":5}');
  if (JSON.stringify(names) !== '{"a":2,"ÿ":3,"漢":4,"__proto__":5}') throw Error("keys");
  const numbered = JSON.parse('{"s":1,"4294967294":2,"10":3,"2":4,"01":5}');
  if (JSON.stringify(numbered) !== '{"2":4,"10":3,"4294967294":2,"s":1,"01":5}') throw Error("order");
  const mixed = '{"id":1,"name":"x","__proto__":{},"length":7,"extra":9,"2":3,"\\u0069d":42}';
  for (let i = 0; i < 3; i++) {
    let seen = 0;
    const row = (JSON.parse as any)(mixed, (k: string, v: any, ctx: any) => {
      if (k === "id" && (++seen !== 1 || ctx.source !== "42")) throw Error("duplicate source");
      return v;
    });
    if (seen !== 1 || Object.getPrototypeOf(row) !== Object.prototype ||
        JSON.stringify(row) !== '{"2":3,"id":42,"name":"x","__proto__":{},"length":7,"extra":9}')
      throw Error("mixed transitions");
  }
  let hits = 0;
  const changing: any = { get a() { hits++; delete changing.b; changing.c = 3; return 1 }, b: 2 };
  Object.defineProperty(changing, "hidden", { value: 9 });
  if (JSON.stringify(changing) !== '{"a":1}' || hits !== 1) throw Error("snapshot");
  const obj = {a:1,b:2};
  if (JSON.stringify(obj, ["b","a"]) !== '{"b":2,"a":1}') throw Error("replacer");
  if (JSON.stringify([obj,{a:3,b:4}]) !== '[{"a":1,"b":2},{"a":3,"b":4}]') throw Error("siblings");
  if (JSON.stringify([0,-0,-2147483648,9007199254740991,1.25,1e21,Infinity]) !==
      '[0,0,-2147483648,9007199254740991,1.25,1e+21,null]') throw Error("numbers");
  if (1 / JSON.parse("-0") !== -Infinity || JSON.parse("1.25e2") !== 125 ||
      JSON.parse("100000000000000000000000000000000e-32") !== 1) throw Error("numeric parse");
  for (const invalid of ['"abc\\x"', '"a\nb"', '"open', '01', '1e+', '{"k":1,}']) {
    let failed = false;
    try { JSON.parse(invalid) } catch { failed = true }
    if (!failed) throw Error("invalid");
  }
  for (const ch of ["ÿ", "漢"]) {
    for (const n of [7, 8, 15, 16, 31, 32, 33, 129]) {
      const s = new Array(n + 1).join(ch);
      const x = JSON.parse('{"' + s + '":"' + s + '\\n' + ch + '"}');
      if (x[s] !== s + "\n" + ch) throw Error("scan boundary");
    }
    // String coercion creates an input not otherwise held by the caller.
    const input = {toString() {
      return '["' + ch + '\\u0041",1.20e2,' + new Array(513).join('{"k":1},') + '"tail"]';
    }};
    const revived = (JSON.parse as any)(input, (k: string, v: any, context: any) => {
      if (k === "0" && typeof v === "string") {
        if (context.source !== '"' + ch + '\\u0041"') throw Error("source");
        JSON.parse("[" + new Array(257).join('{"a":1},') + '0]');
      }
      if (k === "1" && context.source !== "1.20e2") throw Error("exponent source");
      return v;
    });
    if (revived[0] !== ch + "A" || revived[1] !== 120 || revived[514] !== "tail") throw Error("revive");
  }
  if (JSON.stringify(JSON.parse("[2147483647,2147483648,4294967294,4294967295,9007199254740991]"))
      !== "[2147483647,2147483648,4294967294,4294967295,9007199254740991]") throw Error("integers");
  return new Reply("1");
});
