// Input from the battery monitor.
export function badge(sample: { pct: number | null; power: "usb" | "cell" }): {
    label: string;
    tone: "muted" | "charging" | "low" | "normal";
} {
    return null;
}
