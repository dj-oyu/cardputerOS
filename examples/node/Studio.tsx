let page = 0, power = 60, enabled = true, name = "", first = 0, popup = false;
const sky = 0x112644, dusk = 0x604b7e, sun = 0xffbd76, ridge = 0x193759;
const gold = 0xffd293;

function Landscape() {
    return <Row gap={4}>
        <Svg width={128} height={64} viewBox="0 0 128 64">
            <Rect width={128} height={64} fill={[sky,dusk]}/>
            <Circle cx={89} cy={27} r={14} fill={sun}/>
            <Path d="M0 48 L33 22 L60 45 L79 36 L128 55 V64 H0 Z" fill={ridge}/>
            <Line x1={0} y1={54} x2={127} y2={54} stroke={gold}/>
            <SvgText x={6} y={6} fill={gold}>06:45</SvgText>
        </Svg>
        <Canvas width={128} height={64} draw={c=>{
            c.fillStyle=[sky,dusk];
            c.fillRect(0,0,128,64);
            c.fillStyle=sun;
            c.arc(89,27,14,0,Math.PI*2);
            c.fill();
            c.beginPath();
            c.fillStyle=ridge;
            c.moveTo(0,48); c.lineTo(33,22); c.lineTo(60,45); c.lineTo(79,36);
            c.lineTo(128,55); c.lineTo(128,64); c.lineTo(0,64); c.closePath();
            c.fill();
            c.beginPath();
            c.strokeStyle=gold;
            c.moveTo(0,54); c.lineTo(127,54); c.stroke();
            c.fillStyle=gold; c.fillText("06:45",6,6);
        }}/>
    </Row>;
}

export default function App() {
    return <Tabs labels={["View","Tune","Log","Info"]} index={page} onChange={i=>{page=i;redraw();}}>
        <Column gap={2}>
            <Landscape/>
            <Row><Text size={10}>SVG</Text><Text size={10}>CANVAS</Text></Row>
        </Column>
        <Column gap={3}>
            <Grid><Input value={name} placeholder="Name" onChange={s=>{name=s;redraw();}}/>
                <Toggle label="Live" value={enabled} onChange={b=>{enabled=b;redraw();}}/></Grid>
            <Slider value={power} label="Level" step={5} onChange={v=>{power=v;redraw();}}/>
            <Progress width={256} value={power} color={[gold,sun]}/>
        </Column>
        <Box background={sky} padding={3}>
            <Chart height={18} values={[20,45,24,52,32,90,power]} color={gold}/>
            <List items={["Dawn","Noon","Dusk","Night"]} limit={1} offset={first}
                onScroll={i=>{first=i;redraw();}} renderItem={s=><Text>{s}</Text>}/>
        </Box>
        <Column gap={5}>
            <Grid columns={3}>
                <Image rows={[".XX.","XXXX",".XX."]} palette={{X:sun}} scale={5}/>
                <Icon d="M12 1 L23 22 H1 Z"/>
                <Stack><Progress width={60} height={18} value={power}/><Text>LVL</Text></Stack>
            </Grid>
            <Button onPress={()=>{popup=true;redraw();}}>Details</Button>
            <Modal open={popup} title="STUDIO" onClose={()=>{popup=false;redraw();}}>
                <ScrollView limit={2} offset={0} onScroll={()=>{}}>
                    <Text>Vector demo</Text><Text>{name || "Guest"}</Text>
                </ScrollView>
            </Modal>
        </Column>
    </Tabs>;
}
