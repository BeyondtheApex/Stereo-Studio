// The same variant and binding contract as the single-level templates.
// Select shaders/standard/mipped.json to include both families.
import {surfaceTemplates} from './templates.js'
import {mipCoverage,mipUnlitColor,mipUnlitId,mipUnlitGuides,mipLitColor,mipLitId,mipLitGuides} from 'studio/shaders'

export const {coverage,unlit,metallicRoughness}=surfaceTemplates({
    depthCoverage:mipCoverage,unlitColor:mipUnlitColor,unlitId:mipUnlitId,unlitGuides:mipUnlitGuides,
    litColor:mipLitColor,litId:mipLitId,litGuides:mipLitGuides
},'Mip')
