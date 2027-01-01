// The same final SPIR-V ABI is used for ray records and task payloads.
function require(ok,label){if(!ok)throw Error(label)}
export function recordLayout(entry){
    const definitions=new Map(),constants=new Map()
    function append(id,record,depth=0){
        const type=definitions.get(id)
        require(depth<=16&&type&&record.signature.length<2048,entry+' unsupported shader record')
        const [op,,value,n]=type
        if(op===30){
            record.signature+='{'
            for(const member of type.slice(2))append(member,record,depth+1)
            record.signature+='}'
        }else if(op===28){
            const count=constants.get(n)
            require(count&&count<=65536,entry+' invalid record array')
            const before=record.bytes
            record.signature+='['+count+']'
            append(value,record,depth+1)
            record.bytes+=(record.bytes-before)*(count-1)
            require(record.bytes<=0xffffffff,entry+' record array overflow')
        }else if(op===23&&n>=2&&n<=4){
            record.signature+=n
            append(value,record,depth+1)
            record.bytes+=(n-1)*4
        }else{
            require((op===21||op===22)&&value===32,entry+' expected 32-bit record data')
            record.signature+=op===22?'f':n?'i':'u'
            record.bytes+=4
        }
    }
    function visit(op,n,word){
        if([21,22,23,28,30,32].includes(op))
            definitions.set(word(1),[op,...Array.from({length:n-1},(_,i)=>word(i+1))])
        if(op===43&&n===4)constants.set(word(2),word(3))
    }
    function variable(word){
        const pointer=definitions.get(word(1))
        require(pointer?.[0]===32&&pointer[2]===word(3),entry+' invalid record pointer')
        const record={signature:'',bytes:0}
        append(pointer[3],record)
        require(record.bytes,entry+' empty record')
        return record
    }
    return {constants,visit,variable}
}
