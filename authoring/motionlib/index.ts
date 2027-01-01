import {axisAngle,skeleton,type Vec3,type Quat,type FootKey,type RootKey,type RigDescription,
    type LocalRotation,type RigJoint} from '../sdk.js'
import {compose} from './retarget.js'

type Side='left'|'right'
type MotionRig=RigDescription & {readonly handClearance?:number}
type Role='pelvis'|'back'|'chest'|'head'|'leftArm'|'rightArm'|'leftElbow'|'rightElbow'|'leftHand'|'rightHand'
type Roles<R extends RigDescription>=Partial<Record<Role,RigJoint<R>>>
type StepOptions={stepTime?:number;lift?:number;first?:Side}
export type Walk={kind:'walk';distance:number;stepLength?:number}&StepOptions
export type Turn={kind:'turn';angle:number;stepAngle?:number}&StepOptions
export type Sit={kind:'sit';duration:number;height?:number;drop?:number;back?:number}
export type Stand={kind:'stand';duration:number}
export type Still={kind:'still';duration:number}
export type Action=Walk|Turn|Sit|Stand|Still
export type PlanOptions<R extends RigDescription>={
    roles?:Roles<R>;hz?:number;stanceWidth?:number;toeOut?:number
}
export const walk=(distance:number,options:Omit<Walk,'kind'|'distance'>={}):Walk=>({kind:'walk',distance,...options})
export const turn=(angle:number,options:Omit<Turn,'kind'|'angle'>={}):Turn=>({kind:'turn',angle,...options})
export const sit=(duration=1.45,options:Omit<Sit,'kind'|'duration'>={}):Sit=>({kind:'sit',duration,...options})
export const stand=(duration=1.25):Stand=>({kind:'stand',duration})
export const still=(duration:number):Still=>({kind:'still',duration})

const X:Vec3=[1,0,0],Y:Vec3=[0,1,0],Z:Vec3=[0,0,1]
const sign=(s:Side)=>s==='left'?1:-1
const swap=(s:Side):Side=>s==='left'?'right':'left'
const sat=(x:number)=>Math.max(0,Math.min(1,x))
const smooth=(x:number)=>sat(x)**2*(3-2*sat(x))
const minimumJerk=(x:number)=>x*x*x*(10+x*(6*x-15))
const lerp=(x:number,y:number,t:number)=>x+(y-x)*t
const rotate=(p:Vec3,yaw:number):Vec3=>[Math.cos(yaw)*p[0]+Math.sin(yaw)*p[2],p[1],Math.cos(yaw)*p[2]-Math.sin(yaw)*p[0]]
const add=(p:Vec3,q:Vec3):Vec3=>[p[0]+q[0],p[1]+q[1],p[2]+q[2]]
const mix=(a:Vec3,b:Vec3,t:number):Vec3=>[lerp(a[0],b[0],t),lerp(a[1],b[1],t),lerp(a[2],b[2],t)]
const rotation=(pitch:number,yaw=0,roll=0):Quat=>compose(axisAngle(Y,yaw),compose(axisAngle(Z,roll),axisAngle(X,pitch)))
const checked=(value:number,low:number,high:number,label:string)=>{
    if(!Number.isFinite(value)||value<low||value>high)throw new Error(label+' outside ['+low+', '+high+']')
    return value
}
const trim=(n:number)=>Math.round(n*1e7)/1e7
const vector=([x,y,z]:Vec3):Vec3=>[trim(x),trim(y),trim(z)]
const quat=([x,y,z,w]:Quat):Quat=>[trim(x),trim(y),trim(z),trim(w)]
const defaultRoles:Record<Role,string[]>={
    pelvis:['Hips','Pelvis'],back:['Spine02','Spine'],chest:['Spine01','Spine1','Chest'],head:['Head'],
    leftArm:['LeftArm','LeftUpperArm'],rightArm:['RightArm','RightUpperArm'],
    leftElbow:['LeftForeArm','LeftLowerArm'],rightElbow:['RightForeArm','RightLowerArm'],
    leftHand:['LeftHand','LeftWrist'],rightHand:['RightHand','RightWrist']
}
interface Anchor {p:Vec3;yaw:number}
interface Support extends Anchor {plant:boolean;pitch:number}
interface Body {
    displacement:Vec3;yaw:number;pelvis:Vec3;roll:number;twist:number
    arm:number;trail:number;activity:number;lean:number;seat:number;bracing:number;anticipation:number
}
const planted=(a:Anchor):Support=>({...a,plant:true,pitch:0})
function upperBody(b:Body,room:number):Record<Role,Quat>{
    // Model-frame additive rotations. The hips carry weight transfer. The
    // ribcage counter-rotates and the head anticipates a turn.
    // Arm motion follows the opposite leg. The forearm lags the humerus and
    // extends on the back swing. Keep the hands clear of the thighs as the
    // leading shoulder moves inwards and the trailing arm relaxes.
    const arms=(side:Side)=>{
        const s=sign(side)
        const pitch=s*b.arm
        const inward=lerp(.019,.057,room)*b.activity+.044*Math.max(0,-pitch)
        return rotation(pitch-.225*b.seat-.55*b.bracing-b.lean*.38,0,
            s*(-inward-.11*b.seat+.035*b.bracing))
    }
    const elbow=(side:Side)=>{
        const s=sign(side)
        const extension=s*(.73*b.arm-.27*b.trail)+.048*b.activity
        return rotation(extension-.615*b.seat-.24*b.bracing,
            s*(-.18*b.seat-.055*b.activity),s*(lerp(.115,.055,room)*b.activity-.08*b.seat))
    }
    const hand=(side:Side)=>{
        const s=sign(side)
        return rotation(.028*b.seat-s*.19*b.trail,-.061*s*b.activity,
            s*(.865*b.seat-.14*b.arm))
    }
    return {
        pelvis:rotation(0,b.twist,b.roll),
        back:rotation(.63*b.lean,-.90*b.twist+.18*b.anticipation,-.64*b.roll),
        chest:rotation(.37*b.lean,-.85*b.twist+.18*b.anticipation,-.44*b.roll),
        head:rotation(-.66*b.lean,.75*b.twist+.64*b.anticipation,.09*b.roll),
        leftArm:arms('left'),rightArm:arms('right'),
        leftElbow:elbow('left'),rightElbow:elbow('right'),
        leftHand:hand('left'),rightHand:hand('right')
    }
}

interface Stride {
    first:Side;count:number;size:number;speed:number;period:number;lift:number
}
function planStride(action:Action):Stride|undefined {
    if(action.kind!=='turn'&&action.kind!=='walk')return
    const turning=action.kind==='turn'
    const delta=turning?action.angle:action.distance
    const maxStep=turning?checked(action.stepAngle??.56,.15,.82,'turn step'):
                          checked(action.stepLength??.435,.10,.59,'step length')
    const count=Math.max(1,Math.ceil(checked(Math.abs(delta),.001,100,'path length')/maxStep))
    const size=delta/count
    return {
        first:action.first??(turning&&size<0?'right':'left'),count,size,
        speed:turning?.31:Math.min(1,Math.abs(size)/.47)*Math.sign(size),
        period:checked(action.stepTime??(turning?.395:.51),.28,1.35,'step time'),
        lift:checked(action.lift??(turning?.042:.064),.018,.20,'swing clearance')
    }
}
// The gather step occupies the last beat. Continue transferring weight across
// adjacent scores only when the next foot alternates and travel is compatible.
function transition(a:Stride|undefined,b:Stride|undefined):number {
    if(!a||!b||a.speed*b.speed<0)return 0
    const gather=a.count%2?swap(a.first):a.first
    return gather===b.first?0:.66*Math.sign(a.speed)*Math.sqrt(Math.abs(a.speed*b.speed))
}

interface Section {kind:Action['kind'];start:number;end:number;root:Vec3;yaw:number}
interface Grounding {left:Support;right:Support}
type RotationKey={t:number;value:Quat;ease:'cubic'}
function same(a:readonly number[],b:readonly number[]){
    return a.every((v,i)=>Math.abs(v-b[i]!)<1e-7)
}
function compact<K>(keys:K[],equal:(a:K,b:K)=>boolean):K[] {
    return keys.filter((value,i)=>i===0||i===keys.length-1||!equal(value,keys[i-1]!)||!equal(value,keys[i+1]!))
}

// Bake a repeatable movement score. The resulting arrays contain only float
// keys and contact intervals. Radians are unwrapped for multi-turn paths.
// Distances are for a reference actor 1.72 m tall and rescaled by the player.
export function choreography<const R extends MotionRig>(
    rig:R,actions:readonly Action[],options:NoInfer<PlanOptions<R>>={}
) {
    // The exported clearance comes from a second pose of this clothed mesh.
    // Leave more space for loose clothing when the natural stance is narrow.
    const room=smooth((checked(rig.handClearance??0,-.10,.20,'hand clearance')-.008)/.055)
    const hz=checked(options.hz??30,12,120,'sample rate')
    const width=.5*checked(options.stanceWidth??.204,.145,.40,'stance')
    const toeOut=checked(options.toeOut??.095,-.3,.46,'toe-out')
    const roots:RootKey[]=[],feet:Record<Side,FootKey[]>={left:[],right:[]}
    const channels=new Map<Role,RotationKey[]>()
    const names=new Map<Role,RigJoint<R>>()
    for(const role of Object.keys(defaultRoles) as Role[]) {
        const name=options.roles?.[role]??defaultRoles[role].find(x=>rig.joints.includes(x))
        if(!name||!rig.joints.includes(name))throw new Error('provide an inspected joint for '+role)
        if([...names.values()].includes(name))throw new Error('body roles need distinct joints')
        names.set(role,name)
        channels.set(role,[])
    }
    const sections:Section[]=[]
    let root:Vec3=[0,0,0],yaw=0,time=0,seated=false,drop=.375,back=.32
    const stepAnchor=(s:Side,p:Vec3,angle:number):Anchor=>({
        p:add(p,rotate([sign(s)*width,0,.025],angle)),yaw:angle+sign(s)*toeOut
    })
    const anchors:Record<Side,Anchor>={left:stepAnchor('left',root,yaw),right:stepAnchor('right',root,yaw)}
    function emit(seconds:number,pose:Body,contact:Grounding) {
        const t=trim(seconds)
        if(t===roots.at(-1)?.t)return
        if(roots.length>=16384)throw new Error('split the score into shorter movements')
        roots.push({t,position:vector(pose.displacement),yaw:trim(pose.yaw),pelvis:vector(pose.pelvis),ease:'cubic'})
        for(const side of ['left','right'] as const) {
            const foot=contact[side]
            feet[side].push({t,position:vector(foot.p),rotation:quat(rotation(foot.pitch,foot.yaw)),plant:foot.plant,ease:'cubic'})
        }
        const part=upperBody(pose,room)
        for(const [role,keys] of channels)keys.push({t,value:quat(part[role]),ease:'cubic'})
    }
    const strides=actions.map(planStride)
    function steps(action:Turn|Walk,index:number) {
        if(seated)throw new Error('stand before walking or turning')
        const turning=action.kind==='turn'
        const plan=strides[index]!
        const incoming=transition(strides[index-1],plan)
        const outgoing=transition(plan,strides[index+1])
        const {count,size,speed,period,lift}=plan
        let moving=plan.first
        const location=(u:number)=>turning?root:add(root,rotate([0,0,size*u],yaw))
        const heading=(u:number)=>turning?yaw+u*size:yaw
        const start=time
        for(let step=0;step<=count;step++) {
            const s=sign(moving)
            const initial=anchors[moving]
            const where=Math.min(step+1,count)
            const destination=stepAnchor(moving,location(where),heading(where))
            const n=Math.max(10,Math.ceil(period*hz))
            const release=.035,touchdown=1-release
            const phases=Array.from({length:n+1},(_,i)=>i/n)
            phases.push(release,touchdown)
            phases.sort((a,b)=>a-b)
            for(const a of phases) {
                // Cubic Hermite centre-of-mass motion starts and ends at rest.
                const u=step===0?.5*a*a:step===count?step-.5*(1-a)*(1-a):step-.5+a
                const phase=step+a
                const enter=smooth(phase/.83)
                const leave=smooth((count+1-phase)/.83)
                const envelope=enter*leave
                const drift=incoming*(1-enter)+outgoing*(1-leave)
                const activity=envelope+(incoming ? .83*(1-enter) : 0)+(outgoing ? .83*(1-leave) : 0)
                const stride=speed*envelope+drift
                const cycle=Math.PI*a
                const swing=-s*Math.cos(cycle)*stride
                const trail=s*Math.sin(cycle)*stride
                const transfer=-s*Math.sin(cycle)*(.032*activity+.009*Math.abs(stride))
                const trajectory=location(u)
                const currentYaw=heading(u)
                // Preview the remaining angle, tapering before the final
                // heading. A fixed lead would overshoot and snap backwards.
                const lead=Math.min(.47,Math.abs(size)*.84)
                const anticipation=turning?lead*Math.tanh((count-u)*size/lead)*enter:0
                const p=sat((a-release)/(touchdown-release))
                const travel=lerp(smooth(p),minimumJerk(p),.40)
                const arch=Math.sin(Math.PI*p)**2
                const gather=step===0||step===count
                const clearanceScale=gather&&action.lift===undefined ? .78 : 1
                const pitch=(.42*Math.cos(Math.PI*p)+.036)*arch*speed*clearanceScale
                const position=mix(initial.p,destination.p,travel)
                const clearance=Math.hypot(lift*arch*clearanceScale,.166*Math.sin(pitch))
                const foot:Support={
                    p:add(position,rotate([s*(turning?.033:.013)*arch,clearance,0],currentYaw)),
                    yaw:lerp(initial.yaw,destination.yaw,travel),pitch,plant:a<release||a>=touchdown
                }
                const support={left:planted(anchors.left),right:planted(anchors.right)}
                support[moving]=foot
                emit(start+phase*period,{
                    displacement:trajectory,yaw:currentYaw,
                    pelvis:[transfer,-.008-.008*activity-.031*Math.abs(stride)*Math.cos(cycle)**2,.027*drift],
                    lean:.057*stride,twist:-swing*.145,
                    roll:-.98*transfer,arm:swing*.294,trail:trail*.294,activity,seat:0,bracing:0,anticipation
                },support)
            }
            anchors[moving]=destination
            moving=swap(moving)
        }
        time=start+(count+1)*period
        root=location(count)
        yaw=heading(count)
    }
    function supported(action:Sit|Stand|Still) {
        const duration=checked(action.duration,.05,180,'duration')
        if(action.kind==='sit') {
            if(seated)throw new Error('already seated')
            if(action.height!==undefined&&action.drop!==undefined)throw new Error('choose a seat height or explicit pelvic drop')
            const plane=checked(action.height??.44,.20,.58,'seat height')
            drop=checked(action.drop??(rig.seatBaseline??.73)-plane,.18,.475,'seat drop')
            back=checked(action.back??.32,.14,.40,'seat offset')
        }
        if(action.kind==='stand'&&!seated)throw new Error('not seated')
        const n=action.kind==='still'?1:Math.max(12,Math.ceil(duration*hz))
        for(let j=0;j<=n;++j) {
            const p=j/n
            const rising=action.kind==='stand'
            const still=action.kind==='still'
            const lead=still?0:rising?.32:.62
            const amount=still?(seated?1:0):rising?1-smooth((p-.19)/.74):smooth((p-.125)/.775)
            // Shift the center over the feet before extending the knees.
            const reach=still?amount:rising?1-smooth((p-.075)/.68):smooth((p-.18)/.70)
            const sway=still?0:(p<=lead?smooth(p/lead):smooth((1-p)/(1-lead)))
            const offset=-back*reach+.051*sway
            const lean=.042*amount+sway*(rising?.53:.445)
            const unloading=rising?.010*sway:0
            const seat=still?amount:rising?1-smooth(p/.47):smooth((p-.43)/.53)
            emit(time+p*duration,{
                displacement:root,yaw,pelvis:[0,-.008-(drop-.0008)*amount+unloading,offset],lean,
                roll:0,twist:0,arm:0,trail:0,activity:0,seat,bracing:sway,anticipation:0
            },{left:planted(anchors.left),right:planted(anchors.right)})
        }
        if(action.kind!=='still')seated=action.kind==='sit'
        time+=duration
    }
    for(const [index,action] of actions.entries()) {
        const start=trim(time)
        if(action.kind==='walk'||action.kind==='turn')steps(action,index)
        else supported(action)
        sections.push({kind:action.kind,start,end:trim(time),root:vector(root),yaw:trim(yaw)})
    }
    if(!actions.length)throw new Error('empty movement score')
    const bones:LocalRotation<R>[]=[]
    for(const [role,series] of channels) {
        const keys=compact(series,(a,b)=>same(a.value,b.value))
        if(keys.length>4096)throw new Error('split the score or lower the sample rate')
        bones.push({joint:names.get(role)!,mode:'additive',space:'actor',keys})
    }
    const contacts=(keys:FootKey[])=>compact(keys,(a,b)=>a.plant===b.plant&&same(a.position,b.position)&&same(a.rotation!,b.rotation!))
    const actor=skeleton(rig,{bones,locomotion:{
        referenceHeight:1.72,maxDrop:.18,compensation:1,
        root:compact(roots,(a,b)=>a.yaw===b.yaw&&same(a.position!,b.position!)&&same(a.pelvis!,b.pelvis!)),
        left:contacts(feet.left),right:contacts(feet.right)
    }})
    return {duration:trim(time),skeleton:actor,sections,root:vector(root),yaw:trim(yaw),seated}
}
