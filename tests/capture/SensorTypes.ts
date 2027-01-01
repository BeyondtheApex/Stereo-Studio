import {sensor,type CameraSensor,schedule} from '../../authoring/sdk.js'

function ensure(ok:boolean,detail:string):void {
    if(!ok)throw new Error(detail)
}

if(false){
    // @ts-expect-error Response is a complete 3x3 row-major matrix.
    sensor({response:[1,1,1]})
    // @ts-expect-error No automatic string conversion of camera values.
    sensor({iso:'800'})
    // @ts-expect-error Unknown names are mistakes, not silently ignored.
    sensor({focalLenght:50})
    // @ts-expect-error This field requires an explicit boolean.
    sensor({shotNoise:1})
}

const matrix:[number,number,number,number,number,number,number,number,number]=[
    .78,.18,.04,
    .07,.81,.08,
    .03,.10,.69,
]
const spec=sensor({response:matrix,iso:102400,fullWellElectrons:4096,shotNoise:true,
                   exposureSeconds:1/48,fNumber:2.8,focalLengthMm:50,seed:0xffffffff})
matrix[0]=9
ensure(spec.response?.[0]===.78,"SDK retained writable caller matrix")
const timeline=schedule({sensor:spec,photoHz:24})
ensure(JSON.stringify(timeline.sensor)===JSON.stringify(spec),"sequence.sensor changed in IR")
ensure(!('sensor' in schedule({})),"missing sensor must stay missing")
sensor({fullWellElectrons:0,iso:0,fNumber:0,focalLengthMm:0,exposureSeconds:0,seed:0})
sensor({fullWellElectrons:1e8,iso:1e7,fNumber:1024,focalLengthMm:1e5,exposureSeconds:86400})
const malformed:unknown[]=[
    null,[],{junk:1},{response:[1,0,0]},{seed:-4},{response:[1,0,0,1,0,0,0,0,1]},
    {seed:4294967296},{iso:4.5},{iso:true},{shotNoise:"yes"},{shotNoise:true},
    {fullWellElectrons:-1},{fNumber:-1},{exposureSeconds:1e-12},{focalLengthMm:2e8},
    {exposureSeconds:Number.NaN},{response:[0,0,0,1,2,3,4,0,0]},
    {response:[1,0,0,0,1,0,0,0,Number.POSITIVE_INFINITY]},
]
for(const value of malformed) {
    let rejected=false
    try { sensor(value as CameraSensor) }
    catch(error){rejected=String(error).includes("sequence.sensor")}
    ensure(rejected,"missing sensor diagnostic for "+JSON.stringify(value))
}
