import {badge} from "/sd/compiled.js";

export default [[null,"cell"], [null,"usb"], [0,"cell"], [20,"cell"],
    [21,"cell"], [12,"usb"], [100,"usb"]].map(([pct,power])=>badge({pct,power}));
