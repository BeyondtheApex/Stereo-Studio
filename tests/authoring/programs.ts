// Generated from Slang entry reflection by authoring/style.mjs.

export const selectLight = {"source":"studio:tests/authoring/filters.slang","entry":"selectLight","stage":"filter","inputs":["linear"],"output":"mask","reads":["DepthImage"],"params":{}} as const
export const tintLight = {"source":"studio:tests/authoring/filters.slang","entry":"tintLight","stage":"filter","inputs":["linear","mask"],"output":"linear","reads":[],"params":{"power":"float"}} as const
export const blurMask = {"source":"studio:tests/authoring/filters.slang","entry":"blurMask","stage":"filter","inputs":["mask"],"output":"mask","reads":[],"params":{}} as const
export const eyeField = {"source":"studio:tests/authoring/filters.slang","entry":"eyeField","stage":"filter","inputs":["linear"],"output":"field","reads":["SurfaceDepth"],"params":{}} as const
export const unpackField = {"source":"studio:tests/authoring/filters.slang","entry":"unpackField","stage":"filter","inputs":["field"],"output":"linear","reads":[],"params":{}} as const
export const blendLight = {"source":"studio:tests/authoring/filters.slang","entry":"blendLight","stage":"filter","inputs":["linear","linear","mask"],"output":"linear","reads":[],"params":{}} as const
export const mixFinish = {"source":"studio:tests/authoring/shading.slang","entry":"mixFinish","stage":"finish","inputs":[],"output":"linear","reads":[],"params":{"hue":"float3","strength":"float"}} as const
export const showHands = {"source":"studio:tests/authoring/shading.slang","entry":"showHands","stage":"surface","inputs":[],"output":"linear","reads":["ObjectTags"],"params":{}} as const
export const cones = {"source":"studio:tests/authoring/horizon.slang","entry":"cones","stage":"filter","inputs":["linear"],"output":"linear","reads":[],"params":{}} as const
export const chart = {"source":"studio:tests/capture/Optics.slang","entry":"chart","stage":"filter","inputs":["linear"],"output":"linear","reads":[],"params":{}} as const
export const signedRadius = {"source":"studio:tests/capture/Optics.slang","entry":"signedRadius","stage":"filter","inputs":["field"],"output":"linear","reads":[],"params":{}} as const
export const wedge = {"source":"studio:tests/capture/Optics.slang","entry":"wedge","stage":"filter","inputs":["linear"],"output":"linear","reads":[],"params":{}} as const
export const skinAtlas = {"source":"studio:tests/capture/Skin.slang","entry":"skinAtlas","stage":"surface","inputs":[],"output":"linear","reads":["ObjectTags","SurfaceCoverage"],"params":{}} as const
export const skinProbe = {"source":"studio:tests/capture/Skin.slang","entry":"skinProbe","stage":"surface","inputs":[],"output":"linear","reads":["ObjectTags","SurfaceCoverage"],"params":{}} as const
export const labelAtlas = {"source":"studio:tests/capture/Skin.slang","entry":"labelAtlas","stage":"surface","inputs":[],"output":"linear","reads":["ObjectTags"],"params":{"side":"uint"}} as const
export const labelCoverage = {"source":"studio:tests/capture/Skin.slang","entry":"labelCoverage","stage":"surface","inputs":[],"output":"linear","reads":["ObjectTags"],"params":{"side":"uint"}} as const
