using TypeSpec.JsonSchema;
namespace Studio;

enum FilterImage { Linear:"linear", Mask:"mask", Field:"field" }
@minLength(1) @maxLength(48) @pattern("^[a-zA-Z0-9_]+$") scalar KernelName extends string;
model FilterInput {
  name: KernelName;
  @minItems(1) @maxItems(3) inputs: FilterImage[];
  output: FilterImage;
  divisor: 1 | 2 | 4;
}
@maxProperties(16)
@extension("propertyNames", #{type:"string", minLength:1, maxLength:48})
model FilterTable is Record<FilterInput>;
@minValue(-1000000) @maxValue(1000000) scalar UniformNumber extends float32;
model UniformKeyInput {
  t: DriveSeconds;
  ease: Ease;
  @minItems(1) @maxItems(4) value: UniformNumber[];
}
model UniformInput {
  @minLength(1) @maxLength(63) @pattern("^[a-zA-Z0-9_]+$") name: string;
  @minValue(1) @maxValue(4) width: uint32;
  @minItems(1) @maxItems(65536) keys: UniformKeyInput[];
}
model StageInput {
  version: 1;
  @maxItems(16) params: UniformInput[];
  filters?: FilterTable;
}
model CompiledStage {
  ...StageInput;
  @minLength(64) @maxLength(64) @pattern("^[a-f0-9]+$") module: string;
}
model StudioFeatures {
  ...ContractVersion;
  presentation?: 1;
  startup?: 1;
}

// One published scene. The standalone renderer does not consume this format.
// Only the default studio camera supplies a built-in ordered stereo pair.
model StudioDocument {
  ...ProgramFormat;
  @minItems(2) @maxItems(2) views?: string[];
  contract?: StudioFeatures;
  presentation?: PresentationPlan;
  runtime?: RuntimePlan;
  outputs?: OutputPlan;
  compute?: ComputePlan;
  behaviors?: BehaviorPlan;
  cast?: CastInput;
  world?: WorldInput;
  shading?: CompiledStage;
  sequence?: SequenceInput;
  samples?: 1 | 2 | 4 | 8;
  @minItems(4) @maxItems(45) nodes: GraphNode[];
  @minItems(1) @maxItems(4096) timeline: HandKey[];
  @minValue(0.001) @maxValue(3600) duration: float64;
  on: Reactions;
  output: Output;
  @minValue(0) @maxValue(0.95) history: float32;
  @minValue(0) @maxValue(2) customStrength: float32;
  tracks?: PropertyTrackInput[];
  skeleton?: SkeletonInput;
}
