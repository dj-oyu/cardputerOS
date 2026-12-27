// A pinhole camera looks into a three-sided cabinet. Coordinates are in LCD
// pixels relative to the face. Four luminous wires move with the mesh.
uniform sampler2D image, cloud;
uniform vec3 a0,b0,a1,b1,a2,b2,a3,b3;
uniform vec4 lengths;
uniform vec3 lowerL,lowerR,upperL,upperR;
uniform float vapor;

// Irradiance from a segment and a rough specular lobe. Project the segment
// onto a plane perpendicular to the reflected ray and find its nearest point.
vec2 wire(vec3 p,vec3 n,vec3 ray,vec3 center,vec3 axis,float len){
    // A centred segment has constant direction and length. Keep those
    // out of the per-fragment path; project its midpoint once.
    vec3 mid=center-p;
    vec3 u=axis;
    float depth=dot(mid,ray);
    vec3 w=mid-ray*depth;
    float spec=0.;
    // Outside five lobe widths even a white filament contributes less
    // than half an 8-bit step. Bound the entire segment before projecting.
    float radius=.5*len+5.*(1.+.0456*max(0.,depth+.5*len));
    if(dot(w,w)<radius*radius){
        float du=dot(u,ray);
        vec3 v=u-ray*du;
        float k=clamp(-dot(w,v)/(.001+dot(v,v)),-.5,.5);
        vec3 e=w+v*k;
        float width=1.+.0456*max(0.,depth+k*du);
        spec=width*width/(width*width+dot(e,e));
    }
    float inv=inversesqrt(dot(mid,mid)+90.);
    float flux=max(0.,dot(mid,n))*inv*inv*inv*len;
    return vec2(flux,spec*spec);
}

void main(){
    vec2 xy=vec2(gl_FragCoord.x,54.-gl_FragCoord.y)*2.;
    // Use 24 wider samples under the bubble, keeping 2 px around the face.
    xy.x+=min(48.,xy.x);
    vec3 eye=vec3(0.,0.,160.);
    vec3 dir=vec3(xy.x-206.,54.-xy.y,-160.);
    float floorT=38./max(.01,-dir.y);
    float sideT=113./max(.01,abs(dir.x));
    float hit=min(1.45,min(floorT,sideT));
    vec3 p=eye+dir*hit;
    float ground=step(floorT,hit);
    float side=step(sideT,hit)*(1.-ground);
    vec3 n=vec3(-sign(dir.x)*side,ground,1.-side-ground);
    vec3 ray=normalize(dir*vec3(1.-2.*side,1.-2.*ground,2.*(side+ground)-1.));
    vec2 l=wire(p,n,ray,a0,b0,lengths.x)+wire(p,n,ray,a1,b1,lengths.y)
          +wire(p,n,ray,a2,b2,lengths.z)+wire(p,n,ray,a3,b3,lengths.w);
    vec2 uv=vec2(p.x+side*p.z,p.y+ground*p.z);
    vec2 edge=abs(fract(uv/27.+.5)-.5);
    float seam=1.-smoothstep(.014,.063,min(edge.x,edge.y));
    float across=smoothstep(-52.,52.,p.x);
    vec3 flux=mix(mix(upperL,upperR,across),mix(lowerL,lowerR,across),ground);
    float falloff=1./(1.+.00022*dot(p,p));
    vec3 color=vec3(.008,.017,.038)+flux*(.016+falloff*.24+sqrt(l.x)*1.7);
    color+=flux*(.68*l.y);
    // Follow the floor ray back to the emissive image at z=0. A wider
    // footprint towards the viewer gives the floor a brushed finish.
    float travel=max(0.,p.z/max(.01,-ray.z));
    vec3 q=p+ray*travel;
    vec2 m=vec2(q.x+206.,54.-q.y)/vec2(304.,108.);
    vec2 r=(1.+travel*.0336)/vec2(304.,108.);
    vec3 mirror=.25*(texture2D(image,m+r).rgb+texture2D(image,m-r).rgb
               +texture2D(image,m+vec2(-r.x,r.y)).rgb+texture2D(image,m+vec2(r.x,-r.y)).rgb);
    color+=mirror*ground*smoothstep(0.,5.,p.z)*(.92-.006*travel);
    color*=1.-.39*seam;
    // RGBA target coordinates start at the top. The ceiling is four
    // pixels above the display. Keep the room visible through thin fog.
    vec2 st=(xy-vec2(110.,-4.))/vec2(192.,64.);
    vec4 flow=texture2D(cloud,st);
    float d=flow.b*vapor;
    float sx=sign(dir.x);
    float depth=texture2D(cloud,st+vec2(-sx*.035,.076)).b;
    if(d>0.){
        vec2 fromEar=vec2(abs(dir.x)-36.,xy.y-27.);
        float scatter=1./(1.+.0014*dot(fromEar,fromEar));
        // One step towards the wire estimates shadowing inside the plume.
        float fringe=max(0.,d-depth);
        vec3 lamp=mix(upperL,upperR,step(0.,dir.x));
        vec3 fog=vec3(.13,.18,.26)+scatter*lamp*vec3(1.08,.82,.66)*(1.-.7*depth);
        fog+=vec3(.4,.32,.2)*fringe;
        // Fast fresh droplets scatter broad-spectrum light. Old clouds take
        // their colour from the moving filaments and shadow one another.
        vec2 speed=flow.rg-vec2(.50196);
        float fresh=min(1.,dot(speed,speed)*6.);
        fog=mix(fog,vec3(.94,.96,1.),fresh);
        color=mix(color,fog,d/(d+.215));
    }
    gl_FragColor=vec4(color,1.);
}
