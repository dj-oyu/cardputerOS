import { advance, type Session } from "./logic.js";
import { Meter } from "./Meter.js";

let session: Session = { minutes: 0, target: 25 };

export default function App() {
    return (
        <Column gap={6}>
            <Meter session={session}/>
            <Row gap={8}>
                <Button onPress={() => { session = advance(session); redraw(); }}>+5 min</Button>
                <Button onPress={() => { session = { ...session, minutes: 0 }; redraw(); }}>Reset</Button>
            </Row>
        </Column>
    );
}
