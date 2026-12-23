import {Hono} from "/sd/hono/dist/index.js";
import {subtotal} from "./price.js";

const app = new Hono();
app.onError(error => { throw error; });
app.get("/total/:price/:count", c => {
    const price = Number(c.req.param("price"));
    const count = Number(c.req.param("count"));
    return c.json({total: subtotal(price, count)});
});
export default app;
