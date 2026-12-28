/* Built-in GPT Image, transparent_background=true
Use case: stylized-concept. Draw a completely original professional Japanese cel animation character rig parts sheet, TRUE TRANSPARENT BACKGROUND, landscape 3:2. This is a pre-cut production texture atlas of exactly THREE floating pieces of a tiny red fox companion, NOT an assembled character. No text, no labels, no lines between the three pieces, no shadow outside the forms. Arrange as follows, all three fully isolated, separated with generous transparent gutters:
LEFT TWO THIRDS: one gorgeous large, nearly symmetrical, head-on, EARLESS fluffy fox HEAD BASE only. The shape is a broad rounded triangle with a soft dome, little swept up crown cowlick and two generous, soft, tapered layered cheek tufts each side, full milk-cream cheeks and cream fluffy rounded chin. The main central upper 65 percent of the face is a beautifully shaded persimmon orange fur field with room for eyes. The cream muzzle is a continuous cream mask across the bottom 35 percent of the face rising on both sides near the cheeks. Head width approximately 1.4 times the height. Fully blank unbroken face base for animation, NO eyes, NO brows, NO nose, NO mouth, NO facial features, NO attached ears, NO holes. No neck or body. The rig will draw animated eyes, nose and mouth later. Delicate layered golden sunlit tips and ivory glints, copper red volume shadows framing the sides and backing the layered fur. One or two very subtle stroke accents in the fur only at the edges.
TOP RIGHT: one detached large upright tapered triangular RIGHT fox ear, its upper tip pointing up slightly to the right, dark espresso tip, orange outer pelt and creamy tufts overlapping the soft peach inner ear, wide orange base for overlapping behind the head.
BOTTOM RIGHT: one detached plump fox front paw viewed from the front resting over a ledge (no ledge drawn), cream with a little orange at the wrist, three distinct rounded curled ivory toes defined by two curved dark lines coming up from the bottom. Show the furry back of the paw facing the camera, NO pads.
Art direction: premium hand-drawn picture-book anime mascot, charming craft in every contour, intentionally simplified solid masses for readability on a tiny watch screen, polished thick tapered dark chocolate ink outer outlines around all parts (about 2% of head width), rich clean cel shading in warm tangerine, vermilion and honey, small restrained highlights, soft warm rosy bounce on ivory. No realism, no texture noise, no fur strands, no vignette, not a flat geometric logo, no sticker border. Each piece fully visible, cropped nowhere, transparent space around each.
*/
import {execFileSync} from "node:child_process";
import {writeFileSync} from "node:fs";
import {fileURLToPath} from "node:url";

const source=fileURLToPath(new URL("avatar_fox-parts.png",import.meta.url));
const rgba=execFileSync("ffmpeg",["-v","error","-i",source,"-f","rawvideo","-pix_fmt","rgba","-"],{maxBuffer:1e7});
if(rgba.length!==1536*1024*4)throw Error("Expected a 1536x1024 avatar_fox atlas");

// The ear base and the cheek overlap in X. Split in the transparent gutters.
function piece(x,y){
    // Exclude the cheek tuft in the top left corner of the paw crop.
    if(y>=608&&x>=1074)return x<1090&&y<700?null:"paw";
    if(y<590&&x>=(y<478?1060:1120))return "ear";
    return "fox";
}
function pack(name,left,top,w,h,n,pixels=rgba,stride=1536){
    const spr=Buffer.alloc(4+w*h*4);
    spr.writeUInt16LE(w,0);
    spr.writeUInt16LE(h,2);
    let dst=4;
    for(let j=0;j<h;j++)for(let i=0;i<w;i++){
        let r=0,g=0,b=0,a=0;
        for(let v=0;v<n;v++)for(let u=0;u<n;u++){
            const x=left+i*n+u,y=top+j*n+v;
            if(pixels===rgba&&piece(x,y)!==name)continue;
            const p=4*(stride*y+x),alpha=pixels[p+3];
            r+=pixels[p]*alpha;
            g+=pixels[p+1]*alpha;
            b+=pixels[p+2]*alpha;
            a+=alpha;
        }
        const divisor=255*n*n;
        spr[dst++]=Math.round(b/divisor);
        spr[dst++]=Math.round(g/divisor);
        spr[dst++]=Math.round(r/divisor);
        spr[dst++]=Math.round(a/(n*n));
    }
    writeFileSync(new URL("../layers/"+name+".spr",import.meta.url),spr);
}
pack("fox",12,58,136,115,8);
pack("ear",1072,20,56,71,8);
pack("paw",1068,601,44,40,10);
// Continuous elbow-to-toes artwork based on the middle pose in avatar_fox-beckon.png.
const arm=fileURLToPath(new URL("avatar_fox-arm.png",import.meta.url));
const pixels=execFileSync("ffmpeg",["-v","error","-i",arm,"-f","rawvideo","-pix_fmt","rgba","-"],{maxBuffer:1e7});
if(pixels.length!==1024*1536*4)throw Error("Unexpected avatar_fox arm dimensions");
pack("forearm",204,274,38,64,16,pixels,1024);
