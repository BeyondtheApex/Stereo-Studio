import assert from 'node:assert/strict'
import {readFileSync} from 'node:fs'
import {join} from 'node:path'
import {product,local,reader,repairTangents} from './convert.ts'
import {lightGrid} from './grid.ts'
import {blueNoise} from './noise.ts'
import {pose,views,flags,full,sun} from './views.ts'

const source=join(process.argv[2],'scene')
const s=JSON.parse(readFileSync(join(source,'scene.json'),'utf8'))
const bakedSky=JSON.parse(readFileSync(join(source,'lighting.json'),'utf8'))
assert.deepEqual(bakedSky.sun,sun,'Regenerate sky and probes after changing the sun')
assert.deepEqual(bakedSky.files.map((t:{name:string})=>t.name),['sky','irradiance','dfg'])
const expected={nodes:6006,probes:55008,meshes:551,vertices:1738262,uniqueTriangles:1753630,repaired:13552,
    instances:2909,triangles:4209006,groups:[2404,163,3,339],materials:254,
    textures:343,specGloss:234,importedLights:96,pointLights:100}
for(const [key,value] of Object.entries(expected))assert.deepEqual(s.stats[key],value,key)
assert.equal(s.materials.filter((m:{mode:number})=>m.mode===3).length,18)
assert.equal(s.materials.filter((m:{mode:number})=>m.mode===1).length,20)
assert.equal(s.materials.filter((m:{mode:number})=>m.mode===2).length,3)
assert.equal(new Set(Object.values(flags)).size,Object.keys(flags).length)
assert.equal(full,(1<<Object.keys(flags).length)-1)
assert.equal(Math.fround(full),full,'The frame stream must preserve every flag bit')
assert.deepEqual(views(false).map(v=>v.id),['main'])
assert.deepEqual(views(true).map(v=>v.id),['left','right'])
assert.throws(()=>pose('invalid',0))
assert.deepEqual(pose('route',-.1),pose('route',0))
assert.deepEqual(pose('route',1.1),pose('route',1))
const scaled=local({name:'s',scale:[2,3,4],translation:[1,2,3]})
const offset=local({name:'t',matrix:[1,0,0,0,0,1,0,0,0,0,1,0,3,4,5,1]})
assert.deepEqual(product(scaled,offset).filter((_,i)=>i%4===3),[7,14,23,1])
// Verify little-endian strided indices and strictly ordered sparse overrides.
const buf=Buffer.from([1,0,0,0,2,0,0,0,3,0,0,0,0,2,4,0,5,0])
const g={bufferViews:[{buffer:0,byteLength:12,byteStride:4},
    {buffer:0,byteOffset:12,byteLength:2},{buffer:0,byteOffset:14,byteLength:4}],
    accessors:[{type:'SCALAR',count:3,componentType:5123,bufferView:0,sparse:{
        count:2,indices:{bufferView:1,componentType:5121},values:{bufferView:2}}}]}
const read=reader(g as Parameters<typeof reader>[0],[buf])
assert.deepEqual(Array.from(read(0,'SCALAR')),[4,2,5])
buf[13]=0
assert.throws(()=>read(0,'SCALAR'),/Sparse/)
buf[13]=2
g.bufferViews[0].byteLength=8
assert.throws(()=>read(0,'SCALAR'),/Invalid bufferView/)
const T=new Float32Array([1,0,0,1,NaN,0,0,1,0,0,0,0])
assert.equal(repairTangents([0,0,0,1,0,0,0,1,0],[0,0,1,0,0,1,0,0,1],
    [0,0,1,0,0,1],[0,1,2],T),2)
assert(T.every(Number.isFinite))
assert.deepEqual([...T.slice(0,4)],[1,0,0,1])
assert.equal(T[4],1)
assert.equal(T[11],1)
assert.throws(()=>lightGrid([]))
assert.throws(()=>lightGrid([0,0,0,-1,1,1,1,1]))
const raw=readFileSync(join(source,'lights.bin'))
const words=new Float32Array(raw.buffer,raw.byteOffset,raw.length/4)
const grid=lightGrid([...words])
assert.deepEqual(Buffer.from(grid.buffer),readFileSync(join(source,'lightGrid.bin')))
const [ox,oy,oz,inv]=new Float32Array(grid.buffer,0,4)
const [nx,ny]=grid.slice(4,6)
for(let i=0;i<words.length/8;i++){
    const [x,y,z,r]=words.slice(i*8,i*8+4)
    for(const [dx,dy,dz] of [[0,0,0],[1,0,0],[-1,0,0],[0,1,0],[0,-1,0],[0,0,1],[0,0,-1]]){
        const cell=(n:number,delta:number,origin:number)=>Math.floor((n+delta*r*.9999)*inv-origin)
        const c=2+cell(x,dx,ox)+nx*(cell(y,dy,oy)+ny*cell(z,dz,oz))
        assert(grid[c*4+(i>>5)]&(1<<(i&31)),'Light silently dropped at a cell boundary')
    }
}
const noise=blueNoise()
for(const shift of [0,16])assert.equal(new Set(noise.map(v=>(v>>>shift)&65535)).size,4096)
assert.deepEqual(Buffer.from(noise.buffer),readFileSync(join(source,'noise.bin')))
console.log('Verified raw geometry, sparse views, tangent repair, views, light coverage and noise ranks')
