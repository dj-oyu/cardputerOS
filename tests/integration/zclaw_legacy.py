"""Exercise the old single-file Webhook API only on a private test SD."""
from pathlib import Path


def webhook_fixture(folder):
    # These tests cover the native generator and the proposal/cancel protocol.
    # zclaw_navigation.py exercises the unmodified production command parser.
    ui = Path("examples/zclaw/chat_ui.js").read_text(encoding="utf8")
    assert ui.count("onSubmit:submit,") == 1
    ui = ui.replace("onSubmit:submit,", "onSubmit:fixtureSubmit,")
    ui += """
function fixtureSubmit(text){
    if(text==="demo" || text==="timer" || text==="bounce"){
        const job=text==="bounce"?"/jsx radio Bounce animate a cyan ball bouncing up and down and add a size button":
            "/make radio "+(text==="timer"?"timer":"lap")+" --demo";
        if(zclawExchange(job,true)){update();change("")}
    }else if(text==="rename" || text==="conflict" || text==="sky"){
        const request=text==="sky"?"Rename LAP COUNTER to SKY COUNTER":text;
        if(zclawExchange(request,true,"propose",file)){update();change("")}
    }else submit(text);
}
"""
    target = folder / "webhook-ui.js"
    target.write_text(ui, encoding="utf8")
    return ["--no-precompile", "--extra", f"{target}=zclaw/chat_ui.js"]
