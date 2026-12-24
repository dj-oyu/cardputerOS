export type Session = { minutes: number; target: number };

export function advance(s: Session): Session {
    return s;
}
