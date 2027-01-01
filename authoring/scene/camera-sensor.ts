// The SDK compiles this optional description into sequence.sensor.
// Exposure metadata does not apply a second gain to an already exposed scene.
import type {SensorInput} from '../generated/wire.js'
import {checkSensorInput} from '../generated/checks.cjs'
import {checkRecord,type Input} from '../record.js'
export type CameraSensor=Input<SensorInput>

export function sensor(spec:CameraSensor):CameraSensor {
    const fail=(why:string):never=>{ throw new Error('sequence.sensor.'+why) }
    checkRecord(checkSensorInput,spec,'sequence.sensor')
    // Zero means unspecified. Reject a positive subnormal before narrowing.
    for(const [key,min] of [['fullWellElectrons',1],['exposureSeconds',1e-8],['fNumber',.1],['focalLengthMm',.1]] as const){
        const x=spec[key]
        if(x!==undefined&&x!==0&&x<min)fail(key+' out of range')
    }
    if(spec.shotNoise&&!spec.fullWellElectrons)fail('shotNoise requires positive fullWellElectrons')
    const m=spec.response
    if(m===undefined)return {...spec}
    const [a,b,c,d,e,f,g,h,i]=m.map(Math.fround) as [number,number,number,number,number,number,number,number,number]
    const sums=[a+b+c,d+e+f,g+h+i]
    if(!sums.every(x=>x>=Math.fround(.01)&&x<=4+1e-6))fail('response row sum must be in [0.01,4]')
    const determinant=a*(e*i-f*h)-b*(d*i-f*g)+c*(d*h-e*g)
    if(!(Math.abs(determinant)>1e-5*sums.reduce((n,x)=>n*x,1)))fail('response is singular or ill-conditioned')
    return {...spec,response:[...m]}
}
