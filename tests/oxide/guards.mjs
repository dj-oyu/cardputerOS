import {readFileSync, writeFileSync} from "node:fs";

const entry = "/sd/typed.ts";
const base = readFileSync(entry, "utf8");
const suites = [
  ["micro guard object object-guard", {
    safe:1, pair:1368, branch:744, join:480, alloc:47, lookup:48, objectguard:1,
    guard:1, checks:1, scalar:1128, multi:96, capture:1128, method:1664
  }],
  ["flow flow-guard", {
    flowguard:1, flowcheck:1, read:240, make:240, write:146, update:240, across:1320, callloop:53
  }],
  ["ipa ipa-guard", {ipaguard:1, pick:1128, sum:1272, second:1272, fourth:1272, each:1272}],
  ["ctor-guard shell-guard lazy-guard", {lazycheck:1, shellcheck:1, ctorcheck:1, ctxcheck:1, pathcheck:1}],
  ["move-guard", {movecheck:1}],
  ["links-guard json-guard", {linkcheck:1, jsoncheck:1}]
];

for (const [names, expected] of suites) {
  const parts = names.split(" ").map(n => readFileSync("/sd/guards/" + n + ".ts", "utf8"));
  writeFileSync(entry, [base, ...parts].join("\n"));
  for (let pass = 0; pass < 2; pass++) {
    toggle(entry, 15);
    try {
      for (const [key, value] of Object.entries({...expected, verify:1, wrong:-7, ping:42})) {
        const repeat = ["ctxcheck", "shellcheck", "lazycheck"].includes(key) ? 100 : 4;
        for (let i = 0; i < repeat; i++) {
          const result = oxideRoute("/" + key, 42);
          if (result !== value) throw Error(key + " returned " + result);
        }
      }
    } finally {
      toggle();
    }
  }
  console.log("passed", names);
}
console.log("guards-ok");
