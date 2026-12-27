import type { Session } from "./logic.js";
import { Meter } from "./Meter.js";
let session: Session={minutes:0,target:25};
function set(minutes:number){session={minutes,target:25};redraw()}
export default function App(){
 return <Column><Meter session={session}/><Row>
 <Button onPress={()=>set(Math.min(25,session.minutes+5))}>Add</Button>
 <Button onPress={()=>set(0)}>Reset</Button></Row></Column>
}
