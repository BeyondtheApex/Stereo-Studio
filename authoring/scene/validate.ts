export function ensure(ok:unknown,msg:string): asserts ok {
    if(!ok) throw new Error('Studio IR: '+msg)
}
export function object(x:unknown,name:string): asserts x is Record<string,unknown> {
    ensure(typeof x==='object'&&!!x&&!Array.isArray(x),name+' must be an object')
}
export function range(n:unknown,lo:number,hi:number,label:string): asserts n is number {
    ensure(typeof n==='number'&&Number.isFinite(n)&&lo<=n&&n<=hi,
           label+' must be finite and in ['+lo+', '+hi+']')
}
export function allowed(obj:object,keys:readonly string[],label:string) {
    for(const k of Object.keys(obj)) ensure(keys.includes(k),label+' has unknown property '+k)
}
export function choice(s:unknown,list:readonly string[],label:string): asserts s is string {
    ensure(typeof s==='string'&&list.includes(s),label+' has unknown value '+String(s))
}
export function vector(v:unknown,n:number,min:number,max:number,label:string): asserts v is number[] {
    ensure(Array.isArray(v)&&v.length===n,label+' must have '+n+' components')
    for(let i=0;i<n;++i) range(v[i],min,max,label+'['+i+']')
}
