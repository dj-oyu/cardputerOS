# Sourced by run.sh.
broken "sleeps without a look"            's/^        look(q);$//'
broken "the position before the item"     's/^    side_item_t \*i = place(q);$/&\n    __atomic_store_n(\&q->wr, q->wr + 1, __ATOMIC_RELEASE); q->wr--;/'
broken "one place too many"               's/SIDE_SLOTS) {$/SIDE_SLOTS + 1) {/; s/rd_seen == SIDE_SLOTS)$/rd_seen == SIDE_SLOTS + 1)/'
broken "a call overtakes"                 's/^    SIDE_NOTE("ask", -1);$/&\n    if (side_at_home()) { fn(arg); return; }/'
broken "gives the item back too early"    's/^        side_do(q, i, s, s + i->sn);$/        SIDE_STORE(\&q->rd, q->rd + 1, "applied"); q->rd--;\n&/'
broken "does not copy"                    's/^    u8 \*to = more ? more : i->text;$/&\n    if (!more \&\& sn) sn--;/'
broken "comes back before the answer"     's/^        if (q->rd_seen == q->wr)$/        if (q->rd_seen + 1 >= q->wr)/'
