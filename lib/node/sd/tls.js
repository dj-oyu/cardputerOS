import {Socket, Server} from "node:net";

function prepare(socket, server, options) {
    const name = server ? (options.cert ?? "") : (options.servername ?? options.host ?? "localhost");
    const pem = server ? options.key : options.ca;
    if (typeof name !== "string" || (pem !== undefined && typeof pem !== "string"))
        throw new TypeError("Expected PEM strings");
    if (server && (!!name !== (pem !== undefined))) throw new Error("Supply cert and key together");
    if (options.rejectUnauthorized === false) throw new Error("Certificate verification is required");
    socket.encrypted = true;
    socket.authorized = false;
    socket._tls = {server, name, pem};
    socket._handshakeTimer = setTimeout(() => socket._finish(-110), options.handshakeTimeout ?? 30000).unref();
}

// Called only before the first byte of a new exchange. Keep queued writes
// and request listeners while replacing the rejected idle endpoint.
export function reconnect(socket, options) {
    prepare(socket, false, options);
    socket.connect(options);
}

export function connect(options, host, listener) {
    if (typeof host === "function") listener = host;
    if (typeof options === "number") options = {port:options, host:typeof host === "string" ? host : "localhost"};
    const socket = new Socket();
    if (listener) socket.once("secureConnect", listener);
    prepare(socket, false, options);
    try { return socket.connect(options); }
    catch (e) { clearTimeout(socket._handshakeTimer); throw e; }
}

export function createServer(options, listener) {
    const server = new Server();
    if (listener) server.on("secureConnection", listener);
    server.on("connection", peer => {
        const fail = e => server.emit("tlsClientError", e, peer);
        peer.on("error", fail);
        peer.once("secure", () => {
            peer.off("error", fail);
            server.emit("secureConnection", peer);
        });
        prepare(peer, true, options);
    });
    return server;
}
export default {connect, createServer};
