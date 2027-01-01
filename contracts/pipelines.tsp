using TypeSpec.JsonSchema;
namespace Studio;

// Logical views have stable identities. Layer indices refer to the ordered
// views array of a producer, never to SV_ViewID inside one physical batch.
enum ViewSource { Scene: "scene", Camera: "camera", XR: "xr" }
enum ViewGrouping { Auto: "auto", Disabled: "disabled", Strict: "strict" }
enum ImageStage { Linear: "linear", Depth: "depth", Display: "display" }
enum TargetKind { Window: "window", XR: "xr", Offscreen: "offscreen", Encoder: "encoder" }
enum TargetFormat {
  Negotiated: "negotiated",
  Rgba8Unorm: "rgba8-unorm",
  Rgba8Srgb: "rgba8-srgb",
  Bgra8Unorm: "bgra8-unorm",
  Bgra8Srgb: "bgra8-srgb",
  Rgba16Float: "rgba16-float",
  D32Float: "d32-float",
}
enum TargetColor { Display: "display-srgb", Linear: "linear-srgb", Depth: "device-depth" }
enum ImageConversion { Identity: "identity", Scale: "scale", Present: "present" }
enum RenderClock { Display: "display", Fixed: "fixed", Event: "event", Progressive: "progressive" }
enum SnapshotPolicy { Current: "current", Latest: "latest", Frozen: "frozen" }

model LogicalView {
  @minLength(1) @maxLength(96) name: string;
  source: ViewSource;
  // XR requires a runtime projection index. A camera without an index is mono.
  sourceIndex?: uint32;
  camera?: Camera;
}

model ViewGroup {
  @minItems(1) @maxItems(32) views: string[];
}

model PipelineImage {
  @minLength(1) @maxLength(96) name: string;
  stage: ImageStage;
}

model RenderSchedule {
  clock: RenderClock;
  snapshot: SnapshotPolicy;
  @minValue(0.01) @maxValue(1000) frequencyHz?: float64;
  @minLength(1) @maxLength(96) event?: string;
  @minValue(1) budgetUs?: uint32;
}

// Graph nodes are compiled at admission, including shared scene preparation.
enum GraphOp {
  Skin: "skin", Shadow: "shadow", Surface: "surface", Capture: "capture", Display: "display",
  Filter: "filter", Glow: "glow", Grade: "grade", Film: "film", Ink: "ink",
  Custom: "custom", Monochrome: "monochrome",
}
model GraphNode {
  @minLength(1) @maxLength(64) id: string;
  `op`: GraphOp;
  @maxItems(3) inputs: string[];
  @minLength(1) @maxLength(48) kernel?: string;
}

// Logical coordinates. Physical multiview groups and frame slots are resolved
// by the runtime. These reads consume a producer image before target routing.
model PipelineImageRef {
  @minLength(1) @maxLength(96) pipeline: string;
  @minLength(1) @maxLength(96) output: string;
  @minLength(1) @maxLength(96) view: string;
}
enum MaterialSlot { Emission: "emission" }
enum MaterialPlane { XY: "xy", XZ: "xz", ZY: "zy" }
model PipelineMaterial {
  @minLength(1) @maxLength(96) object: string;
  slot: MaterialSlot;
  source: PipelineImageRef;
  plane?: MaterialPlane = MaterialPlane.XY;
}

model RenderPipeline {
  @minLength(1) @maxLength(96) name: string;
  @minItems(1) @maxItems(256) views: LogicalView[];
  grouping: ViewGrouping;
  @minItems(1) @maxItems(256) groups?: ViewGroup[];
  // Omit both dimensions to inherit the runtime's reference render extent.
  @minValue(1) width?: uint32;
  @minValue(1) height?: uint32;
  // An omitted coverage count inherits the compiled scene policy.
  @minValue(1) @maxValue(64) samples?: uint32;
  schedule?: RenderSchedule;
  @minItems(1) @maxItems(32) outputs: PipelineImage[];
  @maxItems(64) after?: string[];
  // Each image read adds a same-sample predecessor, even without after.
  @extension("x-added-after", #{major:1, minor:0})
  @minItems(1) @maxItems(8192) materials?: PipelineMaterial[];
  // Omission inherits the scene graph. Local nodes use this same shader bundle.
  @extension("x-added-after", #{major:1, minor:0})
  @minItems(4) @maxItems(45) nodes?: GraphNode[];
}

model PixelRegion {
  x: uint32;
  y: uint32;
  @minValue(1) width: uint32;
  @minValue(1) height: uint32;
}

model OutputTarget {
  @minLength(1) @maxLength(96) name: string;
  kind: TargetKind;
  format: TargetFormat;
  color: TargetColor;
  @minValue(1) width?: uint32;
  @minValue(1) height?: uint32;
  @minValue(1) layers: uint32;
  @minValue(1) @maxValue(64) samples?: uint32 = 1;
}

model OutputBinding {
  @minLength(1) @maxLength(96) pipeline: string;
  @minLength(1) @maxLength(96) output: string;
  @minLength(1) @maxLength(96) view: string;
  // Optional explicit layer assertion. The named view remains authoritative.
  sourceLayer?: uint32;
  sourceRegion?: PixelRegion;
  @minLength(1) @maxLength(96) target: string;
  targetLayer?: uint32 = 0;
  targetRegion?: PixelRegion;
  conversion: ImageConversion;
  // A local file consumer can pair its linear color with a named depth
  // output from the same view. Both planes use exactly this mapping.
  @extension("x-added-after", #{major:1, minor:0})
  @minLength(1) @maxLength(96) depth?: string;
}

model OutputPlan {
  version: 1;
  @minItems(1) @maxItems(64) pipelines: RenderPipeline[];
  @minItems(1) @maxItems(256) targets: OutputTarget[];
  @minItems(1) @maxItems(4096) bindings: OutputBinding[];
}
