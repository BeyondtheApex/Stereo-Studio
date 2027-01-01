import {bindings} from '../../../authoring/bindings.js'

export default bindings({images:[
    {unit:'main',port:'page',budgetBytes:4194304,samples:[
        {t:0,file:'tiny.pixels',firstMip:7},
        {t:2/90,file:'full.pixels'},
        {t:5/90,file:'tail.pixels',firstMip:3},
        {t:6/90,file:'tail.pixels',firstMip:3}
    ]}
]})
