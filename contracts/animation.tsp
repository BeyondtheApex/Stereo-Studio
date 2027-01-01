using TypeSpec.JsonSchema;
namespace Studio;

// The presentation clock and an actor's local clock share key semantics.
// The enclosing sequence supplies each clip's actual duration.
model TimeKey {
  @minValue(0) @maxValue(3600) at: float64;
  @minValue(0) @maxValue(3600) animation: float64;
}
@minItems(2) @maxItems(65536) model SceneTime is Array<TimeKey>;
@minItems(2) @maxItems(4096) model ActorTime is Array<TimeKey>;

// Event times follow the monotonic transport. Names count Unicode code
// points, including combining marks, before any renderer or UI transforms.
@minLength(1) @maxLength(96) scalar MarkerName extends string;
model Mark {
  @minValue(0) @maxValue(3600) at: float64;
  name: MarkerName;
  cut?: boolean = false;
  capture?: boolean = false;
}
@maxItems(65536) model TimelineMarks is Array<Mark>;

enum ClipRootMode { Bone: "bone", InPlace: "inPlace", Extract: "extract" }
enum ClipBlendMode { Override: "override", Additive: "additive" }
@minLength(1) scalar RigSymbol extends string;

// Preserve numeric indices and named clips, including numeric-looking names.
// Resolve them against the selected asset only after transport validation.
model ClipLayerInput {
  clip: RigSymbol | uint32;
  @minValue(0) @maxValue(3600) start: float64;
  @minValue(0) @maxValue(3600) end: float64;
  @minValue(0) @maxValue(3600) offset?: float32 = 0;
  @minValue(-16) @maxValue(16) speed?: float32 = 1;
  loop?: boolean = true;
  // Poses at end are included by default. Use false on the outgoing
  // layer for a hard switch. Root displacement still integrates up to end.
  includeEnd?: boolean = true;
  @minValue(0) @maxValue(1) weight?: float32 = 1;
  @minValue(0) @maxValue(3600) fadeIn?: float64 = 0;
  @minValue(0) @maxValue(3600) fadeOut?: float64 = 0;
  mode?: ClipBlendMode = ClipBlendMode.Override;
  @minItems(1) mask?: RigSymbol[];
  source?: MotionAlias;
  rootMotion?: ClipRootMode;
}
@maxItems(64) model ClipLayers is Array<ClipLayerInput>;

@minLength(1) @maxLength(64) @pattern("^[a-zA-Z0-9_-]+$")
scalar MotionAlias extends string;
@minLength(1) @maxLength(1024) scalar RigPath extends string;

enum MotionTranslation { Root: "root", All: "all", None: "none" }
enum MotionSampler { Native: "native", Ozz: "ozz" }

@minProperties(1) @maxProperties(4096)
@extension("propertyNames", #{type:"string", minLength:1})
model JointMap is Record<RigSymbol>;

model MotionSourceInput {
  id: MotionAlias;
  asset: RigPath;
  joints?: JointMap;
  root?: RigSymbol;
  @minValue(-1000) @maxValue(1000) yaw?: float32;
  @minValue(0.000001) @maxValue(1000000) scale?: float32;
  translation?: MotionTranslation = MotionTranslation.Root;
  sampler?: MotionSampler = MotionSampler.Native;
}
@minItems(1) @maxItems(32) model MotionCatalog is Array<MotionSourceInput>;
