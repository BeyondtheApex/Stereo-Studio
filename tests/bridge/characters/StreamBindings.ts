import {bindings} from '../../../authoring/sdk.js'
import mixed from './Bindings.js'

const unit='actors'
const fabric={unit,port:'fabric.base',samples:[
    {t:0,file:'fabric.warm.pixels'},
    {t:1.375,file:'fabric.alias.pixels'},
    {t:1.5,file:'fabric.cool.pixels'}
]}
const normal={unit,port:'fabric.normal',samples:[
    {t:0,file:'flat.pixels'},{t:1.625,file:'weave.pixels'}
]}
const glaze={unit,port:'glaze.base',samples:[
    {t:0,file:'indigo.pixels'},{t:1.75,file:'ochre.pixels'}
]}

function reject(pattern:string,fn:()=>void){
    try{fn()}catch(e){
        if(String(e).includes(pattern))return
        throw e
    }
    throw Error('Missing image binding rejection '+pattern)
}
reject('Invalid texture samples',()=>bindings({images:[{...fabric,samples:fabric.samples.slice(1)}]}))
reject('Invalid texture samples',()=>bindings({images:[{...fabric,samples:[...fabric.samples,...fabric.samples]}]}))
reject('Duplicate Renderer input',()=>bindings({images:[fabric,fabric]}))
reject('Duplicate Renderer input',()=>bindings({
    images:[normal],tables:[{unit,port:normal.port,stride:4,samples:[{t:0,words:[0]}]}]
}))
export default bindings({...mixed,images:[fabric,normal,glaze]})
