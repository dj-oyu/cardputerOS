import {resolve} from "node:path";
export const {URL, URLSearchParams} = globalThis;
export function pathToFileURL(path) {
    return new URL("file://" + resolve(path).split("/").map(encodeURIComponent).join("/"));
}
export function fileURLToPath(value) {
    const u = new URL(value);
    if (u.protocol !== "file:" || u.hostname && u.hostname!=="localhost" || /%2f/i.test(u.pathname))
        throw new TypeError("Expected local file URL");
    return decodeURIComponent(u.pathname);
}
export default {URL, URLSearchParams, pathToFileURL, fileURLToPath};
