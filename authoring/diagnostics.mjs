// Only the offline compiler sees these records. No locations enter the IR,
// module hashes, shader binaries or native player.
import fs from 'node:fs'
import path from 'node:path'
import {createRequire} from 'node:module'

const require=createRequire(import.meta.url)
const key=Symbol.for('studio.authoring.locations')
function child(root,file){
    const rel=path.relative(root,file)
    return rel!=='..'&&!rel.startsWith('..'+path.sep)&&!path.isAbsolute(rel)
}
const actual=file=>{try{return fs.realpathSync.native(file)}catch{return path.resolve(file)}}
const tokens=pointer=>pointer.split('/').slice(1).map(s=>s.replaceAll('~1','/').replaceAll('~0','~'))

// A plain exported object might not call a builder. Resolve only unambiguous
// literal members. Dynamic expressions are reported at their export site.
function exported(compiler,file,pointer){
    if(!file?.endsWith('.ts')||!fs.existsSync(file))return
    const ts=require(path.resolve(path.dirname(compiler),'../lib/typescript.js'))
    const source=ts.createSourceFile(file,fs.readFileSync(file,'utf8'),ts.ScriptTarget.Latest)
    const statement=source.statements.find(s=>ts.isExportAssignment(s)&&!s.isExportEquals)
    if(!statement)return
    const bindings=new Map()
    for(const s of source.statements)if(ts.isVariableStatement(s)&&s.declarationList.flags&ts.NodeFlags.Const)
        for(const d of s.declarationList.declarations)
            if(ts.isIdentifier(d.name)&&d.initializer)bindings.set(d.name.text,d.initializer)
    function resolve(node){
        for(let i=0;i<32;i++){
            if(ts.isParenthesizedExpression(node)||ts.isAsExpression(node)||ts.isSatisfiesExpression(node)||
               ts.isTypeAssertionExpression(node))node=node.expression
            else if(ts.isIdentifier(node)&&bindings.has(node.text))node=bindings.get(node.text)
            else break
        }
        return node
    }
    let node=resolve(statement.expression)
    if(pointer)for(const part of tokens(pointer)){
        if(ts.isObjectLiteralExpression(node)){
            if(node.properties.some(p=>!p.name||ts.isComputedPropertyName(p.name)))break
            const members=node.properties.filter(p=>p.name.text===part)
            if(members.length!==1)break
            const member=members[0]
            if(ts.isPropertyAssignment(member))node=resolve(member.initializer)
            else if(ts.isShorthandPropertyAssignment(member))node=resolve(member.name)
            else break
        }else if(ts.isArrayLiteralExpression(node)&&/^(0|[1-9][0-9]*)$/.test(part)&&
            !node.elements.some(ts.isSpreadElement)&&Number(part)<node.elements.length)node=resolve(node.elements[Number(part)])
        else break
    }
    const at=source.getLineAndCharacterOfPosition(node.getStart(source))
    return actual(file)+':'+(at.line+1)+':'+(at.character+1)
}

export function diagnostics(engine,compiler){
    const before=process.sourceMapsEnabled,previous=globalThis[key]
    const sites=new WeakMap(),notes=new WeakMap()
    const sdk=actual(path.join(engine,'authoring'))
    process.setSourceMapsEnabled(true)
    const api={
        declare(value,from){
            if(!sites.has(value))sites.set(value,from&&sites.get(from)||new Error())
        },
        context(error,value,scope,pointer){
            const note=notes.get(error)??{scopes:[]}
            if(scope&&!note.scopes.includes(scope))note.scopes.push(scope)
            let current=value,site=sites.get(value)
            for(const part of tokens(pointer??'')){
                if(!current||typeof current!=='object'||!Object.hasOwn(current,part))break
                current=current[part]
                site=sites.get(current)??site
            }
            note.site??=site
            note.pointer??=pointer
            notes.set(error,note)
        }
    }
    globalThis[key]=api
    function position(error,file){
        for(const line of String(error?.stack??'').split('\n').slice(1)){
            const frame=line.match(/(?:\(|^\s*at )((?:[A-Za-z]:[\\/]|\/).+\.ts):(\d+):(\d+)\)?$/)
            if(!frame)continue
            const source=actual(frame[1])
            if(source!==file&&child(sdk,source)&&
                (path.dirname(source)===sdk||child(path.join(sdk,'scene'),source)||child(path.join(sdk,'standard'),source)))continue
            return source+':'+frame[2]+':'+frame[3]
        }
    }
    return {
        run(file,fn){
            try{return fn()}catch(error){
                const original=error instanceof Error?error.message:String(error)
                const info=notes.get(error)??{}
                const entry=file&&actual(file)
                // A diagnostic failure should never obscure the initial error.
                let location
                try{
                    location=position(info.site,entry)??position(error,entry)??exported(compiler,entry,info.pointer)
                }catch{}
                const context=info.scopes?.length?' ['+info.scopes.join(' in ')+']':''
                throw new Error((location||entry||'authoring')+' '+original+context,{cause:error})
            }
        },
        schema(check,program,label){
            if(check(program))return
            let issue=check.errors?.[0]
            for(const item of check.errors??[])
                if(item.instancePath.length>issue.instancePath.length)issue=item
            let pointer=issue?.instancePath??''
            const extra=issue?.params?.additionalProperty??issue?.params?.missingProperty
            if(typeof extra==='string')pointer+='/'+extra.replaceAll('~','~0').replaceAll('/','~1')
            const field=JSON.stringify(pointer.slice(0,512)).slice(1,-1)
            const error=Error(label+field+' '+(issue?.message??'invalid declaration'))
            if(program&&typeof program==='object')api.context(error,program,'',pointer)
            throw error
        },
        close(){
            if(previous===undefined)delete globalThis[key]
            else globalThis[key]=previous
            process.setSourceMapsEnabled(before)
        }
    }
}
