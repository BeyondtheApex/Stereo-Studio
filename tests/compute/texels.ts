// Image-only graph. Keep the data exactly representable in each destination.
import * as shaders from './kernels/programs.js'
import {clearImage,compute,computePlan,groups,image,kernel,read,readImage,transferImage,write}
    from '../../authoring/sdk.js'

const scalar={width:7,height:3}
const color={...scalar,color:'linear-srgb'} as const
const raw=image('signedInput',{...scalar,format:'r32-sint'})
const mono=image('mono',{...scalar,format:'r32-float'})
const linear=image('linear',{...color,format:'rgba32-float'})
const half=image('halfImage',{...color,format:'rgba16-float'})
const converted=image('converted',{...color,format:'rgba8-unorm'})
const crop=image('resampled',{width:14,height:6,color:'linear-srgb',format:'rgba16-float'})
const multisampled=image('antiAlias',{...color,format:'rgba8-unorm',samples:4})
const resolved=image('resolved',{...color,format:'rgba8-unorm'})
export default compute(computePlan({
    images:[raw,mono,linear,half,converted,crop,multisampled,resolved],
    steps:[
        kernel('values',{grid:groups([2,1,1]),ports:{signedData:write(raw),channel:write(mono),
            frame:write(linear)},
            program:shaders.values}),
        kernel('quantize',{grid:groups([2,1,1]),ports:{before:read(linear),
            small:write(half),unorm:write(converted)},
            program:shaders.quantize}),
        transferImage('magnify',half,crop,'linear'),
        clearImage('resetCoverage',multisampled),
        transferImage('resolveSample',multisampled,resolved,'resolve')
    ],
    readbacks:[raw,mono,linear,half,converted,crop,resolved].map(im=>readImage(im.name,im))
}))
