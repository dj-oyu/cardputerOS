import { advance, type Session } from "./logic.js";
import { Meter } from "./Meter.js";

let session: Session = { minutes: 0, target: 25 };

export default function App() {
    return <Meter session={session}/>;
}
