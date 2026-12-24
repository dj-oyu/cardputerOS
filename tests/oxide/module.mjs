import {value} from "./delay.mjs";
import {parse} from "node:querystring";
import legacy from "./value.cjs";

if (value !== 42 || legacy.id !== "ok") throw Error("module order");
if (!import.meta.main || import.meta.filename !== "/sd/module.mjs" || import.meta.dirname !== "/sd")
    throw Error("import.meta");
if (parse("q=%E7%8C%AB&x=a+b").q !== "猫") throw Error("querystring");
if ((await import("./delay.mjs")).value !== value || globalThis.visits !== 1)
    throw Error("module identity");
console.log("module-ok");
