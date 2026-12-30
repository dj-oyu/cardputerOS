document.documentElement.insertAdjacentHTML("beforeend", `<form id=g method=post action="/forms/to/302/echo/_get.js?r=1"><input name=x value=y></form>`);
kit.run(() => {
    const [, mark] = /^multipart\/form-data; ?boundary=(.+)$/.exec(sent.type) ?? [];
    kit.ok("a boundary", mark);
    const part = (name, value, more = "") => `--${mark}\r\nContent-Disposition: form-data; name="${name}"${more}\r\n\r\n${value}\r\n`;
    kit.is("the parts", sent.body, part("a%22b", "12") + part("t", "x\r\ny") + part("empty", "") +
        part("file", "", `; filename=""\r\nContent-Type: application/octet-stream`) + `--${mark}--\r\n`);
    kit.page();
    document.getElementById("g").submit();
    return new Promise(() => {});
});
