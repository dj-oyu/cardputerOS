import type { Session } from "./logic.js";

export function Meter({ session }: { session: Session }) {
    return <Text>{session.minutes}</Text>;
}
