/** Cardputer UI contract shared by the TSX compiler and editor. */
declare namespace UI {
    /** Current input state, or an empty string on builds without SKK. */
    function inputMode(): "" | "ascii" | "hiragana" | "katakana" | "romaji" | "reading" | "candidate";
    /** Single-key y/n prompt. Optional left and right arrows page through the details. */
    function Confirm(props:{label:string;onAnswer:(yes:boolean)=>void;onPage?:(step:-1|1)=>void}): JSX.Element;
    namespace JSX {
        interface Element { readonly __widget: unique symbol }
        interface ElementChildrenAttribute { children: {} }
        interface IntrinsicElements {}
    }
    type Child = JSX.Element | string | number | boolean | null | undefined | readonly Child[];
    type Color = number | string;
    type Paint = Color | readonly [Color,Color];
    interface StackProps { gap?: number; padding?: number; background?: Color; children?: Child }
    interface TextProps { size?: number; color?: Color; children?: string | number | readonly (string | number)[] }
    interface Surface { width?: number; height?: number }
    interface Style {
        fill?: Paint; stroke?: Color; strokeWidth?: number; opacity?: number;
        transform?: readonly [number,number,number,number,number,number];
        clip?: readonly [number,number,number,number];
    }
    interface Context {
        fillStyle: Paint; strokeStyle: Color; globalAlpha: number; lineWidth: number; fontSize: number;
        save():void; restore():void; translate(x:number,y:number):void; rotate(radians:number):void;
        scale(x:number,y?:number):void;
        transform(a:number,b:number,c:number,d:number,e:number,f:number):void;
        clipRect(x:number,y:number,w:number,h:number):void;
        fillRect(x:number,y:number,w:number,h:number):void;
        strokeRect(x:number,y:number,w:number,h:number):void;
        fillText(text:string,x:number,y:number):void;
        beginPath():void; closePath():void; moveTo(x:number,y:number):void; lineTo(x:number,y:number):void;
        quadraticCurveTo(a:number,b:number,x:number,y:number):void;
        bezierCurveTo(a:number,b:number,c:number,d:number,x:number,y:number):void;
        arc(x:number,y:number,r:number,start:number,end:number):void;
        fill():void; stroke():void;
    }
    interface Page { offset?:number; limit?:number; gap?:number; onScroll:(offset:number)=>void }
    interface ButtonProps { onPress: () => void; disabled?: boolean; children: string }
    function createElement(component: Function, props: unknown, ...children: Child[]): JSX.Element;
    function Fragment(props: { children?: Child }): JSX.Element;
}

declare function Column(props: UI.StackProps): UI.JSX.Element;
declare function Row(props: UI.StackProps): UI.JSX.Element;
declare function Text(props: UI.TextProps): UI.JSX.Element;
declare function Button(props: UI.ButtonProps): UI.JSX.Element;
declare function redraw(): void;
declare function Box(props:UI.StackProps): UI.JSX.Element;
declare function Stack(props:UI.StackProps): UI.JSX.Element;
declare function Grid(props:{columns?:number;gap?:number;children?:UI.Child}): UI.JSX.Element;
declare function ScrollView(props:UI.Page & {children?:UI.Child}): UI.JSX.Element;
declare function List<T>(props:UI.Page & {items:readonly T[];renderItem:(item:T,index:number)=>UI.Child}): UI.JSX.Element;
declare function Input(props:{value:string;placeholder?:string;maxLength?:number;onChange:(v:string)=>void;onSubmit?:(v:string)=>void;onPage?:(step:-1|1)=>void;onMode?:(key:"approval"|"workspace")=>void}): UI.JSX.Element;
declare function Toggle(props:{value:boolean;label?:string;onChange:(v:boolean)=>void}): UI.JSX.Element;
declare function Slider(props:{value:number;min?:number;max?:number;step?:number;label?:string;onChange:(v:number)=>void}): UI.JSX.Element;
declare function Tabs(props:{labels:readonly string[];index:number;onChange:(i:number)=>void;children:UI.Child}): UI.JSX.Element;
declare function Modal(props:{open:boolean;title:string;onClose:()=>void;children?:UI.Child}): UI.JSX.Element;
declare function Progress(props:UI.Surface & {value:number;max?:number;color?:UI.Paint}): UI.JSX.Element;
declare function Chart(props:UI.Surface & {values:readonly number[];min?:number;max?:number;color?:UI.Color}): UI.JSX.Element;
declare function Image(props:{rows:readonly string[];palette:{[key:string]:UI.Color};scale?:number}): UI.JSX.Element;
declare function Icon(props:{d:string;size?:number;color?:UI.Color}): UI.JSX.Element;
interface CanvasContext {
    /** Round-capped quadratic Bezier. Width in quarter-pixel steps, maximum 63.75 px. */
    strokeQuad(x:number,y:number,cx:number,cy:number,ex:number,ey:number,width:number,color:number):void;
    fillTriangle(x:number,y:number,u:number,v:number,x2:number,y2:number,color:number,alpha?:number):void;
    fillOval(x:number,y:number,rx:number,ry:number,color:number,shear?:number):void;
    drawLabel(text:string,x:number,y:number,width:number,color:number,zoom?:1|2):void;
    /** RGB565 black in the source is transparent. */
    /** One-based RGB565 indices. Each entry maps background R5, G6, B5 in 32+64+32 bytes. */
    /** Optional row-major byte offsets per 4x4 source tile, relative to (sx,sy). */
    drawIndexed(image:OffscreenCanvas | CanvasContext,x:number,y:number,sx:number,sy:number,w:number,h:number,table:ArrayBuffer,offsets?:ArrayBuffer):void;
    drawKeyed(image:OffscreenCanvas | CanvasContext,x:number,y:number,sx:number,sy:number,w:number,h:number,alpha?:number):void;
    /** Float32 rows: parent, two (x,y,radians) keys, then output x,y,cos,sin,slot. */
    poseRig(rows:ArrayBuffer,phase:number):void;
    /** LE u16 width,height then premultiplied BGRA. Centre XY, signed size, radians. */
    /** split in [-0.5,0.5] scales local left/right widths by 1+split and 1-split. */
    drawSprite(data:ArrayBuffer,x:number,y:number,w:number,h:number,angle?:number,split?:number):void;
    /** Premultiplied .spr on a row-major Q4 grid, optional horizontal UV reflection. */
    drawSpriteMesh(data:ArrayBuffer,xy:ArrayBuffer,cols:number,rows:number,mirror?:boolean):void;
    /** RGB565 texture and row-major signed Q4 XY pairs for (cols+1)*(rows+1) vertices. */
    drawMesh(texture:ArrayBuffer,w:number,h:number,xy:ArrayBuffer,cols:number,rows:number):void;
    readonly width:number; readonly height:number;
    clear(color:number):void;
    fillRect(x:number,y:number,w:number,h:number,color:number):void;
    fillCircle(x:number,y:number,r:number,color:number):void;
    drawLine(x:number,y:number,x2:number,y2:number,color:number):void;
    drawImage(image:OffscreenCanvas | CanvasContext,x:number,y:number,sx?:number,sy?:number,w?:number,h?:number):void;
}
declare class OffscreenCanvas {
    constructor(width:number,height:number);
    readonly width:number; readonly height:number;
    getContext(type:"2d"):CanvasContext;
    close():void;
}
declare function requestAnimationFrame(callback:(time:number)=>void):number;
declare function cancelAnimationFrame(handle:number):void;
declare function Canvas(props:UI.Surface & ({draw:(ctx:UI.Context)=>void;onFrame?:never} |
    {onFrame:(ctx:CanvasContext,time:number)=>void;fps?:15|30|60;draw?:never})): UI.JSX.Element;
declare function Svg(props:UI.Surface & {viewBox?:string;children?:UI.Child}): UI.JSX.Element;
declare function G(props:UI.Style & {children?:UI.Child}): UI.JSX.Element;
declare function Rect(props:UI.Style & {x?:number;y?:number;width:number;height:number}): UI.JSX.Element;
declare function Circle(props:UI.Style & {cx:number;cy:number;r:number}): UI.JSX.Element;
declare function Line(props:UI.Style & {x1:number;y1:number;x2:number;y2:number}): UI.JSX.Element;
declare function Polygon(props:UI.Style & {points:string}): UI.JSX.Element;
declare function Path(props:UI.Style & {d:string}): UI.JSX.Element;
declare function SvgText(props:UI.Style & {x?:number;y?:number;size?:number;children:string}): UI.JSX.Element;
