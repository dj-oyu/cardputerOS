// Exercise both the ordinary shape walk and paths with observable key order.
app.get("/jsoncheck", () => {
  const encoded = '{"id":42,"name":"test"}';
  const rows = JSON.parse("[" + new Array(65).join(encoded + ",").slice(0, -1) + "]");
  const bulk = JSON.stringify(rows);
  if (bulk.length !== 1537 || JSON.parse(bulk)[63].name !== "test") throw Error("rows");
  const text = 'a\\b"\t\n\u0000\u001fÿ漢字😀\ud800x\udc00';
  const wire = JSON.stringify(text);
  if (JSON.parse(wire) !== text || wire.indexOf("\\ud800x\\udc00") < 0) throw Error("quote");
  const wide = new Array(9).join("12345678あいうえおかきく");
  if (JSON.parse(JSON.stringify(wide)) !== wide) throw Error("wide");
  const names = JSON.parse('{"\\u0061":1,"a":2,"ÿ":3,"漢":4,"__proto__":5}');
  if (JSON.stringify(names) !== '{"a":2,"ÿ":3,"漢":4,"__proto__":5}') throw Error("keys");
  const numbered = JSON.parse('{"s":1,"4294967294":2,"10":3,"2":4,"01":5}');
  if (JSON.stringify(numbered) !== '{"2":4,"10":3,"4294967294":2,"s":1,"01":5}') throw Error("order");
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
  return new Reply("1");
});
