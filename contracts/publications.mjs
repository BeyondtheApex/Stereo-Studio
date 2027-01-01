// Project the registerable built-in sources from the same contract as the
// open PublicationPort. External sources do not need an entry here.
import {banner,identifier,expect,quote} from './model.mjs'
export function publications(m) {
    const js=[banner,'import type {PublicationPort} from "./wire.js"','export const sources={']
    const cpp=[banner,'#pragma once','#include <string_view>',
        'namespace studio::contract::sources {',
        'struct Name { std::string_view source, format; };']
    const names=new Set()
    for(const [key,v] of Object.entries(m.defs.StandardSources.properties)) {
        identifier(key)
        const source=v.const, format=v['x-publication']?.format
        const valid=s=>typeof s==='string'&&/^[a-zA-Z][a-zA-Z0-9_.-]{0,95}$/.test(s)
        expect(valid(source)&&valid(format)&&!names.has(source),'Invalid publication '+key)
        names.add(source)
        js.push('    '+key+':'+quote({source,format})+',')
        cpp.push('inline constexpr Name '+key+'{'+quote(source)+','+quote(format)+'};')
    }
    js.push('} as const satisfies Record<string,PublicationPort>','')
    cpp.push('}','')
    return {'authoring/generated/sources.ts':js.join('\n'),
            'src/contracts/generated/Sources.hpp':cpp.join('\n')}
}
