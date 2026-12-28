export type Session = { minutes: number; target: number };

export function advance(s: Session): Session {
    const minutes = Math.min(s.target, s.minutes + 5);
    return { minutes, target: s.target };
}
