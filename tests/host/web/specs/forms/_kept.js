document.documentElement.insertAdjacentHTML("beforeend", `<form action="?old=1"><input name=x value="a b"></form>`);
const again = location.search;
kit.run(() => {
    if (again) { kit.is("GET takes the place of the query", [sent.method, sent.query], ["GET", "x=a+b"]); return; }
    kit.is("307 keeps it", [sent.method, sent.body, sent.type], ["POST", "x=y\r\n", "text/plain"]);
    kit.page();
    document.forms[0].submit();
    return new Promise(() => {});
});
