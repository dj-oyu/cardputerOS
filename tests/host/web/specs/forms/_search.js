kit.run(() => {
    kit.is("method", sent.method, "GET");
    kit.is("the first button counts as pressed", sent.query, "q=cardputer&hl=a+b%26c&go=Go");
    kit.is("no body", sent.body, "");
    kit.is("no origin", sent.origin, null);
    kit.is("the address", location.search, "?q=cardputer&hl=a+b%26c&go=Go");
});
