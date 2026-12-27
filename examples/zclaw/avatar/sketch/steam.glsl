// One 30 Hz tick. RG = velocity (cells/tick), B = condensate, A = pressure.
// The zero of signed fields is exactly 128. Don't feed byte rounding back
// as persistent motion. The first tick discards the previous mask's field.
uniform sampler2D field;
uniform vec4 jet; // horizontal offset, height, discharge, previous state valid
uniform vec2 drift;
uniform vec4 vent; // centre, cos(yaw), instantaneous and delayed valve pressure
void main(){
    vec2 xy=gl_FragCoord.xy;
    vec2 cell=vec2(1./96.,1./32.);
    // Centre the sample within a 1/256-texel interpolation bin. A value
    // rounded down on VC4 must not leak the adjacent cell into feedback.
    vec2 q=(xy+vec2(.001953125))*cell;
    vec4 z=vec4(128.,128.,0.,128.)/255.;
    vec4 center=texture2D(field,q)-z;
    vec4 l=texture2D(field,q-vec2(cell.x,0.))-z;
    vec4 r=texture2D(field,q+vec2(cell.x,0.))-z;
    vec4 t=texture2D(field,q-vec2(0.,cell.y))-z;
    vec4 b=texture2D(field,q+vec2(0.,cell.y))-z;
    // Trace the velocity through a half step before transporting the dye.
    vec2 mid=texture2D(field,q-3.*center.xy*cell).xy-z.xy;
    vec4 adv=texture2D(field,q-6.*mid*cell)-z;
    float div=r.x-l.x+b.y-t.y;
    float p=.245*(l.w+r.w+t.w+b.w-.68*div);
    vec2 vel=.963*adv.xy-.57*vec2(r.w-l.w,b.w-t.w);
    // Restore the roll along the shear layer lost to bilinear diffusion.
    float spin=r.y-l.y-b.x+t.x;
    vec2 grad=vec2(r.z-l.z,b.z-t.z);
    vel+=.215*spin*vec2(grad.y,-grad.x)*inversesqrt(.025+dot(grad,grad));
    vel.y-=.011*adv.z;
    float rho=max(0.,adv.z*.992-.0021);
    float side=step(vent.x,xy.x);
    float signX=2.*side-1.;
    // No TMU lookups in this block. A closed valve skips all jet
    // geometry while old steam continues to advect and scatter light.
    vel*=jet.w;
    rho*=jet.w;
    vec2 delta=vec2(abs(xy.x-vent.x)-jet.x,xy.y-jet.y);
    if(jet.z+vent.z+vent.w>0. && abs(delta.y+7.)<13. && abs(delta.x-9.)<14.){
        float sway=mix(drift.x,drift.y,side);
        // Coordinates in the projected brass pipe's frame. The leading edge
        // travels out first, even when the star stops within a single tick.
        vec2 off=vec2(delta.x/vent.y,delta.y);
        float path=dot(off,vec2(.81,-.586));
        float along=path-5.5;
        float normal=dot(off,vec2(.586,.81))-sway*min(path,8.);
        float radius=1.05+.19*clamp(path,0.,7.);
        float taper=max(0.,1.-normal*normal/(radius*radius));
        float head=mix(vent.z,vent.w,clamp(path*.21,0.,1.));
        float nose=smoothstep(-1.,.45,path)*(1.-smoothstep(4.,8.,path));
        float amount=head*nose*taper*taper;
        vec2 speed=vec2(signX*(.34+sway)*vent.y,-.242+sway);
        vel=mix(vel,speed,amount);
        rho=mix(rho,1.,min(1.,1.6*amount));
        // Counter-rotating rolls straddle the high-speed core. Leave them
        // moving after the valve closes to curl the next pulse into the last.
        vec2 v=vec2(along-6.,normal);
        float fall=max(0.,1.-dot(v,v)*.014);
        vec2 spiral=vec2(fall-.056*normal*normal,.056*normal*v.x);
        vel+=jet.z*fall*.123*vec2(signX*dot(spiral,vec2(.81,.586)),dot(spiral,vec2(-.586,.81)));
    }
    vel.x-=signX*.005*(1.-smoothstep(1.,10.,xy.y));
    // Slide along the ceiling and exhaust at the sides.
    vel.y*=smoothstep(1.,3.,xy.y);
    float edge=smoothstep(.5,5.,min(xy.x,96.-xy.x))*smoothstep(.5,6.,32.-xy.y);
    gl_FragColor=z+vec4(vel,rho*edge,p*jet.w);
}
