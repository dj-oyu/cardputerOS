// Load only when a caller materializes a form. Search borrowed bytes using
// Buffer's native substring search. Only decode headers and text fields.
function invalid() { throw new TypeError("Invalid form data"); }
function params(header) {
    const result=Object.create(null);
    const re=/;\s*([^=;\s]+)\s*=\s*(?:"([^"]*)"|([^;]*))/g;
    for (const m of header.matchAll(re))
        result[m[1].toLowerCase()] ??= m[2] ?? m[3].trim();
    return result;
}
function part(form,headers,data) {
    let disposition, type="";
    for (const line of headers.split("\r\n")) {
        const colon=line.indexOf(":");
        if (colon<=0) invalid();
        const name=line.slice(0,colon).trim().toLowerCase();
        const value=line.slice(colon+1).trim();
        if (name==="content-disposition") disposition=value;
        if (name==="content-type") type=value;
    }
    if (!disposition || !/^form-data\s*;/i.test(disposition)) invalid();
    const p=params(disposition);
    if (p.name===undefined) invalid();
    const unescape=s=>s.replace(/%0D/gi,"\r").replace(/%0A/gi,"\n").replace(/%22/g,'"');
    let filename=p.filename;
    if (/^utf-8''/i.test(p["filename*"] || "")) {
        try { filename=decodeURIComponent(p["filename*"].slice(7)); }
        catch { invalid(); }
    } else if (filename!==undefined) filename=unescape(filename);
    const value=filename===undefined ? data.toString("utf8") :
        new File([data],filename,{type:type || "text/plain"});
    form.append(unescape(p.name),value);
}
export function parseForm(bytes,contentType) {
    const form=new FormData();
    const body=Buffer.from(bytes.buffer,bytes.byteOffset,bytes.byteLength);
    const mime=contentType.split(";",1)[0].trim().toLowerCase();
    if (mime==="application/x-www-form-urlencoded") {
        // URLSearchParams strips one leading '?' only in its constructor.
        for (const [key,value] of new URLSearchParams("?"+body.toString("utf8"))) form.append(key,value);
        return form;
    }
    if (mime!=="multipart/form-data") invalid();
    const boundary=params(contentType).boundary;
    if (!boundary || boundary.length>70 || /[^\x20-\x7e]/.test(boundary)) invalid();
    const delimiter=Buffer.from("--"+boundary), separator=Buffer.from("\r\n\r\n");
    let start=-1;
    for (let pos=0;;) {
        const at=body.indexOf(delimiter,pos);
        if (at<0) invalid();
        pos=at+delimiter.length;
        if (at && (body[at-2]!==13 || body[at-1]!==10)) continue;
        const last=body[pos]===45 && body[pos+1]===45;
        if (last) pos+=2;
        while (body[pos]===32 || body[pos]===9) pos++;
        if (!(last && pos===body.length) && !(body[pos]===13 && body[pos+1]===10)) continue;
        if (start>=0) {
            const segment=body.subarray(start,at-2);
            const split=segment.indexOf(separator);
            if (split<0) invalid();
            part(form,segment.toString("utf8",0,split),segment.subarray(split+4));
        }
        if (last) return form;
        start=pos+=2;
    }
}
