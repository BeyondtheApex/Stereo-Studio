import { banner, expect, quote, refName } from './model.mjs'
import { records } from './wire.mjs'
import { startupTables } from './clock.mjs'

// Public input types preserve readonly tuples accepted by existing authors.
// General arrays may be assembled programmatically. Bounds are enforced by
// the independent standalone validator at the boundary.
async function types(model,env,roots=records) {
    const {compile}=env.require('json-schema-to-typescript')
    const defs=structuredClone(model.publicSchema.$defs)
    const references=Object.keys(defs).filter(k=>roots.includes(k)||model.enums[k])
    for (const [name,obj] of Object.entries(defs)) {
        obj.title=name
        if(obj.type==='array'&&obj.minItems>0&&obj.minItems===obj.maxItems) {
            const scalar=defs[refName(obj.items)]??obj.items
            if(scalar.type==='number')obj.tsType='readonly ['+Array(obj.minItems).fill('number').join(', ')+']'
        }
    }
    const schema={type:'object',additionalProperties:false,title:'TransportTypes',required:references,$defs:defs,
        properties:Object.fromEntries(references.map(t=>[t,{$ref:'#/$defs/'+t}]))}
    return banner+await compile(schema,'TransportTypes',{bannerComment:'',style:{semi:false,singleQuote:true,printWidth:110},
        ignoreMinAndMaxItems:true,unknownAny:true,strictIndexSignatures:true})
}
function tables(m) {
    const text=[banner]
    for(const [key,mapping] of Object.entries(m.enums)) {
        text.push('export const '+key+'Values='+quote(Object.values(mapping))+' as const')
    }
    text.push(...startupTables(m))
    text.push('export const programFormat='+quote(m.format)+' as const')
    for(const key of ['ComputeDocument','ComputePlan','StartupContract','PresentationContract']){
        const literals=Object.entries(m.defs[key].properties).filter(([name,v])=>v.const!==undefined&&m.defs[key].required?.includes(name))
        text.push('export const '+key[0].toLowerCase()+key.slice(1)+'Format='+
            quote(Object.fromEntries(literals.map(([k,v])=>[k,v.const])))+' as const')
    }
    text.push('export const contractVersion='+quote(m.version)+' as const')
    text.push('export const contractDigest='+quote(m.digest)+' as const')
    text.push('export const limits='+quote(m.limits)+' as const')
    const defaults={}
    for(const [name,record] of Object.entries(m.defs)){
        if(!record.properties||record['x-track'])continue
        const fields=Object.entries(record.properties).filter(([,field])=>field.default!==undefined)
        if(fields.length)defaults[name]=Object.fromEntries(fields.map(([key,field])=>[key,field.default]))
    }
    text.push('export const recordDefaults='+quote(defaults)+' as const')
    text.push('export const properties={')
    for(const f of m.fields) {
        const spec={id:f.id,kind:f.kind,unit:f.unit,role:f.role,min:f.min,max:f.max,
                    minLength:f.minLength,default:f.default,leadDefault:f.leadDefault,roleDefault:f.roleDefault}
        text.push('    '+quote(f.label)+':'+quote(spec)+',')
    }
    text.push('} as const','')
    return text.join('\n')
}
function validators(m,env,roots=records) {
    const standalone=env.require('ajv/dist/standalone').default
    const names=Object.fromEntries(roots.map(name=>['check'+name,m.publicSchema.$id+'#/$defs/'+name]))
    let js=standalone(m.validator,names)
    // The one Ajv runtime dependency is the number of Unicode code points.
    // Use the platform iterator so the authoring package remains self-contained.
    js=js.replaceAll('require("ajv/dist/runtime/ucs2length").default','(text => Array.from(text).length)')
    expect(!/\brequire\(/.test(js),'New Ajv runtime dependency, review before shipping')
    const dts=[banner,"import type * as Wire from './wire.js'",
        'export interface ValidationError {',
        '    readonly instancePath:string',
        '    readonly keyword:string',
        '    readonly params:Readonly<Record<string,unknown>>',
        '    readonly message?:string',
        '}',
        'export interface Check<T> { (v:unknown):v is T; readonly errors?:readonly ValidationError[]|null }',
        ...roots.map(name=>'export const check'+name+':Check<Wire.'+name+'>'),'']
    return {js:banner+js,dts:dts.join('\n')}
}

export async function authoring(model,env,domain,roots=records) {
    const {js,dts}=validators(model,env,roots)
    const dir='authoring/generated/'+(domain?domain+'/':'')
    return {
        [dir+'wire.ts']:await types(model,env,roots),
        ...(domain?{}:{[dir+'properties.ts']:tables(model)}),
        [dir+'checks.cjs']:js,
        [dir+'checks.d.cts']:dts,
        ['contracts/generated/'+(domain||'studio')+'.schema.json']:JSON.stringify(model.publicSchema,null,2)+'\n',
    }
}
