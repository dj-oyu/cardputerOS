import app from "/wt/radio/app.js";

const totals = [];
for (const [price, count] of [[120, 3], [75, 0], [17, 1], [42, 9]]) {
    const res = await app.fetch(new Request("http://localhost/total/" + price + "/" + count));
    if (res.status !== 200) throw Error("HTTP " + res.status);
    totals.push((await res.json()).total);
}
export default totals;
