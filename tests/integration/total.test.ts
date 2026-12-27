import {describe,it,beforeEach,afterEach} from "node:test";
import assert from "node:assert/strict";
import {total} from "./total.js";

describe("price",()=>{
    let ready=false;
    beforeEach(()=>{ready=true});
    afterEach(()=>{ready=false});
    it("whole",()=>{assert.ok(ready);assert.equal(total(120,3),360)});
    it("fraction",async()=>{assert.equal(await total(120,1.5),0)});
});
