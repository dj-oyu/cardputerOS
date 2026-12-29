document.documentElement.insertAdjacentHTML("beforeend", `<form id=g method=post enctype=text/plain><input name=x value=y><button formaction="/forms/to/307/echo/_kept.js" formmethod=post>Go</button></form>`);
kit.run(() => {
    kit.is("302 makes it a GET", [sent.method, sent.query, sent.body, sent.type], ["GET", "r=1", "", null]);
    kit.page();
    document.querySelector("button").click();
    return new Promise(() => {});
});
