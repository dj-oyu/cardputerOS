import numpy as np,mujoco as mj
def attach(row,local):
    slide,tip,rotation=local
    for key,parent,t,r in [('specs','neck',slide,[1,0,0,0]),('index','palmL',tip,rotation)]:
        q=np.array(row[parent][3:])
        offset=np.zeros(3);quat=np.zeros(4)
        mj.mju_rotVecQuat(offset,np.array(t,dtype=float),q)
        mj.mju_mulQuat(quat,q,np.array(r,dtype=float))
        row[key]=list(offset+row[parent][:3])+list(quat)
def display(m,d,local):
    slide,tip,rotation=local
    d.geom('specs').xpos[:]+=d.body('neck').xmat.reshape(3,3)@(np.array(slide)*.25)
    palm=d.body('palmL')
    d.geom('index').xpos[:]=palm.xpos+palm.xmat.reshape(3,3)@(np.array(tip)*.25)
    R=np.empty(9)
    mj.mju_quat2Mat(R,np.array(rotation))
    d.geom('index').xmat[:]=(palm.xmat.reshape(3,3)@R.reshape(3,3)).ravel()
