import {writeFileSync} from "node:fs";

let result;
try {
    const suite = await import("/sd/check.mjs");
    result = {actual:suite.default};
} catch (error) {
    result = {error:String(error), stack:String(error.stack || "").slice(0, 700)};
}
writeFileSync("/sd/result.json", JSON.stringify(result));
console.log("suite-finished");
