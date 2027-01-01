import {recordLayout} from './record-layout.mjs'

const topology=new Map([[27,'points'],[5269,'lines'],[5298,'triangles']])
function require(ok,label){if(!ok)throw Error(label)}
export function meshInspection(stage,entry){
    if(stage!=='mesh'&&stage!=='task')return
    const layout=recordLayout(entry),info={}
    const ceilings=new Map()
    const known=id=>layout.constants.get(id)??ceilings.get(id)
    function bound(id){
        const n=known(id)
        require(n!==undefined,entry+' missing static bound on task grid')
        return n
    }
    function visit(op,n,word){
        layout.visit(op,n,word)
        if(op===16){ // OpExecutionMode
            const mode=word(2)
            if(mode===17)info.local=[word(3),word(4),word(5)]
            if(mode===26)info.vertices=word(3)
            if(mode===5270)info.primitives=word(3)
            if(topology.has(mode))info.topology=topology.get(mode)
        }
        if(op===59&&word(3)===5402){ // TaskPayloadWorkgroupEXT
            require(!info.payload,entry+' duplicate payload')
            info.payload=layout.variable(word).signature
        }
        if(op===169&&n===6&&stage==='task'){ // OpSelect with bounded alternatives
            const a=known(word(4)),b=known(word(5))
            if(a!==undefined&&b!==undefined)ceilings.set(word(2),Math.max(a,b))
        }
        if(op===5294){ // OpEmitMeshTasksEXT
            require(!info.emit,entry+' expected one mesh dispatch')
            info.emit=[bound(word(1)),bound(word(2)),bound(word(3))]
        }
        if(op===5295){ // OpSetMeshOutputsEXT
            const v=layout.constants.get(word(1)),p=layout.constants.get(word(2))
            require((v===undefined||v<=info.vertices)&&(p===undefined||p<=info.primitives),entry+' mesh output bounds')
        }
    }
    return {visit,interface:info}
}
function grid(v){return v?.every(n=>n>0)&&v.reduce((a,b)=>a*b,1)<=0xffffffff}
export function checkMesh(step,modules){
    const {task,shader}=step.mesh
    const mesh=modules.get(shader.module).mesh
    const producer=task&&modules.get(task.module).mesh
    require(grid(mesh.local)&&mesh.topology===step.topology&&mesh.vertices&&mesh.primitives,step.name+' mesh output')
    require(!producer||grid(producer.local)&&grid(producer.emit),step.name+' task grid')
    require(producer?.payload===mesh.payload,step.name+' incompatible task payload')
}
