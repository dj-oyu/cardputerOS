// HTTP can skip message construction without loading the diagnostics API.
export let active;
export function activate(channel) {
    (active ??= new Map()).set(channel.name,channel);
}
export function deactivate(channel) {
    if (active?.get(channel.name)===channel) {
        active.delete(channel.name);
        if (!active.size) active=undefined;
    }
}
