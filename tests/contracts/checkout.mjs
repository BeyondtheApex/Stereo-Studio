// Exercise the public command without editing a checkout. Git archives can
// contain CRLF even when the working tree contains LF.
import assert from 'node:assert/strict'
import {spawnSync} from 'node:child_process'
import fs from 'node:fs'
import path from 'node:path'
import {fileURLToPath} from 'node:url'

const engine=fileURLToPath(new URL('../../',import.meta.url))
const home=path.join(process.env.FRAME_WORK??path.resolve(engine,'../engine-work'),'authoring')
fs.mkdirSync(home,{recursive:true})
const scratch=fs.mkdtempSync(path.join(home,'check-ir-'))
try{
    const source='authoring/studio.ts'
    const expected=fs.readFileSync(path.join(engine,'authoring/studio.ir.json'),'utf8').replaceAll('\r\n','\n')
    assert(expected.includes('\n')&&expected.includes('"version": 1'))
    const dest=path.join(scratch,'program.ir.json')
    function trial(input,ok){
        fs.writeFileSync(dest,input)
        const result=spawnSync(process.execPath,['authoring/build.mjs',source,'--check','--out',dest],
            {cwd:engine,windowsHide:true,encoding:'utf8',timeout:30000})
        if(result.error)throw result.error
        const trace=result.stdout+result.stderr
        assert.equal(result.status,ok?0:1,trace)
        assert.match(trace,ok?/matched /:/stale IR /)
        assert.equal(fs.readFileSync(dest,'utf8'),input,'--check rewrote the program')
    }
    trial(expected,true)
    const archive=expected.replaceAll('\n','\r\n')
    trial(archive,true)
    trial(archive.replace('"version": 1','"version": 2'),false)
    trial(archive.replace('"version": 1','"version":  1'),false)
    console.log('Working tree and archive EOL accepted, actual content and formatting changes rejected')
} finally {
    fs.rmSync(scratch,{recursive:true,force:true})
}
