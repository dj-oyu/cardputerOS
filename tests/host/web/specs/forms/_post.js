const own = "http://" + sent.host;
document.body?.remove();
document.documentElement.insertAdjacentHTML("beforeend", `<body><form id=f method=POST enctype=multipart/form-data action=_multi.js><input name='a"b' value="1&#10;2"><textarea name=t>x
y</textarea><input name=empty><input type=file name=file></form><form id=g method=post action="/forms/to/302/echo/_get.js?r=1"><input name=x value=y></form>`);
kit.run(() => {
    kit.is("POST", [sent.method, sent.query, sent.type, sent.origin], ["POST", "q=1", "application/x-www-form-urlencoded", own]);
    kit.is("the body", sent.body, "n%0D%0A1=%C3%A9+%26%3D%2B*-._%7E%21%27%28%29&t=a%0D%0Ab&legend=1&m=1&m=&box=on&_charset_=UTF-8&b=&out=o&late=%21%26");
    kit.page();
    document.getElementById("f").submit();
    return new Promise(() => {});
});
