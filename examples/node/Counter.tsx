let count = 0;

export default function App() {
    return <Column gap={8} padding={8}>
        <Text size={10} color={0x5be8c1}>CARDPUTER  /  COUNTER</Text>
        <Text>Count: {count}</Text>
        <Row gap={6}>
            <Button onPress={() => { count++; redraw(); }}>Add one</Button>
            <Button disabled={!count} onPress={() => { count = 0; redraw(); }}>Reset</Button>
        </Row>
        <Text color={0xa6b9d1}>Use arrows and Enter</Text>
    </Column>;
}
