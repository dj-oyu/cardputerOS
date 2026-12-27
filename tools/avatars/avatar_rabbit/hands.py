"""Screen-space hand keys in the wrist frame. Each row is one continuous
outer contour plus open crease lines ending at the valleys between digits."""
from a12 import ease

# Wrist, dorsal arch, index, middle, curled fingers, thenar pad, wrist.
rest=[(13,-15),(37,-35,58,-24),(76,-17,77,-3),(77,6,70,6),
      (82,22,70,27),(67,30,61,26),(63,40,54,40),(48,40,44,33),
      (38,25,26,23),(2,32,-11,15)]
reach=[(-17,-10),(-5,-48,6,-65),(28,-96,62,-93),(76,-89,62,-75),
       (77,-75,72,-56),(70,-50,61,-51),(76,-34,64,-30),(58,-28,53,-34),
       (47,-41,38,-40),(31,-14,17,10)]
press=[(-18,1),(-39,-38,-30,-63),(-24,-84,1,-99),(18,-107,18,-91),
       (18,-82,0,-72),(-4,-69,-7,-63),(23,-71,31,-47),(36,-27,17,-20),
       (19,-13,17,-5),(18,-3,18,0)]
# A second silhouette for the palm turning toward the viewer.
face=[(-18,1),(-31,-40,-24,-64),(-17,-87,10,-99),(27,-106,28,-91),
      (28,-83,10,-73),(5,-70,2,-64),(30,-66,35,-44),(37,-30,21,-24),
      (22,-15,19,-6),(18,-3,18,0)]
def mix(a,b,t):return [[x+(y-x)*t for x,y in zip(p,q)] for p,q in zip(a,b)]
def pose(i,v):
 rise=ease((i-8)/6)
 contact=ease((i-14)/8)
 a=mix(rest,reach,rise)
 b=mix(face,press,v)
 return mix(a,b,contact),rise,contact
def right(i,v):
 path,r,c=pose(i,v)
 # The valley between index and middle moves up the palm during extension.
 x,y=path[3][-2:]
 first=[(x-26,y-13),(x-11,y-10,x,y)]
 u,w=path[5][-2:]
 second=[(u-24,w-16),(u-6,w-12,u,w)]
 tip=path[7][-2:]
 edge=path[5][-2:]
 first=mix(first,[(edge[0]-6,edge[1]+6),(edge[0]-3,edge[1]+2,*edge)],c)
 second=mix(second,[(-1,-49),(14,-59,28,-50)],c)
 third=[(tip[0]-7,tip[1]-22),(tip[0]+3,tip[1]-16,*tip)]
 return path,first,second,third,c
left=[(-12,-15),(-35,-22,-47,-3),(-57,16,-44,16),(-41,16,-36,11),
      (-54,34,-39,35),(-33,36,-26,29),(-38,47,-23,47),
      (-3,42,5,30),(13,20,12,14)]
def draw(j,i,v,body,line,oval,white):
 if j:
  body(*left,(-1,-1,-12,-15))
  oval(0,0,18,18,white)
  line(5,(-38,13),(-27,0,-25,-1))
  line(5,(-28,31),(-19,23,-17,18))
  line(4,(-19,-15),(-15,-14,-11,-10))
 else:
  path,a,b,d,c=right(i,v)
  body(*path)
  oval(0,0,18,18,white)
  line(5,*a)
  line(5,*b)
  if c>.08:line(5*c,*d)


def monkey_fist(view,toward,body,line):
 # Rounded heel stays inside the forearm fill at full extension.
 # As the wrist points at the lens, expose the curled fingertips.
 side=[(-7,0),(-7,-15,6,-18),(16,-27,28,-25),
       (38,-25,40,-17),(50,-15,49,-5),(56,2,49,11),
       (47,19,38,20),(28,32,13,26),(4,23,2,16),(-7,13,-7,0)]
 end=[(-6,0),(-6,-20,10,-23),(18,-30,31,-26),
      (41,-25,41,-17),(51,-14,49,-5),(55,5,47,13),
      (45,20,36,22),(27,33,10,26),(1,23,0,16),(-6,13,-6,0)]
 body(*mix(side,end,toward))
 # The thumb starts at the radial edge and folds over the index.
 t=3*view-3*toward
 line(5,(39,20),(36,13,29,6+t),(22,-2+t,16,4+t),
      (11,9+t,19,18))
 line(4,(40,-17),(35,-17,30,-12))
 line(4,(49,-5),(44,-7,38,-3))


def soft_outline(points,flat,ink,white,hole=None):
 # Avoid stacking round stroke joins at every sample of a smooth loop.
 ring=[complex(x,y) for x,y in points]
 sign=1 if sum((a.conjugate()*b).imag for a,b in zip(ring,ring[1:]+ring[:1]))>0 else -1
 outer=[]
 for a,b,c in zip(ring[-1:]+ring[:-1],ring,ring[1:]+ring[:1]):
  tangent=c-a
  point=b-7j*sign*tangent/max(abs(tangent),1e-6)
  outer.append((point.real,point.imag))
 if hole:
  # Retrace the bridge so the aperture has opposite winding in one VG path.
  loop=[complex(x,y) for x,y in hole]
  if sign*sum((a.conjugate()*b).imag for a,b in zip(loop,loop[1:]+loop[:1]))>0:
   loop.reverse()
  center=sum(loop)/len(loop)
  def cut(poly,scale):
   rim=[center+(p-center)*scale for p in loop]
   return [*poly,poly[0],*((z.real,z.imag) for z in rim+rim[:1]),poly[0]]
  outer=cut(outer,.77)
  points=cut(points,1.13)
 flat(ink,*outer)
 flat(white,*points)
